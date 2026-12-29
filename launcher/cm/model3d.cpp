// The 3D model viewer: a car, a driver's helmet or a team's tyres as the pack's model files have them (the glTF that
// season_pack.py exports, or the same file saved again by Blender), with the pack's textures, so an edit shows before
// Build. When the OBJ next to the glTF is the newer file (Build imports that one), its geometry is shown with the
// glTF's materials (matched by name; an OBJ has no decal UVs). Drawn on the CPU (a z-buffered rasterizer on every core
// into a streaming texture: no GPU code of its own, the same on every platform), again only when the view or a file
// changes; a moving view is drawn in fewer pixels when the computer is too slow for the window's size, and once it rests
// it is drawn again at twice the size and scaled down (smoother edges). Files are checked every second and reloaded when
// they change.
//   Car:    CARS/<team>/model/<team>.glb (the close car, lod0); the livery material layers the decal sheet
//           (extras f1ce_decals) over the paint through the second UV set. The tabs: <team>_lod1, _lod2, and _damage
//           (the debris and the broken nose, with the close car they come off)
//   Helmet: HELMETS/Helmet<n>/Helmet<n>.glb + HELMETS/Vent<n>/Vent<n>.glb of the driver's helmet_model / helmet_vent,
//           their Colour picture replaced by the driver's DRIVERS/<id>/Helmet/Colour.png
//   Tyres:  WHEELS/model/Wheels.glb (lod0 - lod2: tabs), the team's rim, sidewall (Blur0) and dry tread in place of the defaults
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>

#include "backend.h"
#include "cm.h"
#include "fs.h"
#include "images.h"
#include "model3d.h"
#include "mtl.h"

namespace cm {
namespace m3d {
std::shared_ptr<Tex> make_tex(int w, int h, const uint32_t* px) {
    auto t = std::make_shared<Tex>();
    Level l{w, h, std::vector<uint32_t>(px, px + (size_t)w * h)};
    uint32_t low = 255;
    for (const uint32_t p : l.px) low = std::min(low, p >> 24);
    t->low = (uint8_t)low;
    t->levels.push_back(std::move(l));
    while (t->levels.back().w > 1 || t->levels.back().h > 1) {   // box-filtered mip chain
        const Level& s = t->levels.back();
        Level d{std::max(1, s.w / 2), std::max(1, s.h / 2), {}};
        d.px.resize((size_t)d.w * d.h);
        for (int y = 0; y < d.h; y++)
            for (int x = 0; x < d.w; x++) {
                const int x0 = std::min(s.w - 1, 2 * x), x1 = std::min(s.w - 1, 2 * x + 1);
                const int y0 = std::min(s.h - 1, 2 * y), y1 = std::min(s.h - 1, 2 * y + 1);
                const uint32_t a = s.px[(size_t)y0 * s.w + x0], b = s.px[(size_t)y0 * s.w + x1];
                const uint32_t c = s.px[(size_t)y1 * s.w + x0], e = s.px[(size_t)y1 * s.w + x1];
                uint32_t o = 0;
                for (int k = 0; k < 32; k += 8)
                    o |= (((a >> k & 255) + (b >> k & 255) + (c >> k & 255) + (e >> k & 255) + 2) >> 2) << k;
                d.px[(size_t)y * d.w + x] = o;
            }
        t->levels.push_back(std::move(d));
    }
    return t;
}
std::shared_ptr<Tex> make_tex(const Pixels& p) {
    std::vector<uint32_t> px((size_t)p.w * p.h);
    memcpy(px.data(), p.px.data(), px.size() * 4);
    return make_tex(p.w, p.h, px.data());
}
}  // namespace m3d

namespace {
using namespace m3d;

// a picture file's texture, kept (until the file changes) while the viewer is open: another LOD has mostly the same
std::map<std::string, std::pair<int64_t, std::shared_ptr<Tex>>> g_texs;
std::shared_ptr<Tex> tex_file(const std::string& path) {
    const int64_t m = path.empty() ? 0 : mtime(path);
    if (!m) return nullptr;
    auto& kept = g_texs[path];
    if (kept.first == m && kept.second) return kept.second;
    auto px = images::read(path);
    kept = {m, px ? make_tex(*px) : nullptr};
    return kept.second;
}
void tex_files(const std::vector<std::string>& paths);   // (below: read on every core, tex_file has them then)

std::shared_ptr<Tex> tex_memory(const unsigned char* data, size_t n) {
    SDL_Surface* s = SDL_LoadPNG_IO(SDL_IOFromConstMem(data, n), true);
    if (!s) return nullptr;
    SDL_Surface* c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(s);
    if (!c) return nullptr;
    Pixels p;
    p.w = c->w;
    p.h = c->h;
    p.px.resize((size_t)c->w * c->h * 4);
    for (int y = 0; y < c->h; y++) memcpy(&p.px[(size_t)y * c->w * 4], (const unsigned char*)c->pixels + (size_t)y * c->pitch, (size_t)c->w * 4);
    SDL_DestroySurface(c);
    return make_tex(p);
}

// a material name as the OBJ export writes it (sg.py safe(): other characters become _), lower case, without
// Blender's .001
std::string key_of(const std::string& name) {
    std::string k;
    for (char ch : plain_name(name)) k += std::isalnum((unsigned char)ch) ? (char)std::tolower((unsigned char)ch) : '_';
    return k;
}

// ---------------------------------------------------------------- matrices (row vectors: p' = p * M, M[r * 4 + c])
using M4 = std::array<float, 16>;
M4 identity() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; }
M4 mul(const M4& a, const M4& b) {
    M4 o{};
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            for (int k = 0; k < 4; k++) o[r * 4 + c] += a[r * 4 + k] * b[k * 4 + c];
    return o;
}
// a glTF node's local matrix (glTF: column vectors, column-major; the transpose is the row-vector matrix)
M4 local_matrix(const Json& node) {
    M4 m = identity();
    if (const Json* mt = node.get("matrix"); mt && mt->a.size() == 16) {
        for (int i = 0; i < 16; i++) m[i] = (float)mt->a[i].num();   // column-major = row-vector rows
        return m;
    }
    float t[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1}, s[3] = {1, 1, 1};
    if (const Json* a = node.get("translation")) for (int i = 0; i < 3 && i < (int)a->a.size(); i++) t[i] = (float)a->a[i].num();
    if (const Json* a = node.get("rotation")) for (int i = 0; i < 4 && i < (int)a->a.size(); i++) q[i] = (float)a->a[i].num();
    if (const Json* a = node.get("scale")) for (int i = 0; i < 3 && i < (int)a->a.size(); i++) s[i] = (float)a->a[i].num();
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float r[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)},
                           {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)},
                           {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)}};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) m[i * 4 + j] = r[i][j] * s[i];
    m[12] = t[0], m[13] = t[1], m[14] = t[2];
    return m;
}
void apply(const M4& m, const float* p, float* o) {
    for (int c = 0; c < 3; c++) o[c] = p[0] * m[c] + p[1] * m[4 + c] + p[2] * m[8 + c] + m[12 + c];
}
// normals: by the inverse transpose of the 3x3 part (its cofactors), normalised
void apply_normal(const M4& m, const float* n, float* o) {
    auto at = [&](int r, int c) { return m[r * 4 + c]; };
    float cof[3][3];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            const int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
            cof[r][c] = at(r1, c1) * at(r2, c2) - at(r1, c2) * at(r2, c1);
        }
    for (int c = 0; c < 3; c++) o[c] = n[0] * cof[0][c] + n[1] * cof[1][c] + n[2] * cof[2][c];
    const float l = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
    if (l > 0) o[0] /= l, o[1] /= l, o[2] /= l;
}

// ---------------------------------------------------------------- glTF binary
struct Glb {
    Json doc;
    std::string bin;
    std::string dir;
    // an accessor as floats (count x components; integer UVs normalised)
    bool floats(int index, std::vector<float>& out, int& comps) const {
        const Json* acc = doc.get("accessors");
        if (!acc || index < 0 || index >= (int)acc->a.size()) return false;
        const Json& a = acc->a[index];
        const std::string type = a.str("type");
        comps = type == "SCALAR" ? 1 : type == "VEC2" ? 2 : type == "VEC3" ? 3 : type == "VEC4" ? 4 : 0;
        const int ct = (int)a.get("componentType")->num(), count = (int)a.get("count")->num();
        const int size = ct == 5126 || ct == 5125 ? 4 : ct == 5123 || ct == 5122 ? 2 : 1;
        const Json* bv = a.get("bufferView");
        if (!comps || !bv) return false;
        const Json& view = doc.get("bufferViews")->a[(int)bv->num()];
        const size_t off = (size_t)(view.get("byteOffset") ? view.get("byteOffset")->num() : 0) +
                           (size_t)(a.get("byteOffset") ? a.get("byteOffset")->num() : 0);
        const size_t stride = view.get("byteStride") ? (size_t)view.get("byteStride")->num() : (size_t)size * comps;
        const bool norm = a.get("normalized") && a.get("normalized")->b;
        if (off + stride * (count ? count - 1 : 0) + (size_t)size * comps > bin.size()) return false;
        out.resize((size_t)count * comps);
        for (int i = 0; i < count; i++)
            for (int c = 0; c < comps; c++) {
                const unsigned char* p = (const unsigned char*)bin.data() + off + stride * i + (size_t)size * c;
                float v;
                switch (ct) {
                    case 5126: memcpy(&v, p, 4); break;
                    case 5125: { uint32_t u; memcpy(&u, p, 4); v = (float)u; break; }
                    case 5123: { uint16_t u; memcpy(&u, p, 2); v = norm ? u / 65535.0f : u; break; }
                    case 5122: { int16_t u; memcpy(&u, p, 2); v = norm ? std::max(u / 32767.0f, -1.0f) : u; break; }
                    case 5121: v = norm ? p[0] / 255.0f : p[0]; break;
                    default: v = norm ? std::max((signed char)p[0] / 127.0f, -1.0f) : (signed char)p[0];
                }
                out[(size_t)i * comps + c] = v;
            }
        return true;
    }
};

bool read_glb(const std::string& path, Glb& g, std::string& err) {
    std::string data;
    if (!read_file(path, data) || data.size() < 20 || data.compare(0, 4, "glTF") != 0) {
        err = "not a glTF binary file";
        return false;
    }
    size_t p = 12;
    while (p + 8 <= data.size()) {
        uint32_t len, type;
        memcpy(&len, &data[p], 4);
        memcpy(&type, &data[p + 4], 4);
        if (p + 8 + len > data.size()) break;
        if (type == 0x4E4F534A && !parse(data.substr(p + 8, len), g.doc, &err)) return false;
        if (type == 0x004E4942) g.bin = data.substr(p + 8, len);
        p += 8 + ((len + 3) & ~3u);
    }
    g.dir = parent(path);
    return g.doc.type == Json::OBJ;
}

// a linear colour (glTF, .mtl) as the pictures' pixels
uint32_t colour_of(const float* rgb, float a) {
    uint32_t c = (uint32_t)(std::clamp(a, 0.0f, 1.0f) * 255 + 0.5f) << 24;
    for (int k = 0; k < 3; k++) {
        const float l = std::clamp(rgb[k], 0.0f, 1.0f), v = l <= 0.0031308f ? 12.92f * l : 1.055f * std::pow(l, 1 / 2.4f) - 0.055f;
        c |= (uint32_t)(v * 255 + 0.5f) << (8 * k);
    }
    return c;
}

