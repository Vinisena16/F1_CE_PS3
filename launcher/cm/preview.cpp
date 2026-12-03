// The driver preview editor: a driver's pre-race photo (512 x 512) and driver select picture (512 x 256) made of PNG
// layers, bottom first. The game shows these PNGs as they are (one texture each), so Save merges the layers into
// DRIVERS/<id>/ui/<kind>.png. The layer files and their places are kept in DRIVERS/<id>/ui/preview/<kind>.json (the
// build ignores that folder; the same files as the Python Content Manager's editor), so a picture can be edited again.
// The pre-race background is the game's backdrop in the team colour until another file is chosen: the backdrop is
// made once from the game's photos (cm_backend.py "backdrop", content_manager_backdrop.png in the launcher folder).
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

#include "backend.h"
#include "cm.h"
#include "fs.h"
#include "images.h"

namespace cm {
namespace {
struct Kind { const char* id; const char* title; int w, h; std::vector<std::pair<const char*, const char*>> layers; };
const Kind KINDS[2] = {{"PreRace", "Pre-race photo", 512, 512, {{"background", "Background"}, {"driver", "Driver"}, {"car", "Car"}}},
                       {"DriverSelect", "Driver select picture", 512, 256, {{"flag", "National flag"}, {"driver", "Driver"}}}};
const char* BACKDROP_CACHE = "content_manager_backdrop";

int g_kind = 0;
std::string g_driver;          // the driver shown (layers loaded for it)
int g_loaded_kind = -1;
Json g_layers = Json::object(); // name -> {file, x, y, scale, visible, auto, placed}
std::string g_sel = "driver";
std::string g_flag_nat;         // the nationality the flag layer was found for

// the backdrop: S, U, alpha planes, the original photos' colours by driver id
struct Backdrop { bool ready = false, making = false; std::string note; std::vector<unsigned char> s, u, a; Json colours; };
Backdrop g_bd;

// textures of the layers' pictures (by file and change time, or by backdrop colour)
struct Src { std::shared_ptr<const Pixels> px; SDL_Texture* tex = nullptr; };
std::map<std::string, Src> g_src;
std::vector<std::string> g_ids;   // drivers with menu pictures
Uint64 g_ids_at = 0;
int g_ids_pack = -2;

// the view: zoom and the picture's corner
float g_z = 1;
ImVec2 g_o;
bool g_dragging = false;
ImVec2 g_drag0;
float g_lx0 = 0, g_ly0 = 0;

const Kind& kind() { return KINDS[g_kind]; }
std::string ui_dir() { return pack_path("DRIVERS/" + g_driver + "/ui"); }
std::string project_path() { return join(ui_dir(), std::string("preview/") + kind().id + ".json"); }
Json* driver_row() { return find_row("drivers", g_driver); }

double num(const Json& l, const char* k, double def) {
    const Json* v = l.get(k);
    return v && v->is_num() ? v->num() : def;
}
bool flag(const Json& l, const char* k) {
    const Json* v = l.get(k);
    return v && v->type == Json::BOOL && v->b;
}
std::string file_of(const Json& l) { return l.str("file"); }

void save_project() {
    if (g_driver.empty()) return;
    Json p = Json::object();
    p["layers"] = g_layers;
    write_file(project_path(), dump(p, 1, true));
}

std::string flag_file() {
    const Json* d = driver_row();
    const std::string nat = d ? d->str("nationality") : std::string();
    const std::string rel = "COUNTRIES/" + nat + "/DriverSelect.png";
    return !nat.empty() && exists(pack_path(rel)) ? rel : std::string();
}

void load_backdrop();

void load_layers() {
    g_layers = Json::object();
    g_loaded_kind = g_kind;
    if (g_driver.empty()) return;
    Json saved;
    std::string text;
    if (read_file(project_path(), text)) {
        Json p;
        if (parse(text, p) && p.get("layers")) saved = *p.get("layers");
    }
    for (const auto& [name, title] : kind().layers) {
        Json l = Json::object();
        l["file"] = Json();
        l["x"] = Json::number(0);
        l["y"] = Json::number(0);
        l["scale"] = Json::number(1);
        l["visible"] = Json::boolean(true);
        if (const Json* s = saved.get(name))
            for (const auto& [k, v] : s->o) l[k] = v;
        const bool autos = (std::string(name) == "flag" || std::string(name) == "background") && (flag(l, "auto") || file_of(l).empty());
        l["auto"] = Json::boolean(autos);
        g_layers[name] = l;
    }
    if (Json* f = g_layers.get("flag"); f && flag(*f, "auto")) {   // follows the nationality
        const std::string ff = flag_file();
        (*f)["file"] = ff.empty() ? Json() : Json::string(ff);
        const Json* d = driver_row();
        g_flag_nat = d ? d->str("nationality") : "";
    }
    if (Json* b = g_layers.get("background"); b && flag(*b, "auto")) load_backdrop();
    if (!g_layers.get(g_sel)) g_sel = kind().layers.back().first;
}

// ---------------------------------------------------------------- the team colour backdrop
const Json* team_of() {
    if (const Json* ts = A.season.ents.get("teams"))
        for (const Json& t : ts->a)
            if (t.str("driver1") == g_driver || t.str("driver2") == g_driver) return &t;
    return nullptr;
}
std::string colour_path(const Json& team) { return pack_path("CARS/" + team.str("id") + "/ui/preview/backdrop.json"); }
bool parse_colour(const std::string& t0, int c[3]) {
    std::string t = t0;
    if (!t.empty() && t[0] == '#') t.erase(0, 1);
    if (t.size() != 6) return false;
    for (int k = 0; k < 3; k++) c[k] = (int)strtol(t.substr(k * 2, 2).c_str(), nullptr, 16);
    return true;
}
std::string hex_colour(const int c[3]) {
    char b[16];
    snprintf(b, sizeof(b), "#%02x%02x%02x", c[0], c[1], c[2]);
    return b;
}
// the team's colour from the pack (changed), else the colour of its original photos
bool team_colour(const Json& team, int c[3]) {
    std::string text;
    if (read_file(colour_path(team), text)) {
        Json j;
        if (parse(text, j) && parse_colour(j.str("colour"), c)) return true;
    }
    std::vector<std::string> who;
    if (const Json* o = A.season.orig_teams.get(team.str("id"))) who = {o->str("driver1"), o->str("driver2")};
    else who = {team.str("driver1"), team.str("driver2")};
    who.push_back(g_driver);
    for (const std::string& d : who)
        if (const Json* v = g_bd.colours.get(lower(d)); v && v->type == Json::ARR && v->a.size() >= 3) {
            for (int k = 0; k < 3; k++) c[k] = (int)v->a[k].num();
            return false;
        }
    c[0] = c[1] = c[2] = 255;
    return false;
}

void read_backdrop_cache() {
    const std::string base = join(A.launcher_dir, BACKDROP_CACHE);
    std::string text;
    auto px = images::pixels(base + ".png");
    if (!px || px->w != 512 || px->h != 512 || !read_file(base + ".json", text)) return;
    Json cols;
    if (!parse(text, cols)) return;
    g_bd.s.resize(512 * 512);
    g_bd.u.resize(512 * 512);
    g_bd.a.resize(512 * 512);
    for (size_t i = 0; i < 512 * 512; i++) {
        g_bd.s[i] = px->px[i * 4];
        g_bd.u[i] = px->px[i * 4 + 1];
        g_bd.a[i] = px->px[i * 4 + 3];
    }
    g_bd.colours = std::move(cols);
    g_bd.ready = true;
    g_bd.note.clear();
}

void load_backdrop() {
    if (g_bd.ready || g_bd.making) return;
    read_backdrop_cache();
    if (g_bd.ready) return;
    if (usrdir().empty()) {
        g_bd.note = "The game's backdrop needs the game folder (Folders, top right)";
        return;
    }
    g_bd.making = true;
    g_bd.note = "Making the team colour backdrop from the game's pre-race photos (once, ~15 s)...";
    Json req = Json::object();
    req["cmd"] = Json::string("backdrop");
    req["game"] = Json::string(A.game_dir);
    req["base"] = Json::string(join(A.launcher_dir, BACKDROP_CACHE));
    backend::request(req, [](const Reply& r) {
        g_bd.making = false;
        for (const std::string& l : r.log) log(l);
        if (!r.ok) {
            g_bd.note = "The game's backdrop could not be made: " + r.error;
            return;
        }
        read_backdrop_cache();
        log(std::string("pre-race backdrop made from the game's photos (") + BACKDROP_CACHE + ".png in the launcher folder)");
    });
}

std::shared_ptr<const Pixels> backdrop_px(const int c[3]) {
    auto p = std::make_shared<Pixels>();
    p->w = p->h = 512;
    p->px.resize(512 * 512 * 4);
    for (size_t i = 0; i < 512 * 512; i++) {
        for (int k = 0; k < 3; k++) p->px[i * 4 + k] = (unsigned char)std::max(0, g_bd.s[i] - g_bd.u[i] * (255 - c[k]) / 255);
        p->px[i * 4 + 3] = g_bd.a[i];
    }
    return p;
}

// a layer's picture (nullptr: nothing to draw)
const Src* src_of(const std::string& name) {
    const Json* l = g_layers.get(name);
    if (!l || !flag(*l, "visible")) return nullptr;
    std::string key;
    std::shared_ptr<const Pixels> px;
    if (name == "background" && flag(*l, "auto")) {
        if (!g_bd.ready) return nullptr;
        int c[3] = {255, 255, 255};
        if (const Json* t = team_of()) team_colour(*t, c);
        key = "backdrop:" + hex_colour(c);
        if (!g_src.count(key)) px = backdrop_px(c);
    } else {
        const std::string f = file_of(*l);
        if (f.empty()) return nullptr;
        const std::string path = pack_path(f);
        key = path + "@" + std::to_string(mtime(path));
        if (!g_src.count(key)) {
            std::string err;
            px = images::pixels(path, &err);
            if (!px) {
                g_src[key] = {};
                log(f + ": " + err);
            }
        }
    }
    auto it = g_src.find(key);
    if (it == g_src.end()) {
        Src s{px, images::texture(*px)};
        it = g_src.emplace(key, s).first;
    }
    return it->second.px ? &it->second : nullptr;
}

// ---------------------------------------------------------------- merging (as the Python editor: bilinear,
// premultiplied alpha, from the mip level nearest above the layer's size)
std::vector<Pixels> mips(const Pixels& p) {
    std::vector<Pixels> v{p};
    while (v.back().w > 1 || v.back().h > 1) {
        const Pixels& s = v.back();
        Pixels o;
        o.w = std::max(1, s.w / 2);
        o.h = std::max(1, s.h / 2);
        o.px.resize((size_t)o.w * o.h * 4);
        for (int y = 0; y < o.h; y++) {
            const int y0 = std::min(s.h - 1, 2 * y), y1 = std::min(s.h - 1, 2 * y + 1);
            for (int x = 0; x < o.w; x++) {
                const int x0 = 2 * x, x1 = s.w == 1 ? x0 : 2 * x + 1;
                for (int k = 0; k < 4; k++)
                    o.px[((size_t)y * o.w + x) * 4 + k] = (unsigned char)((s.px[((size_t)y0 * s.w + x0) * 4 + k] + s.px[((size_t)y0 * s.w + x1) * 4 + k] +
                                                                           s.px[((size_t)y1 * s.w + x0) * 4 + k] + s.px[((size_t)y1 * s.w + x1) * 4 + k] + 2) >> 2);
            }
        }
        v.push_back(std::move(o));
    }
    return v;
}

void blend_layer(std::vector<unsigned char>& dst, int W, int H, const Pixels& src0, double lx, double ly, double scale0) {
    if (scale0 <= 0) return;
    const int x0 = std::max(0, (int)std::floor(lx)), y0 = std::max(0, (int)std::floor(ly));
    const int x1 = std::min(W, (int)std::ceil(lx + src0.w * scale0)), y1 = std::min(H, (int)std::ceil(ly + src0.h * scale0));
    if (x1 <= x0 || y1 <= y0) return;
    double scale = scale0;
    std::vector<Pixels> levels;
    const Pixels* sp = &src0;
    if (scale < 1) {
        levels = mips(src0);
        const int lv = std::min((int)levels.size() - 1, (int)(std::log2(1 / scale) + 1e-9));
        sp = &levels[lv];
        scale *= (double)src0.w / sp->w;
    }
    const Pixels& s = *sp;
    struct Tap { int a, b, w; };
    auto taps = [&](int o, int n, int size, double at) {
        std::vector<Tap> out;
        for (int u = o; u < o + n; u++) {
            const double f = std::min(size - 1.0, std::max(0.0, (u + 0.5 - at) / scale - 0.5));
            const int i = (int)f;
            out.push_back({i, std::min(size - 1, i + 1), (int)((f - i) * 256)});
        }
        return out;
    };
    const auto cols = taps(x0, x1 - x0, s.w, lx), rows = taps(y0, y1 - y0, s.h, ly);
    const unsigned char* px = s.px.data();
    for (int v = y0; v < y1; v++) {
        const Tap& ty = rows[v - y0];
        const size_t ra = (size_t)ty.a * s.w * 4, rb = (size_t)ty.b * s.w * 4;
        for (int u = x0; u < x1; u++) {
            const Tap& tx = cols[u - x0];
            const size_t p00 = ra + tx.a * 4, p01 = ra + tx.b * 4, p10 = rb + tx.a * 4, p11 = rb + tx.b * 4;
            const int64_t w00 = (int64_t)(256 - tx.w) * (256 - ty.w) * px[p00 + 3], w01 = (int64_t)tx.w * (256 - ty.w) * px[p01 + 3];
            const int64_t w10 = (int64_t)(256 - tx.w) * ty.w * px[p10 + 3], w11 = (int64_t)tx.w * ty.w * px[p11 + 3];
            const int64_t tw = w00 + w01 + w10 + w11;
            if (!tw) continue;
            const int a = (int)(tw >> 16);
            int c[3];
            for (int k = 0; k < 3; k++) c[k] = (int)((w00 * px[p00 + k] + w01 * px[p01 + k] + w10 * px[p10 + k] + w11 * px[p11 + k]) / tw);
            unsigned char* d = &dst[((size_t)v * W + u) * 4];
            if (a >= 255 || !d[3]) {
                d[0] = (unsigned char)c[0], d[1] = (unsigned char)c[1], d[2] = (unsigned char)c[2], d[3] = (unsigned char)std::min(255, a);
                continue;
            }
            const int da = d[3], inv = 255 - a, oa = a * 255 + da * inv;
            for (int k = 0; k < 3; k++) d[k] = (unsigned char)((c[k] * a * 255 + d[k] * da * inv) / oa);
            d[3] = (unsigned char)(oa / 255);
        }
    }
}

bool write_merged(const std::string& path) {
    const int W = kind().w, H = kind().h;
    std::vector<unsigned char> out((size_t)W * H * 4, 0);
    for (const auto& [name, title] : kind().layers)
        if (const Src* s = src_of(name)) {
            const Json& l = *g_layers.get(name);
            blend_layer(out, W, H, *s->px, num(l, "x", 0), num(l, "y", 0), num(l, "scale", 1));
        }
    SDL_Surface* surf = SDL_CreateSurfaceFrom(W, H, SDL_PIXELFORMAT_RGBA32, out.data(), W * 4);
    if (!surf) return false;
    std::error_code ec;
    fs::create_directories(P(parent(path)), ec);
    const bool ok = SDL_SavePNG(surf, path.c_str());
    SDL_DestroySurface(surf);
    images::forget(path);
    return ok;
}

// ---------------------------------------------------------------- editing the layers
Json& selected() { return *g_layers.get(g_sel); }
void changed() { save_project(); }

void choose(const std::string& name, const std::string& src) {
    std::string err;
    auto px = images::pixels(src, &err);
    if (!px) {
        message("Layer", file_name(src) + ": " + err + "\n\nSave it again as an 8-bit RGBA PNG.");
        return;
    }
    const std::string dst = join(ui_dir(), std::string("preview/") + kind().id + "_" + name + ".png");
    if (lower(U(fs::weakly_canonical(P(src)))) != lower(U(fs::weakly_canonical(P(dst)))) && !copy_file(src, dst, &err)) {
        message("Layer", err);
        return;
    }
    images::forget(dst);
    Json& l = g_layers[name];
    l["file"] = Json::string(pack_rel(dst));
    l["auto"] = Json::boolean(false);
    l["visible"] = Json::boolean(true);
    if (!flag(l, "placed")) {   // a new layer: fitted to the picture's height, at the right edge
        const double pw = kind().w, ph = kind().h;
        const double sc = name != "background" ? ph / px->h : std::max(pw / px->w, ph / px->h);
        l["scale"] = Json::number(sc);
        l["x"] = Json::number(name == "background" ? 0.0 : pw - px->w * sc);
        l["y"] = Json::number(0);
        l["placed"] = Json::boolean(true);
    }
    g_sel = name;
    changed();
}

void clear_layer(const std::string& name) {
    Json& l = g_layers[name];
    const bool autos = name == "flag" || name == "background";
    l["file"] = Json();
    l["auto"] = Json::boolean(autos);
    l["placed"] = Json::boolean(false);
    l["x"] = Json::number(0);
    l["y"] = Json::number(0);
    l["scale"] = Json::number(1);
    if (name == "flag") {
        const std::string f = flag_file();
        l["file"] = f.empty() ? Json() : Json::string(f);
    } else if (autos) {
        load_backdrop();
    }
    changed();
}

void fit(char how) {
    const Src* s = src_of(g_sel);
    if (!s) return;
    Json& l = selected();
    const double pw = kind().w, ph = kind().h;
    double sc = num(l, "scale", 1);
    if (how == 'h') sc = ph / s->px->h;
    else if (how == 'w') sc = pw / s->px->w;
    else if (how == '1') sc = 1;
    l["scale"] = Json::number(sc);
    l["x"] = Json::number((pw - s->px->w * sc) / 2);
    l["y"] = Json::number(how != 'h' ? (ph - s->px->h * sc) / 2 : 0.0);
    l["placed"] = Json::boolean(true);
    changed();
}

void set_team_colour(const int* c) {
    const Json* team = team_of();
    if (!team) return;
    const std::string p = colour_path(*team);
    if (c) {
        Json j = Json::object();
        j["colour"] = Json::string(hex_colour(c));
        write_file(p, dump(j, -1));
    } else {
        remove_file(p);
    }
    log(team_name(*team) + ": pre-race backdrop colour " + (c ? hex_colour(c) : std::string("back to the original")) +
        " (Save the team's pictures, then Build)");
}

// ---------------------------------------------------------------- drawing
void canvas(float x0, float y0, float x1, float y1) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(150, 150, 150, 255));
    const float pw = (float)kind().w, ph = (float)kind().h;
    g_z = std::min({2.0f, (x1 - x0 - 24 * S) / pw, (y1 - y0 - 24 * S) / ph});
    if (g_z <= 0) return;
    g_o = ImVec2(std::round(x0 + (x1 - x0 - pw * g_z) / 2), std::round(y0 + (y1 - y0 - ph * g_z) / 2));
    const ImVec2 a = g_o, b(g_o.x + pw * g_z, g_o.y + ph * g_z);
    checker(dl, a, b, std::max(4.0f, 16 * g_z));
    dl->PushClipRect(a, b, true);
    for (const auto& [name, title] : kind().layers) {
        const Src* s = src_of(name);
        if (!s || !s->tex) continue;
        const Json& l = *g_layers.get(name);
        const float sc = (float)num(l, "scale", 1) * g_z;
        const ImVec2 p(g_o.x + (float)num(l, "x", 0) * g_z, g_o.y + (float)num(l, "y", 0) * g_z);
        dl->AddImage(tex(s->tex), p, ImVec2(p.x + s->px->w * sc, p.y + s->px->h * sc));
        if (name == g_sel && ImGui::IsMouseHoveringRect(ImVec2(x0, y0), ImVec2(x1, y1)))
            dl->AddRect(p, ImVec2(p.x + s->px->w * sc, p.y + s->px->h * sc), IM_COL32(211, 47, 47, 160), 0, 0, 1.5f * S);
    }
    dl->PopClipRect();
    dl->AddRect(ImVec2(a.x - 1, a.y - 1), ImVec2(b.x + 1, b.y + 1), IM_COL32(40, 40, 40, 255));
    // drag: move the selected layer; wheel: resize it around the mouse
    ImGui::SetCursorScreenPos(ImVec2(x0, y0));
    ImGui::InvisibleButton("canvas", ImVec2(x1 - x0, y1 - y0));
    const bool has = src_of(g_sel) != nullptr;
    const ImGuiIO& io = ImGui::GetIO();
    if (has && ImGui::IsItemActivated()) {
        g_dragging = true;
        g_drag0 = io.MousePos;
        g_lx0 = (float)num(selected(), "x", 0);
        g_ly0 = (float)num(selected(), "y", 0);
    }
    if (g_dragging && ImGui::IsItemActive()) {
        Json& l = selected();
        l["x"] = Json::number(std::round(g_lx0 + (io.MousePos.x - g_drag0.x) / g_z));
        l["y"] = Json::number(std::round(g_ly0 + (io.MousePos.y - g_drag0.y) / g_z));
        l["placed"] = Json::boolean(true);
    }
    if (g_dragging && ImGui::IsItemDeactivated()) {
        g_dragging = false;
        changed();
    }
    if (has && ImGui::IsItemHovered() && io.MouseWheel != 0) {
        Json& l = selected();
        const double k = io.MouseWheel > 0 ? 1.04 : 1 / 1.04;
        const double px = (io.MousePos.x - g_o.x) / g_z, py = (io.MousePos.y - g_o.y) / g_z;
        l["x"] = Json::number(px - (px - num(l, "x", 0)) * k);
        l["y"] = Json::number(py - (py - num(l, "y", 0)) * k);
        l["scale"] = Json::number(num(l, "scale", 1) * k);
        l["placed"] = Json::boolean(true);
        changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(has ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_Arrow);
    drop_target(ImVec2(x0, y0), ImVec2(x1, y1), [](const std::string& f) { choose(g_sel, f); });
    if (drop_hover(ImVec2(x0, y0), ImVec2(x1, y1))) {
        dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), RED, 0, 0, 4 * S);
        const std::string t = "DROP: " + upper(g_sel) + " LAYER";
        text(dl, F.black, 18, ImVec2((x0 + x1 - text_w(F.black, 18, t)) / 2, y1 - 40 * S), WHITE, t);
    }
    const char* hint = "DRAG: MOVE THE LAYER   ·   WHEEL: RESIZE   ·   DROP A PNG: THE SELECTED LAYER";
    text(dl, F.xbold, 11, ImVec2(x0 + 10 * S, y0 + 8 * S), IM_COL32(255, 255, 255, 200), hint);
}

