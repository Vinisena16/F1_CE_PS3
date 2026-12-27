// The 3D model viewer: a car, a driver's helmet or a team's tyres as the pack's model files have them (the glTF that
// season_pack.py exports, or the same file saved again by Blender), with the pack's textures, so an edit shows before
// Build. When the OBJ next to the glTF is the newer file (Build imports that one), its geometry is shown with the
// glTF's materials (matched by name; an OBJ has no decal UVs). Drawn on the CPU (a z-buffered rasterizer into a
// streaming texture: no GPU code of its own, the same on every platform), again only when the view or a file changes;
// once the view rests it is drawn again at twice the size and scaled down (smoother edges). Files are checked every
// second and reloaded when they change.
//   Car:    CARS/<team>/model/<team>.glb (the close car, lod0); the livery material layers the decal sheet
//           (extras f1ce_decals) over the paint through the second UV set
//   Helmet: HELMETS/Helmet<n>/Helmet<n>.glb + HELMETS/Vent<n>/Vent<n>.glb of the driver's helmet_model / helmet_vent,
//           their Colour picture replaced by the driver's DRIVERS/<id>/Helmet/Colour.png
//   Tyres:  WHEELS/model/Wheels.glb (lod0), the team's rim, sidewall (Blur0) and dry tread in place of the defaults
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>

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

std::shared_ptr<Tex> tex_file(const std::string& path) {
    if (path.empty() || !exists(path)) return nullptr;
    auto px = images::pixels(path);
    return px ? make_tex(*px) : nullptr;
}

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

// a material name as the OBJ export writes it (sg.py safe(): other characters become _), lower case
std::string key_of(const std::string& name) {
    std::string k;
    for (char ch : name) k += std::isalnum((unsigned char)ch) ? (char)std::tolower((unsigned char)ch) : '_';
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

std::shared_ptr<Tex> glb_image(const Glb& g, int texture_index) {
    const Json* texs = g.doc.get("textures");
    if (!texs || texture_index < 0 || texture_index >= (int)texs->a.size()) return nullptr;
    const Json* src = texs->a[texture_index].get("source");
    const Json* imgs = g.doc.get("images");
    if (!src || !imgs || (int)src->num() >= (int)imgs->a.size()) return nullptr;
    const Json& im = imgs->a[(int)src->num()];
    if (!im.str("uri").empty()) return tex_file(join(g.dir, im.str("uri")));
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

// the materials of a glTF (with the rules' textures)
void glb_materials(const Glb& g, const Rules& rules, Model& m, std::map<std::string, std::shared_ptr<Tex>>& cache) {
    auto load = [&](const std::string& path) {
        auto it = cache.find(path);
        if (it != cache.end()) return it->second;
        return cache[path] = tex_file(path);
    };
    if (const Json* mats = g.doc.get("materials"))
        for (const Json& j : mats->a) {
            Mat mt;
            mt.name = j.str("name");
            const std::string lo = lower(mt.name);
            mt.hidden = lo.find("shadow") != std::string::npos;
            mt.blend = j.str("alphaMode") == "BLEND";
            int ti = -1;
            if (const Json* pbr = j.get("pbrMetallicRoughness")) {
                if (const Json* bt = pbr->get("baseColorTexture"); bt && bt->get("index")) ti = (int)bt->get("index")->num();
                if (const Json* f = pbr->get("baseColorFactor"); f && f->a.size() >= 3) {
                    uint32_t c = 0;
                    for (int k = 0; k < 4; k++) c |= (uint32_t)std::clamp((k < (int)f->a.size() ? f->a[k].num() : 1.0) * 255.0, 0.0, 255.0) << (8 * k);
                    mt.colour = c;
                }
            }
            const std::string over = rules.base ? rules.base(mt.name, glb_image_name(g, ti)) : std::string();
            if (!over.empty()) mt.base = load(over);
            if (!mt.base && ti >= 0) mt.base = glb_image(g, ti);
            if (const Json* ex = j.get("extras"); ex && !ex->str("f1ce_decals").empty()) mt.decal = load(join(g.dir, ex->str("f1ce_decals")));
            if (!mt.base && ti < 0 && (lo.find("windscreen") != std::string::npos || lo.find("glass") != std::string::npos)) {
                mt.colour = 0x8c37302a;   // tinted glass
                mt.blend = true;
            }
            m.mats.push_back(std::move(mt));
        }
    if (m.mats.empty()) m.mats.push_back(Mat{});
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
                m.tris += prim.idx.size() / 3;
                m.prims.push_back(std::move(prim));
            }
        if (const Json* ch = node.get("children"))
            for (const Json& c : ch->a) visit((int)c.num(), w, p, depth + 1);
    };
    for (int r : roots) visit(r, identity(), "", 0);
    return true;
}