std::shared_ptr<Tex> glb_image(const Glb& g, int texture_index, const std::function<std::shared_ptr<Tex>(const std::string&)>& load) {
    const Json* texs = g.doc.get("textures");
    if (!texs || texture_index < 0 || texture_index >= (int)texs->a.size()) return nullptr;
    const Json* src = texs->a[texture_index].get("source");
    const Json* imgs = g.doc.get("images");
    if (!src || !imgs || (int)src->num() >= (int)imgs->a.size()) return nullptr;
    const Json& im = imgs->a[(int)src->num()];
    if (!im.str("uri").empty()) return load(join(g.dir, im.str("uri")));
    if (const Json* bv = im.get("bufferView")) {
        const Json& view = g.doc.get("bufferViews")->a[(int)bv->num()];
        const size_t off = view.get("byteOffset") ? (size_t)view.get("byteOffset")->num() : 0, n = (size_t)view.get("byteLength")->num();
        if (off + n <= g.bin.size()) return tex_memory((const unsigned char*)g.bin.data() + off, n);
    }
    return nullptr;
}
std::string glb_image_name(const Glb& g, int texture_index) {
    const Json* texs = g.doc.get("textures");
    const Json* imgs = g.doc.get("images");
    if (!texs || !imgs || texture_index < 0 || texture_index >= (int)texs->a.size()) return {};
    const Json* src = texs->a[texture_index].get("source");
    if (!src || (int)src->num() >= (int)imgs->a.size()) return {};
    const Json& im = imgs->a[(int)src->num()];
    return !im.str("uri").empty() ? stem(im.str("uri")) : im.str("name");
}

// a picture of the game's common ones by its name (common06_ca.png), as the packs have them in each car's exported
// model/<file>_textures/common/: the car's own (dir: its model folder), else any other car's; "" when there is none
std::string common_picture(const std::string& dir, const std::string& name) {
    auto in = [&](const std::string& model) -> std::string {
        for (const std::string& d : list_dirs(model))
            if (d.size() > 9 && d.compare(d.size() - 9, 9, "_textures") == 0)
                if (const std::string f = join(join(join(model, d), "common"), name); exists(f)) return f;
        return {};
    };
    if (dir.empty() || name.empty()) return {};
    if (const std::string f = in(dir); !f.empty()) return f;
    const std::string cars = parent(parent(dir));
    for (const std::string& car : list_dirs(cars))
        if (const std::string f = in(join(join(cars, car), "model")); !f.empty()) return f;
    return {};
}
using Load = std::function<std::shared_ptr<Tex>(const std::string&)>;
// the look of the materials that are the game's own and that the model files name without describing them, by the names
// all its cars use (dir: the car's model folder); false: not one of those
bool game_look(Mat& mt, const std::string& name, const std::string& dir, const Load& load) {
    const std::string n = key_of(name);
    auto has = [&](const char* w) { return n.find(w) != std::string::npos; };
    auto look = [&](uint32_t colour, const char* picture) {
        mt.colour = colour;
        mt.blend = colour >> 24 < 255;
        if (picture) mt.base = load(common_picture(dir, picture));
        return true;
    };
    if (has("windscreen") || has("glass")) return look(0x8c37302a, nullptr);   // tinted glass
    if (has("mirror")) return look(0xffa89c90, nullptr);
    if (has("crash") || has("damaged_carb") || has("carshed")) return look(0xff1a1a1a, nullptr);   // the broken carbon
    if (has("carbonfib")) return look(0xff232323, "common_carbonfiber_ca.png");
    if (n == "common" || has("_common")) return look(0xff575d73, "common06_ca.png");
    if (has("driverswap")) {   // the number and name: the first driver's (the livery folder has both)
        const std::string livery = join(parent(dir), "livery");
        for (const std::string& f : list_files(livery))
            if (const std::string l = lower(f); l.find("driverbranding_texswap1") != std::string::npos && l.size() > 6 &&
                                                l.compare(l.size() - 4, 4, ".png") == 0 && l.find("_s.png") == std::string::npos) {
                mt.base = load(join(livery, f));
                mt.blend = true;
                return mt.base != nullptr;
            }
    }
    return false;
}

// the materials of a glTF (with the rules' textures); only: just the ones of these names (key_of)
void glb_materials(const Glb& g, const Rules& rules, Model& m, std::map<std::string, std::shared_ptr<Tex>>& cache,
                   const std::set<std::string>* only = nullptr) {
    auto load = [&](const std::string& path) {
        auto it = cache.find(path);
        if (it != cache.end()) return it->second;
        return cache[path] = tex_file(path);
    };
    if (const Json* mats = g.doc.get("materials"))
        for (const Json& j : mats->a) {
            Mat mt;
            mt.name = j.str("name");
            if (only && !only->count(key_of(mt.name))) continue;
            const std::string lo = lower(mt.name);
            mt.hidden = lo.find("shadow") != std::string::npos;
            mt.blend = j.str("alphaMode") == "BLEND" || j.str("alphaMode") == "MASK";
            int ti = -1;
            bool coloured = false;
            if (const Json* pbr = j.get("pbrMetallicRoughness")) {
                if (const Json* bt = pbr->get("baseColorTexture"); bt && bt->get("index")) ti = (int)bt->get("index")->num();
                if (const Json* f = pbr->get("baseColorFactor"); f && f->a.size() >= 3) {
                    const float rgb[3] = {(float)f->a[0].num(), (float)f->a[1].num(), (float)f->a[2].num()};
                    mt.colour = colour_of(rgb, f->a.size() > 3 ? (float)f->a[3].num() : 1.0f);
                    coloured = true;
                }
            }
            const std::string over = rules.base ? rules.base(mt.name, glb_image_name(g, ti)) : std::string();
            if (!over.empty()) mt.base = load(over);
            if (!mt.base && ti >= 0) mt.base = glb_image(g, ti, load);
            if (const Json* ex = j.get("extras"); ex && !ex->str("f1ce_decals").empty()) mt.decal = load(join(g.dir, ex->str("f1ce_decals")));
            if (!mt.base && ti >= 0) mt.base = load(common_picture(g.dir, glb_image_name(g, ti) + ".png"));   // (its file is gone)
            mt.known = mt.base || coloured || game_look(mt, mt.name, g.dir, load);
            m.mats.push_back(std::move(mt));
        }
    if (m.mats.empty() && !only) m.mats.push_back(Mat{});
}

void add_vertex(Model& m, const Vtx& v) {
    m.v.push_back(v);
    for (int k = 0; k < 3; k++) m.mn[k] = std::min(m.mn[k], v.p[k]), m.mx[k] = std::max(m.mx[k], v.p[k]);
}

// the meshes of a glTF, placed by the node tree
bool glb_meshes(const Glb& g, const Rules& rules, Model& m, int mat_base) {
    const Json* nodes = g.doc.get("nodes");
    const Json* meshes = g.doc.get("meshes");
    if (!nodes || !meshes) return false;
    std::vector<int> roots;
    const Json* scenes = g.doc.get("scenes");
    const int sc = g.doc.get("scene") ? (int)g.doc.get("scene")->num() : 0;
    if (scenes && sc < (int)scenes->a.size() && scenes->a[sc].get("nodes"))
        for (const Json& n : scenes->a[sc].get("nodes")->a) roots.push_back((int)n.num());
    std::function<void(int, const M4&, const std::string&, int)> visit = [&](int ni, const M4& parent_m, const std::string& path, int depth) {
        if (ni < 0 || ni >= (int)nodes->a.size() || depth > 64) return;
        const Json& node = nodes->a[ni];
        const std::string p = path.empty() ? node.str("name") : path + "." + node.str("name");
        if (rules.skip && rules.skip(lower(p))) return;
        const M4 w = mul(local_matrix(node), parent_m);
        const bool mirrored = w[0] * (w[5] * w[10] - w[6] * w[9]) - w[1] * (w[4] * w[10] - w[6] * w[8]) + w[2] * (w[4] * w[9] - w[5] * w[8]) < 0;
        const size_t v0 = m.v.size(), p0 = m.prims.size();
        if (const Json* mi = node.get("mesh"); mi && (int)mi->num() < (int)meshes->a.size())
            for (const Json& pr : meshes->a[(int)mi->num()].get("primitives")->a) {
                const Json* attrs = pr.get("attributes");
                if (!attrs || !attrs->get("POSITION") || (pr.get("mode") && pr.get("mode")->num() != 4)) continue;
                std::vector<float> pos, nrm, uv0, uv1, idx;
                int cp = 0, cn = 0, cu = 0, cu1 = 0, ci = 0;
                if (!g.floats((int)attrs->get("POSITION")->num(), pos, cp) || cp != 3) continue;
                if (attrs->get("NORMAL")) g.floats((int)attrs->get("NORMAL")->num(), nrm, cn);
                if (attrs->get("TEXCOORD_0")) g.floats((int)attrs->get("TEXCOORD_0")->num(), uv0, cu);
                if (attrs->get("TEXCOORD_1")) g.floats((int)attrs->get("TEXCOORD_1")->num(), uv1, cu1);
                const size_t nv = pos.size() / 3, base = m.v.size();
                for (size_t i = 0; i < nv; i++) {
                    Vtx v{};
                    apply(w, &pos[i * 3], v.p);
                    if (cn == 3 && nrm.size() >= (i + 1) * 3) apply_normal(w, &nrm[i * 3], v.n);
                    if (cu == 2 && uv0.size() >= (i + 1) * 2) v.uv0[0] = uv0[i * 2], v.uv0[1] = uv0[i * 2 + 1];
                    if (cu1 == 2 && uv1.size() >= (i + 1) * 2) v.uv1[0] = uv1[i * 2], v.uv1[1] = uv1[i * 2 + 1];
                    add_vertex(m, v);
                }
                Prim prim{mat_base + (pr.get("material") ? (int)pr.get("material")->num() : 0), {}};
                if (pr.get("indices") && g.floats((int)pr.get("indices")->num(), idx, ci)) {
                    for (float f : idx) prim.idx.push_back((uint32_t)(base + (size_t)f));
                } else {
                    for (size_t i = 0; i < nv; i++) prim.idx.push_back((uint32_t)(base + i));
                }
                prim.idx.resize(prim.idx.size() / 3 * 3);
                if (mirrored)   // (glTF: the front of a mirrored node's triangles is the other side)
                    for (size_t i = 0; i + 2 < prim.idx.size(); i += 3) std::swap(prim.idx[i + 1], prim.idx[i + 2]);
                m.tris += prim.idx.size() / 3;
                m.prims.push_back(std::move(prim));
            }
        if (m.v.size() > v0) m.objects.push_back({lower(p), v0, m.v.size(), p0, m.prims.size()});
        if (const Json* ch = node.get("children"))
            for (const Json& c : ch->a) visit((int)c.num(), w, p, depth + 1);
    };
    for (int r : roots) visit(r, identity(), "", 0);
    return true;
}

// the materials an OBJ's faces name
std::vector<std::string> obj_used(const std::string& text) {
    std::vector<std::string> out;
    std::set<std::string> have;
    for (size_t p = text.rfind("usemtl ", 0) == 0 ? 0 : text.find("\nusemtl "); p != std::string::npos; p = text.find("\nusemtl ", p + 1)) {
        const size_t a = text.find(' ', p) + 1;
        std::string name = text.substr(a, text.find_first_of("\r\n", a) - a);
        while (!name.empty() && name.back() == ' ') name.pop_back();
        if (have.insert(name).second) out.push_back(name);
    }
    return out;
}

