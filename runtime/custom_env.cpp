// Custom environments: made in the game's Environment Mode (hle_photo.cpp: the pause menu's row, the panel, the frozen
// scene), used in races and Time Trials when the launcher's Race / Time Trial environment is "custom".
//
// Files: Custom_Race.txt and Custom_TimeTrial.txt in F1CE_ENV_DIR (default ENVIRONMENTS), <key>=<value> lines. Base is the
// environment the custom one was made over (afternoon, sunset, a preset folder), which hle_environment.cpp loads with the
// track. "Lights.Sun Colour"=5 3 1 and the like are values of the game's own files, any of them (custom_light.cpp). Saving also makes the choice in f1ce_launcher.ini, as F9 does for the sun
// exposure. Changes that are not saved last until the next track is loaded.
//
//  - The filter (photo::Look, the shader of Photo Mode's filters) is drawn by the renderers over the finished picture and
//    under the interface: the game copies the scene to the display buffer with an unblended draw, in the rain followed by
//    the streaks (blended, STREAKS) and the water drops (unblended), and everything after that is the interface, blended.
//    So it goes before the first other blended draw there (look_due). Only frames with a race camera have it (view: the
//    hook on 0x2CED34), never the menus. With split screen, whose halves may alternate with their interface, it goes over
//    everything at the flip. No pass at all when the filter changes nothing.
//  - EXPOSURE and SUN EXPOSURE act on the scene luminance (hle_exposure.cpp).
//  - SUN LEVEL scales Lights.Sun Colour in the environment object (+0x490). Every frame 0x42A9D4 multiplies that colour by
//    1 - (+0x504) for the weather and hands it to the shaders, so the weather's part stays the game's. The game writes the
//    field only when it loads the lighting file.
//  - RAIN DROPLETS leaves out the draw of the water drops (gfx_skip_program); the rain itself is not touched.
// Not in the online executable (it has no such hooks).
#include "custom_env.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>

#include "../launcher/ini.h"
#include "kernel.h"
#include "rsx.h"

const float* exposure_steps(int* n);            // hle_exposure.cpp
void environment_choose_custom(bool tt);        // hle_environment.cpp

