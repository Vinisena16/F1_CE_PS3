// Launcher settings changed in the game's own menus (the rows kPatch adds to Options > Display Settings,
// hle_frontend.cpp). The Lua side reads and writes them through os.getenv:
//  - os.getenv("F1CE_GET:<key>") answers the setting's value as a string, in the launcher's values, or false when it
//    cannot change in this run;
//  - os.getenv("F1CE_SET:<key>=<value>") applies it and saves it in f1ce_launcher.ini [options] as the launcher would
//    (the default choice: no key), so the next start, from the launcher or not, keeps it; answers whether it was taken.
// Keys: F1CE_SCALE (internal resolution; "1" = 1280x720, not in a PS3 video mode), F1CE_MSAA ("1" = off, "4" = the
// original), preset (the launcher's graphics preset: original, low, medium, high, custom - the one the current values
// match, else custom). A preset sets the eight options of graphics_presets.h; leaving custom saves its values in the
// ini's [custom preset] section first, and picking custom brings them back, as in the launcher.
// The values start as the launcher passed them (environment variables). What each one changes, and when:
//  - internal resolution, MSAA, shadow / reflection map sizes, textures: the renderer at the end of the frame
//    (rsx::settings_apply in hle_aspect.cpp);
//  - reflection updates (hle_cubemap.cpp), motion blur and car detail distance (hle_gfxopts.cpp): at once; heat haze
//    for the effects spawned from then on (the next session).
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "../launcher/graphics_presets.h"
#include "../launcher/ini.h"
#include "kernel.h"
#include "rsx.h"

void cube_hz_set(const char* v);       // hle_cubemap.cpp
void motion_blur_set(const char* v);   // hle_gfxopts.cpp
void heat_haze_set(const char* v);
void car_lod_set(const char* v);
void cube_rerender();                 // hle_cubemap.cpp

namespace {
using Value = std::optional<std::string>;   // nullopt: the default choice (no ini key)
std::mutex g_lock;
std::map<std::string, Value> g_values;      // the preset options and F1CE_MSAA, as last applied

const char* ini_path() { return getenv("F1CE_WHEEL_INI") ? getenv("F1CE_WHEEL_INI") : "f1ce_launcher.ini"; }
const char* c_str(const Value& v) { return v ? v->c_str() : nullptr; }
bool same(const Value& v, const char* p) { return v ? p && *v == p : !p; }

Value& value(const std::string& key) {
    auto it = g_values.find(key);
    if (it == g_values.end()) {
        const char* e = getenv(key.c_str());
        it = g_values.emplace(key, e && *e ? Value(e) : Value()).first;
    }
    return it->second;
}

// applies one preset option (or F1CE_MSAA)
void apply_option(const std::string& key, const Value& v) {
    value(key) = v;
    const char* p = c_str(v);
    if (key == "F1CE_MSAA") rsx::msaa_request(p ? atoi(p) : 4);
    else if (key == "F1CE_SHADOW_RES") rsx::shadow_res_request(p);
    else if (key == "F1CE_CUBE_HZ") cube_hz_set(p);
    else if (key == "F1CE_CUBE_RES") rsx::cube_res_request(p);
    else if (key == "F1CE_TEX_RES") rsx::tex_res_request(p ? atoi(p) : 0);
    else if (key == "F1CE_CAR_LOD") car_lod_set(p);
    else if (key == "F1CE_MOTION_BLUR") motion_blur_set(p);
    else if (key == "F1CE_HEAT_HAZE") heat_haze_set(p);
}
void save(Ini& ini, const std::string& key, const Value& v) {
    if (v) ini.set("options", key, *v);
    else ini.erase("options", key);
}

int matching_preset() {
    for (int p = 0; p < PRESET_CUSTOM; p++) {
        bool ok = true;
        for (int i = 0; i < PRESET_N && ok; i++) ok = same(value(PRESET_ENVS[i]), PRESETS[p][i]);
        if (ok) return p;
    }
    return PRESET_CUSTOM;
}

bool set_preset(const std::string& name) {
    int p = 0;
    while (p <= PRESET_CUSTOM && name != PRESET_NAMES[p]) p++;
    if (p > PRESET_CUSTOM) return false;
    const int from = matching_preset();
    if (p == from) return true;
    Ini ini;
    ini.load(ini_path());
    if (from == PRESET_CUSTOM)   // (what Custom gives back after trying a preset)
        for (const char* e : PRESET_ENVS) ini.set(CUSTOM_SECTION, e, c_str(value(e)) ? c_str(value(e)) : "");
    for (int i = 0; i < PRESET_N; i++) {
        Value v = value(PRESET_ENVS[i]);
        if (p < PRESET_CUSTOM) v = PRESETS[p][i] ? Value(PRESETS[p][i]) : Value();
        else if (const std::string* s = ini.get(CUSTOM_SECTION, PRESET_ENVS[i])) v = s->empty() ? Value() : Value(*s);
        apply_option(PRESET_ENVS[i], v);
        save(ini, PRESET_ENVS[i], v);
    }
    ini.set("options", "preset", PRESET_NAMES[matching_preset()]);
    if (!ini.save(ini_path())) LOG_W("settings: could not save %s", ini_path());
    cube_rerender();
    LOG_I("settings: graphics preset %s", PRESET_NAMES[p]);
    return true;
}

bool set_option(const std::string& key, const std::string& text, const char* default_value) {
    const Value v = text == default_value ? Value() : Value(text);
    apply_option(key, v);
    Ini ini;
    ini.load(ini_path());
    save(ini, key, v);
    const int preset = matching_preset();
    ini.set("options", "preset", PRESET_NAMES[preset]);
    if (preset == PRESET_CUSTOM)   // (as the launcher keeps Custom's values while it is chosen)
        for (const char* e : PRESET_ENVS) ini.set(CUSTOM_SECTION, e, c_str(value(e)) ? c_str(value(e)) : "");
    if (!ini.save(ini_path())) LOG_W("settings: could not save %s", ini_path());
    LOG_I("settings: %s = %s", key.c_str(), text.c_str());
    return true;
}
}  // namespace