// the geometry of an OBJ written by sg.py (world space already; object names = node paths) with the materials of
// by_key (key_of); faces of another one, or of none (Blender's "(null)"), take the one most of their object's faces
// have, as Build does, else one by the object's name (spare(name))
bool obj_meshes(const std::string& text, const Rules& rules, Model& m, const std::map<std::string, int>& by_key,
                const std::function<int(const std::string&)>& spare) {
    std::vector<std::array<float, 3>> vp, vn;
    std::vector<std::array<float, 2>> vt;
    std::map<int, size_t> prim_of;   // material -> prim index (of this object)
    int mat = -1;
    bool skip = false;
    size_t p = 0;
    // up to 3 numbers of a line (not sscanf: some C libraries measure the whole rest of the file at each call)
    auto numbers = [](const char* q, float* out, int n) {
        for (int i = 0; i < n; i++) {
            char* e;
            out[i] = strtof(q, &e);
            q = e;
        }
    };
    Object object{"", m.v.size(), 0, m.prims.size(), 0};
    auto close_object = [&] {
        object.v1 = m.v.size(), object.p1 = m.prims.size();
        const Prim* most = nullptr;
        for (size_t i = object.p0; i < object.p1; i++)
            if (m.prims[i].mat >= 0 && (!most || m.prims[i].idx.size() > most->idx.size())) most = &m.prims[i];
        for (size_t i = object.p0; i < object.p1; i++)
            if (m.prims[i].mat < 0) {
                m.prims[i].mat = most ? most->mat : spare(object.path);
                if (m.mats[(size_t)m.prims[i].mat].turned)
                    for (const uint32_t k : std::set<uint32_t>(m.prims[i].idx.begin(), m.prims[i].idx.end())) m.v[k].uv0[1] = 1 - m.v[k].uv0[1];
            }
        if (object.v1 > object.v0) m.objects.push_back(object);
    };
    while (p < text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        const char* l = text.c_str() + p;
        const size_t n = e - p;
        p = e + 1;
        if (n < 2) continue;
        if (l[0] == 'v' && l[1] == ' ') { std::array<float, 3> a{}; numbers(l + 2, a.data(), 3); vp.push_back(a); }
        else if (l[0] == 'v' && l[1] == 'n') { std::array<float, 3> a{}; numbers(l + 3, a.data(), 3); vn.push_back(a); }
        else if (l[0] == 'v' && l[1] == 't') { std::array<float, 2> a{}; numbers(l + 3, a.data(), 2); vt.push_back(a); }
        else if (l[0] == 'o' && l[1] == ' ') {
            std::string name(l + 2, n - 2);
            while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
            skip = rules.skip && rules.skip(lower(name));
            close_object();
            prim_of.clear();
            object = {lower(name), m.v.size(), 0, m.prims.size(), 0};
        } else if (n > 7 && strncmp(l, "usemtl ", 7) == 0) {
            std::string name(l + 7, n - 7);
            while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
            auto it = by_key.find(key_of(name));
            mat = it != by_key.end() ? it->second : -1;
        } else if (l[0] == 'f' && l[1] == ' ' && !skip) {
            std::vector<uint32_t> face;
            const bool turned = mat >= 0 && m.mats[(size_t)mat].turned;
            const char* q = l + 2;
            const char* end = l + n;
            while (q < end) {
                while (q < end && *q == ' ') q++;
                if (q >= end || *q == '\r') break;
                int a = 0, b = 0, c = 0;
                a = (int)strtol(q, (char**)&q, 10);
                if (*q == '/') { q++; if (*q != '/') b = (int)strtol(q, (char**)&q, 10); }
                if (*q == '/') { q++; c = (int)strtol(q, (char**)&q, 10); }
                while (q < end && *q != ' ') q++;
                auto fix = [](int i, size_t size) { return i < 0 ? (int)size + i : i - 1; };
                a = fix(a, vp.size()), b = b ? fix(b, vt.size()) : -1, c = c ? fix(c, vn.size()) : -1;
                if (a < 0 || a >= (int)vp.size()) break;
                Vtx v{};
                memcpy(v.p, vp[a].data(), 12);
                if (b >= 0 && b < (int)vt.size()) v.uv0[0] = vt[b][0], v.uv0[1] = turned ? vt[b][1] : 1 - vt[b][1];   // OBJ v up: the picture's v down
                if (c >= 0 && c < (int)vn.size()) memcpy(v.n, vn[c].data(), 12);
                face.push_back((uint32_t)m.v.size());
                add_vertex(m, v);
            }
            if (face.size() < 3) continue;
            auto it = prim_of.find(mat);
            if (it == prim_of.end()) {
                it = prim_of.emplace(mat, m.prims.size()).first;
                m.prims.push_back({mat, {}});
            }
            for (size_t k = 1; k + 1 < face.size(); k++) {
                m.prims[it->second].idx.insert(m.prims[it->second].idx.end(), {face[0], face[k], face[k + 1]});
                m.tris++;
            }
        }
    }
    close_object();
    return true;
}

// ---------------------------------------------------------------- the viewer's state
struct Part {   // one model file (obj: used when newer than the glb)
    std::string glb, obj;
    Rules rules;   // its pictures and the nodes left out
    bool driver = false;   // the in-car driver (moved by the driver position), after the car's parts
    bool missing = false;  // no file (load_model)
};
// what of the car or the tyres is shown (the tabs): lod0 the close-up model, lod1 / lod2 the far ones, the car's crash damage
enum Detail { LOD0, LOD1, LOD2, DAMAGE, LEVELS };
struct Piece {   // an object of the damage file: debris, or what stays on the car (part empty)
    std::string part;   // "fwing", "rwing", "nose"
    size_t v0, v1, p0, p1;
    float away[3];      // where it goes when the pieces are taken apart, at the slider's end
};
struct View {
    bool on = false;
    Model3D kind = Model3D::CAR;
    std::string id, title, sub, error, note;
    std::vector<Part> parts;
    std::vector<std::string> watched;   // files whose change reloads the model
    std::vector<int64_t> stamps;
    Uint64 checked = 0;
    Model model;
    bool loaded = false, framed = false;   // framed: the camera was set to a model
    int level = LOD0;
    bool levels = false;      // it has more than the close-up model: tabs
    size_t tris[LEVELS] = {}; // of the car or tyres alone, once shown
    std::string file;         // the first part's
    // the damage (level DAMAGE): the debris and stump, their vertices where the file has them (from the first one on)
    std::vector<Piece> pieces;
    std::vector<Vtx> pieces_rest;
    size_t car_p0 = 0, car_p1 = 0;   // the unbroken rest of the car (prims)
    bool show_car = true, show_stump = true, show_debris = true;
    float apart = 0.4f;
    // camera
    float yaw = 0.6f, pitch = 0.25f, dist = 0, tgt[3] = {0, 0, 0};
    bool dirty = true, fine = false;
    Uint64 moved = 0;
    // the picture
    SDL_Texture* tex = nullptr;
    int tw = 0, th = 0;
    int rw = 0, rh = 0;   // the part of tex the view is in (less than all of it when drawn in fewer pixels)
    float scale = 1;      // the size a moving view is drawn at, 1 = every pixel of the window
    std::vector<uint32_t> color, big;
    // the driver in the car (CAR): his vertices (from drv_v0, materials from drv_m0) as posed in the cache files,
    // placed by the team's driver position each time it changes
    size_t drv_v0 = SIZE_MAX, drv_m0 = SIZE_MAX;
    std::vector<Vtx> drv_rest;
    bool drv_show = true, see_through = false;
    std::string drv_state;   // "" ready (or no driver), else what the panel says instead of the controls
};
View g_mv;
bool g_driver_requested = false;   // the driver model cache was asked for in this session

std::string newest(const Part& p) {
    const bool g = exists(p.glb), o = !p.obj.empty() && exists(p.obj);
    if (g && o) return mtime(p.obj) > mtime(p.glb) + 1 ? p.obj : p.glb;
    return g ? p.glb : o ? p.obj : std::string();
}

void reset_camera() {
    const Model& m = g_mv.model;
    float r2 = 0;   // the bounding sphere, fitted to the view's height (and a margin per kind)
    for (int k = 0; k < 3; k++) {
        g_mv.tgt[k] = (m.mn[k] + m.mx[k]) / 2;
        r2 += (m.mx[k] - m.mn[k]) * (m.mx[k] - m.mn[k]) / 4;
    }
    const float margin = g_mv.kind == Model3D::CAR ? 0.74f : g_mv.kind == Model3D::HELMET ? 1.0f : 0.8f;
    g_mv.dist = std::max(0.05f, std::sqrt(r2) / std::tan(0.5f * 32.0f * 3.14159f / 180.0f) * margin);
    g_mv.yaw = g_mv.kind == Model3D::HELMET ? 2.4f : 0.65f;
    g_mv.pitch = 0.28f;
    g_mv.dirty = true;
}

// ---------------------------------------------------------------- the driver in the car
// The cache (cm_backend.py driver_model, made once from the game files, next to the launcher): the in-car driver
// seated, his body, helmet shapes, vents, each team's steering wheel and the classic cars' heads and bodies, in the driver's own
// space (origin = the car's driverposition node). Shown with the pack's pictures: the team's in-car overalls and
// arms, its steering wheel, the first driver's helmet.
std::string driver_dir() { return join(A.launcher_dir, "content_manager_driver"); }
const int DRIVER_MODEL_VERSION = 2;   // (cm_backend.py)
bool driver_info(Json& info) {
    std::string t;
    return read_file(join(driver_dir(), "driver.json"), t) && parse(t, info) && info.get("version") &&
           (int)info.get("version")->num() == DRIVER_MODEL_VERSION;
}
// a pack picture: the first of these files that exists ("" when none)
std::string first_file(std::initializer_list<std::string> rels) {
    for (const std::string& r : rels)
        if (exists(pack_path(r))) return pack_path(r);
    return {};
}
std::vector<Part> driver_parts(const std::string& team) {
    Json info;
    if (!driver_info(info)) return {};
    const std::string dir = driver_dir();
    auto part = [&](const std::string& file, Rules rules) {
        Part p{join(dir, file), "", std::move(rules)};
        p.driver = true;
        return p;
    };
    std::vector<Part> out;
    // the body: a classic car's driver has his own (with its own overalls), else the 2006 one in the team's
    const Json* bodies = info.get("bodies");
    const bool classic = bodies && bodies->get(team);
    const std::string arms = first_file({"CARS/" + team + "/driver/InCarArmsHiRes.png", "CARS/" + team + "/driver/InCarArms.png"}),
                      suit = first_file({"CARS/" + team + "/driver/InCarOverallsHiRes.png", "CARS/" + team + "/driver/InCarOveralls.png"});
    Rules body;
    body.base = [arms, suit](const std::string&, const std::string& image) {
        const std::string i = lower(image);
        return i.find("arms") != std::string::npos ? arms : i.find("lowbody") != std::string::npos ? suit : std::string();
    };
    out.push_back(classic ? part(bodies->str(team), {}) : part("Body.glb", body));
    // the head: a classic car's own, else the first driver's helmet shape, vent and paint
    const Json* heads = info.get("heads");
    if (heads && heads->get(team)) {
        out.push_back(part(heads->str(team), {}));
    } else {
        const Json* t = find_row("teams", team);
        const Json* d = t ? find_row("drivers", t->str("driver1")) : nullptr;
        const int shape = d && d->get("helmet_model") ? std::clamp((int)d->get("helmet_model")->num(), 0, 2) : 0;
        const int vent = d && d->get("helmet_vent") ? (int)d->get("helmet_vent")->num() : -1;
        const std::string colour = d ? first_file({"DRIVERS/" + d->str("id") + "/Helmet/Colour.png"}) : std::string();
        Rules helmet;
        helmet.base = [colour](const std::string&, const std::string& image) { return lower(image) == "colour" ? colour : std::string(); };
        out.push_back(part("Helmet" + std::to_string(shape) + ".glb", helmet));
        if (vent >= 0 && vent <= 5) out.push_back(part("Vent" + std::to_string(vent) + ".glb", helmet));
    }
    // the steering wheel, its colour picture from the pack's STEERING/<team>
    const Json* wheels = info.get("wheels");
    const std::string wteam = wheels && wheels->get(team) ? team : "Generic";
    std::string wheel_c;
    for (const std::string& f : list_files(pack_path("STEERING/" + wteam)))
        if (lower(f).size() > 6 && lower(f).compare(lower(f).size() - 6, 6, "_c.png") == 0) wheel_c = pack_path("STEERING/" + wteam + "/" + f);
    Rules wheel;
    wheel.base = [wheel_c](const std::string& material, const std::string& image) {
        return image.empty() && lower(material).find("steeringwheel") != std::string::npos ? wheel_c : std::string();
    };
    if (wheels && wheels->get(wteam)) out.push_back(part(wheels->str(wteam), wheel));
    return out;
}