// the geometry of an OBJ written by sg.py (world space already; object names = node paths) with the glTF's
// materials matched by name
bool obj_meshes(const std::string& path, const Rules& rules, Model& m, int mat_base, int mat_count) {
    std::string text;
    if (!read_file(path, text)) return false;
    std::map<std::string, int> by_key;
    for (int i = 0; i < mat_count; i++) by_key[key_of(m.mats[mat_base + i].name)] = mat_base + i;
    std::vector<std::array<float, 3>> vp, vn;
    std::vector<std::array<float, 2>> vt;
    std::map<int, size_t> prim_of;   // material -> prim index (of this object)
    int mat = mat_base;
    bool skip = false;
    size_t p = 0;
    auto new_object = [&] { prim_of.clear(); };
    while (p < text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        const char* l = text.c_str() + p;
        const size_t n = e - p;
        p = e + 1;
        if (n < 2) continue;
        if (l[0] == 'v' && l[1] == ' ') { std::array<float, 3> a{}; sscanf(l + 2, "%f %f %f", &a[0], &a[1], &a[2]); vp.push_back(a); }
        else if (l[0] == 'v' && l[1] == 'n') { std::array<float, 3> a{}; sscanf(l + 3, "%f %f %f", &a[0], &a[1], &a[2]); vn.push_back(a); }
        else if (l[0] == 'v' && l[1] == 't') { std::array<float, 2> a{}; sscanf(l + 3, "%f %f", &a[0], &a[1]); vt.push_back(a); }
        else if (l[0] == 'o' && l[1] == ' ') {
            std::string name(l + 2, n - 2);
            while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
            skip = rules.skip && rules.skip(lower(name));
            new_object();
        } else if (n > 7 && strncmp(l, "usemtl ", 7) == 0) {
            std::string name(l + 7, n - 7);
            while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
            auto it = by_key.find(key_of(name));
            mat = it != by_key.end() ? it->second : mat_base;
        } else if (l[0] == 'f' && l[1] == ' ' && !skip) {
            std::vector<uint32_t> face;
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
                if (b >= 0 && b < (int)vt.size()) v.uv0[0] = vt[b][0], v.uv0[1] = 1 - vt[b][1];   // OBJ v up: glTF v down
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
    return true;
}

// ---------------------------------------------------------------- the viewer's state
struct Part {   // one model file (obj: used when newer than the glb)
    std::string glb, obj;
    Rules rules;   // its pictures and the nodes left out
    bool driver = false;   // the in-car driver (moved by the driver position), after the car's parts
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
    bool loaded = false;
    // camera
    float yaw = 0.6f, pitch = 0.25f, dist = 0, tgt[3] = {0, 0, 0};
    bool dirty = true, fine = false;
    Uint64 moved = 0;
    // the picture
    SDL_Texture* tex = nullptr;
    int tw = 0, th = 0;
    std::vector<uint32_t> color, big;
    std::vector<float> depth;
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
// seated, his body, helmet shapes, vents, each team's steering wheel and the classic cars' heads, in the driver's own
// space (origin = the car's driverposition node). Shown with the pack's pictures: the team's in-car overalls and
// arms, its steering wheel, the first driver's helmet.
std::string driver_dir() { return join(A.launcher_dir, "content_manager_driver"); }
const int DRIVER_MODEL_VERSION = 1;   // (cm_backend.py)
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
    const std::string arms = first_file({"CARS/" + team + "/driver/InCarArmsHiRes.png", "CARS/" + team + "/driver/InCarArms.png"}),
                      suit = first_file({"CARS/" + team + "/driver/InCarOverallsHiRes.png", "CARS/" + team + "/driver/InCarOveralls.png"});
    Rules body;
    body.base = [arms, suit](const std::string&, const std::string& image) {
        const std::string i = lower(image);
        return i.find("arms") != std::string::npos ? arms : i.find("lowbody") != std::string::npos ? suit : std::string();
    };
    out.push_back(part("Body.glb", body));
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

void load_model() {
    View& v = g_mv;
    v.model = Model{};
    v.error.clear();
    v.note.clear();
    v.watched.clear();
    std::map<std::string, std::shared_ptr<Tex>> cache;
    v.drv_v0 = v.drv_m0 = SIZE_MAX;
    for (const Part& part : v.parts) {
        if (part.driver && v.drv_v0 == SIZE_MAX) v.drv_v0 = v.model.v.size(), v.drv_m0 = v.model.mats.size();
        const std::string file = newest(part);
        if (file.empty()) {
            v.error = "No 3D model file " + pack_rel(part.glb) + " in this pack";
            continue;
        }
        Glb g;
        std::string err;
        const int base = (int)v.model.mats.size();
        if (exists(part.glb)) {
            if (!read_glb(part.glb, g, err)) {
                v.error = pack_rel(part.glb) + ": " + err;
                continue;
            }
            glb_materials(g, part.rules, v.model, cache);
            v.watched.push_back(part.glb);
        } else {
            v.model.mats.push_back(Mat{});
        }
        if (file == part.obj) {
            // the OBJ's own materials (its .mtl) that the glTF lacks: made in Blender, with their pictures; a material
            // the glTF has without a picture (the Toro Rosso's driverswap) takes the one the .mtl gives it
            auto picture = [&](const std::string& path) -> std::shared_ptr<Tex> {
                if (path.empty()) return nullptr;
                auto it = cache.find(path);
                return it != cache.end() ? it->second : (cache[path] = tex_file(path));
            };
            std::map<std::string, int> have;
            for (int i = base; i < (int)v.model.mats.size(); i++) have.emplace(key_of(v.model.mats[i].name), i);
            for (const MtlMat& mm : mtl_materials(part.obj)) {
                if (auto h = have.find(key_of(mm.name)); h != have.end()) {
                    Mat& gm = v.model.mats[h->second];
                    if (!gm.base) gm.base = picture(mm.base);
                    continue;
                }
                Mat mt;
                mt.name = mm.name;
                mt.base = picture(mm.base);
                uint32_t c = (uint32_t)std::clamp(mm.d * 255.0f, 0.0f, 255.0f) << 24;
                for (int k = 0; k < 3; k++) c |= (uint32_t)std::clamp(mm.kd[k] * 255.0f, 0.0f, 255.0f) << (8 * k);
                mt.colour = c;
                mt.blend = mm.d < 1;
                v.model.mats.push_back(std::move(mt));
            }
        }
        const int count = (int)v.model.mats.size() - base;
        if (file == part.obj) {
            obj_meshes(part.obj, part.rules, v.model, base, count);
            v.note = "Showing the edited OBJ (newer than the glTF: Build imports it), with the glTF's materials and its own .mtl ones";
        } else {
            glb_meshes(g, part.rules, v.model, base);
        }
        if (!part.obj.empty()) v.watched.push_back(part.obj);
    }
    for (const auto& [path, t] : cache) v.watched.push_back(path);
    v.drv_rest.clear();
    if (v.drv_v0 != SIZE_MAX) v.drv_rest.assign(v.model.v.begin() + (long)v.drv_v0, v.model.v.end());
    place_driver();
    v.stamps.clear();
    for (const std::string& f : v.watched) v.stamps.push_back(mtime(f));
    v.loaded = true;
    v.dirty = true;
}

// ---------------------------------------------------------------- drawing (CPU)
struct SV { float x, y, iz, dz, light; };   // iz: the weight of perspective-correct interpolation (1: ortho); dz: the depth key
// bilinear, wrapping (the parts' UVs go past 0..1)
inline uint32_t sample(const Tex& t, int lv, float u, float v) {
    const Level& l = t.levels[std::min(lv, (int)t.levels.size() - 1)];
    const float fx = (u - std::floor(u)) * l.w - 0.5f, fy = (v - std::floor(v)) * l.h - 0.5f;
    const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
    const int wx = (int)((fx - x0) * 256), wy = (int)((fy - y0) * 256);
    auto at = [&](int x, int y) { return l.px[(size_t)((y % l.h + l.h) % l.h) * l.w + (size_t)((x % l.w + l.w) % l.w)]; };
    const uint32_t a = at(x0, y0), b = at(x0 + 1, y0), c = at(x0, y0 + 1), d = at(x0 + 1, y0 + 1);
    uint32_t o = 0;
    for (int k = 0; k < 32; k += 8) {
        const int top = (int)(a >> k & 255) * (256 - wx) + (int)(b >> k & 255) * wx;
        const int bot = (int)(c >> k & 255) * (256 - wx) + (int)(d >> k & 255) * wx;
        o |= (uint32_t)((top * (256 - wy) + bot * wy) >> 16) << k;
    }
    return o;
}
inline uint32_t shade(uint32_t c, float k) {
    const int r = std::min(255, (int)((c & 255) * k)), g = std::min(255, (int)((c >> 8 & 255) * k)), b = std::min(255, (int)((c >> 16 & 255) * k));
    return (uint32_t)r | (uint32_t)g << 8 | (uint32_t)b << 16 | (c & 0xff000000u);
}
inline uint32_t mix(uint32_t dst, uint32_t src, int a) {   // src over dst, a 0..255
    uint32_t o = 0xff000000u;
    for (int k = 0; k < 24; k += 8) o |= (uint32_t)(((src >> k & 255) * a + (dst >> k & 255) * (255 - a) + 127) / 255) << k;
    return o;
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

void render(const Model& m, const Camera& v, int W, int H, std::vector<uint32_t>& col, std::vector<float>& zb, std::vector<float>* uvb) {
    col.assign((size_t)W * H, 0);
    zb.assign((size_t)W * H, 0.0f);
    if (uvb) uvb->assign((size_t)W * H * 2, -1.0f);
    // background: a vertical gradient in the theme's greys
    const bool dark = dark_theme();
    for (int y = 0; y < H; y++) {
        const float t = (float)y / std::max(1, H - 1);
        const int g = dark ? (int)(58 - 30 * t) : (int)(236 - 44 * t);
        const uint32_t c = 0xff000000u | (uint32_t)g << 16 | (uint32_t)g << 8 | (uint32_t)g;
        std::fill(col.begin() + (size_t)y * W, col.begin() + (size_t)(y + 1) * W, c);
    }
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
    std::vector<SV> sv(m.v.size());
    std::vector<float> vz(m.v.size());
    for (size_t i = 0; i < m.v.size(); i++) {
        const Vtx& p = m.v[i];
        const float d[3] = {p.p[0] - eye[0], p.p[1] - eye[1], p.p[2] - eye[2]};
        const float x = d[0] * r[0] + d[1] * r[1] + d[2] * r[2], y = d[0] * u[0] + d[1] * u[1] + d[2] * u[2];
        const float z = d[0] * f[0] + d[1] * f[1] + d[2] * f[2];
        vz[i] = z;
        const float nl = std::fabs(p.n[0] * L[0] + p.n[1] * L[1] + p.n[2] * L[2]);
        const bool has_n = p.n[0] != 0 || p.n[1] != 0 || p.n[2] != 0;
        const float light = has_n ? 0.38f + 0.72f * nl : 0.85f;
        if (v.ortho) {   // (the depth key: nearer is larger, always > 0 in front of the far plane)
            sv[i] = {W / 2.0f + x * focal, H / 2.0f - y * focal, 1.0f, 1.0f / (z + 4 * v.dist + 1), light};
        } else {
            const float iz = z > near_z ? 1.0f / z : 0.0f;
            sv[i] = {W / 2.0f + x * iz * focal, H / 2.0f - y * iz * focal, iz, iz, light};
        }
    }
    struct Tri { uint32_t a, b, c; int mat; float z; };
    std::vector<Tri> blended;
    auto draw = [&](uint32_t ia, uint32_t ib, uint32_t ic, const Mat& mt, bool blend) {
        const SV &A = sv[ia], &B = sv[ib], &C = sv[ic];
        if (A.iz <= 0 || B.iz <= 0 || C.iz <= 0) return;   // crosses the near plane
        const float area = (B.x - A.x) * (C.y - A.y) - (B.y - A.y) * (C.x - A.x);
        if (std::fabs(area) < 1e-6f) return;
        const int x0 = std::max(0, (int)std::floor(std::min({A.x, B.x, C.x}))), x1 = std::min(W - 1, (int)std::ceil(std::max({A.x, B.x, C.x})));
        const int y0 = std::max(0, (int)std::floor(std::min({A.y, B.y, C.y}))), y1 = std::min(H - 1, (int)std::ceil(std::max({A.y, B.y, C.y})));
        if (x0 > x1 || y0 > y1) return;
        const Vtx &va = m.v[ia], &vb = m.v[ib], &vc = m.v[ic];
        // mip level: texels per pixel over the triangle
        auto level = [&](const Tex* t, const float* ua, const float* ub, const float* uc) {
            if (!t) return 0;
            const Level& l0 = t->levels[0];
            const float ta = std::fabs((ub[0] - ua[0]) * (uc[1] - ua[1]) - (ub[1] - ua[1]) * (uc[0] - ua[0])) * l0.w * l0.h;
            const float k = ta / std::fabs(area);
            return k > 1 ? std::min((int)t->levels.size() - 1, (int)(0.5f * std::log2(k))) : 0;
        };
        const int lb = level(mt.base.get(), va.uv0, vb.uv0, vc.uv0), ld = level(mt.decal.get(), va.uv1, vb.uv1, vc.uv1);
        const float inv = 1.0f / area;
        for (int y = y0; y <= y1; y++) {
            const float py = y + 0.5f;
            for (int x = x0; x <= x1; x++) {
                const float px = x + 0.5f;
                float w0 = ((B.x - px) * (C.y - py) - (B.y - py) * (C.x - px)) * inv;
                float w1 = ((C.x - px) * (A.y - py) - (C.y - py) * (A.x - px)) * inv;
                float w2 = 1 - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                const float iz = w0 * A.iz + w1 * B.iz + w2 * C.iz, dk = w0 * A.dz + w1 * B.dz + w2 * C.dz;
                float& zd = zb[(size_t)y * W + x];
                if (dk <= zd) continue;
                // perspective-correct weights
                const float a = w0 * A.iz / iz, b = w1 * B.iz / iz, c = w2 * C.iz / iz;
                uint32_t texel = mt.colour;
                if (mt.base) {
                    texel = sample(*mt.base, lb, a * va.uv0[0] + b * vb.uv0[0] + c * vc.uv0[0], a * va.uv0[1] + b * vb.uv0[1] + c * vc.uv0[1]);
                    if (!blend) texel |= 0xff000000u;   // the alpha of an opaque material is its shine mask
                }
                if (mt.decal) {
                    const uint32_t d = sample(*mt.decal, ld, a * va.uv1[0] + b * vb.uv1[0] + c * vc.uv1[0], a * va.uv1[1] + b * vb.uv1[1] + c * vc.uv1[1]);
                    texel = (texel & 0xff000000u) | (mix(texel, d, (int)(d >> 24)) & 0xffffffu);
                }
                if (mt.fade) texel = (texel & 0xffffffu) | (uint32_t)mt.fade << 24;
                const uint32_t lit = shade(texel, a * A.light + b * B.light + c * C.light);
                uint32_t& out = col[(size_t)y * W + x];
                if (blend) {
                    const int al = (int)(lit >> 24);
                    if (al < 8) continue;
                    out = mix(out, lit, al);
                } else {
                    out = lit | 0xff000000u;
                    zd = dk;
                    if (uvb) {
                        float* q = &(*uvb)[((size_t)y * W + x) * 2];
                        q[0] = a * va.uv0[0] + b * vb.uv0[0] + c * vc.uv0[0];
                        q[1] = a * va.uv0[1] + b * vb.uv0[1] + c * vc.uv0[1];
                    }
                }
            }
        }
    };
    for (const Prim& p : m.prims) {
        const Mat& mt = m.mats[std::min((size_t)p.mat, m.mats.size() - 1)];
        if (mt.hidden) continue;
        for (size_t i = 0; i + 2 < p.idx.size(); i += 3) {
            if (mt.blend || mt.fade) {
                blended.push_back({p.idx[i], p.idx[i + 1], p.idx[i + 2], p.mat, std::max({vz[p.idx[i]], vz[p.idx[i + 1]], vz[p.idx[i + 2]]})});
                continue;
            }
            draw(p.idx[i], p.idx[i + 1], p.idx[i + 2], mt, false);
        }
    }
    // see-through parts last, far to near, over the depth of the solid ones
    std::sort(blended.begin(), blended.end(), [](const Tri& a, const Tri& b) { return a.z > b.z; });
    for (const Tri& t : blended) draw(t.a, t.b, t.c, m.mats[t.mat], true);
}
}  // namespace m3d

namespace {

void update_texture(int W, int H) {
    View& v = g_mv;
    const int s = v.fine ? 2 : 1;
    Camera cam;
    cam.yaw = v.yaw, cam.pitch = v.pitch, cam.dist = v.dist;
    memcpy(cam.tgt, v.tgt, sizeof(cam.tgt));
    render(v.model, cam, W * s, H * s, s == 1 ? v.color : v.big, v.depth);
    if (s == 2) {   // 2x2 box down to the shown size
        v.color.resize((size_t)W * H);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const uint32_t* p = &v.big[(size_t)(2 * y) * 2 * W + 2 * x];
                const uint32_t a = p[0], b = p[1], c = p[2 * W], d = p[2 * W + 1];
                uint32_t o = 0xff000000u;
                for (int k = 0; k < 24; k += 8) o |= (((a >> k & 255) + (b >> k & 255) + (c >> k & 255) + (d >> k & 255) + 2) >> 2) << k;
                v.color[(size_t)y * W + x] = o;
            }
    }
    if (!v.tex || v.tw != W || v.th != H) {
        if (v.tex) SDL_DestroyTexture(v.tex);
        v.tex = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, W, H);
        v.tw = W, v.th = H;
    }
    if (v.tex) SDL_UpdateTexture(v.tex, nullptr, v.color.data(), W * 4);
}
}  // namespace

// ---------------------------------------------------------------- opening
// the race tyres of a team: WHEELS/model/Wheels (lod0, the four wheels where every 2006 car's wheel hooks are) with
// the team's rim, sidewall (Blur0) and dry tread in place of the defaults; sub: what they show
Part tyre_part(const std::string& id, std::string* sub) {
    const std::string s = pack_path("WHEELS/model/Wheels");
    Part part{s + ".glb", s + ".obj", {}};
    // the team's rim, sidewall and tread (the rims page's data)
    std::string rim, side, tread;
    if (const Json* teams = A.season.rims.get("teams"); teams && teams->get(id)) {
        const Json& info = *teams->get(id);
        if (const Json* r = info.get("rim")) rim = r->str("rel");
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
    // the close wheels only (lod0)
    part.rules.skip = [](const std::string& path) {
        return path.find("lod1") != std::string::npos || path.find("lod2") != std::string::npos || path.find("shadowcaster") != std::string::npos;
    };
    return part;
}

// the cache made by the backend (seconds, once); the viewer, when still open on a car, gets the driver then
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
        std::vector<Part> d = driver_parts(v.id);
        v.drv_state = d.empty() ? "No driver model for this car" : "";
        v.parts.insert(v.parts.end(), d.begin(), d.end());
        const float yaw = v.yaw, pitch = v.pitch, dist = v.dist, t[3] = {v.tgt[0], v.tgt[1], v.tgt[2]};
        load_model();
        v.yaw = yaw, v.pitch = pitch, v.dist = dist;
        memcpy(v.tgt, t, sizeof(t));
    });
}