// os.getenv("F1CE_GET:<key>") / ("F1CE_SET:<key>=<value>") of the front-end patch (hle_frontend.cpp): false when the
// name is not one of these; value = the boolean answer, text = the string one
bool ingame_setting(const std::string& name, bool& value_out, std::string& text) {
    const bool get = name.compare(0, 9, "F1CE_GET:") == 0, set = name.compare(0, 9, "F1CE_SET:") == 0;
    if (!get && !set) return false;
    std::lock_guard<std::mutex> lk(g_lock);
    std::string key = name.substr(9), v;
    if (set) {
        const size_t eq = key.find('=');
        if (eq == std::string::npos) return value_out = false, true;
        v = key.substr(eq + 1);
        key.resize(eq);
    }
    value_out = false;
    if (key == "F1CE_SCALE") {
        if (!rsx::res_changeable()) return true;
        if (get) {
            const std::string cur = rsx::res_value();
            text = cur.empty() ? "1" : cur;
            return value_out = true, true;
        }
        if (!rsx::res_request(v == "1" ? "" : v)) return true;
        cube_rerender();
        Ini ini;
        ini.load(ini_path());
        save(ini, "F1CE_SCALE", v == "1" ? Value() : Value(v));
        if (!ini.save(ini_path())) LOG_W("settings: could not save %s", ini_path());
        return value_out = true, true;
    }
    if (key == "F1CE_MSAA") {
        if (get) {
            const Value& cur = value(key);
            text = cur ? *cur : "4";
            return value_out = true, true;
        }
        if (v != "1" && v != "2" && v != "4" && v != "8") return true;
        value_out = set_option(key, v, "4");
        return true;
    }
    if (key == "preset") {
        if (get) {
            text = PRESET_NAMES[matching_preset()];
            return value_out = true, true;
        }
        value_out = set_preset(v);
        return true;
    }
    return true;
}
