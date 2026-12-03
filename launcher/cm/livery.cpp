// The player helmet livery editor: the LIVERY EDITOR tab of a player helmet pack. A design (PlayerNN/) is painted
// with layers, bottom first, over a base (a colour, or the design's original picture): rectangles, ellipses, lines and
// PNG pictures, each moved, sized and turned with handles. A layer is either projected (placed in the 3D view and laid
// on the helmet along that view's direction, a planar projection as Substance's: it reaches only the surface seen
// from that side, through a depth map of the helmet seen from there, and fades out where the surface turns away) or
// flat (placed on the texture itself, in the 2D view). Layers paint the shell unless they say otherwise: the visor
// keeps the original picture's pixels (its tint and strip).
// Every texel knows the point of the helmet it paints: the texture coordinates of Helmet0 (the helmet the player
// profiles race with; the garage avatar helmet has the same layout) rasterized at twice the texture's size, the
// islands' edges grown into the gaps so filtering never shows a seam. The layers are evaluated there (on all cores,
// tile by tile, a tile only for the layers whose bounds reach it), then 2x2 averaged into the texture.
// Files: PlayerNN/livery/livery.json (the layers; written at every change), PlayerNN/livery/original.png (the picture
// before the first edit), PlayerNN/livery/*.png (copies of the imported pictures). Save helmet writes PlayerNN/Colour.png
// (the original's alpha kept), then builds the pack (the game reads the built GTF, not the PNG). The helmet model is
// made once from the game (cm_backend.py helmet_model) into content_manager_helmet/ in the launcher folder.
// Over every layer, always: the helmet's details (vents, visor screws, ...: launcher/base_player_helmet.png, built into
// the program; a base_player_helmet.png next to the launcher replaces it): a picture of the whole texture, transparent
// but for the details, at any size.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <thread>

#include "backend.h"
#include "base_player_helmet_png.h"
#include "cm.h"
#include "fs.h"
#include "images.h"
#include "model3d.h"

namespace cm {
namespace {
using namespace m3d;
const char* const MODEL_DIR = "content_manager_helmet";
constexpr float PI = 3.14159265f;
constexpr int TS = 32;   // texel tiles (of the full-size map)

// ---------------------------------------------------------------- the project
enum Kind { RECT, ELLIPSE, LINE, IMAGE };
const char* const KIND_NAMES[] = {"Rectangle", "Ellipse", "Line", "Image"};
const char* const KIND_IDS[] = {"rect", "ellipse", "line", "image"};
const std::vector<std::string> BLENDS = {"Normal", "Multiply", "Screen"};
const char* const BLEND_IDS[] = {"normal", "multiply", "screen"};
const std::vector<std::string> TARGETS = {"Shell", "Visor", "Shell and visor"};
const char* const TARGET_IDS[] = {"shell", "visor", "both"};
struct Layer {
    std::string name, file;          // file: an image layer's picture in livery/
    int kind = RECT;
    bool visible = true;
    bool flat = false;               // on the texture (2D view), else projected from yaw / pitch
    float yaw = 0, pitch = 0;
    // centre, size, turn (degrees). Projected: model units (metres) in the view's plane, from the helmet's centre;
    // flat: 0..1 of the texture. A line: w its length, h its thickness
    float x = 0, y = 0, w = 0.08f, h = 0.08f, rot = 0;
    unsigned char col[3] = {211, 47, 47};
    float opacity = 1;
    float radius = 0;                // rectangle: corner rounding, 0..1 of the smaller half side
    float outline = 0;               // > 0: only an outline that wide (the size's units)
    bool round_ends = true;          // line
    bool mirror = false;             // projected: also on the helmet's other side (readable, not reversed)
    bool flip_x = false, flip_y = false;
    int target = 0;                  // TARGETS
    int blend = 0;                   // BLENDS
};
struct Project {
    int size = 512;                  // the texture written (square)
    unsigned char base[3] = {235, 235, 235};
    bool original = true;            // the original picture under the layers instead of the base colour
    bool details = false;            // the helmet details over every layer (off with the original picture: a design
                                     // painted elsewhere has its own; on with a base colour)
    std::vector<Layer> layers;       // bottom first
};

std::string hex(const unsigned char c[3]) {
    char b[16];
    snprintf(b, sizeof(b), "#%02x%02x%02x", c[0], c[1], c[2]);
    return b;
}
void unhex(std::string t, unsigned char c[3]) {
    if (!t.empty() && t[0] == '#') t.erase(0, 1);
    if (t.size() != 6) return;
    for (int k = 0; k < 3; k++) c[k] = (unsigned char)strtol(t.substr(k * 2, 2).c_str(), nullptr, 16);
}
double num(const Json& j, const char* k, double def) {
    const Json* v = j.get(k);
    return v && v->is_num() ? v->num() : def;
}
bool flag(const Json& j, const char* k, bool def) {
    const Json* v = j.get(k);
    return v && v->type == Json::BOOL ? v->b : def;
}
template <size_t N> int index_of(const char* const (&ids)[N], const std::string& s, int def) {
    for (size_t i = 0; i < N; i++)
        if (s == ids[i]) return (int)i;
    return def;
}

Json layer_json(const Layer& l) {
    Json j = Json::object();
    j["name"] = Json::string(l.name);
    j["kind"] = Json::string(KIND_IDS[l.kind]);
    if (l.kind == IMAGE) j["file"] = Json::string(l.file);
    j["visible"] = Json::boolean(l.visible);
    j["flat"] = Json::boolean(l.flat);
    if (!l.flat) {
        j["yaw"] = Json::number(l.yaw);
        j["pitch"] = Json::number(l.pitch);
    }
    j["x"] = Json::number(l.x);
    j["y"] = Json::number(l.y);
    j["w"] = Json::number(l.w);
    j["h"] = Json::number(l.h);
    j["rot"] = Json::number(l.rot);
    if (l.kind != IMAGE) j["colour"] = Json::string(hex(l.col));
    j["opacity"] = Json::number(l.opacity);
    if (l.kind == RECT) j["radius"] = Json::number(l.radius);
    if (l.kind == RECT || l.kind == ELLIPSE) j["outline"] = Json::number(l.outline);
    if (l.kind == LINE) j["round_ends"] = Json::boolean(l.round_ends);
    if (!l.flat) j["mirror"] = Json::boolean(l.mirror);
    if (l.kind == IMAGE) {
        j["flip_x"] = Json::boolean(l.flip_x);
        j["flip_y"] = Json::boolean(l.flip_y);
    }
    j["target"] = Json::string(TARGET_IDS[l.target]);
    j["blend"] = Json::string(BLEND_IDS[l.blend]);
    return j;
}
Layer layer_of(const Json& j) {
    Layer l;
    l.name = j.str("name");
    l.kind = index_of(KIND_IDS, j.str("kind"), RECT);
    l.file = j.str("file");
    l.visible = flag(j, "visible", true);
    l.flat = flag(j, "flat", false);
    l.yaw = (float)num(j, "yaw", 0);
    l.pitch = (float)num(j, "pitch", 0);
    l.x = (float)num(j, "x", 0);
    l.y = (float)num(j, "y", 0);
    l.w = (float)num(j, "w", 0.08);
    l.h = (float)num(j, "h", 0.08);
    l.rot = (float)num(j, "rot", 0);
    unhex(j.str("colour"), l.col);
    l.opacity = (float)std::clamp(num(j, "opacity", 1), 0.0, 1.0);
    l.radius = (float)std::clamp(num(j, "radius", 0), 0.0, 1.0);
    l.outline = (float)std::max(0.0, num(j, "outline", 0));
    l.round_ends = flag(j, "round_ends", true);
    l.mirror = flag(j, "mirror", false);
    l.flip_x = flag(j, "flip_x", false);
    l.flip_y = flag(j, "flip_y", false);
    l.target = index_of(TARGET_IDS, j.str("target"), 0);
    l.blend = index_of(BLEND_IDS, j.str("blend"), 0);
    if (l.name.empty()) l.name = KIND_NAMES[l.kind];
    return l;
}
Json project_json(const Project& p) {
    Json j = Json::object();
    j["version"] = Json::integer(1);
    j["size"] = Json::integer(p.size);
    j["base"] = Json::string(hex(p.base));
    j["original"] = Json::boolean(p.original);
    j["details"] = Json::boolean(p.details);
    Json ls = Json::array();
    for (const Layer& l : p.layers) ls.a.push_back(layer_json(l));
    j["layers"] = ls;
    return j;
}
Project project_of(const Json& j) {
    Project p;
    p.size = (int)num(j, "size", 512) >= 1024 ? 1024 : 512;
    unhex(j.str("base"), p.base);
    p.original = flag(j, "original", true);
    p.details = flag(j, "details", !p.original);
    if (const Json* ls = j.get("layers"))
        for (const Json& l : ls->a) p.layers.push_back(layer_of(l));
    return p;
}

// ---------------------------------------------------------------- the editor's state
Project g_prj;
std::string g_design;                 // the design open (its folder in the pack)
int g_pack = -2;                      // the pack it belongs to
int g_sel = -1;                       // the selected layer
std::vector<std::string> g_hist;      // undo: the project after each change
int g_hist_at = -1;
bool g_unsaved = false;               // edits not written to Colour.png yet
std::shared_ptr<const Pixels> g_orig; // the original picture
std::vector<std::string> g_with_livery;   // designs with a livery.json (the list's marks)
Uint64 g_marks_at = 0;

std::string design_dir() { return join(pack()->path, g_design); }
std::string livery_dir() { return join(design_dir(), "livery"); }
std::string project_file() { return join(livery_dir(), "livery.json"); }
std::string original_file() { return join(livery_dir(), "original.png"); }
std::string colour_file() { return join(design_dir(), "Colour.png"); }
std::string model_file() { return join(join(A.launcher_dir, MODEL_DIR), "Helmet0.glb"); }
std::string snapshot() { return dump(project_json(g_prj), -1); }

// ---------------------------------------------------------------- the helmet: its model and the texel map
struct Geo {
    Model model;
    int64_t stamp = 0;
    std::vector<uint32_t> tris;           // 3 vertices a triangle, shell and visor
    std::vector<unsigned char> tri_part;  // 1 shell, 2 visor
    float centre[3] = {0, 0, 0}, extent = 0.3f;
    // the texel map (R x R): each texel's point and normal, the world size of a texel there, its part
    int R = 0;
    bool ok = false;
    std::vector<float> pos, nrm, fp;
    std::vector<unsigned char> part;      // 0: no part near, 1 shell, 2 visor
    struct Tile { float mn[3], mx[3]; bool any; };
    std::vector<Tile> tiles;
};
Geo g_geo;
std::string g_model_error;
bool g_model_making = false, g_model_asked = false;

bool load_helmet() {
    const std::string f = model_file();
    const int64_t st = mtime(f);
    if (!st) return false;
    if (g_geo.stamp == st) return true;
    Model m;
    std::string err;
    if (!load_glb(f, Rules{}, m, err)) {
        g_model_error = std::string(MODEL_DIR) + "/Helmet0.glb: " + err;
        g_geo.stamp = st;   // (not again until it changes)
        return false;
    }
    g_geo = Geo{};
    g_geo.stamp = st;
    for (const Prim& p : m.prims) {
        const Mat& mt = m.mats[std::min((size_t)p.mat, m.mats.size() - 1)];
        if (mt.hidden) continue;
        const std::string n = lower(mt.name);
        const unsigned char part = n.find("glass") != std::string::npos || n.find("visor") != std::string::npos ? 2 : 1;
        for (size_t i = 0; i + 2 < p.idx.size(); i += 3) {
            g_geo.tris.insert(g_geo.tris.end(), {p.idx[i], p.idx[i + 1], p.idx[i + 2]});
            g_geo.tri_part.push_back(part);
        }
    }
    float e = 0;
    for (int k = 0; k < 3; k++) {
        g_geo.centre[k] = (m.mn[k] + m.mx[k]) / 2;
        e = std::max(e, m.mx[k] - m.mn[k]);
    }
    g_geo.extent = std::max(e, 1e-3f);
    g_geo.model = std::move(m);
    g_model_error.clear();
    return true;
}

void build_geo(int R) {
    Geo& g = g_geo;
    g.R = R;
    const size_t n = (size_t)R * R;
    g.pos.assign(n * 3, 0);
    g.nrm.assign(n * 3, 0);
    g.fp.assign(n, 0);
    g.part.assign(n, 0);
    const auto& V = g.model.v;
    for (size_t t = 0; t < g.tri_part.size(); t++) {
        const Vtx &a = V[g.tris[t * 3]], &b = V[g.tris[t * 3 + 1]], &c = V[g.tris[t * 3 + 2]];
        const float ax = a.uv0[0] * R, ay = a.uv0[1] * R, bx = b.uv0[0] * R, by = b.uv0[1] * R, cx = c.uv0[0] * R, cy = c.uv0[1] * R;
        const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
        if (std::fabs(area) < 1e-6f) continue;
        const float e1[3] = {b.p[0] - a.p[0], b.p[1] - a.p[1], b.p[2] - a.p[2]}, e2[3] = {c.p[0] - a.p[0], c.p[1] - a.p[1], c.p[2] - a.p[2]};
        const float cr[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        const float fpt = std::sqrt(std::sqrt(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]) / std::fabs(area));   // world size of a texel
        const int x0 = std::max(0, (int)std::floor(std::min({ax, bx, cx}))), x1 = std::min(R - 1, (int)std::ceil(std::max({ax, bx, cx})));
        const int y0 = std::max(0, (int)std::floor(std::min({ay, by, cy}))), y1 = std::min(R - 1, (int)std::ceil(std::max({ay, by, cy})));
        const float inv = 1.0f / area;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                const float px = x + 0.5f, py = y + 0.5f;
                const float w0 = ((bx - px) * (cy - py) - (by - py) * (cx - px)) * inv;
                const float w1 = ((cx - px) * (ay - py) - (cy - py) * (ax - px)) * inv;
                const float w2 = 1 - w0 - w1;
                if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
                const size_t i = (size_t)y * R + x;
                float nn[3], l = 0;
                for (int k = 0; k < 3; k++) {
                    g.pos[i * 3 + k] = w0 * a.p[k] + w1 * b.p[k] + w2 * c.p[k];
                    nn[k] = w0 * a.n[k] + w1 * b.n[k] + w2 * c.n[k];
                    l += nn[k] * nn[k];
                }
                l = l > 0 ? 1 / std::sqrt(l) : 0;
                for (int k = 0; k < 3; k++) g.nrm[i * 3 + k] = nn[k] * l;
                g.fp[i] = fpt;
                g.part[i] = g.tri_part[t];
            }
    }
    // grow the islands into the gaps (a texel copies its neighbour's point): R / 64 texels
    std::vector<int> front, next;
    for (size_t i = 0; i < n; i++)
        if (g.part[i]) front.push_back((int)i);
    for (int pass = 0; pass < R / 64 && !front.empty(); pass++) {
        next.clear();
        for (int i : front) {
            const int x = i % R, y = i / R;
            const int nb[4] = {x > 0 ? i - 1 : -1, x < R - 1 ? i + 1 : -1, y > 0 ? i - R : -1, y < R - 1 ? i + R : -1};
            for (int j : nb) {
                if (j < 0 || g.part[j]) continue;
                memcpy(&g.pos[(size_t)j * 3], &g.pos[(size_t)i * 3], 12);
                memcpy(&g.nrm[(size_t)j * 3], &g.nrm[(size_t)i * 3], 12);
                g.fp[j] = g.fp[i];
                g.part[j] = g.part[i];
                next.push_back(j);
            }
        }
        front.swap(next);
    }
    const int nt = R / TS;
    g.tiles.assign((size_t)nt * nt, Geo::Tile{{1e9f, 1e9f, 1e9f}, {-1e9f, -1e9f, -1e9f}, false});
    for (int y = 0; y < R; y++)
        for (int x = 0; x < R; x++) {
            const size_t i = (size_t)y * R + x;
            if (!g.part[i]) continue;
            Geo::Tile& t = g.tiles[(size_t)(y / TS) * nt + x / TS];
            t.any = true;
            for (int k = 0; k < 3; k++) t.mn[k] = std::min(t.mn[k], g.pos[i * 3 + k]), t.mx[k] = std::max(t.mx[k], g.pos[i * 3 + k]);
        }
    g.ok = true;
}

void make_model() {
    if (g_model_making) return;
    if (usrdir().empty()) {
        g_model_error = "The helmet model is made from the game's files: choose the game folder first (Folders, top right).";
        return;
    }
    g_model_making = true;
    g_model_error.clear();
    Json req = Json::object();
    req["cmd"] = Json::string("helmet_model");
    req["game"] = Json::string(A.game_dir);
    req["dir"] = Json::string(join(A.launcher_dir, MODEL_DIR));
    backend::request(req, [](const Reply& r) {
        g_model_making = false;
        for (const std::string& l : r.log) log(l);
        if (!r.ok) g_model_error = "The helmet model could not be made: " + r.error;
        else log(std::string("livery editor: helmet model made from the game (") + MODEL_DIR + "/Helmet0.glb in the launcher folder)");
    });
}

// ---------------------------------------------------------------- pictures of the image layers
struct Img { int64_t stamp = 0; std::shared_ptr<Tex> tex; };
std::map<std::string, Img> g_imgs;
std::shared_ptr<Tex> image_of(const Layer& l) {
    if (l.kind != IMAGE || l.file.empty()) return nullptr;
    const std::string path = join(livery_dir(), l.file);
    const int64_t st = mtime(path);
    Img& e = g_imgs[path];
    if (e.stamp != st) {
        e.stamp = st;
        auto px = st ? images::pixels(path) : nullptr;
        e.tex = px ? make_tex(*px) : nullptr;
    }
    return e.tex;
}
// bilinear, clamped to the edges; transparent outside
inline uint32_t sample_clamp(const Tex& t, int lv, float u, float v) {
    const Level& l = t.levels[std::min(lv, (int)t.levels.size() - 1)];
    if (u < 0 || u > 1 || v < 0 || v > 1) return 0;
    const float fx = u * l.w - 0.5f, fy = v * l.h - 0.5f;
    const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
    const int wx = (int)((fx - x0) * 256), wy = (int)((fy - y0) * 256);
    auto at = [&](int x, int y) { return l.px[(size_t)std::clamp(y, 0, l.h - 1) * l.w + std::clamp(x, 0, l.w - 1)]; };
    const uint32_t a = at(x0, y0), b = at(x0 + 1, y0), c = at(x0, y0 + 1), d = at(x0 + 1, y0 + 1);
    // premultiplied, so transparent texels do not darken the edges
    int acc[4] = {0, 0, 0, 0};
    const int w[4] = {(256 - wx) * (256 - wy), wx * (256 - wy), (256 - wx) * wy, wx * wy};
    const uint32_t s[4] = {a, b, c, d};
    for (int q = 0; q < 4; q++) {
        const int al = (int)(s[q] >> 24);
        for (int k = 0; k < 3; k++) acc[k] += (int)((s[q] >> (8 * k)) & 255) * al / 255 * (w[q] >> 8);
        acc[3] += al * (w[q] >> 8);
    }
    const int al = acc[3] >> 8;
    if (al <= 0) return 0;
    uint32_t o = (uint32_t)std::min(255, al) << 24;
    for (int k = 0; k < 3; k++) o |= (uint32_t)std::min(255, acc[k] / std::max(1, al)) << (8 * k);
    return o;
}

// ---------------------------------------------------------------- the details always on top
struct Details { std::shared_ptr<Tex> tex; std::string from; int64_t stamp = -1; };
Details g_details;
const Details& details() {
    const std::string file = join(A.launcher_dir, "base_player_helmet.png");
    const int64_t st = mtime(file);
    if (st == g_details.stamp) return g_details;
    g_details = Details{};
    g_details.stamp = st;
    if (auto px = st ? images::pixels(file) : nullptr) {
        g_details.tex = make_tex(*px);
        g_details.from = file;
    } else if (SDL_Surface* s = SDL_LoadPNG_IO(SDL_IOFromConstMem(base_player_helmet_png, base_player_helmet_png_size), true)) {
        if (SDL_Surface* c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32)) {
            std::vector<uint32_t> px((size_t)c->w * c->h);
            for (int y = 0; y < c->h; y++) memcpy(&px[(size_t)y * c->w], (const unsigned char*)c->pixels + (size_t)y * c->pitch, (size_t)c->w * 4);
            g_details.tex = make_tex(c->w, c->h, px.data());
            SDL_DestroySurface(c);
        }
        SDL_DestroySurface(s);
    }
    return g_details;
}

