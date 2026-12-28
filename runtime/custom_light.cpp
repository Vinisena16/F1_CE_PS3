// The light of a custom environment (custom_env.h): the values of the track's EnvironmentSettings.txt and PostEffects.txt,
// changed while the game runs.
//
// Both files are read into objects that live as long as the game: the environment object *0x10139AA0 and the post effects
// settings (**(*0x70E070 + 8)). Each has a table of its values (+4 begin, +8 end, 0x24 bytes an entry: +0 count, +1 type
// (8 float, 1 bool byte), +2 size, +4 address, +0xC name, a string of 16 bytes or a pointer, +0x1C length, +0x20 capacity),
// which the file reader (0x42811C) looks the names up in; the path read is at +0x10. The game uses the values anew every
// frame, so writing them there is enough. After a track was loaded they are noted (g_game). A preset chosen in Environment
// Mode is read as at a track's load (hle_environment.cpp), over g_game; the player's own changes (Settings::light) come
// last. Only values that differ from what was written before are written: the game changes some itself.
//
// The sky (object *(*0x70E138)): five pictures at +0xC (fair or dawn, cloud, rain, storm, ground), the weather picks two of
// them. Afternoon and sunset differ in the first: 0x2F4BF0(sky, path, slot) loads another in its place. +0x33: it is the
// dawn sky, +0x2C the weather, +0x40 a copy of Sky.Reflection Tint, +0x32 = 1: the sky's reflection is drawn again. The sky's
// constructor sets Lights.EnvMap Scalar to 2 under a dawn sky in fair weather (unless environment +0x410 is set).
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "custom_env.h"
#include "kernel.h"

// hle_environment.cpp: the values ("key", text) a track has under environment `base`; dir: its folder on the host
bool environment_values(const std::string& base, bool tt, const std::string& dir, std::vector<std::pair<std::string, std::string>>& out,
                        bool* sunset);
std::string environment_dir();
void cube_rerender();   // hle_cubemap.cpp