// the driver at the team's position (DATABASE/driver_positions.json as edited now), the car see-through or not
void place_driver() {
    View& v = g_mv;
    for (size_t i = 0; i < v.model.mats.size(); i++) {
        Mat& mt = v.model.mats[i];
        const bool drv = i >= v.drv_m0;
        mt.fade = !drv && v.see_through ? 70 : 0;
        if (drv) mt.hidden = !v.drv_show;
    }
    if (v.drv_v0 == SIZE_MAX) return;
    float p[4] = {0, 0, 0, 0};   // forward, up, side (cm), recline (degrees)
    const Json* pos = A.season.driver_pos.get(v.id);
    if (!pos) pos = A.season.driver_pos_game.get(v.id);
    const char* keys[4] = {"forward", "up", "side", "recline"};
    for (int k = 0; k < 4; k++)
        if (const Json* x = pos ? pos->get(keys[k]) : nullptr) p[k] = (float)x->num();
    const float a = p[3] * 3.14159265f / 180, c = std::cos(a), s = std::sin(a);
    // rows of the node's matrix (season_pack.py with_driver_position): [1 0 0] [0 c -s] [0 s c], then the place
    for (size_t i = 0; i < v.drv_rest.size(); i++) {
        const Vtx& r = v.drv_rest[i];
        Vtx& o = v.model.v[v.drv_v0 + i];
        o.p[0] = r.p[0] + p[2] / 100;
        o.p[1] = r.p[1] * c + r.p[2] * s + p[1] / 100;
        o.p[2] = -r.p[1] * s + r.p[2] * c + p[0] / 100;
        o.n[0] = r.n[0];
        o.n[1] = r.n[1] * c + r.n[2] * s;
        o.n[2] = -r.n[1] * s + r.n[2] * c;
    }
    v.dirty = true;
    v.fine = false;
    v.moved = SDL_GetTicks();
}

// ---------------------------------------------------------------- the crash damage
// The car's part an object belongs to when it is one that breaks off (its path or readable name, as sg.py
// simple_car_parts takes them: REAR_WING_x, rwing, carparts.lod0.pitsnose.nose.x), else ""
std::string breaking_part(const std::string& path) {
    size_t p = 0;
    while (p <= path.size()) {
        const size_t e = std::min(path.find('.', p), path.size());
        std::string k;
        for (size_t i = p; i < e; i++)
            if (std::isalnum((unsigned char)path[i])) k += (char)std::tolower((unsigned char)path[i]);
        for (const auto& [start, part] : {std::pair{"fwing", "fwing"}, std::pair{"frontwing", "fwing"}, std::pair{"rwing", "rwing"},
                                          std::pair{"rearwing", "rwing"}, std::pair{"nose", "nose"}})
            if (k.rfind(start, 0) == 0) return part;
        p = e + 1;
    }
    return {};
}
// the damage file's objects (the first part): debris is <part>_damaged<n>, the rest the broken nose left on the car
void find_pieces(const Model& m, size_t objects) {
    View& v = g_mv;
    v.pieces.clear();
    std::map<std::string, std::array<float, 4>> middle;   // of each part's debris: the sum of the pieces' middles, how many
    auto centre = [&](const Piece& p, float* c) {
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (size_t i = p.v0; i < p.v1; i++)
            for (int k = 0; k < 3; k++) lo[k] = std::min(lo[k], m.v[i].p[k]), hi[k] = std::max(hi[k], m.v[i].p[k]);
        for (int k = 0; k < 3; k++) c[k] = (lo[k] + hi[k]) / 2;
    };
    for (size_t i = 0; i < objects; i++) {
        const Object& o = m.objects[i];
        const size_t d = o.path.find("_damaged");
        const bool debris = d != std::string::npos && d + 8 < o.path.size() && std::isdigit((unsigned char)o.path[d + 8]);
        Piece p{debris ? breaking_part(o.path) : "", o.v0, o.v1, o.p0, o.p1, {0, 0, 0}};
        if (debris && p.part.empty()) p.part = "other";
        if (debris) {
            float c[3];
            centre(p, c);
            auto& s = middle[p.part];
            for (int k = 0; k < 3; k++) s[k] += c[k];
            s[3]++;
        }
        v.pieces.push_back(p);
    }
    // apart: each piece away from its part's middle, and the parts away from the car (z: forward)
    for (Piece& p : v.pieces) {
        if (p.part.empty()) continue;
        const float up = p.part == "fwing" ? -0.1f : 0.35f, forward = p.part == "rwing" ? -0.7f : p.part == "fwing" ? 1.4f : 0.8f;
        float c[3];
        centre(p, c);
        const auto& s = middle[p.part];
        for (int k = 0; k < 3; k++) p.away[k] = (c[k] - s[k] / s[3]) * 2.5f + (k == 1 ? up : k == 2 ? forward : 0);
    }
}
void place_pieces() {
    View& v = g_mv;
    if (v.level != DAMAGE) return;
    for (const Piece& p : v.pieces) {
        for (size_t i = p.v0; i < p.v1; i++)
            for (int k = 0; k < 3; k++) v.model.v[i].p[k] = v.pieces_rest[i].p[k] + p.away[k] * v.apart;
        for (size_t i = p.p0; i < p.p1; i++) v.model.prims[i].hidden = !(p.part.empty() ? v.show_stump : v.show_debris);
    }
    for (size_t i = v.car_p0; i < v.car_p1; i++) v.model.prims[i].hidden = !v.show_car;
    v.dirty = true;
    v.fine = false;
    v.moved = SDL_GetTicks();
}

// the materials an OBJ names, added to the model as Build takes them: the car's own by that name (the glTF exported
// with the file; for the far cars and the damage also the close-up car's: they are one model in the game), else the
// .mtl's (made in Blender), else the game's common ones. Returns name (key_of) -> material
std::map<std::string, int> obj_materials(const Part& part, const Glb& g, const std::vector<std::string>& used, bool damage,
                                         std::map<std::string, std::shared_ptr<Tex>>& cache) {
    Model& m = g_mv.model;
    const std::string dir = parent(part.obj);
    const Load picture = [&](const std::string& path) -> std::shared_ptr<Tex> {
        if (path.empty()) return nullptr;
        auto it = cache.find(path);
        return it != cache.end() ? it->second : (cache[path] = tex_file(path));
    };
    std::set<std::string> keys;
    for (const std::string& n : used)
        if (n != "(null)") keys.insert(key_of(n));
    std::map<std::string, const MtlMat*> mtl;
    std::vector<std::string> pictures;
    for (const MtlMat& mm : mtl_materials(part.obj))
        if (keys.count(key_of(mm.name)) && mtl.emplace(key_of(mm.name), &mm).second) pictures.push_back(mm.base);
    tex_files(pictures);
    std::map<std::string, int> out;
    auto from_glb = [&](const Glb& glb, const Rules& rules) {
        const size_t first = m.mats.size();
        glb_materials(glb, rules, m, cache, &keys);
        for (size_t i = first; i < m.mats.size(); i++)
            if (auto [it, added] = out.emplace(key_of(m.mats[i].name), (int)i); !added && !m.mats[(size_t)it->second].known) it->second = (int)i;
    };
    from_glb(g, part.rules);
    std::set<std::string> own;   // the car's (or the game's common) ones, not made in Blender
    const std::string close_up = join(dir, g_mv.id + ".glb");
    if (g_mv.kind == Model3D::CAR && !part.driver && close_up != part.glb && parent(part.glb) == parent(pack_path("CARS/" + g_mv.id + "/model/x")) &&
        exists(close_up)) {
        Glb c;
        std::string err;
        if (read_glb(close_up, c, err)) from_glb(c, {});
        g_mv.watched.push_back(close_up);
    }
    for (const auto& [key, i] : out) own.insert(key);
    for (const std::string& name : used) {
        const std::string key = key_of(name);
        if (name == "(null)") continue;
        auto it = out.find(key);
        if (it != out.end() && m.mats[(size_t)it->second].known) continue;
        const MtlMat* mm = mtl.count(key) ? mtl[key] : nullptr;
        Mat mt;
        if (it != out.end()) mt = m.mats[(size_t)it->second];   // (the car's, its picture not known: the Toro Rosso's driverswap)
        mt.name = name;
        mt.hidden |= key.find("shadow") != std::string::npos;
        mt.base = mm ? picture(mm->base) : nullptr;
        if (mm && !mt.base && !mm->missing.empty()) mt.base = picture(common_picture(dir, stem(mm->missing) + ".png"));   // (a path on another PC)
        if (mt.base) {
            // see-through as Build makes it: by the picture's alpha (sg.py ALPHA_OPAQUE). Without a map_d an exported
            // picture's alpha is its shine
            const bool exported = mm->base.empty() || mm->base.find("_textures/") != std::string::npos || mm->base.find("_textures\\") != std::string::npos;
            mt.blend |= mt.base->low < (mm->alpha ? 255 : exported ? 0 : 200);
            if (exported) own.insert(key);
        } else if (mm && mm->d < 1) {
            mt.colour = colour_of(mm->kd, mm->d);
            mt.blend = true;
        } else if (game_look(mt, name, dir, picture)) {
            own.insert(key);
        } else {
            if (mm) mt.colour = colour_of(mm->kd, 1);
            else if (damage) mt.colour = 0xff1a1a1a;   // (the damage's own: the broken inside)
            else if (it == out.end()) continue;        // unknown: drawn as the rest of the part
        }
        if (it != out.end()) {
            m.mats[(size_t)it->second] = std::move(mt);
        } else {
            m.mats.push_back(std::move(mt));
            out[key] = (int)m.mats.size() - 1;
        }
    }
    for (const auto& [key, i] : out) m.mats[(size_t)i].turned = own.count(key) && !(mtl.count(key) && mtl[key]->upright);
    return out;
}

void load_model() {
    View& v = g_mv;
    v.model = Model{};
    v.error.clear();
    v.note.clear();
    v.watched.clear();
    std::map<std::string, std::shared_ptr<Tex>> cache;
    v.drv_v0 = v.drv_m0 = SIZE_MAX;
    v.pieces.clear();
    v.pieces_rest.clear();
    v.car_p0 = v.car_p1 = 0;
    v.file.clear();
    for (size_t pi = 0; pi < v.parts.size(); pi++) {
        Part& part = v.parts[pi];
        if (part.driver && v.drv_v0 == SIZE_MAX) v.drv_v0 = v.model.v.size(), v.drv_m0 = v.model.mats.size();
        const std::string file = newest(part);
        part.missing = file.empty();
        if (part.missing) {
            if (v.error.empty()) v.error = "No 3D model file " + pack_rel(part.glb) + " in this pack";
            continue;
        }
        const size_t prims0 = v.model.prims.size(), tris0 = v.model.tris;
        Glb g;
        std::string err;
        const int base = (int)v.model.mats.size();
        if (exists(part.glb)) {
            if (!read_glb(part.glb, g, err)) {
                v.error = pack_rel(part.glb) + ": " + err;
                continue;
            }
            v.watched.push_back(part.glb);
        }
        if (file == part.obj) {
            std::string text;
            read_file(part.obj, text);
            const std::map<std::string, int> mats = obj_materials(part, g, obj_used(text), v.level == DAMAGE && pi == 0, cache);
            obj_meshes(text, part.rules, v.model, mats, [&](const std::string& object) {
                Mat mt;
                mt.name = object;
                mt.colour = 0xff232323;
                game_look(mt, object, parent(part.obj), [&](const std::string& p) { return tex_file(p); });
                v.model.mats.push_back(std::move(mt));
                return (int)v.model.mats.size() - 1;
            });
            for (const std::string& f : mtl_files(part.obj)) v.watched.push_back(f);
            if (exists(part.glb)) v.note = "Showing the edited OBJ (newer than the glTF: Build imports it), with the glTF's materials and its own .mtl ones";
        } else {
            glb_materials(g, part.rules, v.model, cache);
            glb_meshes(g, part.rules, v.model, base);
        }
        if (!part.obj.empty()) v.watched.push_back(part.obj);
        if (pi == 0) {
            v.file = file;
            v.tris[v.level] = v.model.tris - tris0;
            if (v.level == DAMAGE) find_pieces(v.model, v.model.objects.size()), v.pieces_rest = v.model.v;
        } else if (pi == 1 && v.level == DAMAGE) {
            v.car_p0 = prims0, v.car_p1 = v.model.prims.size();
        }
    }
    for (const auto& [path, t] : cache) v.watched.push_back(path);
    v.drv_rest.clear();
    if (v.drv_v0 != SIZE_MAX) v.drv_rest.assign(v.model.v.begin() + (long)v.drv_v0, v.model.v.end());
    place_driver();
    place_pieces();
    v.stamps.clear();
    std::sort(v.watched.begin(), v.watched.end());
    v.watched.erase(std::unique(v.watched.begin(), v.watched.end()), v.watched.end());
    for (const std::string& f : v.watched) unsee(f), v.stamps.push_back(seen(f));
    v.loaded = true;
    v.dirty = true;
    v.fine = false;
    v.moved = SDL_GetTicks();
    if (!v.framed && v.error.empty() && !v.model.v.empty()) reset_camera(), v.framed = true;
}