// ---------------------------------------------------------------- evaluating the layers
// a layer as drawn: its frame (projected: the view's plane through the helmet's centre; mirrored: reflected over the
// helmet's middle, a picture's content flipped back so it reads the same), its bounds there and the helmet's depth seen from it
struct Inst {
    Layer l;
    int index = -1;
    bool mirrored = false;
    float O[3] = {0, 0, 0}, r[3] = {1, 0, 0}, u[3] = {0, 1, 0}, f[3] = {0, 0, -1};
    float cs = 1, sn = 0, hw = 0, hh = 0;
    float b0[2] = {0, 0}, b1[2] = {0, 0};
    int dm = 0;
    float d0[2] = {0, 0}, dk[2] = {1, 1}, cell = 0;
    std::vector<float> depth;
    float z0 = 0;   // the surface's depth at the layer's centre (where the handles sit)
    std::shared_ptr<Tex> img;
    float col[3] = {0, 0, 0};
};
std::vector<Inst> g_inst;   // of the last composition, bottom first (picking uses them)

inline bool reaches_part(int target, unsigned char part) { return target == 2 ? part != 0 : part == target + 1; }

void frame_of(const Layer& l, bool mirrored, float O[3], float r[3], float u[3], float f[3]) {
    Camera c;
    c.yaw = l.yaw, c.pitch = l.pitch, c.dist = 1;
    memcpy(c.tgt, g_geo.centre, sizeof(c.tgt));
    const Basis b = basis(c, 1);
    memcpy(O, g_geo.centre, 12);
    memcpy(r, b.r, 12);
    memcpy(u, b.u, 12);
    memcpy(f, b.f, 12);
    if (mirrored) {   // x -> -x over the centre: a true reflection (a tilted line keeps its slope front to back)
        r[0] = -r[0];
        u[0] = -u[0];
        f[0] = -f[0];
    }
}

Inst prepare(const Layer& l, int index, bool mirrored) {
    Inst in;
    in.l = l;
    in.index = index;
    in.mirrored = mirrored;
    const float a = l.rot * PI / 180;
    in.cs = std::cos(a), in.sn = std::sin(a);
    in.hw = std::fabs(l.w) / 2, in.hh = std::fabs(l.h) / 2;
    in.col[0] = l.col[0] / 255.0f, in.col[1] = l.col[1] / 255.0f, in.col[2] = l.col[2] / 255.0f;
    in.img = image_of(l);
    const Geo& g = g_geo;
    float ex = in.hw, ey = in.hh;
    if (l.kind == LINE && l.round_ends) ex += in.hh;
    const float m = l.flat ? 3.0f / g.R : g.extent * 4.0f / g.R;   // (room for the smoothed edge)
    in.b0[0] = in.b0[1] = 1e9f, in.b1[0] = in.b1[1] = -1e9f;
    for (int c = 0; c < 4; c++) {
        const float lx = (c & 1 ? ex : -ex) + (c & 1 ? m : -m), ly = (c & 2 ? ey : -ey) + (c & 2 ? m : -m);
        const float px = l.x + in.cs * lx - in.sn * ly, py = l.y + in.sn * lx + in.cs * ly;
        in.b0[0] = std::min(in.b0[0], px), in.b1[0] = std::max(in.b1[0], px);
        in.b0[1] = std::min(in.b0[1], py), in.b1[1] = std::max(in.b1[1], py);
    }
    if (l.flat) return in;
    frame_of(l, mirrored, in.O, in.r, in.u, in.f);
    // the helmet's depth along f over the bounds (the parts the layer paints): the nearest surface wins
    in.dm = 160;
    const int D = in.dm;
    const float ss = std::max(1e-5f, in.b1[0] - in.b0[0]), st = std::max(1e-5f, in.b1[1] - in.b0[1]);
    in.d0[0] = in.b0[0], in.d0[1] = in.b0[1];
    in.dk[0] = D / ss, in.dk[1] = D / st;
    in.cell = std::max(ss, st) / D;
    in.depth.assign((size_t)D * D, 1e9f);
    const auto& V = g.model.v;
    for (size_t t = 0; t < g.tri_part.size(); t++) {
        if (!reaches_part(l.target, g.tri_part[t])) continue;
        float P2[3][3];
        for (int k = 0; k < 3; k++) {
            const float* p = V[g.tris[t * 3 + k]].p;
            const float d[3] = {p[0] - in.O[0], p[1] - in.O[1], p[2] - in.O[2]};
            P2[k][0] = ((d[0] * in.r[0] + d[1] * in.r[1] + d[2] * in.r[2]) - in.d0[0]) * in.dk[0];
            P2[k][1] = ((d[0] * in.u[0] + d[1] * in.u[1] + d[2] * in.u[2]) - in.d0[1]) * in.dk[1];
            P2[k][2] = d[0] * in.f[0] + d[1] * in.f[1] + d[2] * in.f[2];
        }
        const float area = (P2[1][0] - P2[0][0]) * (P2[2][1] - P2[0][1]) - (P2[1][1] - P2[0][1]) * (P2[2][0] - P2[0][0]);
        if (std::fabs(area) < 1e-9f) continue;
        const int x0 = std::max(0, (int)std::floor(std::min({P2[0][0], P2[1][0], P2[2][0]}))),
                  x1 = std::min(D - 1, (int)std::ceil(std::max({P2[0][0], P2[1][0], P2[2][0]})));
        const int y0 = std::max(0, (int)std::floor(std::min({P2[0][1], P2[1][1], P2[2][1]}))),
                  y1 = std::min(D - 1, (int)std::ceil(std::max({P2[0][1], P2[1][1], P2[2][1]})));
        const float inv = 1.0f / area;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                const float px = x + 0.5f, py = y + 0.5f;
                const float w0 = ((P2[1][0] - px) * (P2[2][1] - py) - (P2[1][1] - py) * (P2[2][0] - px)) * inv;
                const float w1 = ((P2[2][0] - px) * (P2[0][1] - py) - (P2[2][1] - py) * (P2[0][0] - px)) * inv;
                const float w2 = 1 - w0 - w1;
                if (w0 < -1e-3f || w1 < -1e-3f || w2 < -1e-3f) continue;
                float& z = in.depth[(size_t)y * D + x];
                z = std::min(z, w0 * P2[0][2] + w1 * P2[1][2] + w2 * P2[2][2]);
            }
    }
    const int ci = std::clamp((int)((l.x - in.d0[0]) * in.dk[0]), 0, D - 1), cj = std::clamp((int)((l.y - in.d0[1]) * in.dk[1]), 0, D - 1);
    const float zc = in.depth[(size_t)cj * D + ci];
    in.z0 = zc < 1e8f ? zc : 0;
    return in;
}