namespace custom_env {
namespace {
constexpr u32 ENV = 0x10139AA0, POST = 0x70E070, SKY = 0x70E138, SKY_LOAD = 0x2F4BF0, TOC = 0x70F138;
constexpr float kDeg = 3.14159265358979f / 180;
const char* const SUN_DIR = "Lights.Sun Direction";

struct Value { u32 ea = 0; u8 type = 0, n = 0; };
std::map<std::string, Value> g_table;                     // by name
using Values = std::map<std::string, std::vector<float>>;
Values g_game, g_under, g_last;                           // as the game loaded them; under the player's changes; last written
std::string g_base;                                       // the environment g_under is of
bool g_tt = false, g_ready = false, g_sunset = false;

std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
u32 deref(u32 ea) { return ea && mem::readable(ea, 4) ? ld32(ea) : 0; }
u32 sky() { return deref(deref(SKY)); }
u32 post() { const u32 m = deref(POST); return m ? deref(deref(m + 8)) : 0; }

// the game's own business: the camera switches motion blur, the weather the rain on the glass
bool ours(const std::string& name) { return name != "Motion Blur.Enable" && name.rfind("Rain And Muck.", 0) != 0; }

void read_table(u32 o) {
    if (!o || !mem::readable(o, 0x410)) return;
    const u32 b = ld32(o + 4), e = ld32(o + 8);
    if (e <= b || e - b > 0x24 * 200 || !mem::readable(b, e - b)) return;
    for (u32 p = b; p + 0x24 <= e; p += 0x24) {
        const u32 len = ld32(p + 0x1C), name = ld32(p + 0x20) < 16 ? p + 0xC : ld32(p + 0xC);
        const Value v{ld32(p + 4), ld8(p + 1), ld8(p)};
        if (!len || len > 100 || !mem::readable(name, len) || !v.n || v.n > 4 || (v.type != 8 && v.type != 1) || !mem::readable(v.ea, 16)) continue;
        const std::string key((const char*)gmem(name), len);
        if (ours(key)) g_table[key] = v;
    }
}
std::vector<float> get(const Value& v) {
    std::vector<float> r(v.n);
    for (int i = 0; i < v.n; i++) r[i] = v.type == 1 ? (float)(ld8(v.ea + i) != 0) : ldf32(v.ea + i * 4);
    return r;
}
void put(const std::string& key, const std::vector<float>& x) {
    const auto it = g_table.find(key);
    if (it == g_table.end()) return;
    const Value& v = it->second;
    for (int i = 0; i < v.n && i < (int)x.size(); i++) {
        if (v.type == 1) st8(v.ea + i, x[i] != 0);
        else stf32(v.ea + i * 4, x[i]);
    }
    if (key == "Lights.Sun Colour") sun_changed();
}
void write() {
    bool any = false;
    for (const auto& [key, v] : g_table) {
        const auto own = cur.light.find(key);
        const std::vector<float>& x = own != cur.light.end() ? own->second : g_under[key];
        if (x == g_last[key]) continue;
        put(key, x);
        g_last[key] = x;
        any = true;
    }
    if (!any) return;
    if (const u32 s = sky(); s && mem::readable(s, 0x60)) {
        for (int i = 0; i < 16; i += 4) st32(s + 0x40 + i, ld32(ld32(ENV) + 0x5A0 + i));
        st8(s + 0x32, 1);
    }
    cube_rerender();
}

void load_sky(PPUContext& c, bool sunset) {
    const u32 s = sky(), env = ld32(ENV);
    const std::string path = (const char*)gmem(env + 0x10);   // Tracks/Silverstone/EnvironmentSettings.txt
    const size_t slash = path.find_last_of("/\\");
    if (!s || !mem::readable(s, 0x60) || slash == std::string::npos) return;
    const std::string file = path.substr(0, slash) + (sunset ? "/Skies/Dawn.ddsn" : "/Skies/Fair.ddsn");
    const PPUContext saved = c;
    c.r[1] -= 0x300;                                     // room for the text above the callee's frame
    const u32 text = (u32)c.r[1] + 0x100;
    memcpy(gmem(text), file.c_str(), file.size() + 1);
    c.r[2] = TOC;
    c.r[3] = s;
    c.r[4] = (u64)file.size() << 32 | text;
    c.r[5] = 0;
    call_indirect(c, SKY_LOAD);
    c = saved;
    st8(s + 0x33, sunset);
    st8(s + 0x32, 1);
    LOG_I("custom environment: sky %s", file.c_str());
}
}  // namespace

void light_track(bool tt) {
    if (g_ready)   // (a value the next track's file does not have)
        for (const auto& [key, x] : g_game) put(key, x);
    g_ready = false;
    g_tt = tt;
}
void light_view() {   // the first camera of a track: its files were read
    if (g_ready) return;
    const u32 env = deref(ENV), s = sky();
    if (!env || !s || !mem::readable(s, 0x60)) return;
    g_table.clear();
    read_table(env);
    read_table(post());
    if (g_table.empty()) return;
    g_game.clear();
    for (const auto& [key, v] : g_table) g_game[key] = get(v);
    g_under = g_last = g_game;
    g_base = cur.base;
    g_sunset = ld8(s + 0x33) != 0;
    g_ready = true;
    sun_changed();
    write();
}
bool light_ready() { return g_ready; }
void light_apply(PPUContext& c) {
    if (!g_ready) return;
    if (cur.base != g_base) {
        std::vector<std::pair<std::string, std::string>> lines;
        bool sunset = g_sunset;
        g_base = cur.base;
        if (environment_values(cur.base, g_tt, environment_dir(), lines, &sunset)) {
            g_under = g_game;
            std::map<std::string, std::string> names;
            for (const auto& [key, v] : g_table) names[lower(key)] = key;
            for (const auto& [k, text] : lines) {
                const auto it = names.find(lower(k));
                if (it == names.end()) continue;
                std::vector<float>& x = g_under[it->second];
                const char* p = text.c_str();
                for (float& f : x) {
                    char* end;
                    const float v = strtof(p, &end);
                    if (end == p || !std::isfinite(v)) break;
                    f = v;
                    p = end;
                }
            }
            const u32 s = sky();
            if (sunset && ld32(s + 0x2C) == 1 && !ld8(ld32(ENV) + 0x410)) g_under["Lights.EnvMap Scalar"] = {2};
            if (sunset != g_sunset) load_sky(c, g_sunset = sunset);
            LOG_I("custom environment: base \"%s\", %zu values", cur.base.c_str(), lines.size());
        } else {
            LOG_W("custom environment: cannot read \"%s\"", cur.base.c_str());
        }
    }
    write();
}

bool light_known(const std::string& key) { return g_table.count(key) != 0; }
static std::vector<float> values(const std::string& key) {
    if (const auto it = cur.light.find(key); it != cur.light.end()) return it->second;
    if (const auto it = g_under.find(key); it != g_under.end()) return it->second;
    return {0, 0, 0};
}
static void set_values(const std::string& key, const std::vector<float>& x) {
    if (const auto it = g_under.find(key); it != g_under.end() && it->second == x) cur.light.erase(key);
    else cur.light[key] = x;
}
float light(const std::string& key, int i) {
    const std::vector<float> x = values(key);
    if (i >= 0) return i < (int)x.size() ? x[i] : 0;
    return *std::max_element(x.begin(), x.end());
}
void set_light(const std::string& key, int i, float v) {
    std::vector<float> x = values(key);
    if (i >= (int)x.size()) return;
    if (i >= 0) x[i] = v;
    else {
        const float m = light(key, -1);
        for (float& f : x) f = m > 0 ? f / m * v : v;
    }
    set_values(key, x);
}
void clear_light(const std::string& key) { cur.light.erase(key); }

void sun_angles(float* height, float* heading) {
    const std::vector<float> d = values(SUN_DIR);   // (the way the light goes)
    const float l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    *height = l > 0 ? std::asin(std::clamp(-d[1] / l, -1.0f, 1.0f)) / kDeg : 90;
    *heading = std::atan2(-d[0], -d[2]) / kDeg;
}
void set_sun_angles(float height, float heading) {
    const std::vector<float> d = values(SUN_DIR);
    float l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (l <= 0) l = 100;
    const float h = height * kDeg, a = heading * kDeg;
    set_values(SUN_DIR, {-std::sin(a) * std::cos(h) * l, -std::sin(h) * l, -std::cos(a) * std::cos(h) * l});
}

std::vector<std::string> presets() {   // in the order of the day, then the player's own folders
    namespace fs = std::filesystem;
    std::vector<std::string> own;
    bool golden = false;
    const char* dir = getenv("F1CE_ENV_DIR");
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(fs::u8path(dir && *dir ? dir : "ENVIRONMENTS"), ec)) {
        if (!e.is_directory(ec)) continue;
        const std::string n = PATH_STR(e.path().filename());
        if (n == "Golden_Hour") golden = true;
        else own.push_back(n);
    }
    std::sort(own.begin(), own.end());
    std::vector<std::string> r{"afternoon"};
    if (golden) r.push_back("Golden_Hour");
    r.push_back("sunset");
    r.insert(r.end(), own.begin(), own.end());
    if (std::find(r.begin(), r.end(), cur.base) == r.end()) r.push_back(cur.base);
    return r;
}
std::string preset_text(const std::string& base) {
    if (base == "afternoon") return "EARLY AFTERNOON";
    std::string s = base;
    for (char& c : s) c = c == '_' ? ' ' : (char)toupper((unsigned char)c);
    return s;
}
void set_base(const std::string& base) {
    cur.base = base;
    cur.light.clear();   // (the preset as it is)
    cur.sun = 100;
}
}  // namespace custom_env