void layer_rows(float w) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& layers = kind().layers;
    for (int i = (int)layers.size() - 1; i >= 0; i--) {   // top first
        const std::string name = layers[i].first;
        Json& l = g_layers[name];
        ImGui::PushID(name.c_str());
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const bool on = name == g_sel;
        // the row: a click selects it
        std::string info;
        const std::string f = file_of(l);
        if (name == "flag" && flag(l, "auto")) {
            const Json* d = driver_row();
            const std::string nat = d ? d->str("nationality") : "";
            info = f.empty() ? "(no driver select flag for " + (nat.empty() ? std::string("no nationality") : nat) + ")" : "the game's flag of " + nat;
        } else if (name == "background" && flag(l, "auto")) {
            const Json* team = team_of();
            if (!g_bd.ready) info = g_bd.note.empty() ? "The game's backdrop: loading..." : g_bd.note;
            else if (!team) info = "The game's backdrop (this driver has no team: white)";
            else info = "The game's backdrop in the team colour";
        } else {
            info = f.empty() ? "(none)" : file_name(f);
        }
        const float rh = 58 * S;
        ImGui::SetNextItemAllowOverlap();   // else the row keeps the mouse and the Shown / Choose / Clear buttons over it never get it
        ImGui::InvisibleButton("row", ImVec2(w, rh));
        if (ImGui::IsItemClicked()) g_sel = name;
        const bool hv = ImGui::IsItemHovered();
        if (on) {
            carbon(dl, p, ImVec2(p.x + w, p.y + rh), 1);
            dl->AddRectFilled(p, ImVec2(p.x + 5 * S, p.y + rh), RED);
        } else {
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rh), hv ? G(226) : LIGHT);
        }
        text(dl, F.xbold, 15.5f, ImVec2(p.x + 16 * S, p.y + 7 * S), on ? WHITE : INK, upper(layers[i].second));
        dl->PushClipRect(p, ImVec2(p.x + w - 8 * S, p.y + rh), true);
        text(dl, F.medium, 12.5f, ImVec2(p.x + 16 * S, p.y + 30 * S), on ? IM_COL32(190, 190, 190, 255) : HELP, info);
        dl->PopClipRect();
        drop_target(p, ImVec2(p.x + w, p.y + rh), [name](const std::string& src) { choose(name, src); });
        if (drop_hover(p, ImVec2(p.x + w, p.y + rh))) dl->AddRect(p, ImVec2(p.x + w, p.y + rh), RED, 0, 0, 3 * S);
        // show / choose / clear, at the right of the row
        const float bw = 64 * S, by = p.y + 6 * S;
        float bx = p.x + w - 3 * (bw + 4 * S) - 4 * S;
        auto small = [&](const char* id, const char* label, bool active) {
            ImGui::SetCursorScreenPos(ImVec2(bx, by));
            const bool c = ImGui::InvisibleButton(id, ImVec2(bw, 20 * S));
            const bool h = ImGui::IsItemHovered();
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + 20 * S), h ? RED : active ? IM_COL32(60, 60, 60, 255) : G(200));
            text(dl, F.xbold, 10.5f, ImVec2(bx + (bw - text_w(F.xbold, 10.5f, label)) / 2, by + 3 * S), active || h ? WHITE : INK, label);
            bx += bw + 4 * S;
            return c;
        };
        const bool vis = flag(l, "visible");
        if (small("vis", vis ? "SHOWN" : "HIDDEN", vis)) {
            l["visible"] = Json::boolean(!vis);
            changed();
        }
        if (small("choose", "CHOOSE", false))
            pick_file("Layer picture", {{"PNG pictures", "png"}}, [name](const std::string& src) {
                if (!src.empty()) choose(name, src);
            });
        if (small("clear", "CLEAR", false)) clear_layer(name);
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh + 4 * S));
        // the backdrop's colour: a swatch and its picker
        if (name == "background" && flag(l, "auto") && g_bd.ready) {
            if (const Json* team = team_of()) {
                int c[3];
                const bool custom = team_colour(*team, c);
                const ImVec2 q = ImGui::GetCursorScreenPos();
                dl->AddRectFilled(q, ImVec2(q.x + 32 * S, q.y + 30 * S), IM_COL32(c[0], c[1], c[2], 255));
                dl->AddRect(q, ImVec2(q.x + 32 * S, q.y + 30 * S), IM_COL32(60, 60, 60, 255));
                ImGui::SetCursorScreenPos(ImVec2(q.x + 40 * S, q.y - 1 * S));
                static float col[3];
                if (button("colour", "Team colour", Btn::DARK, 0, nullptr, true,
                           "The pre-race backdrop colour of the team (its drivers share it: Save each picture).")) {
                    for (int k = 0; k < 3; k++) col[k] = c[k] / 255.0f;
                    ImGui::OpenPopup("picker");
                }
                ImGui::SameLine(0, 6 * S);
                if (button("orig", "Original", Btn::LIGHT, 0, nullptr, custom)) set_team_colour(nullptr);
                ImGui::SetNextWindowSize(ImVec2(300 * S, 0));
                if (ImGui::BeginPopup("picker")) {
                    ImGui::SetNextItemWidth(280 * S);
                    if (ImGui::ColorPicker3("##pick", col, ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_DisplayHex)) {
                        const int nc[3] = {(int)std::lround(col[0] * 255), (int)std::lround(col[1] * 255), (int)std::lround(col[2] * 255)};
                        set_team_colour(nc);
                    }
                    ImGui::EndPopup();
                }
                ImGui::SetCursorScreenPos(ImVec2(q.x, q.y + 38 * S));
            }
        }
        ImGui::PopID();
    }
}