void open_model(Model3D kind, const std::string& id) {
    View& v = g_mv;
    v = View{};
    v.on = true;
    v.kind = kind;
    v.id = id;
    if (kind == Model3D::CAR) {
        const Json* t = find_row("teams", id);
        v.title = (t ? team_name(*t) : id) + "   ·   car";
        const std::string stem_path = pack_path("CARS/" + id + "/model/" + id);
        v.parts = {{stem_path + ".glb", stem_path + ".obj", {}}};
        // a race car: its race tyres for reference (the classic cars' wheels are part of their own model)
        const auto& race = A.season.race_teams;
        if (std::find(race.begin(), race.end(), id) != race.end() && !newest(tyre_part(id, nullptr)).empty()) {
            std::string tyres;
            v.parts.push_back(tyre_part(id, &tyres));
            v.sub = "With the race tyres (WHEELS/model, for reference)   ·   " + tyres;
        }
        // the driver in his seat, placed by the team's driver position (the panel on the left edits it)
        if (A.season.driver_pos_game.get(id)) {
            std::vector<Part> d = driver_parts(id);
            if (d.empty()) request_driver_model();
            v.parts.insert(v.parts.end(), d.begin(), d.end());
        }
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
        v.parts = {tyre_part(id, &v.sub)};
    }
    load_model();
    reset_camera();
}
bool model_viewer_open() { return g_mv.on; }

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
    return true;
}