// ---------------------------------------------------------------- drawing (CPU, on every core)
// The picture is cut into bands of rows, each drawn by one thread: first the depth and the front triangle of every
// pixel, then the textures and light of that triangle only (nothing hidden is textured), then the see-through parts.
class Pool {
public:
    Pool() {
        const int n = std::clamp((int)std::thread::hardware_concurrency() - 1, 0, 23);
        for (int i = 0; i < n; i++) threads_.emplace_back([this] { worker(); });
    }
    ~Pool() {
        {
            std::lock_guard l(m_);
            stop_ = true;
        }
        go_.notify_all();
        for (std::thread& t : threads_) t.join();
    }
    int size() const { return (int)threads_.size() + 1; }
    // f(0) .. f(n - 1), in any order on all the threads and this one; back when all are done
    void run(int n, const std::function<void(int)>& f) {
        {
            std::lock_guard l(m_);
            f_ = &f;
            n_ = n;
            next_ = 0;
            busy_ = (int)threads_.size();
            turn_++;
        }
        go_.notify_all();
        for (int i; (i = next_++) < n;) f(i);
        std::unique_lock l(m_);
        done_.wait(l, [this] { return busy_ == 0; });
    }

private:
    void worker() {
        uint64_t seen = 0;
        std::unique_lock l(m_);
        for (;;) {
            go_.wait(l, [&] { return stop_ || turn_ != seen; });
            if (stop_) return;
            seen = turn_;
            const auto& f = *f_;
            const int n = n_;
            l.unlock();
            for (int i; (i = next_++) < n;) f(i);
            l.lock();
            if (--busy_ == 0) done_.notify_one();
        }
    }
    std::vector<std::thread> threads_;
    std::mutex m_;
    std::condition_variable go_, done_;
    const std::function<void(int)>* f_ = nullptr;
    int n_ = 0, busy_ = 0;
    std::atomic<int> next_{0};
    uint64_t turn_ = 0;
    bool stop_ = false;
};
Pool& pool() {
    static Pool p;
    return p;
}

void tex_files(const std::vector<std::string>& paths) {
    std::vector<std::pair<std::string, int64_t>> todo;
    for (const std::string& p : paths) {
        const int64_t t = p.empty() ? 0 : mtime(p);
        const auto it = g_texs.find(p);
        if (!t || (it != g_texs.end() && it->second.first == t && it->second.second)) continue;
        if (std::find(todo.begin(), todo.end(), std::pair{p, t}) == todo.end()) todo.push_back({p, t});
    }
    std::vector<std::shared_ptr<Tex>> done(todo.size());
    pool().run((int)todo.size(), [&](int i) {
        if (auto px = images::read(todo[(size_t)i].first)) done[(size_t)i] = make_tex(*px);
    });
    for (size_t i = 0; i < todo.size(); i++) g_texs[todo[i].first] = {todo[i].second, done[i]};
}

inline int ifloor(float v) {
    const int i = (int)v;
    return i - (v < (float)i);
}
inline int iceil(float v) {
    const int i = (int)v;
    return i + (v > (float)i);
}
// two pixels weighted (256 - w : w), two channels at a time
inline uint32_t lerp(uint32_t a, uint32_t b, uint32_t w) {
    const uint32_t m = 0x00ff00ffu, v = 256 - w;
    return (((a & m) * v + (b & m) * w) >> 8 & m) | (((a >> 8 & m) * v + (b >> 8 & m) * w) & ~m);
}
// bilinear, wrapping (the parts' UVs go past 0..1)
inline uint32_t sample(const Level& l, float u, float v) {
    const float fx = (u - (float)ifloor(u)) * (float)l.w - 0.5f, fy = (v - (float)ifloor(v)) * (float)l.h - 0.5f;
    int x0 = ifloor(fx), y0 = ifloor(fy);   // -1 .. size - 1
    const uint32_t wx = (uint32_t)((fx - (float)x0) * 256) & 255, wy = (uint32_t)((fy - (float)y0) * 256) & 255;
    if (x0 < 0) x0 = l.w - 1;
    if (y0 < 0) y0 = l.h - 1;
    if ((unsigned)x0 >= (unsigned)l.w) x0 = 0;   // (UVs that are not numbers)
    if ((unsigned)y0 >= (unsigned)l.h) y0 = 0;
    const int x1 = x0 + 1 == l.w ? 0 : x0 + 1, y1 = y0 + 1 == l.h ? 0 : y0 + 1;
    const uint32_t *r0 = &l.px[(size_t)y0 * l.w], *r1 = &l.px[(size_t)y1 * l.w];
    return lerp(lerp(r0[x0], r0[x1], wx), lerp(r1[x0], r1[x1], wx), wy);
}
inline uint32_t shade(uint32_t c, float k) {
    const uint32_t q = (uint32_t)(k * 256);
    const uint32_t r = std::min(255u, (c & 255) * q >> 8), g = std::min(255u, (c >> 8 & 255) * q >> 8), b = std::min(255u, (c >> 16 & 255) * q >> 8);
    return r | g << 8 | b << 16 | (c & 0xff000000u);
}
inline uint32_t mix(uint32_t dst, uint32_t src, int a) {   // src over dst, a 0..255
    return lerp(dst, src, (uint32_t)(a + (a >> 7))) | 0xff000000u;
}

struct SV { float x, y, iz, dz, light, z; };   // iz: the weight of perspective-correct interpolation (1: ortho); dz: the depth key
// a triangle on the screen: its box in pixels, and the weights of its vertices b and c as they change along x and y
// from vertex a (a's weight is the rest)
struct Setup {
    uint32_t a, b, c;
    int mat, x0, x1, y0, y1;
    float ax, ay, bx, by, cx, cy;
    float back;                  // seen from its back: how much further its depth key counts (0: from its front)
    uint8_t base_lv, decal_lv;   // the mip levels
};
// the pixels of row y inside the triangle (a hair more, so that no gap opens between neighbours); false: none
inline bool span(const Setup& t, int y, int& xa, int& xb) {
    const float dy = (float)y + 0.5f - t.ay, e = 1e-5f, off = t.ax - 0.5f;
    float lo = (float)t.x0 - off, hi = (float)t.x1 - off;
    const float r1 = dy * t.by, r2 = dy * t.cy;
    const float r[3] = {r1, r2, 1 - r1 - r2}, s[3] = {t.bx, t.cx, -t.bx - t.cx};
    for (int k = 0; k < 3; k++) {
        if (s[k] > 0) lo = std::max(lo, (-e - r[k]) / s[k]);
        else if (s[k] < 0) hi = std::min(hi, (-e - r[k]) / s[k]);
        else if (r[k] < -e) return false;
    }
    if (!(lo <= hi)) return false;
    xa = std::max(t.x0, iceil(lo + off));
    xb = std::min(t.x1, ifloor(hi + off));
    return xa <= xb;
}
// a value given at the three vertices, along a row: at its first pixel, and the step to the next one
struct Lin {
    float v, s;
    Lin(const Setup& t, float w1, float w2, float a, float b, float c)
        : v(a + w1 * (b - a) + w2 * (c - a)), s(t.bx * (b - a) + t.cx * (c - a)) {}
    float at(int i) const { return v + s * (float)i; }
};

// the textures and light of pixels xa..xb of row y; z: the depths there, for see-through triangles (mixed over col)
void fill(const Model& m, const std::vector<SV>& sv, const Setup& t, int y, int xa, int xb, uint32_t* col, float* uv, float* z) {
    const Mat& mt = m.mats[(size_t)t.mat];
    const SV &A = sv[t.a], &B = sv[t.b], &C = sv[t.c];
    const Vtx &va = m.v[t.a], &vb = m.v[t.b], &vc = m.v[t.c];
    const float dx = (float)xa + 0.5f - t.ax, dy = (float)y + 0.5f - t.ay;
    const float w1 = dx * t.bx + dy * t.by, w2 = dx * t.cx + dy * t.cy;
    auto lin = [&](float a, float b, float c) { return Lin(t, w1, w2, a * A.iz, b * B.iz, c * C.iz); };
    const Lin iz = lin(1, 1, 1), light = lin(A.light, B.light, C.light), dk(t, w1, w2, A.dz - t.back, B.dz - t.back, C.dz - t.back);
    const Lin u0 = lin(va.uv0[0], vb.uv0[0], vc.uv0[0]), v0 = lin(va.uv0[1], vb.uv0[1], vc.uv0[1]);
    const Lin u1 = lin(va.uv1[0], vb.uv1[0], vc.uv1[0]), v1 = lin(va.uv1[1], vb.uv1[1], vc.uv1[1]);
    const Level* base = mt.base ? &mt.base->levels[t.base_lv] : nullptr;
    const Level* decal = mt.decal ? &mt.decal->levels[t.decal_lv] : nullptr;
    for (int i = 0; i <= xb - xa; i++) {
        const int x = xa + i;
        if (z && dk.at(i) <= z[x]) continue;
        const float k = 1.0f / iz.at(i);   // perspective-correct
        uint32_t texel = mt.colour;
        if (base) {
            texel = sample(*base, u0.at(i) * k, v0.at(i) * k);
            if (!z) texel |= 0xff000000u;   // the alpha of an opaque material is its shine mask
        }
        if (decal) {
            const uint32_t d = sample(*decal, u1.at(i) * k, v1.at(i) * k);
            texel = (texel & 0xff000000u) | (mix(texel, d, (int)(d >> 24)) & 0xffffffu);
        }
        if (mt.fade) texel = (texel & 0xffffffu) | (mt.blend ? (texel >> 24) * mt.fade / 255 : (uint32_t)mt.fade) << 24;
        const uint32_t lit = shade(texel, light.at(i) * k);
        if (z) {
            const int al = (int)(lit >> 24);
            if (al >= 8) col[x] = mix(col[x], lit, al);
            if (al >= 250) z[x] = dk.at(i);   // (solid there: hides what is behind, whatever the order)
        } else {
            col[x] = lit | 0xff000000u;
            if (uv) uv[2 * x] = u0.at(i) * k, uv[2 * x + 1] = v0.at(i) * k;
        }
    }
}
}  // namespace