void selected_box(float w) {
    group_title("Selected layer");
    Json* lp = g_layers.get(g_sel);
    if (!lp) return;
    Json& l = *lp;
    Grid g = grid_begin(3, 70, 58);
    static std::string bx, by, bs;
    static std::string shown_key;
    char t[64];
    const std::string key = g_driver + g_sel + std::to_string(g_kind);
    auto fmtv = [&](double v) {
        snprintf(t, sizeof(t), "%.6g", v);   // %.4g turned 12345 into 1.234e+04
        return std::string(t);
    };
    // the fields follow the layer unless one is being typed in
    if (!ImGui::IsAnyItemActive() || key != shown_key) {
        bx = fmtv(num(l, "x", 0));
        by = fmtv(num(l, "y", 0));
        bs = fmtv(num(l, "scale", 1) * 100);
        shown_key = key;
    }
    auto edit = [&](const char* id, const char* label, std::string& b, const char* k, double mul) {
        grid_cell(g);
        // parsed after the field took this frame's typing (parsing before it applied the text one key late)
        auto parse_num = [&](double& v) {
            char* end = nullptr;
            v = strtod(b.c_str(), &end);
            return end && *end == 0 && !b.empty() && (mul == 1 || v > 0);
        };
        double v;
        const bool ok_before = parse_num(v);
        if (field_text(id, label, b, !ok_before) && parse_num(v)) {
            l[k] = Json::number(v / mul);
            l["placed"] = Json::boolean(true);
            changed();
        }
    };
    edit("##lx", "X (pixels)", bx, "x", 1);
    edit("##ly", "Y (pixels)", by, "y", 1);
    edit("##ls", "Size (%)", bs, "scale", 100);
    grid_end(g);
    const bool has = src_of(g_sel) != nullptr;
    const float bw = (w - 3 * 6 * S) / 4;
    if (button("fh", "Fit height", Btn::LIGHT, bw, nullptr, has)) fit('h');
    ImGui::SameLine(0, 6 * S);
    if (button("fw", "Fit width", Btn::LIGHT, bw, nullptr, has)) fit('w');
    ImGui::SameLine(0, 6 * S);
    if (button("fc", "Centre", Btn::LIGHT, bw, nullptr, has)) fit('c');
    ImGui::SameLine(0, 6 * S);
    if (button("f1", "100%", Btn::LIGHT, bw, nullptr, has)) fit('1');
}
}  // namespace