// the coverage (0..1) of a layer at texel (x, y) = index i, and its colour there; aa: the edge smoothing, in texels
inline float cover(const Inst& in, const Geo& g, int x, int y, size_t i, float aa_texels, float rgb[3]) {
    const Layer& l = in.l;
    if (!reaches_part(l.target, g.part[i])) return 0;
    float s, t, aa, facing = 1;
    if (l.flat) {
        s = (x + 0.5f) / g.R, t = (y + 0.5f) / g.R;
        if (s < in.b0[0] || s > in.b1[0] || t < in.b0[1] || t > in.b1[1]) return 0;
        aa = aa_texels / g.R;
    } else {
        const float* p = &g.pos[i * 3];
        const float d[3] = {p[0] - in.O[0], p[1] - in.O[1], p[2] - in.O[2]};
        s = d[0] * in.r[0] + d[1] * in.r[1] + d[2] * in.r[2];
        if (s < in.b0[0] || s > in.b1[0]) return 0;
        t = d[0] * in.u[0] + d[1] * in.u[1] + d[2] * in.u[2];
        if (t < in.b0[1] || t > in.b1[1]) return 0;
        const float* n = &g.nrm[i * 3];
        const float nd = -(n[0] * in.f[0] + n[1] * in.f[1] + n[2] * in.f[2]);   // the surface facing the view
        if (nd <= 0.05f) return 0;
        facing = std::min(1.0f, (nd - 0.05f) / 0.15f);
        const float z = d[0] * in.f[0] + d[1] * in.f[1] + d[2] * in.f[2];
        const int ci = std::clamp((int)((s - in.d0[0]) * in.dk[0]), 0, in.dm - 1), cj = std::clamp((int)((t - in.d0[1]) * in.dk[1]), 0, in.dm - 1);
        const float zd = in.depth[(size_t)cj * in.dm + ci];
        // behind the nearest surface? (the bias grows on slopes: the depth is the cell centre's)
        const float slope = std::sqrt(std::max(0.0f, 1 - nd * nd)) / nd;
        if (zd < 1e8f && z > zd + g.extent * 0.02f + in.cell * slope) return 0;
        aa = g.fp[i] * aa_texels;
    }
    const float dx = s - l.x, dy = t - l.y;
    const float lx = in.cs * dx + in.sn * dy, ly = -in.sn * dx + in.cs * dy;
    const float hw = in.hw, hh = in.hh;
    auto box = [&](float rr) {
        const float qx = std::fabs(lx) - (hw - rr), qy = std::fabs(ly) - (hh - rr);
        return std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - rr;
    };
    float dist;
    switch (l.kind) {
        case RECT: dist = box(std::clamp(l.radius, 0.0f, 1.0f) * std::min(hw, hh)); break;
        case ELLIPSE:
            if (std::fabs(hw - hh) < 1e-6f * std::max(hw, hh)) {
                dist = std::hypot(lx, ly) - hw;
            } else {
                const float k0 = std::hypot(lx / std::max(hw, 1e-7f), ly / std::max(hh, 1e-7f));
                const float k1 = std::hypot(lx / std::max(hw * hw, 1e-12f), ly / std::max(hh * hh, 1e-12f));
                dist = k1 > 0 ? k0 * (k0 - 1) / k1 : -std::min(hw, hh);
            }
            break;
        case LINE: dist = l.round_ends ? std::hypot(std::max(std::fabs(lx) - hw, 0.0f), ly) - hh : box(0); break;
        default: dist = box(0);
    }
    if (l.outline > 0 && (l.kind == RECT || l.kind == ELLIPSE)) dist = std::fabs(dist + l.outline / 2) - l.outline / 2;
    float c = std::clamp(0.5f - dist / std::max(aa, 1e-7f), 0.0f, 1.0f);
    if (c <= 0) return 0;
    if (l.kind == IMAGE) {
        if (!in.img) return 0;
        float iu = lx / std::max(2 * hw, 1e-7f) + 0.5f, iv = l.flat ? ly / std::max(2 * hh, 1e-7f) + 0.5f : 0.5f - ly / std::max(2 * hh, 1e-7f);
        if (l.flip_x != in.mirrored) iu = 1 - iu;   // (the mirrored copy of a picture reads the right way)
        if (l.flip_y) iv = 1 - iv;
        const Level& l0 = in.img->levels[0];
        const float k = aa / std::max(2 * hw, 1e-7f) * l0.w;   // picture texels per texel
        const int lv = k > 1 ? std::min((int)in.img->levels.size() - 1, (int)std::log2(k)) : 0;
        const uint32_t px = sample_clamp(*in.img, lv, std::clamp(iu, 0.0f, 1.0f), std::clamp(iv, 0.0f, 1.0f));
        for (int q = 0; q < 3; q++) rgb[q] = ((px >> (8 * q)) & 255) / 255.0f;
        c *= (px >> 24) / 255.0f;
    } else {
        rgb[0] = in.col[0], rgb[1] = in.col[1], rgb[2] = in.col[2];
    }
    return c * facing * l.opacity;
}

// does an instance reach a tile at all
bool reaches_tile(const Inst& in, const Geo& g, int tx, int ty) {
    if (in.l.flat) {
        const float s0 = (float)tx * TS / g.R, s1 = (float)(tx + 1) * TS / g.R, t0 = (float)ty * TS / g.R, t1 = (float)(ty + 1) * TS / g.R;
        return s1 >= in.b0[0] && s0 <= in.b1[0] && t1 >= in.b0[1] && t0 <= in.b1[1];
    }
    const Geo::Tile& tl = g.tiles[(size_t)ty * (g.R / TS) + tx];
    if (!tl.any) return false;
    float smn = 1e9f, smx = -1e9f, tmn = 1e9f, tmx = -1e9f;
    for (int c = 0; c < 8; c++) {
        const float p[3] = {c & 1 ? tl.mx[0] : tl.mn[0], c & 2 ? tl.mx[1] : tl.mn[1], c & 4 ? tl.mx[2] : tl.mn[2]};
        const float d[3] = {p[0] - in.O[0], p[1] - in.O[1], p[2] - in.O[2]};
        const float s = d[0] * in.r[0] + d[1] * in.r[1] + d[2] * in.r[2], t = d[0] * in.u[0] + d[1] * in.u[1] + d[2] * in.u[2];
        smn = std::min(smn, s), smx = std::max(smx, s), tmn = std::min(tmn, t), tmx = std::max(tmx, t);
    }
    return smx >= in.b0[0] && smn <= in.b1[0] && tmx >= in.b0[1] && tmn <= in.b1[1];
}

// the original picture at texture coordinates (bilinear), RGB 0..1
void original_at(float u, float v, float c[3]) {
    const Pixels& p = *g_orig;
    const float fx = u * p.w - 0.5f, fy = v * p.h - 0.5f;
    const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
    const float wx = fx - x0, wy = fy - y0;
    auto at = [&](int x, int y, int k) { return p.px[((size_t)std::clamp(y, 0, p.h - 1) * p.w + std::clamp(x, 0, p.w - 1)) * 4 + k] / 255.0f; };
    for (int k = 0; k < 3; k++)
        c[k] = (at(x0, y0, k) * (1 - wx) + at(x0 + 1, y0, k) * wx) * (1 - wy) + (at(x0, y0 + 1, k) * (1 - wx) + at(x0 + 1, y0 + 1, k) * wx) * wy;
}

void blend_into(float c[3], const float rgb[3], float a, int mode) {
    for (int k = 0; k < 3; k++) {
        const float v = mode == 1 ? c[k] * rgb[k] : mode == 2 ? 1 - (1 - c[k]) * (1 - rgb[k]) : rgb[k];
        c[k] += (v - c[k]) * a;
    }
}

void prepare_all() {
    g_inst.clear();
    for (int i = 0; i < (int)g_prj.layers.size(); i++) {
        const Layer& l = g_prj.layers[i];
        if (!l.visible || (l.kind == IMAGE && !image_of(l))) continue;
        g_inst.push_back(prepare(l, i, false));
        if (l.mirror && !l.flat) g_inst.push_back(prepare(l, i, true));
    }
}

// the layers over the base into out (RGB 0..1, N x N, N = R / step: every step-th texel)
void compose(int step, std::vector<float>& out, int& N) {
    const Geo& g = g_geo;
    N = g.R / step;
    out.assign((size_t)N * N * 3, 0);
    prepare_all();
    const float base[3] = {g_prj.base[0] / 255.0f, g_prj.base[1] / 255.0f, g_prj.base[2] / 255.0f};
    const Details& det = details();
    const int det_w = det.tex ? det.tex->levels[0].w : 0;   // (its mip level: its texels per texel)
    const int det_lv = det_w > g.R / step ? std::min((int)det.tex->levels.size() - 1, (int)std::log2((float)det_w * step / g.R)) : 0;
    const int nt = g.R / TS;
    auto work = [&](int ty0, int ty1) {
        std::vector<int> live;
        for (int ty = ty0; ty < ty1; ty++)
            for (int tx = 0; tx < nt; tx++) {
                live.clear();
                for (int k = 0; k < (int)g_inst.size(); k++)
                    if (reaches_tile(g_inst[k], g, tx, ty)) live.push_back(k);
                for (int y = ty * TS; y < (ty + 1) * TS; y += step)
                    for (int x = tx * TS; x < (tx + 1) * TS; x += step) {
                        const size_t i = (size_t)y * g.R + x;
                        float c[3] = {base[0], base[1], base[2]};
                        if (g_orig && (g_prj.original || g.part[i] == 2)) original_at((x + 0.5f) / g.R, (y + 0.5f) / g.R, c);
                        for (int k : live) {
                            float rgb[3];
                            const float a = cover(g_inst[k], g, x, y, i, (float)step, rgb);
                            if (a > 0) blend_into(c, rgb, a, g_inst[k].l.blend);
                        }
                        if (det.tex && g_prj.details) {   // the details, over everything
                            if (const uint32_t px = sample_clamp(*det.tex, det_lv, (x + 0.5f) / g.R, (y + 0.5f) / g.R); px >> 24) {
                                const float rgb[3] = {(px & 255) / 255.0f, (px >> 8 & 255) / 255.0f, (px >> 16 & 255) / 255.0f};
                                blend_into(c, rgb, (px >> 24) / 255.0f, 0);
                            }
                        }
                        float* o = &out[((size_t)(y / step) * N + x / step) * 3];
                        o[0] = c[0], o[1] = c[1], o[2] = c[2];
                    }
            }
    };
    const int threads = std::clamp((int)std::thread::hardware_concurrency(), 1, std::min(16, nt));
    std::vector<std::thread> pool;
    for (int k = 1; k < threads; k++) pool.emplace_back(work, nt * k / threads, nt * (k + 1) / threads);
    work(0, nt / threads);
    for (std::thread& t : pool) t.join();
}

// out (N x N) to the texture's pixels (size x size, RGBA, R in the low byte): 2x2 averaged when N is twice the size;
// the alpha is the original's
std::vector<uint32_t> finish(const std::vector<float>& out, int N, int size) {
    std::vector<uint32_t> px((size_t)size * size);
    const int k = N / size;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            float c[3] = {0, 0, 0};
            for (int j = 0; j < k; j++)
                for (int i = 0; i < k; i++)
                    for (int q = 0; q < 3; q++) c[q] += out[((size_t)(y * k + j) * N + x * k + i) * 3 + q];
            uint32_t a = 255;
            if (g_orig) a = g_orig->px[((size_t)(y * g_orig->h / size) * g_orig->w + x * g_orig->w / size) * 4 + 3];
            uint32_t o = a << 24;
            for (int q = 0; q < 3; q++) o |= (uint32_t)std::clamp((int)std::lround(c[q] / (k * k) * 255), 0, 255) << (8 * q);
            px[(size_t)y * size + x] = o;
        }
    return px;
}

// ---------------------------------------------------------------- the picture shown
std::vector<uint32_t> g_px;            // the texture now (g_prj.size x g_prj.size)
SDL_Texture* g_tex2d = nullptr;
int g_tex2d_size = 0;
bool g_comp_dirty = true, g_comp_fast = false;
float g_comp_ms = 0;

struct View {
    Camera cam;
    bool two_d = false, fitted = false;
    float z2 = 1, o2[2] = {0, 0};      // 2D: zoom over the fitted size, offset in pixels
    bool wire = true;                  // 2D: the helmet's UV lines
    SDL_Texture* tex = nullptr;
    int tw = 0, th = 0;
    std::vector<uint32_t> color, big;
    std::vector<float> depth, uv;
    int uvw = 0, uvs = 1;              // the uv buffer's width and its scale over the view
    bool dirty = true, fine = false;
    Uint64 moved = 0;
};
View g_v;