namespace m3d {
Basis basis(const Camera& v, int H) {
    Basis b;
    const float cp = std::cos(v.pitch), sp = std::sin(v.pitch), cy = std::cos(v.yaw), sy = std::sin(v.yaw);
    const float eye[3] = {v.tgt[0] + v.dist * cp * sy, v.tgt[1] + v.dist * sp, v.tgt[2] + v.dist * cp * cy};
    const float f[3] = {-cp * sy, -sp, -cp * cy};
    float r[3] = {-f[2], 0, f[0]};   // f x up
    const float rl = std::sqrt(r[0] * r[0] + r[2] * r[2]);
    for (float& c : r) c /= rl > 0 ? rl : 1;
    const float u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
    memcpy(b.eye, eye, sizeof(eye));
    memcpy(b.f, f, sizeof(f));
    memcpy(b.r, r, sizeof(r));
    memcpy(b.u, u, sizeof(u));
    b.focal = v.ortho ? H / std::max(1e-6f, v.ortho_h) : (H / 2.0f) / std::tan(0.5f * 32.0f * 3.14159f / 180.0f);
    return b;
}
bool project(const Camera& c, const Basis& b, int W, int H, const float p[3], float& x, float& y) {
    const float d[3] = {p[0] - b.eye[0], p[1] - b.eye[1], p[2] - b.eye[2]};
    const float vx = d[0] * b.r[0] + d[1] * b.r[1] + d[2] * b.r[2], vy = d[0] * b.u[0] + d[1] * b.u[1] + d[2] * b.u[2];
    const float vz = d[0] * b.f[0] + d[1] * b.f[1] + d[2] * b.f[2];
    const float k = c.ortho ? b.focal : vz > 1e-6f ? b.focal / vz : 0.0f;
    x = W / 2.0f + vx * k;
    y = H / 2.0f - vy * k;
    return c.ortho || vz > 1e-6f;
}

void render(const Model& m, const Camera& v, int W, int H, std::vector<uint32_t>& col, std::vector<float>* uvb) {
    col.resize((size_t)W * H);
    if (uvb) uvb->resize((size_t)W * H * 2);
    // (kept between frames: the main thread draws, one picture at a time)
    static std::vector<SV> sv;
    static std::vector<Setup> tris;
    static std::vector<std::vector<uint32_t>> bins;   // [part of the triangles][band]: the solid triangles there
    static std::vector<std::vector<std::pair<float, uint32_t>>> glass;   // the see-through ones, with their distance
    static std::vector<std::vector<uint32_t>> glass_bins;
    Pool& p = pool();
    // camera
    const Basis bs = basis(v, H);
    const float *eye = bs.eye, *f = bs.f, *r = bs.r, *u = bs.u;
    const float focal = bs.focal;
    const float near_z = v.ortho ? -1e9f : std::max(0.01f, v.dist * 0.02f);
    // light from the camera's upper left, both faces lit
    float L[3];
    for (int k = 0; k < 3; k++) L[k] = -f[k] * 0.75f + u[k] * 0.5f - r[k] * 0.35f;
    const float ll = std::sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
    for (float& c : L) c /= ll;
    // sides nearer to each other than this are one sheet: 8 mm of a 5 m car
    float size2 = 0;
    for (int k = 0; k < 3; k++) size2 += (m.mx[k] - m.mn[k]) * (m.mx[k] - m.mn[k]);
    const float thin = 0.0015f * std::sqrt(size2);
    sv.resize(m.v.size());
    const size_t VN = 4096;
    p.run((int)((m.v.size() + VN - 1) / VN), [&](int part) {
        for (size_t i = part * VN, e = std::min(m.v.size(), i + VN); i < e; i++) {
            const Vtx& p = m.v[i];
            const float d[3] = {p.p[0] - eye[0], p.p[1] - eye[1], p.p[2] - eye[2]};
            const float x = d[0] * r[0] + d[1] * r[1] + d[2] * r[2], y = d[0] * u[0] + d[1] * u[1] + d[2] * u[2];
            const float z = d[0] * f[0] + d[1] * f[1] + d[2] * f[2];
            const float nl = std::fabs(p.n[0] * L[0] + p.n[1] * L[1] + p.n[2] * L[2]);
            const bool has_n = p.n[0] != 0 || p.n[1] != 0 || p.n[2] != 0;
            const float light = has_n ? 0.38f + 0.72f * nl : 0.85f;
            if (v.ortho) {   // (the depth key: nearer is larger, always > 0 in front of the far plane)
                sv[i] = {W / 2.0f + x * focal, H / 2.0f - y * focal, 1.0f, 1.0f / (z + 4 * v.dist + 1), light, z};
            } else {
                const float iz = z > near_z ? 1.0f / z : 0.0f;
                sv[i] = {W / 2.0f + x * iz * focal, H / 2.0f - y * iz * focal, iz, iz, light, z};
            }
        }
    });
    // the triangles on the screen, sorted into the bands they touch (in the model's order: the first wins a tie)
    const int BH = 32, bands = (H + BH - 1) / BH;
    std::vector<size_t> start{0};   // each prim's first triangle
    for (const Prim& q : m.prims) start.push_back(start.back() + (q.hidden ? 0 : q.idx.size() / 3));
    const size_t total = start.back();
    const int parts = (int)std::min<size_t>(p.size() * 3, total / 512 + 1);
    if (tris.size() < total) tris.resize(total);
    if (bins.size() < (size_t)parts * bands) bins.resize((size_t)parts * bands);
    if (glass.size() < (size_t)parts) glass.resize(parts);
    if (glass_bins.size() < (size_t)bands) glass_bins.resize(bands);
    p.run(parts, [&](int part) {
        for (int b = 0; b < bands; b++) bins[(size_t)part * bands + b].clear();
        glass[part].clear();
        const size_t t0 = total * part / parts, t1 = total * (part + 1) / parts;
        size_t q = (size_t)(std::upper_bound(start.begin(), start.end(), t0) - start.begin()) - 1;
        for (size_t n = t0; n < t1; n++) {
            while (n >= start[q + 1]) q++;
            const Prim& pr = m.prims[q];
            const int mat = (int)std::min((size_t)pr.mat, m.mats.size() - 1);
            const Mat& mt = m.mats[(size_t)mat];
            if (mt.hidden) continue;
            const uint32_t* ix = &pr.idx[(n - start[q]) * 3];
            const SV &A = sv[ix[0]], &B = sv[ix[1]], &C = sv[ix[2]];
            if (A.iz <= 0 || B.iz <= 0 || C.iz <= 0) continue;   // crosses the near plane
            const float abx = B.x - A.x, aby = B.y - A.y, acx = C.x - A.x, acy = C.y - A.y;
            const float area = abx * acy - aby * acx;
            if (!(std::fabs(area) >= 1e-6f)) continue;
            Setup& t = tris[n];   // the pixels whose centres its box holds
            t.x0 = iceil(std::clamp(std::min({A.x, B.x, C.x}) - 0.5f, 0.0f, (float)W));
            t.x1 = ifloor(std::clamp(std::max({A.x, B.x, C.x}) - 0.5f, -1.0f, (float)(W - 1)));
            t.y0 = iceil(std::clamp(std::min({A.y, B.y, C.y}) - 0.5f, 0.0f, (float)H));
            t.y1 = ifloor(std::clamp(std::max({A.y, B.y, C.y}) - 0.5f, -1.0f, (float)(H - 1)));
            if (t.x0 > t.x1 || t.y0 > t.y1) continue;
            t.a = ix[0], t.b = ix[1], t.c = ix[2];
            t.mat = mat;
            // the game does not draw the backs of triangles. Here they show (an open part is not a hole), but behind any
            // front as good as in the same place: the two sides of a thin sheet, which are one in the low LODs, a wing's
            // text mirrored through its other side
            const float dz = std::max({A.dz, B.dz, C.dz});
            t.back = area > 0 ? std::min(thin * dz * dz, 0.5f * std::min({A.dz, B.dz, C.dz})) : 0.0f;
            const float inv = 1.0f / area;
            t.ax = A.x, t.ay = A.y;
            t.bx = acy * inv, t.by = -acx * inv;
            t.cx = -aby * inv, t.cy = abx * inv;
            // mip level: texels per pixel over the triangle
            auto level = [&](const Tex* tx, const float* ua, const float* ub, const float* uc) {
                if (!tx) return 0;
                const Level& l0 = tx->levels[0];
                const float ta = std::fabs((ub[0] - ua[0]) * (uc[1] - ua[1]) - (ub[1] - ua[1]) * (uc[0] - ua[0])) * l0.w * l0.h;
                const float k = ta * std::fabs(inv);
                return k > 1 ? std::min((int)tx->levels.size() - 1, (int)std::min(30.0f, 0.5f * std::log2(k))) : 0;
            };
            const Vtx &va = m.v[t.a], &vb = m.v[t.b], &vc = m.v[t.c];
            t.base_lv = (uint8_t)level(mt.base.get(), va.uv0, vb.uv0, vc.uv0);
            t.decal_lv = (uint8_t)level(mt.decal.get(), va.uv1, vb.uv1, vc.uv1);
            if (mt.blend || mt.fade) {
                glass[part].push_back({std::max({A.z, B.z, C.z}), (uint32_t)n});
                continue;
            }
            for (int b = t.y0 / BH; b <= t.y1 / BH; b++) bins[(size_t)part * bands + b].push_back((uint32_t)n);
        }
    });
    // see-through parts last, far to near, over the depth of the solid ones
    std::vector<std::pair<float, uint32_t>> far_first;
    for (int k = 0; k < parts; k++) far_first.insert(far_first.end(), glass[k].begin(), glass[k].end());
    std::stable_sort(far_first.begin(), far_first.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (int b = 0; b < bands; b++) glass_bins[b].clear();
    for (const auto& [z, n] : far_first)
        for (int b = tris[n].y0 / BH; b <= tris[n].y1 / BH; b++) glass_bins[b].push_back(n);
    const bool dark = dark_theme();
    p.run(bands, [&](int band) {
        const int y0 = band * BH, y1 = std::min(H, y0 + BH) - 1;
        const uint32_t NONE = ~0u;
        static thread_local std::vector<uint32_t> front;   // per pixel of the band: the triangle in front, its depth key
        static thread_local std::vector<float> depth;
        front.assign((size_t)W * (y1 - y0 + 1), NONE);
        depth.assign(front.size(), 0.0f);
        if (uvb) std::fill(uvb->begin() + (size_t)y0 * W * 2, uvb->begin() + (size_t)(y1 + 1) * W * 2, -1.0f);
        for (int y = y0; y <= y1; y++) {   // background: a vertical gradient in the theme's greys
            const float t = (float)y / std::max(1, H - 1);
            const int g = dark ? (int)(58 - 30 * t) : (int)(236 - 44 * t);
            std::fill(col.begin() + (size_t)y * W, col.begin() + (size_t)(y + 1) * W, 0xff000000u | (uint32_t)g * 0x010101u);
        }
        int xa, xb;
        for (int part = 0; part < parts; part++)
            for (const uint32_t n : bins[(size_t)part * bands + band]) {
                const Setup& t = tris[n];
                const SV &A = sv[t.a], &B = sv[t.b], &C = sv[t.c];
                for (int y = std::max(y0, t.y0); y <= std::min(y1, t.y1); y++) {
                    if (!span(t, y, xa, xb)) continue;
                    const float dx = (float)xa + 0.5f - t.ax, dy = (float)y + 0.5f - t.ay;
                    const Lin d(t, dx * t.bx + dy * t.by, dx * t.cx + dy * t.cy, A.dz - t.back, B.dz - t.back, C.dz - t.back);
                    float* __restrict z = &depth[(size_t)(y - y0) * W + xa];
                    uint32_t* __restrict id = &front[(size_t)(y - y0) * W + xa];
                    for (int i = 0, e = xb - xa; i <= e; i++) {
                        const float k = d.at(i);
                        const bool nearer = k > z[i];
                        z[i] = nearer ? k : z[i];
                        id[i] = nearer ? n : id[i];
                    }
                }
            }
        for (int y = y0; y <= y1; y++) {   // runs of pixels of one triangle
            const uint32_t* id = &front[(size_t)(y - y0) * W];
            for (int x = 0; x < W;) {
                const uint32_t n = id[x];
                int e = x + 1;
                while (e < W && id[e] == n) e++;
                if (n != NONE) fill(m, sv, tris[n], y, x, e - 1, &col[(size_t)y * W], uvb ? &(*uvb)[(size_t)y * W * 2] : nullptr, nullptr);
                x = e;
            }
        }
        for (const uint32_t n : glass_bins[band])
            for (int y = std::max(y0, tris[n].y0); y <= std::min(y1, tris[n].y1); y++)
                if (span(tris[n], y, xa, xb)) fill(m, sv, tris[n], y, xa, xb, &col[(size_t)y * W], nullptr, &depth[(size_t)(y - y0) * W]);
    });
}

void halve(const std::vector<uint32_t>& big, int W, int H, std::vector<uint32_t>& out) {
    out.resize((size_t)W * H);
    const int BH = 32;
    pool().run((H + BH - 1) / BH, [&](int band) {
        const uint32_t m = 0x00ff00ffu, half = 0x00020002u;
        for (int y = band * BH; y < std::min(H, (band + 1) * BH); y++) {
            const uint32_t *p = &big[(size_t)(2 * y) * 2 * W], *q = p + 2 * W;
            uint32_t* __restrict o = &out[(size_t)y * W];
            for (int x = 0; x < W; x++) {
                const uint32_t a = p[2 * x], b = p[2 * x + 1], c = q[2 * x], d = q[2 * x + 1];
                const uint32_t lo = ((a & m) + (b & m) + (c & m) + (d & m) + half) >> 2 & m;
                const uint32_t hi = ((a >> 8 & m) + (b >> 8 & m) + (c >> 8 & m) + (d >> 8 & m) + half) >> 2 & m;
                o[x] = lo | hi << 8 | 0xff000000u;
            }
        }
    });
}

void upload(SDL_Texture* t, const std::vector<uint32_t>& px, int W, int H) {
    const SDL_Rect r{0, 0, W, H};
    void* to = nullptr;
    int pitch = 0;
    if (!t || !SDL_LockTexture(t, &r, &to, &pitch)) return;
    const int BH = 64;
    pool().run((H + BH - 1) / BH, [&](int band) {
        for (int y = band * BH; y < std::min(H, (band + 1) * BH); y++) memcpy((char*)to + (size_t)y * pitch, &px[(size_t)y * W], (size_t)W * 4);
    });
    SDL_UnlockTexture(t);
}
}  // namespace m3d

namespace {
// the view in W x H pixels: while it moves, in fewer pixels when a frame takes too long; at rest twice as fine
void update_texture(int W, int H) {
    View& v = g_mv;
    if (!v.tex || v.tw != W || v.th != H) {
        if (v.tex) SDL_DestroyTexture(v.tex);
        v.tex = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, W, H);
        v.tw = W, v.th = H;
    }
    Camera cam;
    cam.yaw = v.yaw, cam.pitch = v.pitch, cam.dist = v.dist;
    memcpy(cam.tgt, v.tgt, sizeof(cam.tgt));
    if (v.fine) {
        render(v.model, cam, W * 2, H * 2, v.big);
        halve(v.big, W, H, v.color);
        v.rw = W, v.rh = H;
        upload(v.tex, v.color, W, H);
        return;
    }
    v.rw = std::max(16, (int)(W * v.scale)), v.rh = std::max(16, (int)(H * v.scale));
    const Uint64 t0 = SDL_GetTicksNS();
    render(v.model, cam, v.rw, v.rh, v.color);
    upload(v.tex, v.color, v.rw, v.rh);
    const float ms = (float)(SDL_GetTicksNS() - t0) / 1e6f;
    if (ms > 13 || (ms < 7 && v.scale < 1)) v.scale = std::clamp(v.scale * std::clamp(std::sqrt(10 / ms), 0.7f, 1.2f), 0.35f, 1.0f);
}
}  // namespace