namespace custom_env {
Settings cur;

namespace {
namespace fs = std::filesystem;
constexpr u64 STREAKS = 0xB3BB8C60E0A2ull;      // the falling rain's streaks over the picture (program hash, low 48 bits)
constexpr u32 LIGHTING = 0x10139AA0, SUN_COLOUR = 0x490;   // the pointer to the environment object; the colour in it

Settings g_ref;                                 // as loaded or saved
bool g_tt = false;                              // the track was loaded for a Time Trial or a test
std::mutex g_m;                                 // g_look
photo::Look g_look;
std::atomic<bool> g_has_look{false}, g_dry{false};
std::atomic<u64> g_view_at{0};                  // the last race camera
int g_views = 0;                                // cameras of the frame being built
std::atomic<u64> g_next{0};                     // number of the flip that ends it
enum Tag : u8 { NONE, SCENE, WHOLE };
std::atomic<u8> g_tags[16];
u32 g_sun_of = 0;                               // (sun) the object whose colour is known
u64 g_flip = ~0ull, g_done = ~0ull;             // (RSX thread) the last flip reached; the flip whose picture has the look

bool live() { return !g_online_image && time_usec() - g_view_at.load(std::memory_order_relaxed) < 500000; }

fs::path file(bool tt) {
    const char* dir = getenv("F1CE_ENV_DIR");
    return fs::u8path(dir && *dir ? dir : "ENVIRONMENTS") / (tt ? "Custom_TimeTrial.txt" : "Custom_Race.txt");
}

struct Number { const char* key; float photo::Filters::*f; float lo, hi; };
const Number kNumbers[] = {
    {"Strength", &photo::Filters::strength, 0, 100},      {"Exposure", &photo::Filters::ev, -3, 3},
    {"Contrast", &photo::Filters::contrast, 50, 150},     {"Saturation", &photo::Filters::saturation, 0, 200},
    {"Temperature", &photo::Filters::temp, -100, 100},    {"Vignette", &photo::Filters::vignette, 0, 100},
    {"Film Grain", &photo::Filters::grain, 0, 100},       {"Sharpness", &photo::Filters::sharp, 0, 100},
};
std::string num(float v) {
    char b[32];
    snprintf(b, sizeof b, "%g", std::round(v * 100) / 100);
    return b;
}
float number(const std::string& s, float lo, float hi, float def) {
    char* end = nullptr;
    const float v = strtof(s.c_str(), &end);
    return end == s.c_str() || !std::isfinite(v) ? def : std::clamp(v, lo, hi);
}
std::string range_key(int i) {
    int n;
    const float* steps = exposure_steps(&n);
    return i <= 0 ? "option" : i > n ? "unlimited" : num(steps[i - 1]);
}
}  // namespace

int range_count() {
    int n;
    exposure_steps(&n);
    return n + 2;
}
std::string range_text(int i) {
    int n;
    const float* steps = exposure_steps(&n);
    return i <= 0 ? "AS IN GAME" : i > n ? "UNLIMITED" : "X" + num(steps[i - 1]);
}

namespace {
bool read(bool tt, Settings& s, std::string& base) {
    std::ifstream in(file(tt), std::ios::binary);
    if (!in) return false;
    auto trim = [](std::string s) {
        const size_t a = s.find_first_not_of(" \t\r\""), b = s.find_last_not_of(" \t\r\"");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    for (std::string line; std::getline(in, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos || line.compare(0, 2, "//") == 0) continue;
        const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (k == "Base") base = v;
        else if (k.find('.') != std::string::npos) {   // a value of the game's files
            std::vector<float> x;
            const char* p = v.c_str();
            for (char* end; x.size() < 4; p = end) {
                const float f = strtof(p, &end);
                if (end == p || !std::isfinite(f)) break;
                x.push_back(f);
            }
            if (!x.empty()) s.light[k] = x;
        }
        else if (k == "Filter") s.f.filter = photo::filter_index(v);
        else if (k == "Sun Level") s.sun = number(v, 0, 200, 100);
        else if (k == "Rain Droplets") s.droplets = atoi(v.c_str()) != 0;
        else if (k == "Sun Exposure") {
            for (int i = 0; i < range_count(); i++)
                if (v == range_key(i)) s.range = i;
        } else {
            for (const Number& n : kNumbers)
                if (k == n.key) s.f.*n.f = number(v, n.lo, n.hi, s.f.*n.f);
        }
    }
    return true;
}
}  // namespace

void apply() {
    const photo::Filters neutral;
    photo::Filters f = cur.f;
    f.ev = 0;                                   // (acts on the luminance, not in the shader)
    if (f.strength <= 0) f.filter = 0;
    if (!f.filter) f.strength = neutral.strength;
    const photo::Look l = photo::make_look(f);
    std::lock_guard lk(g_m);
    g_look = l;
    g_has_look = !(f == neutral);
    g_dry = !cur.droplets;
}
bool changed() { return !(cur == g_ref); }

std::string load(bool tt) {
    cur = {};
    std::string base;
    if (read(tt, cur, base))
        LOG_I("custom environment: %s, filter %s, sun %.0f%%, base \"%s\", %zu light values", PATH_STR(file(tt)).c_str(),
              photo::filter_name(cur.f.filter), cur.sun, base.c_str(), cur.light.size());
    else
        LOG_W("custom environment: no %s yet (Environment Mode in the game's pause menu makes it)", PATH_STR(file(tt)).c_str());
    return base;
}
void track(bool tt, bool custom, const std::string& base) {
    light_track(tt);
    if (!custom) cur = {};   // (else load() has set it)
    cur.base = base;
    g_tt = tt;
    g_ref = cur;
    apply();
}
void reset() {
    cur = {};
    cur.base = g_tt ? "sunset" : "afternoon";
    apply();
}
void reload() {
    cur = g_ref;
    apply();
}

bool save(bool tt) {
    const fs::path p = file(tt);
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream o(p, std::ios::binary | std::ios::trunc);
        o << "// Custom environment for " << (tt ? "Time Trial and tests" : "races, Grands Prix and practice")
          << ", made with Environment Mode in the game's pause menu.\r\n"
             "// Base: the light it starts from: afternoon, sunset or a preset folder. Lines in quotes change its values.\r\n"
          << "Base=" << cur.base << "\r\nFilter=" << photo::filter_name(cur.f.filter) << "\r\n";
        for (const Number& n : kNumbers) o << n.key << '=' << num(cur.f.*n.f) << "\r\n";
        o << "Sun Level=" << num(cur.sun) << "\r\nSun Exposure=" << range_key(cur.range) << "\r\nRain Droplets=" << cur.droplets << "\r\n";
        for (const auto& [k, v] : cur.light) {
            o << '"' << k << "\"=";
            for (size_t i = 0; i < v.size(); i++) o << (i ? " " : "") << v[i];
            o << "\r\n";
        }
        o.flush();
        if (!o) {
            LOG_W("custom environment: cannot write %s", PATH_STR(p).c_str());
            return false;
        }
    }
    g_ref = cur;
    environment_choose_custom(tt);
    const char* e = getenv("F1CE_WHEEL_INI");
    const char* path = e ? e : "f1ce_launcher.ini";
    Ini ini;
    ini.load(path);
    ini.set("options", tt ? "F1CE_TT_ENV" : "F1CE_RACE_ENV", "custom");
    if (!ini.save(path)) LOG_W("custom environment: could not save %s", path);
    LOG_I("custom environment: saved %s (base \"%s\")", PATH_STR(p).c_str(), cur.base.c_str());
    return true;
}

// ------------------------------------------------------------------ the game
void view() {
    if (g_online_image) return;
    g_view_at = time_usec();
    light_view();
    g_views++;
    g_tags[g_next & 15] = g_views > 1 ? WHOLE : SCENE;
}
void queue_flip(u64 n) {
    g_views = 0;
    g_tags[(n + 1) & 15] = NONE;
    g_next = n + 1;
}
float exposure_range(float option) {
    if (!cur.range || !live()) return option;
    int n;
    const float* steps = exposure_steps(&n);
    return cur.range > n ? 0.0f : steps[cur.range - 1];
}
float exposure_gain() { return cur.f.ev != 0 && live() ? std::exp2(cur.f.ev) : 1.0f; }
void range_follow() {
    if (live()) cur.range = 0;
}

void sun_changed() { g_sun_of = 0; }
void sun() {
    static float base[3], put[3];               // the file's colour, what was written last
    if (g_online_image || !light_ready()) return;
    const u32 env = ld32(LIGHTING);
    if (!env) return;
    const float k = live() ? cur.sun / 100 : 1.0f;
    float now[3];
    for (int i = 0; i < 3; i++) now[i] = ldf32(env + SUN_COLOUR + i * 4);
    if (env != g_sun_of || memcmp(now, put, sizeof now)) {   // another object, or a file was loaded
        g_sun_of = env;
        memcpy(base, now, sizeof base);
        memcpy(put, now, sizeof put);
    }
    for (int i = 0; i < 3; i++) {
        const float v = k == 1.0f ? base[i] : base[i] * k;
        if (v != put[i]) stf32(env + SUN_COLOUR + i * 4, put[i] = v);
    }
}

// ------------------------------------------------------------------ the renderers
void begin_flip(u64 n) { g_flip = n; }
bool streaks(u64 fh) { return (fh & 0xFFFFFFFFFFFFull) == STREAKS; }
bool look_due(u32 offset, bool blend, bool depth_test, u64 fh) {
    if (!blend || depth_test || !g_has_look.load(std::memory_order_relaxed) || g_done == g_flip + 1) return false;
    if (g_tags[(g_flip + 1) & 15] != SCENE || streaks(fh) || !rsx::is_display(offset)) return false;
    g_done = g_flip + 1;
    return true;
}
bool look_due_flip() {
    if (!g_has_look.load(std::memory_order_relaxed) || g_done == g_flip || g_tags[g_flip & 15] == NONE) return false;
    g_done = g_flip;
    return true;
}
photo::Look look() {
    std::lock_guard lk(g_m);
    return g_look;
}
// the grain changes with every frame, but not while Photo Mode averages them
float grain_seed() { return photo::active() ? 0.0f : (float)(g_flip % 61) * 7.31f; }
bool dry_lens() { return g_dry.load(std::memory_order_relaxed) && live(); }
}  // namespace custom_env