// ---------------------------------------------------------------- the overlay
// the driver position panel (a car with a driverposition node): the same values as the team page's "Driver in the
// car" fields (DATABASE/driver_positions.json), the driver moved as they change
void driver_panel(float x, float y) {
    View& v = g_mv;
    const Json* game = A.season.driver_pos_game.get(v.id);
    if (!game) return;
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
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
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
        for (size_t i = 0; i < v.watched.size(); i++) changed |= mtime(v.watched[i]) != v.stamps[i];
        for (const Part& p : v.parts) changed |= !v.error.empty() && !newest(p).empty();   // (exported meanwhile)
        if (changed) {
            const float yaw = v.yaw, pitch = v.pitch, dist = v.dist, t[3] = {v.tgt[0], v.tgt[1], v.tgt[2]};
            for (const std::string& f : v.watched) images::forget(f);
            load_model();
            v.yaw = yaw, v.pitch = pitch, v.dist = dist;
            memcpy(v.tgt, t, sizeof(t));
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
    } else if (v.loaded && v.error.empty() && !v.fine && !active && SDL_GetTicks() - v.moved > 250) {
        v.fine = true;   // the view rests: the smooth version
        update_texture(W, H);
    }
    if (v.tex && v.error.empty()) dl->AddImage(tex(v.tex), a0, ImVec2(a0.x + W, a0.y + H));
    if (!v.error.empty()) {
        const std::string t = upper(v.error);
        text(dl, F.black, 18, ImVec2((ds.x - text_w(F.black, 18, t)) / 2, ds.y / 2 - 40 * S), IM_COL32(220, 220, 220, 255), t);
        const char* hint = "Export the 3D models first (the button next to 3D view), or Build-ready files from Blender.";
        text(dl, F.medium, 14, ImVec2((ds.x - text_w(F.medium, 14, hint)) / 2, ds.y / 2 - 8 * S), IM_COL32(170, 170, 170, 255), hint);
    }
    if (v.kind == Model3D::CAR && v.error.empty()) driver_panel(16 * S, top + 12 * S);
    // top: title, files, buttons
    carbon(dl, ImVec2(0, 0), ImVec2(ds.x, top - 8 * S), 1);
    chrome(dl, 0, ds.x, top - 8 * S, true);
    text(dl, F.black, 22, ImVec2(24 * S, 8 * S), WHITE, upper(v.title));
    char info[96] = "";
    if (v.loaded && v.error.empty()) snprintf(info, sizeof(info), "   ·   %zu triangles", v.model.tris);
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
        v = View{};
    }
}
}  // namespace cm