void fit_camera() {
    g_v.cam.ortho = true;
    g_v.cam.dist = 1;
    memcpy(g_v.cam.tgt, g_geo.centre, sizeof(g_v.cam.tgt));
    g_v.cam.ortho_h = g_geo.extent * 1.3f;
    g_v.cam.yaw = 0.75f;
    g_v.cam.pitch = 0.22f;
    g_v.fitted = true;
    g_v.dirty = true;
}

void recompose(bool fast) {
    if (!g_geo.ok) return;
    const Uint64 t0 = SDL_GetTicksNS();
    std::vector<float> out;
    int N = 0;
    compose(fast ? 2 : 1, out, N);
    g_px = finish(out, N, g_prj.size);
    g_comp_ms = (SDL_GetTicksNS() - t0) / 1e6f;
    auto t = make_tex(g_prj.size, g_prj.size, g_px.data());
    for (Mat& m : g_geo.model.mats) m.base = t;
    if (!g_tex2d || g_tex2d_size != g_prj.size) {
        if (g_tex2d) SDL_DestroyTexture(g_tex2d);
        g_tex2d = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, g_prj.size, g_prj.size);
        g_tex2d_size = g_prj.size;
    }
    if (g_tex2d) {
        std::vector<uint32_t> opaque(g_px);   // (shown without the alpha: it is the game's mask, not transparency)
        for (uint32_t& p : opaque) p |= 0xff000000u;
        SDL_UpdateTexture(g_tex2d, nullptr, opaque.data(), g_prj.size * 4);
    }
    g_v.dirty = true;
}

void render_view(int W, int H) {
    View& v = g_v;
    const int s = v.fine ? 2 : 1;
    render(g_geo.model, v.cam, W * s, H * s, s == 1 ? v.color : v.big, v.depth, &v.uv);
    v.uvw = W * s, v.uvs = s;
    if (s == 2) {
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

// ---------------------------------------------------------------- editing
void save_project() {
    std::error_code ec;
    fs::create_directories(P(livery_dir()), ec);
    write_file(project_file(), dump(project_json(g_prj), 1));
}
// after a change: kept for undo and in livery.json
void commit() {
    const std::string s = snapshot();
    if (g_hist_at >= 0 && g_hist_at < (int)g_hist.size() && g_hist[g_hist_at] == s) return;
    g_hist.resize(g_hist_at + 1);
    g_hist.push_back(s);
    if (g_hist.size() > 300) g_hist.erase(g_hist.begin());
    g_hist_at = (int)g_hist.size() - 1;
    save_project();
    g_unsaved = true;
}
void changed() { g_comp_dirty = true; }
void restore(int at) {
    if (at < 0 || at >= (int)g_hist.size()) return;
    Json j;
    if (!parse(g_hist[at], j)) return;
    const int size = g_prj.size;
    g_prj = project_of(j);
    g_hist_at = at;
    g_sel = std::min(g_sel, (int)g_prj.layers.size() - 1);
    save_project();
    g_unsaved = true;
    changed();
    if (g_prj.size != size) g_geo.ok = false;
}
void undo() { restore(g_hist_at - 1); }
void redo() { restore(g_hist_at + 1); }

void load_design(const std::string& d) {
    g_design = d;
    g_prj = Project{};
    g_sel = -1;
    g_imgs.clear();
    g_orig = nullptr;
    if (d.empty()) return;
    // the picture before any edit, kept once
    if (!exists(original_file()) && exists(colour_file())) {
        std::error_code ec;
        fs::create_directories(P(livery_dir()), ec);
        copy_file(colour_file(), original_file());
    }
    g_orig = images::pixels(exists(original_file()) ? original_file() : colour_file());
    std::string text;
    Json j;
    if (read_file(project_file(), text) && parse(text, j)) {
        g_prj = project_of(j);
    } else if (g_orig && g_orig->w >= 1024) {
        g_prj.size = 1024;
    }
    g_hist = {snapshot()};
    g_hist_at = 0;
    // the layers changed after the last Save helmet
    g_unsaved = exists(project_file()) && mtime(project_file()) > mtime(colour_file()) + 1;
    changed();
    if (g_geo.R != std::min(2048, g_prj.size * 2)) g_geo.ok = false;
}

Layer& sel() { return g_prj.layers[g_sel]; }
bool has_sel() { return g_sel >= 0 && g_sel < (int)g_prj.layers.size(); }

std::string unique_name(const std::string& base) {
    for (int n = 1;; n++) {
        const std::string s = base + " " + std::to_string(n);
        bool used = false;
        for (const Layer& l : g_prj.layers) used |= l.name == s;
        if (!used) return s;
    }
}

// the plane coordinates of a point, for a layer projected with this frame
void plane_of(const float O[3], const float r[3], const float u[3], const float p[3], float& s, float& t) {
    const float d[3] = {p[0] - O[0], p[1] - O[1], p[2] - O[2]};
    s = d[0] * r[0] + d[1] * r[1] + d[2] * r[2];
    t = d[0] * u[0] + d[1] * u[1] + d[2] * u[2];
}

void add_layer(int kind, const std::string& file = {}, int img_w = 1, int img_h = 1) {
    Layer l;
    l.kind = kind;
    l.file = file;
    l.name = unique_name(kind == IMAGE ? stem(file) : KIND_NAMES[kind]);
    l.flat = g_v.two_d;
    if (l.flat) {   // the middle of the texture shown
        l.x = 0.5f, l.y = 0.5f;
        l.w = 0.18f;
    } else {        // projected from the view, at its centre, a fifth of its height
        l.yaw = g_v.cam.yaw, l.pitch = g_v.cam.pitch;
        float O[3], r[3], u[3], f[3];
        frame_of(l, false, O, r, u, f);
        plane_of(O, r, u, g_v.cam.tgt, l.x, l.y);
        l.w = g_v.cam.ortho_h * 0.22f;
    }
    l.h = l.w;
    if (kind == LINE) l.h = l.w * 0.08f;
    if (kind == IMAGE) l.h = l.w * img_h / std::max(1, img_w);
    if (kind == RECT) l.h = l.w * 0.6f;
    if (kind != IMAGE && !g_prj.original && g_prj.base[0] * 3 + g_prj.base[1] * 6 + g_prj.base[2] < 1000)
        l.col[0] = l.col[1] = l.col[2] = 240;   // (red on a light base or the original, white on a dark one)
    const int at = has_sel() ? g_sel + 1 : (int)g_prj.layers.size();
    g_prj.layers.insert(g_prj.layers.begin() + at, l);
    g_sel = at;
    changed();
    commit();
}

void import_image(const std::string& src) {
    if (src.empty() || g_design.empty()) return;
    std::string err;
    auto px = images::pixels(src, &err);
    if (!px) {
        message("Image layer", file_name(src) + ": " + err + "\n\nSave it again as an 8-bit RGBA PNG.");
        return;
    }
    std::error_code ec;
    fs::create_directories(P(livery_dir()), ec);
    std::string name = file_name(src);
    const bool same = lower(U(fs::weakly_canonical(P(src), ec))) == lower(U(fs::weakly_canonical(P(join(livery_dir(), name)), ec)));
    if (!same) {
        std::string a, b;
        for (int n = 2; exists(join(livery_dir(), name)); n++) {
            if (read_file(src, a) && read_file(join(livery_dir(), name), b) && a == b) break;   // (the same picture again)
            name = stem(file_name(src)) + " " + std::to_string(n) + ".png";
        }
        if (!exists(join(livery_dir(), name)) && !copy_file(src, join(livery_dir(), name), &err)) {
            message("Image layer", err);
            return;
        }
    }
    add_layer(IMAGE, name, px->w, px->h);
}

void delete_layer() {
    if (!has_sel()) return;
    g_prj.layers.erase(g_prj.layers.begin() + g_sel);
    g_sel = std::min(g_sel, (int)g_prj.layers.size() - 1);
    changed();
    commit();
}
void duplicate_layer() {
    if (!has_sel()) return;
    Layer l = sel();
    l.name = unique_name(l.name);
    // a little aside, so it shows
    const float k = l.flat ? 0.02f : g_v.cam.ortho_h * 0.03f;
    l.x += k, l.y -= k;
    g_prj.layers.insert(g_prj.layers.begin() + g_sel + 1, l);
    g_sel++;
    changed();
    commit();
}
void move_layer(int d) {
    if (!has_sel()) return;
    const int to = g_sel + d;
    if (to < 0 || to >= (int)g_prj.layers.size()) return;
    std::swap(g_prj.layers[g_sel], g_prj.layers[to]);
    g_sel = to;
    changed();
    commit();
}

// Save helmet: the texture into Colour.png, then Build
void save_helmet() {
    if (!g_geo.ok || g_design.empty()) return;
    std::vector<float> out;
    int N = 0;
    compose(1, out, N);
    const std::vector<uint32_t> px = finish(out, N, g_prj.size);
    const std::string path = colour_file();
    SDL_Surface* surf = SDL_CreateSurfaceFrom(g_prj.size, g_prj.size, SDL_PIXELFORMAT_RGBA32, (void*)px.data(), g_prj.size * 4);
    const bool ok = surf && SDL_SavePNG(surf, path.c_str());
    if (surf) SDL_DestroySurface(surf);
    images::forget(path);
    if (!ok) {
        message("Save helmet", "Could not write " + path + ": " + SDL_GetError());
        return;
    }
    remove_file(with_ext(path, ".dds"));   // a DDS next to the PNG would win at Build
    save_project();
    g_unsaved = false;
    log(pack()->name + "/" + g_design + "/Colour.png: written by the livery editor");
    if (exists(join(pack()->path, "template.json"))) {
        toast("Helmet saved: building the pack");
        run_task({"build", pack()->path});
    } else {
        message("Save helmet", "Colour.png is written, but this pack has no template.json (not made by the Content Manager): "
                               "nothing to build it with, so the game does not see it yet.");
    }
}

void export_png(const std::string& dst) {
    if (dst.empty() || !g_geo.ok) return;
    std::vector<float> out;
    int N = 0;
    compose(1, out, N);
    std::vector<uint32_t> px = finish(out, N, g_prj.size);
    for (uint32_t& p : px) p |= 0xff000000u;
    SDL_Surface* surf = SDL_CreateSurfaceFrom(g_prj.size, g_prj.size, SDL_PIXELFORMAT_RGBA32, px.data(), g_prj.size * 4);
    const bool ok = surf && SDL_SavePNG(surf, dst.c_str());
    if (surf) SDL_DestroySurface(surf);
    if (ok) log(g_design + ": livery texture exported to " + dst);
    else message("Export", "Could not write " + dst + ": " + SDL_GetError());
}

// ---------------------------------------------------------------- the handles
// how a layer's plane maps to the view: screen = o + s * a + t * b (s, t: the plane's coordinates)
struct Map { ImVec2 o, a, b; };
bool layer_map(const Layer& l, ImVec2 a0, int W, int H, ImVec2 q0, float qs, Map& m) {
    if (g_v.two_d) {
        if (!l.flat) return false;
        m = {q0, ImVec2(qs, 0), ImVec2(0, qs)};
        return true;
    }
    if (l.flat) return false;
    float O[3], r[3], u[3], f[3];
    frame_of(l, false, O, r, u, f);
    float z0 = 0;
    for (const Inst& in : g_inst)
        if (in.index == g_sel && !in.mirrored) z0 = in.z0;
    const Basis b = basis(g_v.cam, H);
    auto at = [&](float s, float t, ImVec2& out) {
        const float p[3] = {O[0] + s * r[0] + t * u[0] + z0 * f[0], O[1] + s * r[1] + t * u[1] + z0 * f[1], O[2] + s * r[2] + t * u[2] + z0 * f[2]};
        float x, y;
        project(g_v.cam, b, W, H, p, x, y);
        out = ImVec2(a0.x + x, a0.y + y);
    };
    ImVec2 p0, p1, p2;
    const float k = g_geo.extent * 0.1f;
    at(0, 0, p0), at(k, 0, p1), at(0, k, p2);
    m = {p0, ImVec2((p1.x - p0.x) / k, (p1.y - p0.y) / k), ImVec2((p2.x - p0.x) / k, (p2.y - p0.y) / k)};
    return true;
}
float det(const Map& m) { return m.a.x * m.b.y - m.a.y * m.b.x; }
ImVec2 to_screen(const Map& m, float s, float t) { return ImVec2(m.o.x + s * m.a.x + t * m.b.x, m.o.y + s * m.a.y + t * m.b.y); }
void to_plane(const Map& m, ImVec2 p, float& s, float& t) {
    const float dt = det(m), dx = p.x - m.o.x, dy = p.y - m.o.y;
    s = (dx * m.b.y - dy * m.b.x) / dt;
    t = (m.a.x * dy - m.a.y * dx) / dt;
}
// a point of the layer (its own axes, from its centre) in the plane
void local_to_plane(const Layer& l, float lx, float ly, float& s, float& t) {
    const float a = l.rot * PI / 180, cs = std::cos(a), sn = std::sin(a);
    s = l.x + cs * lx - sn * ly;
    t = l.y + sn * lx + cs * ly;
}
void plane_to_local(const Layer& l, float s, float t, float& lx, float& ly) {
    const float a = l.rot * PI / 180, cs = std::cos(a), sn = std::sin(a), dx = s - l.x, dy = t - l.y;
    lx = cs * dx + sn * dy;
    ly = -sn * dx + cs * dy;
}

// handles: 0-3 corners, 4-7 sides (top, right, bottom, left as local -y, +x, +y, -x), 8 turn; a line: 0, 1 its ends
enum DragKind { D_NONE, D_ORBIT, D_PAN, D_MOVE, D_HANDLE };
struct Drag {
    DragKind kind = D_NONE;
    int handle = -1;
    ImVec2 m0;
    Layer l0;
    float p0[2] = {0, 0};   // the mouse's plane point at the start
    bool moved = false;
};
Drag g_drag;
const float CORNER[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}, SIDE[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};

// the handles' places on screen (count: how many)
int handles(const Layer& l, const Map& m, ImVec2 out[9]) {
    const float hw = std::fabs(l.w) / 2, hh = std::fabs(l.h) / 2;
    float s, t;
    if (l.kind == LINE) {
        local_to_plane(l, -hw, 0, s, t), out[0] = to_screen(m, s, t);
        local_to_plane(l, hw, 0, s, t), out[1] = to_screen(m, s, t);
        return 2;
    }
    for (int k = 0; k < 4; k++) local_to_plane(l, CORNER[k][0] * hw, CORNER[k][1] * hh, s, t), out[k] = to_screen(m, s, t);
    for (int k = 0; k < 4; k++) local_to_plane(l, SIDE[k][0] * hw, SIDE[k][1] * hh, s, t), out[4 + k] = to_screen(m, s, t);
    // the turn handle: past the side that is higher on screen, 26 px out
    local_to_plane(l, 0, 0, s, t);
    const ImVec2 c = to_screen(m, s, t);
    const int top = out[4].y <= out[6].y ? 4 : 6;
    ImVec2 d(out[top].x - c.x, out[top].y - c.y);
    const float len = std::max(1e-3f, std::sqrt(d.x * d.x + d.y * d.y));
    out[8] = ImVec2(out[top].x + d.x / len * 26 * S, out[top].y + d.y / len * 26 * S);
    return 9;
}

bool inside_layer(const Layer& l, const Map& m, ImVec2 p) {
    float s, t, lx, ly;
    to_plane(m, p, s, t);
    plane_to_local(l, s, t, lx, ly);
    const float hw = std::fabs(l.w) / 2, hh = std::fabs(l.h) / 2;
    // a few pixels of slack (thin lines)
    const float px = 6 * S / std::max(1e-6f, std::sqrt(std::fabs(det(m))));
    if (l.kind == LINE) return std::fabs(lx) <= hw + px && std::fabs(ly) <= hh + px;
    return std::fabs(lx) <= hw + px && std::fabs(ly) <= hh + px;
}

void drag_handle(Layer& l, const Drag& d, float ms, float mt, bool shift) {
    const Layer& l0 = d.l0;
    const float hw0 = std::fabs(l0.w) / 2, hh0 = std::fabs(l0.h) / 2;
    const float minsz = l0.flat ? 1.0f / 2048 : g_geo.extent / 500;
    if (l0.kind == LINE) {   // an end: the other one stays
        float as, at;
        local_to_plane(l0, d.handle == 0 ? hw0 : -hw0, 0, as, at);
        const float dx = d.handle == 1 ? ms - as : as - ms, dy = d.handle == 1 ? mt - at : at - mt;
        l.w = std::max(minsz, std::hypot(dx, dy));
        l.x = (as + ms) / 2, l.y = (at + mt) / 2;
        float r = std::atan2(dy, dx) * 180 / PI;
        if (shift) r = std::round(r / 15) * 15;
        l.rot = r;
        return;
    }
    if (d.handle == 8) {   // turn around the centre
        const float a0 = std::atan2(d.p0[1] - l0.y, d.p0[0] - l0.x), a1 = std::atan2(mt - l0.y, ms - l0.x);
        float r = l0.rot + (a1 - a0) * 180 / PI;
        if (shift) r = std::round(r / 15) * 15;
        while (r > 180) r -= 360;
        while (r <= -180) r += 360;
        l.rot = r;
        return;
    }
    const bool corner = d.handle < 4;
    const float* h = corner ? CORNER[d.handle] : SIDE[d.handle - 4];
    float as, at;   // the opposite corner / side stays
    local_to_plane(l0, -h[0] * hw0, -h[1] * hh0, as, at);
    const float a = l0.rot * PI / 180, cs = std::cos(a), sn = std::sin(a);
    const float dx = ms - as, dy = mt - at;
    float lx = cs * dx + sn * dy, ly = -sn * dx + cs * dy;   // the mouse from the anchor, in the layer's axes
    float w = l0.w, hgt = l0.h;
    if (corner) {
        w = std::max(minsz, lx * h[0]), hgt = std::max(minsz, ly * h[1]);
        // pictures keep their shape (Shift: free); shapes are free (Shift: keep)
        if ((l0.kind == IMAGE) != shift) {
            const float k = std::max(w / std::max(minsz, 2 * hw0), hgt / std::max(minsz, 2 * hh0));
            w = 2 * hw0 * k, hgt = 2 * hh0 * k;
        }
        lx = h[0] * w, ly = h[1] * hgt;
    } else if (h[0] != 0) {
        w = std::max(minsz, lx * h[0]);
        lx = h[0] * w, ly = 0;
    } else {
        hgt = std::max(minsz, ly * h[1]);
        lx = 0, ly = h[1] * hgt;
    }
    l.w = w, l.h = hgt;
    l.x = as + (cs * lx - sn * ly) / 2;
    l.y = at + (sn * lx + cs * ly) / 2;
}

// the topmost layer painting a texel
int pick_texel(float u, float v) {
    const Geo& g = g_geo;
    if (!g.ok || u < 0 || v < 0 || u >= 1 || v >= 1) return -1;
    const int x = std::clamp((int)(u * g.R), 0, g.R - 1), y = std::clamp((int)(v * g.R), 0, g.R - 1);
    for (int k = (int)g_inst.size() - 1; k >= 0; k--) {
        float rgb[3];
        if (cover(g_inst[k], g, x, y, (size_t)y * g.R + x, 1, rgb) > 0.2f) return g_inst[k].index;
    }
    return -1;
}

// the view from a layer's side (projected) and a layer made to project from the view
void look_from_layer() {
    if (!has_sel() || sel().flat) return;
    const Layer& l = sel();
    float O[3], r[3], u[3], f[3];
    frame_of(l, false, O, r, u, f);
    float z0 = 0;
    for (const Inst& in : g_inst)
        if (in.index == g_sel && !in.mirrored) z0 = in.z0;
    g_v.cam.yaw = l.yaw, g_v.cam.pitch = l.pitch;
    for (int k = 0; k < 3; k++) g_v.cam.tgt[k] = O[k] + l.x * r[k] + l.y * u[k] + z0 * f[k];
    g_v.two_d = false;
    g_v.dirty = true;
}
void project_from_view() {
    if (!has_sel() || sel().flat) return;
    Layer& l = sel();
    float O[3], r[3], u[3], f[3];
    frame_of(l, false, O, r, u, f);
    float z0 = 0;
    for (const Inst& in : g_inst)
        if (in.index == g_sel && !in.mirrored) z0 = in.z0;
    const float c[3] = {O[0] + l.x * r[0] + l.y * u[0] + z0 * f[0], O[1] + l.x * r[1] + l.y * u[1] + z0 * f[1], O[2] + l.x * r[2] + l.y * u[2] + z0 * f[2]};
    l.yaw = g_v.cam.yaw, l.pitch = g_v.cam.pitch;
    frame_of(l, false, O, r, u, f);
    plane_of(O, r, u, c, l.x, l.y);
    changed();
    commit();
}

void set_view(float yaw, float pitch) {
    g_v.two_d = false;
    g_v.cam.yaw = yaw, g_v.cam.pitch = pitch;
    memcpy(g_v.cam.tgt, g_geo.centre, sizeof(g_v.cam.tgt));
    g_v.cam.ortho_h = g_geo.extent * 1.3f;
    g_v.dirty = true;
}

// ---------------------------------------------------------------- small controls
bool chip(const char* id, const std::string& label, bool on, const char* tip = nullptr, bool enabled = true) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const std::string t = upper(label);
    const float w = text_w(F.xbold, 12, t) + 22 * S, h = 28 * S;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool c = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hv = ImGui::IsItemHovered() && enabled;
    if (ImGui::IsItemHovered() && tip) ImGui::SetTooltip("%s", tip);
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), on ? RED : hv ? G(214) : G(232), 3 * S);
    text(dl, F.xbold, 12, ImVec2(p.x + 11 * S, p.y + (h - 12 * S) / 2 - 1.5f * S), on ? WHITE : enabled ? INK : G(170), t);
    return c && enabled;
}