// ---------------------------------------------------------------- opening
// the race tyres of a team: WHEELS/model/Wheels (one detail level, the four wheels where every 2006 car's wheel hooks are) with
// the team's rim, sidewall (Blur0) and dry tread in place of the defaults; sub: what they show
Part tyre_part(const std::string& id, int level, std::string* sub) {
    const std::string s = pack_path("WHEELS/model/Wheels");
    Part part{s + ".glb", s + ".obj", {}};
    // the team's rim, sidewall and tread (the rims page's data)
    std::string rim, side, tread;
    if (const Json* teams = A.season.rims.get("teams"); teams && teams->get(id)) {
        const Json& info = *teams->get(id);
        rim = info.str("rim");
        if (const Json* sd = info.get("side"))
            for (const Json& f : sd->a)
                if (side.empty() || lower(f.s).find("blur0") != std::string::npos) side = f.s;
        tread = info.str("tread_dry");
    }
    auto full = [](const std::string& rel) { return rel.empty() ? std::string() : pack_path(rel); };
    const std::string prim = full(rim), psid = full(side), ptr = full(tread);
    if (sub)
        *sub = "Rim " + (rim.empty() ? std::string("(default)") : file_name(rim)) + "   ·   sidewall " +
               (side.empty() ? std::string("(default)") : file_name(side));
    part.rules.base = [prim, psid, ptr](const std::string& material, const std::string&) {
        const std::string m = lower(material);
        if (m.find("alloy") != std::string::npos) return prim;
        if (m.find("sidewall") != std::string::npos) return psid;
        if (m.find("tred") != std::string::npos || m.find("tread") != std::string::npos) return ptr;
        return std::string();
    };
    part.rules.skip = [level](const std::string& path) {
        for (int l = LOD0; l <= LOD2; l++)
            if (l != level && path.find("lod" + std::to_string(l)) != std::string::npos) return true;
        return path.find("shadowcaster") != std::string::npos;
    };
    return part;
}

// the cache made by the backend (seconds, once); the viewer, when still open on a car, gets the driver then
void choose_parts();
void request_driver_model() {
    if (g_driver_requested) {
        g_mv.drv_state = "Making the driver model from the game files (once)...";
        return;
    }
    g_driver_requested = true;
    g_mv.drv_state = "Making the driver model from the game files (once)...";
    Json req = Json::object();
    req["cmd"] = Json::string("driver_model");
    req["game"] = Json::string(A.game_dir);
    req["dir"] = Json::string(driver_dir());
    backend::request(req, [](const Reply& r) {
        for (const std::string& l : r.log) log(l);
        View& v = g_mv;
        if (!r.ok) {
            g_driver_requested = false;
            log("driver model: " + r.error);
            if (v.on) v.drv_state = "The driver model could not be made: " + r.error;
            return;
        }
        if (!v.on || v.kind != Model3D::CAR) return;
        v.drv_state = driver_parts(v.id).empty() ? "No driver model for this car" : "";
        choose_parts();
        load_model();
    });
}

// the files of the car or the tyres at the level shown
void choose_parts() {
    View& v = g_mv;
    if (v.kind == Model3D::TYRES) {
        v.parts = {tyre_part(v.id, v.level, &v.sub)};
        return;
    }
    const std::string stem_path = pack_path("CARS/" + v.id + "/model/" + v.id);
    auto car = [&](const std::string& level) { return Part{stem_path + level + ".glb", stem_path + level + ".obj", {}}; };
    v.parts = {car(v.level == LOD1 ? "_lod1" : v.level == LOD2 ? "_lod2" : v.level == DAMAGE ? "_damage" : "")};
    if (v.level == DAMAGE) {   // the rest of the close-up car around the pieces
        v.parts.push_back(car(""));
        v.parts.back().rules.skip = [](const std::string& path) { return !breaking_part(path).empty(); };
    }
    // a race car: its race tyres for reference (the classic cars' wheels are part of their own model)
    if (v.levels) {
        std::string tyres;
        Part t = tyre_part(v.id, v.level == DAMAGE ? LOD0 : v.level, &tyres);
        if (!newest(t).empty()) {
            v.parts.push_back(t);
            v.sub = "With the race tyres (WHEELS/model, for reference)   ·   " + tyres;
        }
    }
    // the driver in his seat, placed by the team's driver position (the panel on the left edits it)
    if (A.season.driver_pos_game.get(v.id)) {
        std::vector<Part> d = driver_parts(v.id);
        v.parts.insert(v.parts.end(), d.begin(), d.end());
    }
}

void open_model(Model3D kind, const std::string& id, int level) {
    View& v = g_mv;
    v = View{};
    v.on = true;
    v.kind = kind;
    v.id = id;
    if (kind == Model3D::CAR) {
        const Json* t = find_row("teams", id);
        v.title = (t ? team_name(*t) : id) + "   ·   car";
        const auto& race = A.season.race_teams;
        v.levels = std::find(race.begin(), race.end(), id) != race.end();   // (the classic cars have one model)
        v.level = v.levels ? std::clamp(level, 0, LEVELS - 1) : LOD0;
        choose_parts();
        if (A.season.driver_pos_game.get(id) && driver_parts(id).empty()) request_driver_model();
    } else if (kind == Model3D::HELMET) {
        const Json* d = find_row("drivers", id);
        v.title = (d ? d->str("display_name", id) : id) + "   ·   helmet";
        const int shape = d && d->get("helmet_model") ? (int)d->get("helmet_model")->num() : 0;
        const int vent = d && d->get("helmet_vent") ? (int)d->get("helmet_vent")->num() : -1;
        const std::string colour = pack_path("DRIVERS/" + id + "/Helmet/Colour.png");
        Rules rules;
        rules.base = [colour](const std::string&, const std::string& image) {
            return lower(image) == "colour" && exists(colour) ? colour : std::string();
        };
        auto part = [rules](const std::string& n) {
            const std::string s = pack_path("HELMETS/" + n + "/" + n);
            return Part{s + ".glb", s + ".obj", rules};
        };
        v.parts.push_back(part("Helmet" + std::to_string(std::clamp(shape, 0, 2))));
        if (vent >= 0 && vent <= 5) v.parts.push_back(part("Vent" + std::to_string(vent)));
        v.sub = "Shape Helmet" + std::to_string(std::clamp(shape, 0, 2)) + (vent >= 0 ? ", vent Vent" + std::to_string(vent) : ", no vent") +
                "   ·   paint " + pack_rel(colour);
    } else {
        const Json* t = find_row("teams", id);
        v.title = (t ? team_name(*t) : id) + "   ·   tyres";
        v.levels = true;
        v.level = std::clamp(level, (int)LOD0, (int)LOD2);
        choose_parts();
    }
    load_model();
}
// F1CE_CM_3D_BENCH=<file> (tests): the open model loaded, and drawn from 48 sides at 1080p and 4K, and smooth; the
// times go to the file
void bench() {
    static bool done = false;
    const char* out = SDL_getenv("F1CE_CM_3D_BENCH");
    if (!out || done || !g_mv.loaded) return;
    done = true;
    std::string t;
    for (const char* what : {"load", "load again, pictures kept"}) {
        if (!strchr(what, ',')) {
            for (const std::string& f : g_mv.watched) images::forget(f);
            g_texs.clear();
        }
        const Uint64 t0 = SDL_GetTicksNS();
        load_model();
        t += std::string(what) + ": " + std::to_string((SDL_GetTicksNS() - t0) / 1000000) + " ms\n";
    }
    for (const auto& [W, H, s] : {std::array{1920, 940, 1}, std::array{3840, 2000, 1}, std::array{3840, 2000, 2}}) {
        std::vector<double> ms;
        for (int i = 0; i < (s == 2 ? 6 : 48); i++) {
            g_mv.yaw = 0.65f + i * 0.13f;
            g_mv.fine = s == 2;
            g_mv.scale = 1;
            const Uint64 t0 = SDL_GetTicksNS();
            update_texture(W, H);
            ms.push_back((SDL_GetTicksNS() - t0) / 1e6);
        }
        std::sort(ms.begin(), ms.end());
        char l[160];
        snprintf(l, sizeof(l), "%dx%d x%d: median %.1f ms, max %.1f ms, %zu triangles, %zu vertices\n", W, H, s, ms[ms.size() / 2], ms.back(),
                 g_mv.model.tris, g_mv.model.v.size());
        t += l;
    }
    write_file(out, t);
    g_mv.fine = false;
    reset_camera();
}
bool model_viewer_open() { return g_mv.on; }
bool model_viewer_settling() { return g_mv.on && g_mv.loaded && g_mv.error.empty() && !g_mv.fine; }

bool m3d::load_glb(const std::string& path, const Rules& rules, Model& m, std::string& err) {
    Glb g;
    if (!read_glb(path, g, err)) return false;
    std::map<std::string, std::shared_ptr<Tex>> cache;
    const int base = (int)m.mats.size();
    glb_materials(g, rules, m, cache);
    if (!glb_meshes(g, rules, m, base)) {
        err = "no meshes";
        return false;
    }
    if (!g_mv.on) g_texs.clear();   // (the model holds its own)
    return true;
}

