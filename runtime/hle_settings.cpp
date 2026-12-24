// Launcher settings changed in the game's own menus (the rows kPatch adds to Options > Display Settings and to its
// Advanced Settings, hle_frontend.cpp). The Lua side reads and writes them through os.getenv:
//  - os.getenv("F1CE_GET:<key>") answers the setting's value as a string, in the launcher's values, or false when it
//    cannot change in this run;
//  - os.getenv("F1CE_SET:<key>=<value>") applies it and saves it in f1ce_launcher.ini [options] as the launcher would
//    (the default choice: no key), so the next start, from the launcher or not, keeps it; answers whether it was taken.
// Keys: F1CE_SCALE (internal resolution; "1" = 1280x720, not in a PS3 video mode), F1CE_MSAA ("1" = off, "4" = the
// original), preset (the launcher's graphics preset: original, low, medium, high, custom - the one the current values
// match, else custom). A preset sets the eight options of graphics_presets.h; leaving custom saves its values in the
// ini's [custom preset] section first, and picking custom brings them back, as in the launcher.
// The other keys (OPTIONS below) are launcher options too, with the menu's value DEFAULT for the launcher's default
// choice (no ini key) and "0" / "1" for its check boxes; F1CE_GPU_LABEL:<i> / F1CE_GPU_VALUE:<i> (1, 2...) list the
// GPUs of its GPU choice (false past the last; Windows only, else the GPU row is left out).
// The values start as the launcher passed them (environment variables). What each one changes, and when:
//  - internal resolution, MSAA, shadow / reflection map sizes, textures, vsync: the renderer at the end of the frame
//    (rsx::settings_apply in hle_aspect.cpp);
//  - reflection updates, mode and distance (hle_cubemap.cpp), motion blur, depth of field, bloom, light rays, crowd and
//    car detail distance (hle_gfxopts.cpp), FXAA, stretch, sun exposure, the 60 fps mode cap, full screen and the
//    window size: at once; heat haze for the effects spawned from then on (the next session);
//  - renderer, GPU, anisotropic filtering, 60 fps mode: saved only, for the next start (the row's help says so);
//  - career start (the row kPatch adds to Single Player > Career): the next new career (career_start.cpp).
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include <vector>

#include "../launcher/graphics_presets.h"
#include "../launcher/ini.h"
#include "host.h"
#include "kernel.h"
#include "rsx.h"

#ifdef _WIN32
#include <windows.h>
#include <dxgi.h>
#endif

void cube_hz_set(const char* v);       // hle_cubemap.cpp
void reflections_set(const char* v);
void cube_dist_set(const char* v);
void cube_rerender();
void motion_blur_set(const char* v);   // hle_gfxopts.cpp
void heat_haze_set(const char* v);
void car_lod_set(const char* v);
void postfx_set(const char* v);
void dof_set(const char* v);
void bloom_set(const char* v);
void light_rays_set(const char* v);
void crowd_set(const char* v);
void exposure_set(const char* v);      // hle_exposure.cpp
void fps_cap_set(const char* v);       // hle_gcm.cpp
void career_start_set(const char* v);  // career_start.cpp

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