// a colour swatch that opens a picker; true when a change is finished (the picker closed after edits)
bool colour_edit(const char* id, unsigned char c[3], float w, float h) {
    static std::string open_id;
    static bool edited = false;
    static float buf[3];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    if (ImGui::InvisibleButton("sw", ImVec2(w, h))) {
        for (int k = 0; k < 3; k++) buf[k] = c[k] / 255.0f;
        open_id = id;
        edited = false;
        ImGui::OpenPopup("pick");
    }
    const bool hv = ImGui::IsItemHovered();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(c[0], c[1], c[2], 255), 3 * S);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), hv ? RED : G(150), 3 * S, 0, (hv ? 2.0f : 1.0f) * S);
    bool done = false;
    ImGui::SetNextWindowSize(ImVec2(300 * S, 0));
    if (ImGui::BeginPopup("pick")) {
        ImGui::SetNextItemWidth(280 * S);
        if (ImGui::ColorPicker3("##pick", buf, ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_DisplayRGB)) {
            for (int k = 0; k < 3; k++) c[k] = (unsigned char)std::lround(std::clamp(buf[k], 0.0f, 1.0f) * 255);
            edited = true;
            changed();
        }
        ImGui::EndPopup();
    } else if (open_id == id) {
        done = edited;
        open_id.clear();
        edited = false;
    }
    ImGui::PopID();
    return done;
}