// ---------------------------------------------------------------- the overlay
// the driver position panel (a car with a driverposition node): the same values as the team page's "Driver in the
// car" fields (DATABASE/driver_positions.json), the driver moved as they change
float driver_panel(float x, float y) {   // the y it ends at
    View& v = g_mv;
    const Json* game = A.season.driver_pos_game.get(v.id);
    if (!game) return y;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(20, 20, 20, 225));
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(230, 230, 230, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * S, 12 * S));
    ImGui::BeginChild("drvpanel", ImVec2(320 * S, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x;
    text(dl, F.black, 17, ImGui::GetCursorScreenPos(), WHITE, "DRIVER IN THE CAR");
    ImGui::Dummy(ImVec2(0, 26 * S));
    if (!v.drv_state.empty()) {
        const ImVec2 q = ImGui::GetCursorScreenPos();
        text(dl, F.medium, 13, q, IM_COL32(190, 190, 190, 255), v.drv_state, w);
        ImGui::Dummy(ImVec2(w, text_h(F.medium, 13, v.drv_state, w) + 4 * S));
    } else {
        bool view = ImGui::Checkbox("Driver", &v.drv_show);
        ImGui::SameLine(0, 20 * S);
        view |= ImGui::Checkbox("See-through car", &v.see_through);
        ImGui::Dummy(ImVec2(0, 4 * S));
        if (A.season.driver_pos.type != Json::OBJ) A.season.driver_pos = Json::object();
        Json& pos = A.season.driver_pos[v.id];
        if (pos.type != Json::OBJ) pos = *game;
        const char* rows[4][3] = {{"forward", "Forward", "%.1f cm"}, {"up", "Up", "%.1f cm"}, {"side", "To the left", "%.1f cm"},
                                  {"recline", "Recline (head back)", "%.1f deg"}};
        bool edited = false;
        for (const auto& r : rows) {
            float f = pos.get(r[0]) ? (float)pos.get(r[0])->num() : 0;
            ImGui::SetNextItemWidth(w * 0.5f);
            if (ImGui::DragFloat(r[1], &f, 0.1f, r[0][0] == 'r' ? -60.0f : -150.0f, r[0][0] == 'r' ? 60.0f : 150.0f, r[2])) {
                pos[r[0]] = Json::number(std::round(f * 10) / 10);
                edited = true;
            }
        }
        bool moved = false;
        for (const auto& r : rows) {
            const Json *a = game->get(r[0]), *b = pos.get(r[0]);
            moved |= !a || !b || std::fabs(a->num() - b->num()) >= 0.05;
        }
        ImGui::Dummy(ImVec2(0, 4 * S));
        if (button("drvgame", "Game position", Btn::LIGHT, 0, nullptr, moved, "Back to the game's position for this car")) {
            pos = *game;
            edited = true;
        }
        const char* help = "Drag a value (or Ctrl+click to type it). Save, then Build: the game shows the driver there. The cockpit "
                           "camera stays where it is.";
        ImGui::Dummy(ImVec2(0, 4 * S));
        const ImVec2 q = ImGui::GetCursorScreenPos();
        text(dl, F.medium, 12, q, IM_COL32(170, 170, 170, 255), help, w);
        ImGui::Dummy(ImVec2(w, text_h(F.medium, 12, help, w)));
        if (edited) {
            mark_dirty();
            forms_reset();   // (the team page's fields read the values again)
        }
        if (edited || view) place_driver();
    }
    ImGui::EndChild();
    y = ImGui::GetItemRectMax().y;
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    return y;
}

// what of the crash damage is shown
void damage_panel(float x, float y) {
    View& v = g_mv;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(20, 20, 20, 225));
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(230, 230, 230, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * S, 12 * S));
    ImGui::BeginChild("dmgpanel", ImVec2(320 * S, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x;
    text(dl, F.black, 17, ImGui::GetCursorScreenPos(), WHITE, "CRASH DAMAGE");
    ImGui::Dummy(ImVec2(0, 26 * S));
    bool edited = ImGui::Checkbox("Car", &v.show_car);
    ImGui::SameLine(0, 20 * S);
    edited |= ImGui::Checkbox("Broken nose", &v.show_stump);
    ImGui::SameLine(0, 20 * S);
    edited |= ImGui::Checkbox("Debris", &v.show_debris);
    ImGui::Dummy(ImVec2(0, 4 * S));
    float percent = v.apart * 100;
    ImGui::SetNextItemWidth(w * 0.5f);
    if (ImGui::SliderFloat("Pieces apart", &percent, 0, 100, "%.0f %%", ImGuiSliderFlags_AlwaysClamp)) v.apart = percent / 100, edited = true;
    const char* help = "The front wing, nose and rear wing fly off as the debris; the broken nose stays on the car. The suspension's pieces "
                       "are the game's own, not shown here.";
    ImGui::Dummy(ImVec2(0, 4 * S));
    const ImVec2 q = ImGui::GetCursorScreenPos();
    text(dl, F.medium, 12, q, IM_COL32(170, 170, 170, 255), help, w);
    ImGui::Dummy(ImVec2(w, text_h(F.medium, 12, help, w)));
    if (edited) place_pieces();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

// the detail levels, at the top right of the view; under them the file shown and its triangles
void level_tabs(float right, float y) {
    View& v = g_mv;
    static const char* names[LEVELS] = {"Close-up", "LOD 1", "LOD 2", "Damage"};
    static const char* tips[LEVELS] = {"The model seen from near (lod0)   [1]", "The model seen from further away   [2]",
                                       "The model seen from far away   [3]", "The pieces the car breaks into in a crash   [4]"};
    const int n = v.kind == Model3D::CAR ? LEVELS : DAMAGE;
    float x = right - 24 * S;
    int pick = -1;
    for (int l = n - 1; l >= 0; l--) {
        const float w = text_w(F.xbold, 14, names[l]) + 44 * S;
        x -= w;
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        if (button(("lv" + std::to_string(l)).c_str(), names[l], l == v.level ? Btn::PRIMARY : Btn::DARK, w, nullptr, true, tips[l])) pick = l;
        x -= 6 * S;
        if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_1 + l), false)) pick = l;
    }
    if (v.error.empty()) {
        std::string t = file_name(v.file) + "   ·   " + std::to_string(v.tris[v.level]) + " triangles";
        if (v.level != LOD0 && v.level != DAMAGE && v.tris[LOD0]) {
            char p[48];
            snprintf(p, sizeof(p), " (%.0f%% of the close-up)", 100.0 * v.tris[v.level] / v.tris[LOD0]);
            t += p;
        }
        text(ImGui::GetWindowDrawList(), F.medium, 13, ImVec2(right - 24 * S - text_w(F.medium, 13, t), y + 48 * S),
             dark_theme() ? IM_COL32(190, 190, 190, 255) : IM_COL32(70, 70, 70, 255), t);
    }
    if (pick >= 0 && pick != v.level) {
        v.level = pick;
        choose_parts();
        load_model();   // (the camera stays)
    }
}

void model_viewer() {
    View& v = g_mv;
    if (!v.on) return;
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 ds = io.DisplaySize;
    // files changed on disk: load again (the camera stays)
    if (SDL_GetTicks() - v.checked > 1000) {
        v.checked = SDL_GetTicks();
        bool changed = false;
        for (size_t i = 0; i < v.watched.size(); i++) changed |= seen(v.watched[i]) != v.stamps[i];
        for (const Part& p : v.parts) changed |= p.missing && !newest(p).empty();   // (exported meanwhile)
        if (changed) {
            for (const std::string& f : v.watched) images::forget(f);
            load_model();
            log(v.title + ": reloaded (a file changed)");
        }
    }
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ds);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("model3d", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetWindowFocus();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(12, 12, 12, 245));
    const float top = 64 * S, bottom = 40 * S;
    const ImVec2 a0(0, top), a1(ds.x, ds.y - bottom);
    const int W = std::max(16, (int)(a1.x - a0.x)), H = std::max(16, (int)(a1.y - a0.y));
    ImGui::SetCursorScreenPos(a0);
    ImGui::SetNextItemAllowOverlap();   // (the tabs are over it)
    ImGui::InvisibleButton("canvas", ImVec2((float)W, (float)H), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                                                     ImGuiButtonFlags_MouseButtonMiddle);
    const bool hv = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    bool moved = false;
    if (active && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {   // turn
            v.yaw -= io.MouseDelta.x * 0.008f;
            v.pitch = std::clamp(v.pitch + io.MouseDelta.y * 0.008f, -1.5f, 1.5f);
        } else {   // move the centre in the view plane
            const float k = v.dist * 0.0012f * (900.0f / H);
            const float cy = std::cos(v.yaw), sy = std::sin(v.yaw), sp = std::sin(v.pitch), cp = std::cos(v.pitch);
            const float r[3] = {cy, 0, -sy}, u[3] = {-sp * sy, cp, -sp * cy};
            for (int i = 0; i < 3; i++) v.tgt[i] += (-io.MouseDelta.x * r[i] + io.MouseDelta.y * u[i]) * k;
        }
        moved = true;
    }
    if (hv && io.MouseWheel != 0) {
        v.dist *= io.MouseWheel > 0 ? 1 / 1.12f : 1.12f;
        moved = true;
    }
    if (hv && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) reset_camera(), moved = true;
    if (ImGui::IsKeyPressed(ImGuiKey_R, false)) { load_model(); }
    if (moved) v.dirty = true, v.fine = false, v.moved = SDL_GetTicks();
    if (v.loaded && v.error.empty() && (v.dirty || v.tw != W || v.th != H)) {
        update_texture(W, H);
        v.dirty = false;
    } else if (v.loaded && v.error.empty() && !v.fine && SDL_GetTicks() - v.moved > 250) {
        v.fine = true;   // the view rests: the smooth version
        update_texture(W, H);
    }
    if (v.tex && v.error.empty())
        dl->AddImage(tex(v.tex), a0, ImVec2(a0.x + W, a0.y + H), ImVec2(0, 0), ImVec2(v.rw == W ? 1.0f : (v.rw - 0.5f) / W, v.rh == H ? 1.0f : (v.rh - 0.5f) / H));
    if (!v.error.empty()) {
        const std::string t = upper(v.error);
        text(dl, F.black, 18, ImVec2((ds.x - text_w(F.black, 18, t)) / 2, ds.y / 2 - 40 * S), IM_COL32(220, 220, 220, 255), t);
        const char* hint = v.level == DAMAGE ? "The car breaks into the game's own pieces. Generate LODs on the team page makes this car's from its edited close-up model."
                           : v.level != LOD0 ? "Generate LODs on the team page makes it from the edited close-up model."
                                             : "Export the 3D models first (the button next to 3D view), or Build-ready files from Blender.";
        text(dl, F.medium, 14, ImVec2((ds.x - text_w(F.medium, 14, hint)) / 2, ds.y / 2 - 8 * S), IM_COL32(170, 170, 170, 255), hint);
    }
    if (v.kind == Model3D::CAR && v.error.empty()) {
        const float y = driver_panel(16 * S, top + 12 * S);
        if (v.level == DAMAGE) damage_panel(16 * S, y + 12 * S);
    }
    if (v.levels) level_tabs(ds.x, top + 12 * S);
    bench();
    // top: title, files, buttons
    carbon(dl, ImVec2(0, 0), ImVec2(ds.x, top - 8 * S), 1);
    chrome(dl, 0, ds.x, top - 8 * S, true);
    text(dl, F.black, 22, ImVec2(24 * S, 8 * S), WHITE, upper(v.title));
    char info[96] = "";
    if (v.loaded && v.error.empty() && !v.levels) snprintf(info, sizeof(info), "   ·   %zu triangles", v.model.tris);
    std::string line = (v.sub.empty() ? (v.parts.empty() ? std::string() : pack_rel(newest(v.parts[0]))) : v.sub) + info;
    text(dl, F.medium, 13, ImVec2(24 * S, 34 * S), IM_COL32(180, 180, 180, 255), line);
    float bx = ds.x - 24 * S;
    auto top_button = [&](const char* id, const char* label, Btn style, const char* key) {
        const float w = text_w(F.xbold, 14, label) + 40 * S + (key ? text_w(F.semi, 11, key) + 22 * S : 0);
        bx -= w;
        ImGui::SetCursorScreenPos(ImVec2(bx, 12 * S));
        bx -= 10 * S;
        return button(id, label, style, w, key);
    };
    if (top_button("mclose", "Close", Btn::GHOST, "ESC") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) v.on = false;
    if (top_button("mreload", "Reload", Btn::GHOST, "R")) load_model();
    if (top_button("mreset", "Reset view", Btn::GHOST, nullptr)) reset_camera();
    if (!v.parts.empty() && top_button("mfolder", "Open folder", Btn::GHOST, nullptr)) open_in_shell(parent(v.parts[0].glb));
    std::string hint = "DRAG: TURN   ·   RIGHT DRAG: MOVE   ·   WHEEL: ZOOM   ·   DOUBLE CLICK: RESET";
    if (!v.note.empty()) hint = upper(v.note) + "   ·   " + hint;
    text(dl, F.xbold, 12, ImVec2((ds.x - text_w(F.xbold, 12, hint)) / 2, ds.y - bottom + 12 * S), IM_COL32(150, 150, 150, 255), hint);
    ImGui::End();
    ImGui::PopStyleVar();
    if (!v.on) {   // closed: free the picture and the model
        if (v.tex) SDL_DestroyTexture(v.tex);
        g_texs.clear();
        v = View{};
    }
}
}  // namespace cm