// the launcher options of the Advanced Settings that are not in the graphics presets: def = the menu's value of the
// default choice, apply = what changes it in this run (nullptr: the next start)
constexpr const char* DEF = "DEFAULT";
void window_size(const char* v) {
    int w = 1280, h = 720;
    if (v) sscanf(v, "%dx%d", &w, &h);
    host::window_set_size(w, h);
}
struct Option { const char* key; const char* def; void (*apply)(const char*); };
const Option OPTIONS[] = {
    {"F1CE_RENDERER", DEF, nullptr},
    {"F1CE_GPU", DEF, nullptr},
    {"F1CE_ANISO", DEF, nullptr},
    {"F1CE_60FPS", "0", nullptr},
    {"F1CE_CROWD", DEF, crowd_set},
    {"F1CE_FULLSCREEN", "0", [](const char* v) { host::window_set_fullscreen(v && atoi(v)); }},
    {"F1CE_WINDOW", DEF, window_size},
    {"F1CE_STRETCH", "0", [](const char* v) { rsx::stretch_set(v && atoi(v)); }},
    {"F1CE_EXPOSURE", DEF, exposure_set},
    {"F1CE_VSYNC", DEF, [](const char* v) { rsx::vsync_request(v ? atoi(v) : 1); }},
    {"F1CE_FPS_CAP", DEF, fps_cap_set},
    {"F1CE_FXAA", "0", [](const char* v) { rsx::fxaa_set(v && atoi(v)); }},
    {"F1CE_POSTFX", DEF, postfx_set},
    {"F1CE_BLOOM", DEF, bloom_set},
    {"F1CE_LIGHT_RAYS", DEF, light_rays_set},
    {"F1CE_DOF", DEF, dof_set},
    {"F1CE_REFLECTIONS", DEF, reflections_set},
    {"F1CE_CUBE_DIST", DEF, cube_dist_set},
    {"F1CE_CAREER_START", DEF, career_start_set},   // (the career screen's row, not Display Settings)
};
const Option* find_option(const std::string& key) {
    for (const Option& o : OPTIONS)
        if (key == o.key) return &o;
    return nullptr;
}
bool is_preset_option(const std::string& key) {
    for (const char* e : PRESET_ENVS)
        if (key == e) return true;
    return false;
}

// the GPUs of the launcher's GPU choice: "vendor:device" values as it writes them, adapter names as labels
struct Gpu { std::string label, value; };
const std::vector<Gpu>& gpus() {
    static const std::vector<Gpu> list = [] {
        std::vector<Gpu> v;
#ifdef _WIN32
        IDXGIFactory1* f = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return v;
        IDXGIAdapter1* a = nullptr;
        for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 d{};
            a->GetDesc1(&d);
            a->Release();
            if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            char value[16];
            snprintf(value, sizeof(value), "%04x:%04x", d.VendorId, d.DeviceId);
            std::string label;   // (the menu font is ASCII)
            for (const wchar_t* p = d.Description; *p; p++) label += *p >= 32 && *p < 127 ? (char)*p : '?';
            while (!label.empty() && label.back() == ' ') label.pop_back();
            bool dup = false;
            for (const Gpu& g : v) dup |= g.value == value;
            if (!dup) v.push_back({label, value});
        }
        f->Release();
#endif
        return v;
    }();
    return list;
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
    if (get && (key.compare(0, 15, "F1CE_GPU_LABEL:") == 0 || key.compare(0, 15, "F1CE_GPU_VALUE:") == 0)) {
        const size_t i = (size_t)atoi(key.c_str() + 15);
        if (i < 1 || i > gpus().size()) return true;
        text = key[9] == 'L' ? gpus()[i - 1].label : gpus()[i - 1].value;
        return value_out = !text.empty(), true;
    }
    if (is_preset_option(key)) {
        if (get) {
            const Value& cur = value(key);
            text = cur ? *cur : DEF;
            return value_out = true, true;
        }
        value_out = set_option(key, v, DEF);
        return true;
    }
    const Option* o = find_option(key);
    if (!o) return true;
#ifndef F1CE_VULKAN
    if (key == "F1CE_RENDERER") return true;   // (OpenGL only: no choice)
#endif
    if (key == "F1CE_GPU" && gpus().empty()) return true;
    if (get) {
        const Value& cur = value(key);
        text = cur && !cur->empty() ? *cur : o->def;
        if (key == "F1CE_RENDERER" && text != "opengl") text = o->def;   // ("vulkan", from before it was the default)
        return value_out = true, true;
    }
    const Value nv = v == o->def ? Value() : Value(v);
    value(key) = nv;
    if (o->apply) o->apply(c_str(nv));
    Ini ini;
    ini.load(ini_path());
    save(ini, key, nv);
    if (!ini.save(ini_path())) LOG_W("settings: could not save %s", ini_path());
    LOG_I("settings: %s = %s%s", key.c_str(), v.c_str(), o->apply ? "" : " (next start)");
    return value_out = true, true;
}

// a value changed elsewhere in the game (F9: the custom sun exposure), so that the menu shows it
void ingame_setting_note(const char* key, const char* v) {
    std::lock_guard<std::mutex> lk(g_lock);
    value(key) = v ? Value(v) : Value();
}