// numbers in the selected layer's fields: shown from the layer unless typed in
std::map<std::string, std::string> g_bufs;
std::string g_active_field, g_active_now;
bool num_field(Grid& g, const char* id, const std::string& label, float& v, float mul, float lo, float hi) {
    grid_cell(g);
    std::string& b = g_bufs[id];
    if (g_active_field != id) {
        char t[32];
        snprintf(t, sizeof(t), "%.4g", v * mul);
        b = t;
    }
    auto parse_num = [&](float& out) {
        char* end = nullptr;
        const double d = strtod(b.c_str(), &end);
        if (!end || *end != 0 || b.empty()) return false;
        out = (float)std::clamp(d / mul, (double)lo, (double)hi);
        return true;
    };
    float nv;
    const bool ok_before = parse_num(nv);
    bool ch = false;
    if (field_text(id, label, b, !ok_before) && parse_num(nv) && nv != v) {
        v = nv;
        ch = true;
    }
    if (ImGui::IsItemActive()) g_active_now = id;
    return ch;
}
bool toggle(const char* id, const std::string& label, bool& v, float w, const char* tip = nullptr) {
    if (button(id, label, v ? Btn::DARK : Btn::LIGHT, w, nullptr, true, tip)) {
        v = !v;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- the panels
void layer_rows(float w) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rh = 46 * S;
    for (int i = (int)g_prj.layers.size() - 1; i >= 0; i--) {   // top first
        Layer& l = g_prj.layers[i];
        ImGui::PushID(i);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const bool on = i == g_sel;
        ImGui::SetNextItemAllowOverlap();   // (the eye button over the row)
        ImGui::InvisibleButton("row", ImVec2(w, rh));
        if (ImGui::IsItemClicked()) g_sel = i;
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
            Dialog d;
            d.title = "Rename layer";
            d.input = true;
            d.input_label = "Name";
            d.value = l.name;
            d.buttons = {"Rename", "Cancel"};
            d.done = [i](int b, const std::string& v, bool) {
                if (b == 0 && i < (int)g_prj.layers.size() && !v.empty()) {
                    g_prj.layers[i].name = v;
                    commit();
                }
            };
            dialog(std::move(d));
        }
        const bool hv = ImGui::IsItemHovered();
        if (on) {
            carbon(dl, p, ImVec2(p.x + w, p.y + rh), 1);
            dl->AddRectFilled(p, ImVec2(p.x + 4 * S, p.y + rh), RED);
        } else {
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rh), hv ? G(226) : i % 2 ? PANEL : LIGHT);
        }
        // shown / hidden
        const ImVec2 e(p.x + 10 * S, p.y + 12 * S);
        ImGui::SetCursorScreenPos(e);
        if (ImGui::InvisibleButton("eye", ImVec2(22 * S, 22 * S))) {
            l.visible = !l.visible;
            changed();
            commit();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(l.visible ? "Shown (click: hide)" : "Hidden (click: show)");
        const ImVec2 ec(e.x + 11 * S, e.y + 11 * S);
        const ImU32 ecol = on ? WHITE : INK;
        dl->AddEllipse(ec, ImVec2(9 * S, 5.5f * S), l.visible ? ecol : G(170), 0, 0, 1.6f * S);
        if (l.visible) dl->AddCircleFilled(ec, 2.8f * S, ecol);
        else dl->AddLine(ImVec2(ec.x - 9 * S, ec.y + 6 * S), ImVec2(ec.x + 9 * S, ec.y - 6 * S), G(170), 1.6f * S);
        // its colour or picture
        const ImVec2 q(p.x + 40 * S, p.y + 8 * S), q1(q.x + 30 * S, q.y + 30 * S);
        if (l.kind == IMAGE) {
            checker(dl, q, q1, 5 * S);
            const images::Image& im = images::get(join(livery_dir(), l.file));
            if (im.state == images::READY && im.tex) {
                const float k = std::min(30.0f / std::max(1, im.w), 30.0f / std::max(1, im.h)) * S;
                const float iw = im.w * k, ih = im.h * k;
                dl->AddImage(tex(im.tex), ImVec2(q.x + (30 * S - iw) / 2, q.y + (30 * S - ih) / 2), ImVec2(q.x + (30 * S + iw) / 2, q.y + (30 * S + ih) / 2));
            }
        } else {
            const ImU32 c = IM_COL32(l.col[0], l.col[1], l.col[2], 255);
            if (l.kind == ELLIPSE) dl->AddCircleFilled(ImVec2(q.x + 15 * S, q.y + 15 * S), 13 * S, c);
            else if (l.kind == LINE) dl->AddLine(ImVec2(q.x + 3 * S, q.y + 25 * S), ImVec2(q.x + 27 * S, q.y + 5 * S), c, 4 * S);
            else dl->AddRectFilled(ImVec2(q.x + 2 * S, q.y + 6 * S), ImVec2(q1.x - 2 * S, q1.y - 6 * S), c, l.radius * 8 * S);
        }
        dl->PushClipRect(p, ImVec2(p.x + w - 8 * S, p.y + rh), true);
        const ImU32 fg = on ? WHITE : l.visible ? INK : GREY;
        text(dl, F.xbold, 14.5f, ImVec2(p.x + 80 * S, p.y + 5 * S), fg, upper(l.name));
        std::string sub = std::string(KIND_NAMES[l.kind]) + "  ·  " + (l.flat ? "flat (2D)" : "projected (3D)");
        if (l.mirror && !l.flat) sub += "  ·  mirrored";
        if (l.target) sub += "  ·  " + lower(TARGETS[l.target]);
        if (l.blend) sub += "  ·  " + lower(BLENDS[l.blend]);
        text(dl, F.medium, 12, ImVec2(p.x + 80 * S, p.y + 25 * S), on ? IM_COL32(190, 190, 190, 255) : HELP, sub);
        dl->PopClipRect();
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh + 3 * S));
        ImGui::PopID();
    }
    // the base, always at the bottom
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rh), G(218));
        const ImVec2 q(p.x + 40 * S, p.y + 8 * S);
        if (g_prj.original) {
            dl->AddRectFilled(q, ImVec2(q.x + 30 * S, q.y + 30 * S), G(150));
            const images::Image& im = images::get(exists(original_file()) ? original_file() : colour_file());
            if (im.state == images::READY && im.tex) dl->AddImage(tex(im.tex), q, ImVec2(q.x + 30 * S, q.y + 30 * S));
        } else {
            dl->AddRectFilled(q, ImVec2(q.x + 30 * S, q.y + 30 * S), IM_COL32(g_prj.base[0], g_prj.base[1], g_prj.base[2], 255), 3 * S);
            dl->AddRect(q, ImVec2(q.x + 30 * S, q.y + 30 * S), G(150), 3 * S);
        }
        text(dl, F.xbold, 14.5f, ImVec2(p.x + 80 * S, p.y + 5 * S), INK, "BASE");
        text(dl, F.medium, 12, ImVec2(p.x + 80 * S, p.y + 25 * S), HELP,
             g_prj.original ? "The original design (the visor keeps it always)" : "Base colour " + hex(g_prj.base) + " (the visor keeps the original)");
        ImGui::Dummy(ImVec2(w, rh + 6 * S));
    }
}

void base_box(float w) {
    group_title("Base", "Under every layer: one colour, or the design as it was before the editor. The visor keeps the original picture "
                        "either way (its tint and strip) unless a layer paints it. Over every layer: the helmet details (vents, screws), "
                        "unless switched off (a design painted elsewhere keeps its own).");
    const ImVec2 p = ImGui::GetCursorScreenPos();
    if (colour_edit("basecol", g_prj.base, 44 * S, 32 * S)) {
        if (g_prj.original) g_prj.details = true;
        g_prj.original = false;
        changed();
        commit();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The base colour");
    ImGui::SetCursorScreenPos(ImVec2(p.x + 52 * S, p.y));
    if (button("basebtn", "Base colour", g_prj.original ? Btn::LIGHT : Btn::DARK, 0, nullptr, true,
               "The helmet in one colour under the layers (click the swatch to choose it); the helmet details on.")) {
        if (g_prj.original) g_prj.details = true;
        g_prj.original = false;
        changed();
        commit();
    }
    ImGui::SameLine(0, 6 * S);
    if (button("baseorig", "Original design", g_prj.original ? Btn::DARK : Btn::LIGHT, 0, nullptr, g_orig != nullptr,
               "The design as it was before the editor under the layers; the helmet details off (it has its own).")) {
        if (!g_prj.original) g_prj.details = false;
        g_prj.original = true;
        changed();
        commit();
    }
    ImGui::Dummy(ImVec2(0, 4 * S));
    // the helmet details: on / off
    if (button("details", g_prj.details ? "Helmet details: on" : "Helmet details: off", g_prj.details ? Btn::DARK : Btn::LIGHT, 0, nullptr,
               details().tex != nullptr,
               "The helmet's vents and screws over every layer (base_player_helmet.png). Off: nothing is added, e.g. for a design "
               "painted elsewhere that has its own.")) {
        g_prj.details = !g_prj.details;
        changed();
        commit();
    }
    if (!details().tex) note("base_player_helmet.png could not be read.");
    ImGui::Dummy(ImVec2(0, 4 * S));
    Grid g = grid_begin(2, 150, 58);
    grid_cell(g);
    int si = g_prj.size >= 1024 ? 1 : 0;
    if (field_combo("##size", "Texture size", {"512 x 512 (the game's)", "1024 x 1024"}, si)) {
        g_prj.size = si ? 1024 : 512;
        g_geo.ok = false;   // (the texel map follows the size)
        changed();
        commit();
    }
    grid_end(g);
    (void)w;
}

void selected_box(float w) {
    if (!has_sel()) {
        group_title("Selected layer");
        note("Click a layer on the helmet or in the list, or add one with the buttons over the view.");
        return;
    }
    Layer& l = sel();
    group_title("Selected layer: " + l.name);
    const std::string key = g_design + "/" + std::to_string(g_sel);
    ImGui::PushID(key.c_str());
    bool ch = false, done = false;
    // colour and opacity
    if (l.kind != IMAGE) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        text(ImGui::GetWindowDrawList(), F.xbold, 11.5f, ImVec2(p.x + 2 * S, p.y + 1 * S), G(120), "COLOUR");
        ImGui::Dummy(ImVec2(0, 18 * S));
        if (colour_edit("lcol", l.col, 64 * S, 30 * S)) done = true;
        ImGui::SameLine(0, 10 * S);
        // a few quick colours
        static const unsigned char QUICK[][3] = {{255, 255, 255}, {20, 20, 20}, {211, 47, 47}, {255, 196, 0}, {0, 102, 204},
                                                 {0, 150, 70},   {255, 120, 0}, {140, 140, 140}, {120, 40, 160}, {0, 190, 220}};
        for (int k = 0; k < 10; k++) {
            ImGui::PushID(k);
            const ImVec2 q = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("q", ImVec2(22 * S, 30 * S))) {
                memcpy(l.col, QUICK[k], 3);
                ch = done = true;
            }
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(q.x, q.y + 4 * S), ImVec2(q.x + 22 * S, q.y + 26 * S),
                                                      IM_COL32(QUICK[k][0], QUICK[k][1], QUICK[k][2], 255), 2 * S);
            ImGui::GetWindowDrawList()->AddRect(ImVec2(q.x, q.y + 4 * S), ImVec2(q.x + 22 * S, q.y + 26 * S), G(170), 2 * S);
            ImGui::PopID();
            ImGui::SameLine(0, 3 * S);
        }
        ImGui::NewLine();
        ImGui::Dummy(ImVec2(0, 4 * S));
    }
    // place and size: projected in cm, flat in texture pixels
    const float mul = l.flat ? (float)g_prj.size : 100.0f;
    const char* unit = l.flat ? " (px)" : " (cm)";
    const float big = l.flat ? 4.0f : 2.0f, tiny = l.flat ? 1.0f / 4096 : 0.0005f;
    Grid g = grid_begin(3, 90, 58);
    ch |= num_field(g, "##x", std::string("X") + unit, l.x, mul, -big, big);
    ch |= num_field(g, "##y", std::string("Y") + unit, l.y, mul, -big, big);
    ch |= num_field(g, "##rot", "Turn (degrees)", l.rot, 1, -360, 360);
    ch |= num_field(g, "##w", std::string(l.kind == LINE ? "Length" : "Width") + unit, l.w, mul, tiny, big);
    ch |= num_field(g, "##h", std::string(l.kind == LINE ? "Thickness" : "Height") + unit, l.h, mul, tiny, big);
    ch |= num_field(g, "##op", "Opacity (%)", l.opacity, 100, 0, 1);
    if (l.kind == RECT) ch |= num_field(g, "##rad", "Corner rounding (%)", l.radius, 100, 0, 1);
    if (l.kind == RECT || l.kind == ELLIPSE) ch |= num_field(g, "##ol", std::string("Outline, 0 = filled") + unit, l.outline, mul, 0, big);
    grid_end(g);
    Grid g2 = grid_begin(2, 140, 58);
    grid_cell(g2);
    if (field_combo("##blend", "Blend", BLENDS, l.blend)) ch = done = true;
    grid_cell(g2);
    if (field_combo("##target", "Paints", TARGETS, l.target)) ch = done = true;
    if (l.kind == LINE) {
        grid_cell(g2);
        int e = l.round_ends ? 0 : 1;
        if (field_combo("##ends", "Ends", {"Round", "Square"}, e)) {
            l.round_ends = e == 0;
            ch = done = true;
        }
    }
    grid_end(g2);
    const float bw = (w - 2 * 6 * S) / 3;
    if (l.kind == IMAGE) {
        if (toggle("fx", "Flip X", l.flip_x, bw)) ch = done = true;
        ImGui::SameLine(0, 6 * S);
        if (toggle("fy", "Flip Y", l.flip_y, bw)) ch = done = true;
        ImGui::SameLine(0, 6 * S);
        if (button("aspect", "Its shape", Btn::LIGHT, bw, nullptr, true, "Height from the width, as the picture's proportions")) {
            if (auto t = image_of(l)) {
                l.h = l.w * t->levels[0].h / std::max(1, t->levels[0].w);
                ch = done = true;
            }
        }
        ImGui::Dummy(ImVec2(0, 4 * S));
    }
    if (!l.flat) {
        if (toggle("mirror", "Mirror", l.mirror, bw, "Also on the other side of the helmet (pictures stay readable)")) ch = done = true;
        ImGui::SameLine(0, 6 * S);
        if (button("look", "Look from it", Btn::LIGHT, bw, nullptr, true, "Turns the view to the side the layer is projected from")) look_from_layer();
        ImGui::SameLine(0, 6 * S);
        if (button("reproj", "From this view", Btn::LIGHT, bw, nullptr, !g_v.two_d,
                   "Projects the layer from the view's side now (it stays on the same spot of the helmet)"))
            project_from_view();
        char t[96];
        snprintf(t, sizeof(t), "Projected from the 3D view: turned %.0f°, raised %.0f°.", l.yaw * 180 / PI, l.pitch * 180 / PI);
        note(t);
    } else {
        note("Flat on the texture: move it in the 2D view (it follows the texture's own layout, seams included).");
    }
    if (ch || done) {
        changed();
        commit();
    }
    ImGui::PopID();
}