void preview_reset() {
    for (auto& [k, s] : g_src)
        if (s.tex) SDL_DestroyTexture(s.tex);
    g_src.clear();
    g_driver.clear();
    g_loaded_kind = -1;
    g_ids_pack = -2;
}

void preview_page(float x0, float y0, float x1, float y1) {
    // the drivers with menu pictures (looked up again every few seconds)
    if (g_ids_pack != A.cur || SDL_GetTicks() - g_ids_at > 3000) {
        g_ids.clear();
        if (const Json* ds = A.season.ents.get("drivers"))
            for (const Json& d : ds->a)
                if (is_dir(pack_path("DRIVERS/" + d.str("id") + "/ui"))) g_ids.push_back(d.str("id"));
        g_ids_pack = A.cur;
        g_ids_at = SDL_GetTicks();
    }
    const float lw = std::clamp((x1 - x0) * 0.2f, 220 * S, 300 * S), gap = 22 * S;
    // left: the drivers
    {
        ImGui::SetCursorScreenPos(ImVec2(x0, y0));
        ImGui::BeginChild("pleft", ImVec2(lw, y1 - y0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        input_text("##filter", A.filter, lw, "Filter   (Ctrl+F)");
        ImGui::Dummy(ImVec2(0, 4 * S));
        std::vector<ListRow> rows;
        std::vector<std::string> ids;
        const std::string f = lower(A.filter);
        for (const std::string& id : g_ids) {
            const Json* d = find_row("drivers", id);
            const std::string n = d ? d->str("display_name", id) : id;
            if (!f.empty() && lower(n + " " + id).find(f) == std::string::npos) continue;
            rows.push_back({n.empty() ? id : n, id});
            ids.push_back(id);
        }
        if (A.sel[PREVIEW].empty() && !g_ids.empty()) A.sel[PREVIEW] = g_ids[0];
        const int sel = (int)(std::find(ids.begin(), ids.end(), A.sel[PREVIEW]) - ids.begin());
        ImGui::BeginChild("prows", ImVec2(lw, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        const int c = list_rows("p", rows, sel, false);
        ImGui::EndChild();
        if (c >= 0) A.sel[PREVIEW] = ids[c];
        ImGui::EndChild();
    }
    // a nationality changed in the Drivers tab: its flag
    if (g_driver != A.sel[PREVIEW] || g_loaded_kind != g_kind) {
        g_driver = A.sel[PREVIEW];
        load_layers();
    } else if (Json* fl = g_layers.get("flag"); fl && flag(*fl, "auto")) {
        const Json* d = driver_row();
        if (d && d->str("nationality") != g_flag_nat) {
            const std::string ff = flag_file();
            (*fl)["file"] = ff.empty() ? Json() : Json::string(ff);
            g_flag_nat = d->str("nationality");
        }
    }
    const float cx0 = x0 + lw + gap;
    if (g_driver.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(cx0, y0));
        text(ImGui::GetWindowDrawList(), F.black, 20, ImVec2(cx0, y0 + 20 * S), GREY, "NO DRIVER WITH MENU PICTURES IN THIS PACK");
        ImGui::Dummy(ImVec2(0, 60 * S));
        return;
    }
    // the picture kind, as tabs over the canvas
    const float side_w = std::clamp((x1 - cx0) * 0.36f, 330 * S, 440 * S);
    const float cv_x1 = x1 - side_w - gap;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float tx = cx0;
    for (int k = 0; k < 2; k++) {
        char lbl[96];
        snprintf(lbl, sizeof(lbl), "%s  %dx%d", upper(KINDS[k].title).c_str(), KINDS[k].w, KINDS[k].h);
        ImGui::SetCursorScreenPos(ImVec2(tx, y0));
        ImGui::PushID(k);
        if (button("kind", lbl, k == g_kind ? Btn::DARK : Btn::LIGHT)) g_kind = k;
        ImGui::PopID();
        tx = ImGui::GetItemRectMax().x + 8 * S;
    }
    canvas(cx0, y0 + 42 * S, cv_x1, y1);
    // right: layers, the selected layer, the picture in the pack and Save
    ImGui::SetCursorScreenPos(ImVec2(cv_x1 + gap, y0));
    ImGui::BeginChild("pside", ImVec2(side_w, y1 - y0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    const float w = ImGui::GetContentRegionAvail().x;
    {
        const Json* d = driver_row();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        text(dl, F.black, 26, p, INK, upper(d ? d->str("display_name", g_driver) : g_driver));
        ImGui::Dummy(ImVec2(w, 34 * S));
    }
    group_title("Layers", "From the bottom up; PNGs with transparency (cut-outs) for the layers above the first. Drag in the "
                          "preview to move the selected layer, mouse wheel to resize it; drop a PNG on a layer or on the preview. "
                          "Save picture merges the layers into the driver's picture (Build to apply).");
    layer_rows(w);
    selected_box(w);
    ImGui::Dummy(ImVec2(0, 8 * S));
    group_title("In the pack now");
    const std::string cur = join(ui_dir(), std::string(kind().id) + ".png");
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float th = 120 * S, tw = th * kind().w / kind().h;
        checker(dl, p, ImVec2(p.x + tw, p.y + th), 6 * S);
        const images::Image& im = images::get(cur);
        if (im.state == images::READY && im.tex) dl->AddImage(tex(im.tex), p, ImVec2(p.x + tw, p.y + th));
        else text(dl, F.xbold, 12, ImVec2(p.x + 8 * S, p.y + th / 2 - 8 * S), GREY, im.state == images::LOADING ? "..." : "NONE");
        dl->AddRect(p, ImVec2(p.x + tw, p.y + th), G(200));
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y));
        if (ImGui::InvisibleButton("cur", ImVec2(tw, th)) && im.state == images::READY) open_viewer(cur, kind().title);
        ImGui::SetCursorScreenPos(ImVec2(p.x + tw + 12 * S, p.y));
        ImGui::BeginGroup();
        bool any = false;
        for (const auto& [name, t] : kind().layers) any |= src_of(name) != nullptr;
        if (button("save", "Save picture", Btn::PRIMARY, 0, nullptr, any, "Replaces the driver's picture with the merged layers (Build to apply)."))
            confirm("Save picture", "Replace " + pack_rel(cur) + " with the merged layers?", "Replace", [cur] {
                if (write_merged(cur)) {
                    remove_file(with_ext(cur, ".dds"));   // a DDS replacing the PNG would win at Build
                    log(pack_rel(cur) + ": merged from the preview layers (Build to apply)");
                    toast("Picture saved: Build to apply");
                } else {
                    message("Save picture", std::string("Could not write ") + cur + ": " + SDL_GetError());
                }
            });
        ImGui::Dummy(ImVec2(0, 2 * S));
        if (button("export", "Export...", Btn::LIGHT, 0, nullptr, any))
            save_file("Export the merged picture", g_driver + "_" + kind().id + ".png", {{"PNG pictures", "png"}}, [](const std::string& dst) {
                if (dst.empty()) return;
                if (write_merged(dst)) log(g_driver + " " + kind().id + ": merged picture exported to " + dst);
            });
        ImGui::Dummy(ImVec2(0, 2 * S));
        if (button("folder", "Open folder", Btn::LIGHT)) {
            const std::string d = join(ui_dir(), "preview");
            open_in_shell(is_dir(d) ? d : ui_dir());
        }
        ImGui::EndGroup();
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + th + 10 * S));
        ImGui::Dummy(ImVec2(w, 1));
    }
    ImGui::EndChild();
}
}  // namespace cm