// ---------------------------------------------------------------- the view
void viewport(float x0, float y0, float x1, float y1) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 a0(std::round(x0), std::round(y0));
    const int W = std::max(16, (int)(x1 - x0)), H = std::max(16, (int)(y1 - y0));
    const ImVec2 a1(a0.x + W, a0.y + H);
    View& v = g_v;
    // 2D: the texture's square
    const float fit = std::min((float)W, (float)H) - 24 * S;
    const float qs = std::max(16.0f, fit * v.z2);
    const ImVec2 q0(std::round(a0.x + (W - qs) / 2 + v.o2[0]), std::round(a0.y + (H - qs) / 2 + v.o2[1]));

    ImGui::SetCursorScreenPos(a0);
    ImGui::InvisibleButton("view", ImVec2((float)W, (float)H),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hv = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    drop_target(a0, a1, [](const std::string& f) { import_image(f); });
    // the selected layer's handles
    Map m{};
    bool can_edit = has_sel() && layer_map(sel(), a0, W, H, q0, qs, m) && std::fabs(det(m)) > 1e-3f;
    ImVec2 hp[9];
    int nh = 0;
    if (can_edit) {
        // nearly edge-on: no handles (they would jump)
        const float k = std::sqrt(std::fabs(det(m))), ref = v.two_d ? qs : H / std::max(1e-6f, v.cam.ortho_h);
        if (k < ref * 0.25f) can_edit = false;
        else nh = handles(sel(), m, hp);
    }
    const ImVec2 mp = io.MousePos;
    int hover_handle = -1;
    if (can_edit && hv && g_drag.kind == D_NONE)
        for (int k = 0; k < nh; k++)
            if (std::fabs(mp.x - hp[k].x) <= 7 * S && std::fabs(mp.y - hp[k].y) <= 7 * S) hover_handle = k;
    const bool over_body = can_edit && hv && hover_handle < 0 && inside_layer(sel(), m, mp);
    if (hv && g_drag.kind == D_NONE)
        ImGui::SetMouseCursor(hover_handle >= 0 ? ImGuiMouseCursor_Hand : over_body ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_Arrow);

    // the mouse
    if (ImGui::IsItemActivated()) {
        g_drag = Drag{};
        g_drag.m0 = mp;
        const bool left = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        if (left && hover_handle >= 0) g_drag.kind = D_HANDLE, g_drag.handle = hover_handle;
        else if (left && over_body) g_drag.kind = D_MOVE;
        else if (left && !v.two_d) g_drag.kind = D_ORBIT;
        else g_drag.kind = D_PAN;
        if ((g_drag.kind == D_HANDLE || g_drag.kind == D_MOVE) && has_sel()) {
            g_drag.l0 = sel();
            to_plane(m, mp, g_drag.p0[0], g_drag.p0[1]);
        }
    }
    if (active && g_drag.kind != D_NONE) {
        const float dx = mp.x - g_drag.m0.x, dy = mp.y - g_drag.m0.y;
        if (std::fabs(dx) + std::fabs(dy) > 3 * S) g_drag.moved = true;
        if (g_drag.moved && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
            switch (g_drag.kind) {
                case D_ORBIT:
                    v.cam.yaw -= io.MouseDelta.x * 0.008f;
                    v.cam.pitch = std::clamp(v.cam.pitch + io.MouseDelta.y * 0.008f, -1.5705f, 1.5705f);
                    v.dirty = true, v.fine = false, v.moved = SDL_GetTicks();
                    break;
                case D_PAN:
                    if (v.two_d) {
                        v.o2[0] += io.MouseDelta.x, v.o2[1] += io.MouseDelta.y;
                    } else {
                        const Basis b = basis(v.cam, H);
                        const float k = v.cam.ortho_h / H;
                        for (int i = 0; i < 3; i++) v.cam.tgt[i] += (-io.MouseDelta.x * b.r[i] + io.MouseDelta.y * b.u[i]) * k;
                        v.dirty = true, v.fine = false, v.moved = SDL_GetTicks();
                    }
                    break;
                case D_MOVE:
                case D_HANDLE:
                    if (can_edit) {
                        float s, t;
                        to_plane(m, mp, s, t);
                        Layer& l = sel();
                        if (g_drag.kind == D_MOVE) {
                            l.x = g_drag.l0.x + s - g_drag.p0[0];
                            l.y = g_drag.l0.y + t - g_drag.p0[1];
                        } else {
                            drag_handle(l, g_drag, s, t, io.KeyShift);
                        }
                        changed();
                    }
                    break;
                default: break;
            }
        }
    }
    if (ImGui::IsItemDeactivated() && g_drag.kind != D_NONE) {
        if (!g_drag.moved && (g_drag.kind == D_ORBIT || g_drag.kind == D_PAN || g_drag.kind == D_MOVE) &&
            ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {   // a click: the layer under the mouse
            int hit = -1;
            if (v.two_d) {
                hit = pick_texel((mp.x - q0.x) / qs, (mp.y - q0.y) / qs);
            } else {
                const int px = (int)((mp.x - a0.x) * v.uvs), py = (int)((mp.y - a0.y) * v.uvs);
                if (px >= 0 && py >= 0 && px < v.uvw && (size_t)(py * v.uvw + px) * 2 + 1 < v.uv.size()) {
                    const float* q = &v.uv[((size_t)py * v.uvw + px) * 2];
                    if (q[0] >= 0) hit = pick_texel(q[0], q[1]);
                }
            }
            g_sel = hit;
        }
        if (g_drag.moved && (g_drag.kind == D_MOVE || g_drag.kind == D_HANDLE)) commit();
        g_drag = Drag{};
    }
    if (hv && io.MouseWheel != 0) {
        const float k = io.MouseWheel > 0 ? 1.12f : 1 / 1.12f;
        if (v.two_d) {   // around the mouse
            const float nz = std::clamp(v.z2 * k, 0.3f, 12.0f), r = nz / v.z2;
            const float cx = a0.x + W / 2.0f + v.o2[0], cy = a0.y + H / 2.0f + v.o2[1];
            v.o2[0] += (mp.x - cx) * (1 - r);
            v.o2[1] += (mp.y - cy) * (1 - r);
            v.z2 = nz;
        } else {
            v.cam.ortho_h = std::clamp(v.cam.ortho_h / k, g_geo.extent * 0.08f, g_geo.extent * 4);
            v.dirty = true, v.fine = false, v.moved = SDL_GetTicks();
        }
    }
    // keys
    if ((hv || ImGui::IsWindowFocused()) && !io.WantTextInput && !dialog_open()) {
        if (has_sel() && (ImGui::IsKeyPressed(ImGuiKey_Delete, false))) delete_layer();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicate_layer();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) io.KeyShift ? redo() : undo();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) redo();
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) g_sel = -1;
    }

    // the picture: the texture again when the layers changed (quick while dragging), the view when it changed
    const bool dragging = active && g_drag.moved && (g_drag.kind == D_MOVE || g_drag.kind == D_HANDLE);
    if (g_comp_dirty) {
        recompose(dragging);
        g_comp_fast = dragging;
        g_comp_dirty = false;
    } else if (g_comp_fast && !dragging) {
        recompose(false);
        g_comp_fast = false;
    }
    if (!v.two_d) {
        const bool busy = active && g_drag.moved;
        if (v.dirty || v.tw != W || v.th != H) {
            v.fine = false;
            render_view(W, H);
            v.dirty = false;
        } else if (!v.fine && !busy && SDL_GetTicks() - v.moved > 250) {
            v.fine = true;   // at rest: the smooth version
            render_view(W, H);
        }
        if (v.tex) dl->AddImage(tex(v.tex), a0, a1);
    } else {
        dl->AddRectFilled(a0, a1, dark_theme() ? IM_COL32(40, 40, 40, 255) : IM_COL32(200, 200, 200, 255));
        dl->PushClipRect(a0, a1, true);
        if (g_tex2d) dl->AddImage(tex(g_tex2d), q0, ImVec2(q0.x + qs, q0.y + qs));
        if (v.wire) {   // the helmet's texture layout
            const auto& V = g_geo.model.v;
            const ImU32 c = IM_COL32(0, 0, 0, 60);
            for (size_t t = 0; t + 2 < g_geo.tris.size(); t += 3)
                for (int e = 0; e < 3; e++) {
                    const float* p = V[g_geo.tris[t + e]].uv0;
                    const float* q = V[g_geo.tris[t + (e + 1) % 3]].uv0;
                    dl->AddLine(ImVec2(q0.x + p[0] * qs, q0.y + p[1] * qs), ImVec2(q0.x + q[0] * qs, q0.y + q[1] * qs), c, 1);
                }
        }
        dl->AddRect(ImVec2(q0.x - 1, q0.y - 1), ImVec2(q0.x + qs + 1, q0.y + qs + 1), IM_COL32(30, 30, 30, 255));
        dl->PopClipRect();
    }
    // the handles
    dl->PushClipRect(a0, a1, true);
    if (can_edit) {
        const Layer& l = sel();
        if (l.kind == LINE) {
            dl->AddLine(hp[0], hp[1], IM_COL32(255, 255, 255, 200), 3 * S);
            dl->AddLine(hp[0], hp[1], RED, 1.5f * S);
        } else {
            for (int k = 0; k < 4; k++) dl->AddLine(hp[k], hp[(k + 1) % 4], IM_COL32(255, 255, 255, 190), 3 * S);
            for (int k = 0; k < 4; k++) dl->AddLine(hp[k], hp[(k + 1) % 4], RED, 1.5f * S);
            const int top = hp[4].y <= hp[6].y ? 4 : 6;
            dl->AddLine(hp[top], hp[8], RED, 1.5f * S);
        }
        for (int k = 0; k < nh; k++) {
            const bool on = k == hover_handle || (g_drag.kind == D_HANDLE && g_drag.handle == k);
            if (k == 8) {
                dl->AddCircleFilled(hp[k], 6.5f * S, on ? RED : WHITE);
                dl->AddCircle(hp[k], 6.5f * S, RED, 0, 1.8f * S);
            } else {
                const float r = (k >= 4 ? 4.5f : 5.5f) * S;
                dl->AddRectFilled(ImVec2(hp[k].x - r, hp[k].y - r), ImVec2(hp[k].x + r, hp[k].y + r), on ? RED : WHITE);
                dl->AddRect(ImVec2(hp[k].x - r, hp[k].y - r), ImVec2(hp[k].x + r, hp[k].y + r), RED, 0, 0, 1.8f * S);
            }
        }
    }
    // notes over the view
    std::string over;
    if (has_sel() && !can_edit) {
        const Layer& l = sel();
        if (v.two_d && !l.flat) over = "PROJECTED LAYER: MOVE IT IN THE 3D VIEW";
        else if (!v.two_d && l.flat) over = "FLAT LAYER: MOVE IT IN THE 2D VIEW";
        else over = "THE LAYER IS SEEN EDGE-ON: TURN THE VIEW TOWARD IT (OR LOOK FROM IT)";
    }
    if (!over.empty()) {
        const float tw = text_w(F.xbold, 12, over);
        dl->AddRectFilled(ImVec2(a0.x + 10 * S, a0.y + 10 * S), ImVec2(a0.x + 26 * S + tw, a0.y + 36 * S), IM_COL32(20, 20, 20, 200), 3 * S);
        text(dl, F.xbold, 12, ImVec2(a0.x + 18 * S, a0.y + 15 * S), WHITE, over);
    }
    {
        char t[64];
        snprintf(t, sizeof(t), "%d x %d  ·  %.0f ms", g_prj.size, g_prj.size, g_comp_ms);
        text(dl, F.medium, 11.5f, ImVec2(a1.x - text_w(F.medium, 11.5f, t) - 10 * S, a1.y - 22 * S), IM_COL32(150, 150, 150, 255), t);
    }
    if (drop_hover(a0, a1)) {
        dl->AddRect(a0, a1, RED, 0, 0, 4 * S);
        const char* t = "DROP: A NEW IMAGE LAYER";
        text(dl, F.black, 18, ImVec2((a0.x + a1.x - text_w(F.black, 18, t)) / 2, a1.y - 50 * S), WHITE, t);
    }
    dl->PopClipRect();
}

void toolbar(float x0, float y0) {
    ImGui::SetCursorScreenPos(ImVec2(x0, y0));
    if (chip("m3d", "3D view", !g_v.two_d, "The helmet: new layers are projected from the view's side")) g_v.two_d = false, g_v.dirty = true;
    ImGui::SameLine(0, 4 * S);
    if (chip("m2d", "2D texture", g_v.two_d, "The texture flat: new layers are placed on it as they are")) g_v.two_d = true;
    ImGui::SameLine(0, 18 * S);
    if (!g_v.two_d) {
        struct V { const char* id; const char* label; float yaw, pitch; };
        static const V VIEWS[] = {{"vf", "Front", 0, 0},          {"vl", "Left", PI / 2, 0}, {"vb", "Back", PI, 0},
                                  {"vr", "Right", -PI / 2, 0},   {"vt", "Top", 0, 1.5705f}, {"v34", "3/4", 0.75f, 0.22f}};
        for (const V& w : VIEWS) {
            if (chip(w.id, w.label, false, "A view from this side (new layers are projected from it)")) set_view(w.yaw, w.pitch);
            ImGui::SameLine(0, 4 * S);
        }
    } else {
        if (chip("wire", "UV lines", g_v.wire, "The helmet's texture layout over the picture")) g_v.wire = !g_v.wire;
        ImGui::SameLine(0, 4 * S);
        if (chip("fit", "Fit", false)) g_v.z2 = 1, g_v.o2[0] = g_v.o2[1] = 0;
        ImGui::SameLine(0, 4 * S);
    }
    ImGui::NewLine();   // (else the next row would take this one's line)
    ImGui::SetCursorScreenPos(ImVec2(x0, y0 + 34 * S));
    const bool ok = g_geo.ok;
    if (chip("arect", "+ Rectangle", false, nullptr, ok)) add_layer(RECT);
    ImGui::SameLine(0, 4 * S);
    if (chip("aell", "+ Circle", false, "An ellipse (a circle until its sides are pulled)", ok)) add_layer(ELLIPSE);
    ImGui::SameLine(0, 4 * S);
    if (chip("aline", "+ Line", false, nullptr, ok)) add_layer(LINE);
    ImGui::SameLine(0, 4 * S);
    if (chip("aimg", "+ Image", false, "A PNG (logo, number, sticker...): transparency is kept. Or drop a PNG on the view.", ok))
        pick_file("Image layer", {{"PNG pictures", "png"}}, [](const std::string& f) { import_image(f); });
    ImGui::SameLine(0, 18 * S);
    if (chip("undo", "Undo", false, "Ctrl+Z", g_hist_at > 0)) undo();
    ImGui::SameLine(0, 4 * S);
    if (chip("redo", "Redo", false, "Ctrl+Y", g_hist_at + 1 < (int)g_hist.size())) redo();
}
}  // namespace

// ---------------------------------------------------------------- the page
void livery_reset() {
    g_design.clear();
    g_pack = -2;
    g_inst.clear();
    g_imgs.clear();
    g_orig = nullptr;
    g_px.clear();
    if (g_tex2d) SDL_DestroyTexture(g_tex2d);
    g_tex2d = nullptr;
    g_tex2d_size = 0;
    if (g_v.tex) SDL_DestroyTexture(g_v.tex);
    const Camera cam = g_v.cam;
    const bool fitted = g_v.fitted, two_d = g_v.two_d;
    g_v = View{};
    g_v.cam = cam, g_v.fitted = fitted, g_v.two_d = two_d;   // (the view stays from pack to pack)
}

bool livery_unsaved() { return g_unsaved && !g_design.empty(); }

void livery_page(float x0, float y0, float x1, float y1) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (g_pack != A.cur) {
        livery_reset();
        g_pack = A.cur;
    }
    // the designs with a livery (the list's marks), every few seconds
    if (SDL_GetTicks() - g_marks_at > 3000 || g_marks_at == 0) {
        g_marks_at = SDL_GetTicks();
        g_with_livery.clear();
        for (const std::string& d : A.helmets)
            if (exists(join(join(join(pack()->path, d), "livery"), "livery.json"))) g_with_livery.push_back(d);
    }
    const float lw = std::clamp((x1 - x0) * 0.15f, 190 * S, 250 * S), rw = std::clamp((x1 - x0) * 0.28f, 360 * S, 450 * S), gap = 18 * S;
    // left: the designs
    {
        ImGui::SetCursorScreenPos(ImVec2(x0, y0));
        ImGui::BeginChild("lleft", ImVec2(lw, y1 - y0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        input_text("##filter", A.filter, lw, "Filter   (Ctrl+F)");
        ImGui::Dummy(ImVec2(0, 4 * S));
        std::vector<ListRow> rows;
        std::vector<std::string> ids;
        const std::string f = lower(A.filter);
        for (const std::string& d : A.helmets) {
            if (!f.empty() && lower(d).find(f) == std::string::npos) continue;
            const bool has = std::find(g_with_livery.begin(), g_with_livery.end(), d) != g_with_livery.end();
            rows.push_back({d, has ? "livery" : "", ""});
            ids.push_back(d);
        }
        if (A.sel[LIVERY].empty() && !A.helmets.empty()) A.sel[LIVERY] = A.helmets[0];
        const int s = (int)(std::find(ids.begin(), ids.end(), A.sel[LIVERY]) - ids.begin());
        ImGui::BeginChild("lrows", ImVec2(lw, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        const int c = list_rows("l", rows, s, false);
        ImGui::EndChild();
        ImGui::EndChild();
        if (c >= 0 && ids[c] != g_design) {
            const std::string to = ids[c];
            if (livery_unsaved()) {
                Dialog d;
                d.title = "Helmet not saved";
                d.text = g_design + ": the layers are kept, but the helmet texture does not have the last edits yet. Save the helmet now?";
                d.buttons = {"Save helmet", "Not now", "Cancel"};
                d.done = [to](int b, const std::string&, bool) {
                    if (b == 2) return;
                    if (b == 0) save_helmet();
                    A.sel[LIVERY] = to;
                };
                dialog(std::move(d));
            } else {
                A.sel[LIVERY] = to;
            }
        }
    }
    if (A.sel[LIVERY] != g_design) load_design(A.sel[LIVERY]);
    const float cx0 = x0 + lw + gap, cx1 = x1 - rw - gap;
    if (g_design.empty()) {
        text(dl, F.black, 20, ImVec2(cx0, y0 + 20 * S), GREY, "NO HELMET DESIGNS IN THIS PACK");
        return;
    }
    // the model and the texel map
    if (!exists(model_file())) {
        if (!g_model_asked) {
            g_model_asked = true;
            make_model();
        }
    } else if (load_helmet() && (!g_geo.ok || g_geo.R != std::min(2048, g_prj.size * 2))) {
        build_geo(std::min(2048, g_prj.size * 2));
        if (!g_v.fitted) fit_camera();
        g_comp_dirty = true;
    }
    // F1CE_CM_LIVERY (tests): "demo" (sample layers in place of the design's), a view (front, left, back, right, top,
    // 2d), "sel=<n>" (the selected layer), "details" / "nodetails", "save", space separated; once the helmet is in
    if (static const char* t = SDL_getenv("F1CE_CM_LIVERY"); t && g_geo.ok) {
        static bool done = false;
        if (!done) {
            done = true;
            const std::string s = std::string(" ") + t + " ";
            auto has = [&](const char* w) { return s.find(std::string(" ") + w + " ") != std::string::npos; };
            if (has("demo")) {
                g_prj.layers.clear();
                g_prj.original = false;
                g_prj.details = true;
                g_prj.base[0] = 20, g_prj.base[1] = 40, g_prj.base[2] = 120;
                set_view(PI / 2, 0);   // stripes and a disc from the left, mirrored
                add_layer(RECT);
                sel().w = 0.5f, sel().h = 0.035f, sel().y = 0.02f, sel().rot = -8, sel().mirror = true;
                memcpy(sel().col, "\xff\xc4\x00", 3);
                add_layer(ELLIPSE);
                sel().x = -0.02f, sel().y = -0.04f, sel().w = sel().h = 0.07f, sel().mirror = true;
                memcpy(sel().col, "\xff\xff\xff", 3);
                add_layer(ELLIPSE);
                sel().x = -0.02f, sel().y = -0.04f, sel().w = sel().h = 0.07f, sel().outline = 0.008f, sel().mirror = true;
                memcpy(sel().col, "\xd3\x2f\x2f", 3);
                set_view(0, 1.5705f);  // a line over the top
                add_layer(LINE);
                sel().w = 0.4f, sel().h = 0.012f, sel().rot = 90, sel().x = 0, sel().y = 0;
                memcpy(sel().col, "\xd3\x2f\x2f", 3);
                g_v.two_d = true;      // a flat rectangle on the visor strip
                add_layer(RECT);
                sel().x = 0.5f, sel().y = 0.86f, sel().w = 0.5f, sel().h = 0.05f, sel().target = 1, sel().radius = 1;
                memcpy(sel().col, "\xff\xff\xff", 3);
                g_v.two_d = false;
                set_view(PI / 2, 0);   // a picture on the side, mirrored
                if (exists(join(design_dir(), "bmw logo.png"))) {
                    import_image(join(design_dir(), "bmw logo.png"));
                    sel().w = sel().h = 0.06f, sel().x = 0.07f, sel().y = 0.08f, sel().mirror = true;
                }
                changed();
                commit();
            }
            const char* views[][2] = {{"front", "0"}, {"left", "1"}, {"back", "2"}, {"right", "3"}, {"top", "4"}};
            const float yaws[] = {0, PI / 2, PI, -PI / 2, 0};
            for (int k = 0; k < 5; k++)
                if (has(views[k][0])) set_view(yaws[k], k == 4 ? 1.5705f : 0);
            if (has("2d")) g_v.two_d = true;
            if (const size_t at = s.find(" sel="); at != std::string::npos) g_sel = std::min((int)g_prj.layers.size() - 1, atoi(s.c_str() + at + 5));
            if (has("nodetails") || has("details")) {
                g_prj.details = has("details");
                changed();
                commit();
            }
            if (has("save")) save_helmet();
        }
    }
    // centre: the toolbar, the view and its hints
    toolbar(cx0, y0);
    const float vy0 = y0 + 70 * S, vy1 = y1 - 24 * S;
    if (g_geo.ok) {
        viewport(cx0, vy0, cx1, vy1);
    } else {
        dl->AddRectFilled(ImVec2(cx0, vy0), ImVec2(cx1, vy1), G(236));
        const std::string t = g_model_making ? "MAKING THE HELMET MODEL FROM THE GAME (ONCE)..." : upper(g_model_error.empty() ? "Loading the helmet..." : g_model_error);
        if (g_model_making) spinner(dl, ImVec2((cx0 + cx1) / 2, (vy0 + vy1) / 2 - 40 * S), 18 * S, RED);
        text(dl, F.black, 15, ImVec2(cx0 + 24 * S, (vy0 + vy1) / 2), GREY, t, cx1 - cx0 - 48 * S);
        if (!g_model_making && !g_model_error.empty()) {
            ImGui::SetCursorScreenPos(ImVec2(cx0 + 24 * S, (vy0 + vy1) / 2 + 50 * S));
            if (button("mkmodel", "Make the helmet model", Btn::PRIMARY)) make_model();
        }
    }
    {
        const char* hint = g_v.two_d ? "DRAG A LAYER: MOVE   ·   HANDLES: SIZE / TURN (SHIFT: KEEP SHAPE, 15°)   ·   DRAG: PAN   ·   WHEEL: ZOOM   ·   CLICK: SELECT"
                                     : "DRAG: TURN   ·   RIGHT DRAG: PAN   ·   WHEEL: ZOOM   ·   CLICK: SELECT   ·   DRAG A LAYER / HANDLES: MOVE, SIZE, TURN (SHIFT)";
        dl->PushClipRect(ImVec2(cx0, vy1), ImVec2(cx1, y1), true);
        text(dl, F.xbold, 11, ImVec2(cx0, vy1 + 6 * S), GREY, hint);
        dl->PopClipRect();
    }
    // right: save, layers, the selected layer, the base
    ImGui::SetCursorScreenPos(ImVec2(cx1 + gap, y0));
    ImGui::BeginChild("lside", ImVec2(rw, y1 - y0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    const float w = ImGui::GetContentRegionAvail().x;
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        text(dl, F.black, 26, p, INK, upper(g_design));
        text(dl, F.xbold, 12, ImVec2(p.x, p.y + 32 * S), g_unsaved ? RED : GREY,
             g_unsaved ? "EDITED: SAVE HELMET TO SEE IT IN GAME" : "THE HELMET HAS THESE LAYERS");
        ImGui::Dummy(ImVec2(w, 52 * S));
    }
    const bool can = g_geo.ok && !A.task;
    const float bw = (w - 2 * 6 * S) / 3;
    if (button("lsave", "Save helmet", Btn::PRIMARY, bw, nullptr, can, "Writes the texture into Colour.png and builds the pack (the game reads the built file)."))
        save_helmet();
    ImGui::SameLine(0, 6 * S);
    if (button("lexport", "Export PNG", Btn::LIGHT, bw, nullptr, g_geo.ok, "The texture as a PNG anywhere (for Photoshop, Substance...)."))
        save_file("Export the helmet texture", g_design + "_Colour.png", {{"PNG pictures", "png"}}, [](const std::string& f) { export_png(f); });
    ImGui::SameLine(0, 6 * S);
    if (button("lorig", "Original", Btn::LIGHT, bw, nullptr, exists(original_file()) && !A.task,
               "Puts the design's original picture back into Colour.png (the layers stay) and builds."))
        confirm("Original helmet", "Put " + g_design + "'s original picture back into Colour.png and build? The layers stay in the editor.", "Put back", [] {
            std::string err;
            if (!copy_file(original_file(), colour_file(), &err)) return message("Original helmet", err);
            images::forget(colour_file());
            g_unsaved = true;
            log(pack()->name + "/" + g_design + "/Colour.png: the original picture again");
            if (exists(join(pack()->path, "template.json"))) run_task({"build", pack()->path});
        });
    ImGui::Dummy(ImVec2(0, 6 * S));
    group_title("Layers", "Top first, as in Photoshop / Substance: each layer covers those under it. Click to select, double click to rename, "
                          "the eye shows / hides. Projected layers are laid on the helmet from the side they were placed from; flat ones "
                          "on the texture itself.");
    layer_rows(w);
    const float b4 = (w - 3 * 6 * S) / 4;
    if (button("lup", "Up", Btn::LIGHT, b4, nullptr, has_sel() && g_sel + 1 < (int)g_prj.layers.size(), "Over the layer above it")) move_layer(1);
    ImGui::SameLine(0, 6 * S);
    if (button("ldown", "Down", Btn::LIGHT, b4, nullptr, has_sel() && g_sel > 0, "Under the layer below it")) move_layer(-1);
    ImGui::SameLine(0, 6 * S);
    if (button("ldup", "Copy", Btn::LIGHT, b4, nullptr, has_sel(), "Duplicate (Ctrl+D)")) duplicate_layer();
    ImGui::SameLine(0, 6 * S);
    if (button("ldel", "Delete", Btn::LIGHT, b4, nullptr, has_sel(), "Delete (Del)")) delete_layer();
    ImGui::Dummy(ImVec2(0, 6 * S));
    g_active_now.clear();
    selected_box(w);
    g_active_field = g_active_now;
    ImGui::Dummy(ImVec2(0, 6 * S));
    base_box(w);
    ImGui::Dummy(ImVec2(0, 20 * S));
    ImGui::EndChild();
}
}  // namespace cm
