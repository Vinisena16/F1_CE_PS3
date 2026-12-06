// On-track Car MFD & Pit-Stop Tyre Selector (F1CE_ONTRACK_MFD):
//   - Modes (default off = original PS3 D-Pad behavior):
//       1 / menu  -> Integrated 5-row Car MFD on gamepad D-Pad (menus, pause, garage and replays stay 100% normal):
//                    1st D-Pad press opens the MFD safely (no accidental change); while open:
//                      D-Pad Up/Down    -> select row (PIT TYRE / BRAKE BIAS / TRACTION / ABS / FUEL)
//                      D-Pad Left/Right -> adjust value live (auto-hides after 5 s)
//       quick     -> 1-tap 4-way Pit Tyre selector (UP=SOFT, DN=HARD, LT=INTER, RT=WET; tap again=AUTO)
//       keyboard  -> keyboard shortcuts only (gamepad D-Pad left 100% untouched for original game shortcuts)
//   - Keyboard shortcuts (active in menu / quick / keyboard modes):
//       F5 / Shift+F5 -> cycle next pit-stop tyre (AUTO / SOFT / HARD / INTER / WET)
//       F6            -> live Traction Control cycle
//       F7            -> live ABS toggle
//   - Hooks sub_0010D3E8 for both automatic (0x121870, lr=0x121A34) and interactive (0x5F833C, lr=0x5F84DC) pit stops.
//   - Uses controller_update_hook (0x3574C0) r4 (driving) so it ONLY activates when the player actually has live
//     control of the car on track (plus pit entry / pit lane after driving). Strips gamepad D-Pad bits/pressures while
//     driving so D-Pad Left/Right never steers the car; keyboard arrow keys are never touched.
#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "host.h"
#include "kernel.h"
#include "overlay.h"

// (weak: f1ce_online is translated from ONLINE.BIN without this EBOOT-only function)
__attribute__((weak)) void sub_0010D3E8(PPUContext& __restrict c);
bool hle_tyre_rule_enabled();   // hle_ai.cpp (F1CE_TYRE_RULE=2007)
bool hle_2006_tyres_enabled();

namespace {

enum class MfdMode { off, keyboard_only, quick, menu };

MfdMode mfd_mode() {
    static const MfdMode mode = [] {
        if (g_online_image) return MfdMode::off;
        const char* e = getenv("F1CE_ONTRACK_MFD");
        if (!e || !*e) return MfdMode::off;   // off by default (original PS3 behavior)
        std::string s(e);
        for (char& ch : s) ch = (char)tolower((unsigned char)ch);
        if (s == "0" || s == "off" || s == "false") return MfdMode::off;
        if (s == "kb" || s == "keyboard" || s == "keys") return MfdMode::keyboard_only;
        if (s == "quick" || s == "tyres" || s == "tires") return MfdMode::quick;
        return MfdMode::menu;   // "1", "on", "menu", "mfd", "integrated"
    }();
    return mode;
}

enum class NextTyre : int { Auto = 0, Hard = 1, Soft = 2, Inter = 3, Wet = 4, Count = 5 };

const char* tyre_label(NextTyre t) {
    switch (t) {
        case NextTyre::Auto:  return "AUTO";
        case NextTyre::Hard:  return "HARD";
        case NextTyre::Soft:  return "SOFT";
        case NextTyre::Inter: return "INTER";
        case NextTyre::Wet:   return "WET";
        default:              return "AUTO";
    }
}

const char* tyre_dir_hint(NextTyre t) {
    switch (t) {
        case NextTyre::Soft:  return "UP";
        case NextTyre::Hard:  return "DN";
        case NextTyre::Inter: return "LT";
        case NextTyre::Wet:   return "RT";
        default:              return "";
    }
}

float ldf(u32 ea) { return std::bit_cast<float>(ld32(ea)); }
void stf(u32 ea, float v) { st32(ea, std::bit_cast<u32>(v)); }

constexpr u32 kTrackLogicPtr = 0x100DB3B8;
constexpr u32 kSessionTickAddr = 0x100DB35C;
constexpr u32 kPlayerMgrPtr = 0x100DE2A0;   // TOC - 17892

// Walk the game's player manager list (same logic as sub_00140578(mgr, 0)) to get player_ctrl.
u32 find_player_ctrl() {
    if (!mem::readable(kPlayerMgrPtr, 4)) return 0;
    const u32 mgr = ld32(kPlayerMgrPtr);
    if (!mgr || (mgr & 3) || !mem::readable(mgr + 68, 4)) return 0;
    const u32 head = ld32(mgr + 68);
    if (!head || (head & 3) || !mem::readable(head, 4)) return 0;
    const u32 first = ld32(head);
    if (!first || first == head || (first & 3) || !mem::readable(first + 8, 4)) return 0;
    const u32 ctrl = ld32(first + 8);
    if (!ctrl || (ctrl & 3) || !mem::readable(ctrl + 548, 4)) return 0;
    return ctrl;
}

bool is_replaying() {
    if (!mem::readable(kPlayerMgrPtr, 4)) return false;
    const u32 sess = ld32(kPlayerMgrPtr);
    if (!sess || (sess & 3) || !mem::readable(sess + 0x2C, 4)) return false;
    return ld32(sess + 0x28) != 0;
}

bool is_human_car(u32 car) {
    if (!car || (car & 3) || !mem::readable(car + 0x70, 4)) return false;
    if (ld32(car + 0x64) & 2u) return true;
    if (!mem::readable(kTrackLogicPtr, 4)) return false;
    const u32 tl = ld32(kTrackLogicPtr);
    if (!tl || !mem::readable(tl + 0x1A5C, 88)) return false;
    const u32 slot = ld32(car + 0x6C);
    return slot < 22 && ld32(tl + 0x1A5C + 4 * slot) == 0;
}

struct TcStep {
    float val;
    int slot;
    const char* name;
};

std::vector<TcStep> build_tc_ladder(u32 car) {
    float slots[3] = {0.0f, 0.0f, 0.0f};
    bool ok = car && mem::readable(car + 0x48, 12);
    if (ok) {
        for (int i = 0; i < 3; i++) {
            slots[i] = ldf(car + 0x48 + (u32)(i * 4));
            if (!std::isfinite(slots[i]) || slots[i] < 0.0f || slots[i] > 1.0f) ok = false;
        }
    }
    if (!ok || (slots[0] == 0.0f && slots[1] == 0.0f && slots[2] == 0.0f)) {
        return {{0.0f, 0, "OFF"}, {0.45f, 0, "LOW"}, {0.72f, 1, "MED"}, {0.90f, 2, "HIGH"}};
    }

    struct Raw { float v; int s; };
    std::vector<Raw> raw = {{slots[0], 0}, {slots[1], 1}, {slots[2], 2}};
    std::sort(raw.begin(), raw.end(), [](const Raw& a, const Raw& b) { return a.v < b.v; });

    std::vector<Raw> uniq;
    for (const auto& r : raw) {
        if (uniq.empty() || std::fabs(r.v - uniq.back().v) > 0.015f) uniq.push_back(r);
    }

    std::vector<TcStep> out;
    if (uniq.empty() || uniq.front().v > 0.02f) {
        out.push_back({0.0f, uniq.empty() ? 0 : uniq.front().s, "OFF"});
    }
    for (size_t i = 0; i < uniq.size(); i++) {
        const float v = uniq[i].v;
        const char* lbl = "HIGH";
        if (v <= 0.02f) lbl = "OFF";
        else if (uniq.size() == 1) lbl = "ON";
        else if (i == 0) lbl = "LOW";
        else if (i + 1 == uniq.size()) lbl = "HIGH";
        else lbl = "MED";
        out.push_back({v, uniq[i].s, lbl});
    }
    return out;
}

struct BiasStep {
    float val;
    int slot;
    std::string label;
};

std::vector<BiasStep> build_bias_ladder(u32 car, bool log_once = false) {
    float slots[3] = {0.0f, 0.0f, 0.0f};
    bool ok = car && mem::readable(car + 0x3C, 12);
    if (ok) {
        for (int i = 0; i < 3; i++) {
            slots[i] = ldf(car + 0x3C + (u32)(i * 4));
            if (!std::isfinite(slots[i])) ok = false;
        }
    }
    if (log_once && ok) {
        const u8 cur_slot = mem::readable(car + 0x180, 1) ? ld8(car + 0x180) : 0;
        LOG_I("mfd: brake bias presets [%.3f, %.3f, %.3f] (slot=%u)", slots[0], slots[1], slots[2], (u32)cur_slot);
    }
    if (!ok || (std::fabs(slots[0] - slots[1]) < 1e-5f && std::fabs(slots[1] - slots[2]) < 1e-5f)) {
        return {{0.45f, 0, "REAR (1/3)"}, {0.55f, 1, "BAL (2/3)"}, {0.65f, 2, "FRONT (3/3)"}};
    }

    struct Raw { float v; int s; };
    std::vector<Raw> raw = {{slots[0], 0}, {slots[1], 1}, {slots[2], 2}};
    std::sort(raw.begin(), raw.end(), [](const Raw& a, const Raw& b) { return a.v < b.v; });

    const bool pct_range = (raw.front().v >= 0.30f && raw.back().v <= 0.85f);
    const char* names[3] = {"REAR", "BAL", "FRONT"};
    std::vector<BiasStep> out;
    for (int i = 0; i < 3; i++) {
        char buf[32];
        if (pct_range) snprintf(buf, sizeof(buf), "%s (%d%%)", names[i], (int)std::lround(raw[i].v * 100.0f));
        else snprintf(buf, sizeof(buf), "%s (%d/3)", names[i], i + 1);
        out.push_back({raw[i].v, raw[i].s, buf});
    }
    return out;
}

struct MfdStateLocal {
    u32 track_logic = 0;
    u32 human_car = 0;
    u32 last_tick = 0;
    u64 last_tick_us = 0;
    u64 pause_guard_until_us = 0;
    bool dpad_armed = true;
    u8 dpad_hold_dir = 0;
    u64 dpad_hold_since_us = 0;
    u64 dpad_zero_since_us = 0;
    int cursor = 0;            // 0=PIT TYRE, 1=BRAKE BIAS, 2=TRACTION, 3=ABS, 4=FUEL
    bool bias_logged = false;
    NextTyre next_tyre = NextTyre::Auto;
    int next_fuel_percent = 0; // 0=AUTO, otherwise target total tank level after service.
    bool interactive_fuel_active = false;
    float interactive_fuel_target = 0.0f;
    float fuel_ref_kg = 0.0f;
    float fuel_ref_odo = 0.0f;
    float fuel_kg_per_lap = 0.0f;
    overlay::MfdState ov;
};

MfdStateLocal g_mfd;

// Pending keyboard triggers queued from host_sdl.cpp UI thread
std::atomic<int> g_kb_tyre_delta{0};
std::atomic<int> g_kb_tc_step{0};
std::atomic<int> g_kb_abs_toggle{0};

// Updated per-frame by controller_update_hook (0x3574C0, hle_rumble.cpp): r4 (driving) is 1 ONLY while the human
// player actually has live control of the car on track (0 in menus, Grand Prix screen, garage, attract mode, replays,
// and stopped completely while paused).
std::atomic<u64> g_ctl_last_us{0};
std::atomic<bool> g_ctl_driving{false};
std::atomic<bool> g_driven_in_session{false};

// Latched user MFD overrides enforced each controller tick so native game code never reverts TC/ABS behind our back
std::atomic<bool> g_user_tc_override{false};
std::atomic<float> g_user_tc_val{0.0f};
std::atomic<u8> g_user_tc_slot{0};
std::atomic<bool> g_user_abs_override{false};
std::atomic<bool> g_user_abs_on{false};

void push_tyre_overlay(const std::string& note, u64 popup_ms) {
    g_mfd.ov.visible = true;
    g_mfd.ov.menu_mode = false;
    g_mfd.ov.tyre_code = (int)g_mfd.next_tyre;
    g_mfd.ov.tyre_label = tyre_label(g_mfd.next_tyre);
    g_mfd.ov.note = note;
    g_mfd.ov.popup_until_us = popup_ms ? (time_usec() + popup_ms * 1000ull) : 0;
    overlay::set_mfd_state(g_mfd.ov);
}

void push_aid_toast(const char* tag, const std::string& val, bool green, u64 dur_ms) {
    g_mfd.ov.visible = true;
    g_mfd.ov.tyre_code = (int)g_mfd.next_tyre;
    g_mfd.ov.tyre_label = tyre_label(g_mfd.next_tyre);
    g_mfd.ov.aid_tag = tag;
    g_mfd.ov.aid_val = val;
    g_mfd.ov.aid_green = green;
    g_mfd.ov.aid_until_us = time_usec() + dur_ms * 1000ull;
    overlay::set_mfd_state(g_mfd.ov);
}

struct TyreRuleState {
    u32 track_logic = 0;
    u32 race_seed = 0;
    bool pit_stops_active = false;
    bool human_used_hard = false;
    bool human_used_soft = false;
    bool wet_waived = false;
    bool satisfied_toast = false;
    bool late_warn_shown = false;
    bool finish_checked = false;
    bool ai_used_hard[22] = {};
    bool ai_used_soft[22] = {};
    u8 ai_cur_comp[22] = {};   // 0=Hard, 1=Soft
    int ai_start_soft_cnt = 0;
    int ai_start_hard_cnt = 0;
};

TyreRuleState g_rule;

u32 race_total_laps_mfd() {
    if (!mem::readable(kTrackLogicPtr, 4)) return 0;
    const u32 tl = ld32(kTrackLogicPtr);
    if (!tl || !mem::readable(tl + 0x7F0, 4)) return 0;
    const u32 track_info = ld32(tl + 0x7F0);
    if (!track_info || !mem::readable(track_info + 0x44, 4)) return 0;
    const u32 base_laps = ld32(track_info + 0x40);
    if (!mem::readable(0x101108A4, 4)) return 0;
    const u32 settings = ld32(0x101108A4);
    if (!settings || !mem::readable(settings + 0xB4, 4)) return 0;
    const float race_dist = ldf(settings + 0xB0);
    if (!std::isfinite(race_dist) || race_dist <= 0.0f) return 0;
    return (u32)std::max(1l, std::lround((double)base_laps * (double)race_dist));
}

float track_wetness_mfd() {
    if (!mem::readable(kTrackLogicPtr, 4)) return 0.0f;
    const u32 tl = ld32(kTrackLogicPtr);
    if (!tl || !mem::readable(tl + 0x80C, 4)) return 0.0f;
    const u32 weather = ld32(tl + 0x80C);
    if (!weather || !mem::readable(weather + 0x24, 4)) return 0.0f;
    return std::clamp(ldf(weather + 0x24), 0.0f, 1.0f);
}

bool is_race_session_mfd(u32 car) {
    if (race_total_laps_mfd() < 2) return false;
    if (mem::readable(kTrackLogicPtr, 4)) {
        const u32 tl = ld32(kTrackLogicPtr);
        if (tl && mem::readable(tl + 2056, 8)) {
            const u64 sflags = ld64(tl + 2056);
            // Same race check as sub_00121870 (0x121A3C): top 3 bits of sflags == 0 -> non-race
            if ((sflags & 0xE000000000000000ull) == 0) {
                if (!car || !mem::readable(car + 0x9F, 1) || ld8(car + 0x9F) == 0) return false;
            }
        }
    }
    return true;
}

void reset_tyre_rule(u32 tl) {
    g_rule = {};
    g_rule.track_logic = tl;
    std::random_device rd;
    g_rule.race_seed = rd();
}

const char* missing_compound_label() {
    if (g_rule.wet_waived || (g_rule.human_used_hard && g_rule.human_used_soft)) return nullptr;
    if (g_rule.human_used_soft && !g_rule.human_used_hard) return "HARD";
    if (g_rule.human_used_hard && !g_rule.human_used_soft) return "SOFT";
    return nullptr;
}

void push_rule_banner(overlay::PenaltySeverity sev, const char* title, const char* detail, u64 dur_ms) {
    overlay::PenaltyBanner b;
    b.active = true;
    b.severity = sev;
    b.title = title;
    b.subtitle = detail;
    b.expires_at_us = dur_ms ? (time_usec() + dur_ms * 1000ull) : 0;
    overlay::set_penalty_banner(b);
}

void reset_mfd_session(u32 tl, u32 car) {
    g_mfd.track_logic = tl;
    g_mfd.human_car = car;
    g_mfd.cursor = 0;
    g_mfd.bias_logged = false;
    g_mfd.next_tyre = NextTyre::Auto;
    g_mfd.next_fuel_percent = 0;
    g_mfd.interactive_fuel_active = false;
    g_mfd.interactive_fuel_target = 0.0f;
    g_mfd.fuel_ref_kg = 0.0f;
    g_mfd.fuel_ref_odo = 0.0f;
    g_mfd.fuel_kg_per_lap = 0.0f;
    g_mfd.ov = {};
    g_driven_in_session.store(false);
    g_user_tc_override.store(false);
    g_user_abs_override.store(false);
    g_kb_tyre_delta.store(0);
    g_kb_tc_step.store(0);
    g_kb_abs_toggle.store(0);
    overlay::set_mfd_state({});
    if (tl != g_rule.track_logic) reset_tyre_rule(tl);
}

void sync_mfd_live_values(u32 car, u32 phys) {
    g_mfd.ov.tyre_code = (int)g_mfd.next_tyre;
    g_mfd.ov.tyre_label = tyre_label(g_mfd.next_tyre);

    // Live Brake Bias (car + 0x3C presets, car + 0x180 slot, phys + 2396 float)
    const auto bias_steps = build_bias_ladder(car, !g_mfd.bias_logged);
    g_mfd.bias_logged = true;
    if (!bias_steps.empty()) {
        int bidx = 1;
        if (phys && mem::readable(phys + 2396, 4)) {
            const float cur = ldf(phys + 2396);
            float best_d = 1e9f;
            for (int i = 0; i < (int)bias_steps.size(); i++) {
                const float d = std::fabs(bias_steps[i].val - cur);
                if (d < best_d) { best_d = d; bidx = i; }
            }
        }
        g_mfd.ov.bias_label = bias_steps[bidx].label;
    }

    // Live Traction Control (car + 0x48 presets, phys + 2400 float)
    const auto tc_steps = build_tc_ladder(car);
    if (!tc_steps.empty() && phys && mem::readable(phys + 2400, 4)) {
        const float cur = std::clamp(g_user_tc_override.load() ? g_user_tc_val.load() : ldf(phys + 2400), 0.0f, 1.0f);
        int tidx = 0;
        float best_d = 1e9f;
        for (int i = 0; i < (int)tc_steps.size(); i++) {
            const float d = std::fabs(tc_steps[i].val - cur);
            if (d < best_d) { best_d = d; tidx = i; }
        }
        const int pct = (int)std::lround(tc_steps[tidx].val * 100.0f);
        char val[32];
        if (pct <= 1) snprintf(val, sizeof(val), "OFF");
        else snprintf(val, sizeof(val), "%s (%d%%)", tc_steps[tidx].name, pct);
        g_mfd.ov.tc_label = val;
        g_mfd.ov.tc_on = (pct > 1);
    }

    // Live ABS (phys + 1520 bit 0x10)
    if (g_user_abs_override.load()) {
        g_mfd.ov.abs_on = g_user_abs_on.load();
    } else if (phys && mem::readable(phys + 1520, 4)) {
        g_mfd.ov.abs_on = (ld32(phys + 1520) & 0x10u) != 0;
    }
}

// Optional engine telemetry in MFD footer (F1CE_ENGINE_HUD):
//   0 / unset = off
//   1 / status = live health status (OK / WARN 75% / BLOWN) without spoiling rolled failure distance
//   2 / debug  = exact % remaining to rolled engine failure distance + odometer (for reliability testing)
int engine_hud_mode() {
    static const int mode = [] {
        const char* e = getenv("F1CE_ENGINE_HUD");
        if (!e || !*e || strcmp(e, "0") == 0 || strcmp(e, "off") == 0) return 0;
        if (strcmp(e, "2") == 0 || strcmp(e, "debug") == 0 || strcmp(e, "pct") == 0) {
            LOG_I("mfd: engine telemetry = debug (%% to failure)");
            return 2;
        }
        if (strcmp(e, "1") == 0 || strcmp(e, "status") == 0 || strcmp(e, "health") == 0) {
            LOG_I("mfd: engine telemetry = status (health)");
            return 1;
        }
        return 0;
    }();
    return mode;
}

std::string format_engine_telemetry(u32 phys) {
    const int mode = engine_hud_mode();
    if (mode == 0 || !phys || !mem::readable(phys + 4064, 4)) return {};
    const float health = ldf(phys + 2384);  // 1.0 = healthy, 0.75 = gradual warning, 0.0 = blown
    const char* state = (!std::isfinite(health) || health <= 0.01f) ? "BLOWN"
                      : (health < 0.90f)                            ? "WARN 75%"
                                                                    : "OK";
    if (mode == 1) {
        char buf[48];
        snprintf(buf, sizeof(buf), "ENG: %s", state);
        return buf;
    }
    // Debug mode: odometer (+4032) vs earliest rolled engine failure distance (min(+4056 gradual, +4060 sudden))
    const float odo = ldf(phys + 4032);
    const float d_grad = ldf(phys + 4056);
    const float d_sud = ldf(phys + 4060);
    float limit = 0.0f;
    if (std::isfinite(d_grad) && d_grad > 100.0f) limit = d_grad;
    if (std::isfinite(d_sud) && d_sud > 100.0f && (limit <= 0.0f || d_sud < limit)) limit = d_sud;
    char buf[64];
    if (limit > 100.0f && limit < 5000000.0f && std::isfinite(odo) && odo >= 0.0f) {
        const float pct = std::clamp((1.0f - odo / limit) * 100.0f, 0.0f, 100.0f);
        snprintf(buf, sizeof(buf), "ENG %s %.0f%% (%.1f/%.1fkm)", state, pct, odo / 1000.0f, limit / 1000.0f);
    } else {
        snprintf(buf, sizeof(buf), "ENG %s 100%% (%.1fkm)", state, std::max(0.0f, odo) / 1000.0f);
    }
    return buf;
}

std::string format_fuel_label(u32 phys) {
    if (g_mfd.next_fuel_percent <= 0) return "AUTO";
    if (phys && mem::readable(phys + 4220, 4)) {
        const float cap = ldf(phys + 4220);
        if (std::isfinite(cap) && cap > 10.0f && cap < 300.0f) {
            const float target_kg = cap * (float)g_mfd.next_fuel_percent / 100.0f;
            float burn = g_mfd.fuel_kg_per_lap;
            if (burn <= 0.2f) {
                // Estimate scaled fuel burn from race distance (50% races burn ~2x per lap, etc.)
                float dist_scale = 1.0f;
                const u32 tl = g_mfd.track_logic;
                if (tl && mem::readable(tl + 0x1A24, 4) && mem::readable(tl + 0x7FC, 4)) {
                    const u32 race_laps = ld32(tl + 0x1A24);
                    const u32 track_len = ld32(tl + 0x7FC);
                    if (race_laps >= 3 && race_laps <= 100 && track_len >= 1500 && track_len <= 12000) {
                        const float full_laps = 305000.0f / (float)track_len;
                        dist_scale = std::clamp(full_laps / (float)race_laps, 1.0f, 5.0f);
                    }
                }
                burn = (cap / 42.0f) * dist_scale;
            }
            const int laps = std::max(1, (int)std::lround(target_kg / burn));
            char buf[32];
            snprintf(buf, sizeof(buf), "%d%% (~%dL)", g_mfd.next_fuel_percent, laps);
            return buf;
        }
    }
    return std::to_string(g_mfd.next_fuel_percent) + "% TANK";
}

void push_menu_overlay(u32 car, u32 phys, const char* custom_note, u64 popup_ms) {
    sync_mfd_live_values(car, phys);
    g_mfd.ov.visible = true;
    g_mfd.ov.menu_mode = true;
    g_mfd.ov.cursor = g_mfd.cursor;
    g_mfd.ov.fuel_label = format_fuel_label(phys);
    if (custom_note && *custom_note) {
        g_mfd.ov.note = custom_note;
    } else {
        const std::string eng = format_engine_telemetry(phys);
        const char* need = (hle_tyre_rule_enabled() && g_rule.pit_stops_active) ? missing_compound_label() : nullptr;
        if (!eng.empty()) {
            g_mfd.ov.note = eng;
        } else if (need) {
            char buf[64];
            snprintf(buf, sizeof(buf), "2007 Rule: need %s", need);
            g_mfd.ov.note = buf;
        } else {
            g_mfd.ov.note = "U/D Select   L/R Adjust";
        }
    }
    g_mfd.ov.popup_until_us = popup_ms ? (time_usec() + popup_ms * 1000ull) : 0;
    overlay::set_mfd_state(g_mfd.ov);
}

void set_next_tyre(NextTyre target, bool toggle_to_auto, bool show_quick_card = true) {
    if (toggle_to_auto && g_mfd.next_tyre == target) {
        g_mfd.next_tyre = NextTyre::Auto;
    } else {
        g_mfd.next_tyre = target;
    }
    LOG_I("mfd: next pit tyre -> %s", tyre_label(g_mfd.next_tyre));
    if (!show_quick_card) return;
    char note[64];
    const char* need = (hle_tyre_rule_enabled() && g_rule.pit_stops_active) ? missing_compound_label() : nullptr;
    if (g_mfd.next_tyre == NextTyre::Auto) {
        if (need) snprintf(note, sizeof(note), "AUTO | 2007 Rule: need %s", need);
        else snprintf(note, sizeof(note), "AUTO (weather selection)");
    } else {
        if (need) snprintf(note, sizeof(note), "Next pit: %s | Need %s", tyre_label(g_mfd.next_tyre), need);
        else snprintf(note, sizeof(note), "Next pit: %s (%s again = AUTO)",
                      tyre_label(g_mfd.next_tyre), tyre_dir_hint(g_mfd.next_tyre));
    }
    push_tyre_overlay(note, 4000);
}

void apply_tyre_delta(int delta, bool show_quick_card = true) {
    constexpr NextTyre order[5] = {NextTyre::Auto, NextTyre::Soft, NextTyre::Hard, NextTyre::Inter, NextTyre::Wet};
    int cur = 0;
    for (int i = 0; i < 5; i++) {
        if (order[i] == g_mfd.next_tyre) { cur = i; break; }
    }
    int v = (cur + delta) % 5;
    if (v < 0) v += 5;
    set_next_tyre(order[v], false, show_quick_card);
}

void apply_bias_delta(u32 car, u32 phys, int delta) {
    if (!car || !phys || !mem::readable(phys + 2396, 4)) return;
    const auto steps = build_bias_ladder(car, !g_mfd.bias_logged);
    g_mfd.bias_logged = true;
    if (steps.empty()) return;

    const float cur = ldf(phys + 2396);
    int idx = 1;
    float best_d = 1e9f;
    for (int i = 0; i < (int)steps.size(); i++) {
        const float d = std::fabs(steps[i].val - cur);
        if (d < best_d) { best_d = d; idx = i; }
    }
    const int next_idx = std::clamp(idx + delta, 0, (int)steps.size() - 1);
    const BiasStep& chosen = steps[next_idx];

    stf(phys + 2396, chosen.val);
    if (mem::readable(car + 0x180, 1)) st8(car + 0x180, (u8)std::clamp(chosen.slot, 0, 2));
    LOG_I("mfd: brake bias -> %s (slot=%d val=%.3f)", chosen.label.c_str(), chosen.slot, chosen.val);
}

void apply_tc_delta(u32 car, u32 phys, int delta, bool wrap, bool show_toast) {
    if (!car || !phys || !mem::readable(phys + 2400, 4)) return;
    const auto steps = build_tc_ladder(car);
    if (steps.empty()) return;

    const float cur = std::clamp(g_user_tc_override.load() ? g_user_tc_val.load() : ldf(phys + 2400), 0.0f, 1.0f);
    int idx = 0;
    float best_d = 1e9f;
    for (int i = 0; i < (int)steps.size(); i++) {
        const float d = std::fabs(steps[i].val - cur);
        if (d < best_d) { best_d = d; idx = i; }
    }
    int next_idx = idx + delta;
    if (wrap) {
        next_idx %= (int)steps.size();
        if (next_idx < 0) next_idx += (int)steps.size();
    } else {
        next_idx = std::clamp(next_idx, 0, (int)steps.size() - 1);
    }
    const TcStep& chosen = steps[next_idx];

    g_user_tc_val.store(chosen.val);
    g_user_tc_slot.store((u8)std::clamp(chosen.slot, 0, 2));
    g_user_tc_override.store(true);
    stf(phys + 2400, chosen.val);
    if (mem::readable(car + 0x181, 1)) st8(car + 0x181, (u8)std::clamp(chosen.slot, 0, 2));
    if (mem::readable(car + 444, 1)) st8(car + 444, 0);

    const int pct = (int)std::lround(chosen.val * 100.0f);
    char val[32];
    if (pct <= 1) snprintf(val, sizeof(val), "OFF");
    else snprintf(val, sizeof(val), "%s (%d%%)", chosen.name, pct);
    LOG_I("mfd: traction control -> %s", val);
    if (show_toast) push_aid_toast("TC", val, pct > 1, 3000);
}

void apply_abs_toggle(u32 player_ctrl, u32 phys, bool show_toast) {
    if (!phys || !mem::readable(phys + 1520, 4)) return;
    u32 flags = ld32(phys + 1520);
    const bool cur_on = g_user_abs_override.load() ? g_user_abs_on.load() : ((flags & 0x10u) != 0);
    const bool new_on = !cur_on;
    g_user_abs_on.store(new_on);
    g_user_abs_override.store(true);

    flags = new_on ? (flags | 0x10u) : (flags & ~0x10u);
    st32(phys + 1520, flags);

    if (player_ctrl && mem::readable(player_ctrl + 536, 4)) {
        const u32 aids = ld32(player_ctrl + 536);
        if (aids && !(aids & 3) && mem::readable(aids + 8, 2)) {
            // sub_00153C7C / sub_001546D8 / sub_00154980: (aids+8 & 0x4) != 0 -> phys+1520 |= 0x10 (ABS ON)
            u16 bits = ld16(aids + 8);
            bits = new_on ? (u16)(bits | 0x4u) : (u16)(bits & ~0x4u);
            st16(aids + 8, bits);
        }
    }

    LOG_I("mfd: ABS -> %s", new_on ? "ON" : "OFF");
    if (show_toast) push_aid_toast("ABS", new_on ? "ON" : "OFF", new_on, 3000);
}

}  // namespace

// Called from hle_rumble.cpp inside controller_update_hook (0x3574C0) on the main PPU thread
void mfd_controller_tick(u32 ctl, bool driving) {
    g_ctl_last_us.store(time_usec());
    g_ctl_driving.store(driving);
    if (driving) g_driven_in_session.store(true);

    const MfdMode mode = mfd_mode();
    if (!driving || mode == MfdMode::off) return;

    // Suppress the game's native in-car TC (0x80) and Brake Bias (0x100) quick-change actions in ctl+0x168
    // whenever our D-Pad MFD owns them, and keep the native quick-change HUD popup (ctl+0x16C/0x170) cleared.
    if (ctl && (mode == MfdMode::menu || mode == MfdMode::quick) && mem::readable(ctl + 0x168, 12)) {
        const u32 act = ld32(ctl + 0x168);
        if (act & 0x180u) st32(ctl + 0x168, act & ~0x180u);
        if (mode == MfdMode::menu) {
            if (ld32(ctl + 0x16C) != 0) st32(ctl + 0x16C, 0);
            if (ld32(ctl + 0x170) != 0) st32(ctl + 0x170, 0);
        }
    }

    // Enforce latched TC / ABS overrides every tick so native game code never reverts them behind the MFD's back
    if (g_user_tc_override.load() || g_user_abs_override.load()) {
        const u32 pctrl = find_player_ctrl();
        const u32 car = pctrl ? ld32(pctrl + 544) : 0;
        const u32 phys = (car && !(car & 3) && mem::readable(car + 28, 4)) ? ld32(car + 28) : 0;
        if (phys) {
            if (g_user_tc_override.load() && mem::readable(phys + 2400, 4)) {
                stf(phys + 2400, g_user_tc_val.load());
                if (mem::readable(car + 0x181, 1)) st8(car + 0x181, g_user_tc_slot.load());
            }
            if (g_user_abs_override.load() && mem::readable(phys + 1520, 4)) {
                const bool on = g_user_abs_on.load();
                const u32 f = ld32(phys + 1520);
                const u32 nf = on ? (f | 0x10u) : (f & ~0x10u);
                if (nf != f) st32(phys + 1520, nf);
                if (pctrl && mem::readable(pctrl + 536, 4)) {
                    const u32 aids = ld32(pctrl + 536);
                    if (aids && !(aids & 3) && mem::readable(aids + 8, 2)) {
                        const u16 bits = ld16(aids + 8);
                        const u16 nb = on ? (u16)(bits | 0x4u) : (u16)(bits & ~0x4u);
                        if (nb != bits) st16(aids + 8, nb);
                    }
                }
            }
        }
    }
}

// Called from host_sdl.cpp UI thread on F5 / F6 / F7 key presses
void mfd_key_tyre(int delta) {
    if (mfd_mode() == MfdMode::off) return;
    g_kb_tyre_delta.fetch_add(delta);
}
void mfd_key_tc() {
    if (mfd_mode() == MfdMode::off) return;
    g_kb_tc_step.fetch_add(1);
}
void mfd_key_abs() {
    if (mfd_mode() == MfdMode::off) return;
    g_kb_abs_toggle.fetch_add(1);
}

// Called from hle_misc.cpp inside cellPadGetData on every pad poll
void mfd_pad_filter(host::PadState& s) {
    const MfdMode mode = mfd_mode();
    if (mode == MfdMode::off && !hle_tyre_rule_enabled()) return;

    const u64 now = time_usec();
    if (s.digital1 & 0x08u) g_mfd.pause_guard_until_us = now + 300000ull;

    const u32 tl = mem::readable(kTrackLogicPtr, 4) ? ld32(kTrackLogicPtr) : 0;
    const u32 tick = mem::readable(kSessionTickAddr, 4) ? ld32(kSessionTickAddr) : 0;
    const u32 player_ctrl = tl ? find_player_ctrl() : 0;
    const u32 car = player_ctrl ? ld32(player_ctrl + 544) : 0;
    const u32 phys = (car && !(car & 3) && mem::readable(car + 28, 4)) ? ld32(car + 28) : 0;

    if (!tl || !car || !phys || tl != g_mfd.track_logic || car != g_mfd.human_car) {
        if (g_mfd.track_logic || g_mfd.human_car || g_mfd.next_tyre != NextTyre::Auto)
            reset_mfd_session(tl, car);
        else {
            g_mfd.track_logic = tl;
            g_mfd.human_car = car;
        }
        g_mfd.last_tick = tick;
        g_mfd.last_tick_us = 0;
        g_mfd.dpad_armed = ((s.gp_dpad & 0xF0u) == 0);
        g_mfd.dpad_hold_dir = 0;
        g_mfd.dpad_hold_since_us = 0;
        g_mfd.dpad_zero_since_us = 0;
        return;
    }

    if (tick != g_mfd.last_tick) {
        if (g_mfd.last_tick > 60 && tick + 30 < g_mfd.last_tick) reset_mfd_session(tl, car);
        g_mfd.last_tick = tick;
        if (tick > 0) g_mfd.last_tick_us = now;
    }

    const u32 c104 = mem::readable(car + 0x68, 4) ? ld32(car + 0x68) : 0;
    const u32 f0 = mem::readable(car + 0xF0, 4) ? ld32(car + 0xF0) : 0;
    const u32 pit_state = (c104 >> 28) & 0xFu;   // 0=track, 1=pit entry, 2=pit lane, 3/4=box, 5=pit exit
    const bool finished_or_dnf = ((c104 & 0x0C000000u) != 0) || ((f0 & 0x8000u) != 0);

    // Finalize interactive pit-stop MFD fuel target on pit-box exit (if player asked for more fuel
    // than the native interactive hose duration pumped) and track live fuel burn per lap on track.
    if (phys && mem::readable(phys + 4220, 4)) {
        const float cur_fuel = ldf(phys + 2408);
        const float cap_fuel = ldf(phys + 4220);
        if (g_mfd.interactive_fuel_active && (pit_state == 5 || pit_state == 0)) {
            if (std::isfinite(cur_fuel) && std::isfinite(cap_fuel) && cap_fuel > 0.0f &&
                g_mfd.interactive_fuel_target > cur_fuel && g_mfd.interactive_fuel_target <= cap_fuel) {
                stf(phys + 2408, g_mfd.interactive_fuel_target);
                LOG_I("mfd: interactive pit fuel topped up -> %.2f / %.2f kg (%d%%)",
                      g_mfd.interactive_fuel_target, cap_fuel, g_mfd.next_fuel_percent);
            } else {
                LOG_I("mfd: interactive pit fuel finalized -> %.2f / %.2f kg (%d%%)",
                      cur_fuel, cap_fuel, g_mfd.next_fuel_percent);
            }
            g_mfd.interactive_fuel_active = false;
            g_mfd.fuel_ref_kg = 0.0f;
        }
        if (pit_state == 0 && !finished_or_dnf && std::isfinite(cur_fuel) && cur_fuel > 0.0f &&
            mem::readable(phys + 4032, 4)) {
            const float odo = ldf(phys + 4032);
            if (std::isfinite(odo) && odo >= 0.0f) {
                if (g_mfd.fuel_ref_kg <= 0.0f || cur_fuel > g_mfd.fuel_ref_kg + 0.5f || odo < g_mfd.fuel_ref_odo) {
                    g_mfd.fuel_ref_kg = cur_fuel;
                    g_mfd.fuel_ref_odo = odo;
                } else if (odo - g_mfd.fuel_ref_odo >= 800.0f && g_mfd.fuel_ref_kg - cur_fuel > 0.1f) {
                    u32 track_len = 5000;
                    if (tl && mem::readable(tl + 0x7FC, 4)) {
                        const u32 l = ld32(tl + 0x7FC);
                        if (l >= 1500 && l <= 12000) track_len = l;
                    }
                    const float burn_per_m = (g_mfd.fuel_ref_kg - cur_fuel) / (odo - g_mfd.fuel_ref_odo);
                    const float per_lap = burn_per_m * (float)track_len;
                    if (std::isfinite(per_lap) && per_lap > 0.3f && per_lap < 25.0f) {
                        g_mfd.fuel_kg_per_lap = per_lap;
                    }
                }
            }
        }
    }

    // 2007+ Two-Compound Rule monitoring during Races (even if MFD mode is off)
    if (hle_tyre_rule_enabled() && is_race_session_mfd(car)) {
        // Activate pit-stop tracking immediately on lap 1 whenever native tyre wear (phys+0x1148 bit 1)
        // or planned stops (car+0x9F) is active, without waiting for an AI car to pit first.
        if (!g_rule.pit_stops_active) {
            const bool wear_on = phys && mem::readable(phys + 0x1148, 4) && ((ld32(phys + 0x1148) & 0x2u) != 0);
            const bool has_stops = mem::readable(car + 0x9F, 1) && (ld8(car + 0x9F) > 0);
            if (wear_on || has_stops) g_rule.pit_stops_active = true;
        }
        if (g_rule.pit_stops_active && !g_rule.wet_waived) {
            // Observe the player's live mounted tyre directly from physics wear-rate (phys + 0x37C:
            // Hard ~0.070, Soft ~0.085, Inter ~0.35, Wet ~0.7875), which is always populated on track
            // even when starting tyres were set in garage/quali without going through 0x10D3E8.
            if (pit_state == 0 && !finished_or_dnf && phys && mem::readable(phys + 0x37C, 4)) {
                const float orig_hi = ldf(phys + 0x37C);
                if (std::isfinite(orig_hi) && orig_hi > 0.001f) {
                    if (orig_hi >= 0.20f) {
                        g_rule.wet_waived = true;
                        LOG_I("tyre_rule: detected player on-track WET/INTER (hi=%.3f) -> dry two-compound rule waived",
                              orig_hi);
                    } else {
                        const bool is_soft = (orig_hi >= 0.080f);
                        bool changed = false;
                        if (is_soft && !g_rule.human_used_soft) {
                            g_rule.human_used_soft = true;
                            changed = true;
                        } else if (!is_soft && !g_rule.human_used_hard) {
                            g_rule.human_used_hard = true;
                            changed = true;
                        }
                        if (changed) {
                            LOG_I("tyre_rule: detected player on-track %s (hi=%.3f, used S=%d H=%d)",
                                  is_soft ? "SOFT" : "HARD", orig_hi,
                                  g_rule.human_used_soft ? 1 : 0, g_rule.human_used_hard ? 1 : 0);
                            if (g_rule.human_used_soft && g_rule.human_used_hard && !g_rule.satisfied_toast) {
                                g_rule.satisfied_toast = true;
                                push_rule_banner(overlay::PenaltySeverity::Info, "2007 TYRE RULE SATISFIED",
                                                 "Both Soft & Hard compounds used", 4500);
                            }
                        }
                    }
                }
            }
            if (!g_rule.wet_waived && track_wetness_mfd() >= 0.25f) {
                g_rule.wet_waived = true;
                LOG_I("tyre_rule: track wetness >= 25%% -> mandatory dry two-compound rule waived");
            } else if (!g_rule.wet_waived) {
                const char* need = missing_compound_label();
                const u32 total_laps = race_total_laps_mfd();
                const int cur_lap = mem::readable(car + 0x5C, 2) ? (int)(s16)ld16(car + 0x5C) : 0;
                const bool race_finished = ((c104 & 0x08000000u) != 0) || (total_laps >= 2 && cur_lap > (int)total_laps);
                if (need && !g_rule.late_warn_shown && total_laps >= 3 && cur_lap >= (int)total_laps - 1 && !race_finished) {
                    g_rule.late_warn_shown = true;
                    char msg[80];
                    snprintf(msg, sizeof(msg), "Fit %s tyres before the finish or face DSQ", need);
                    LOG_I("tyre_rule: penultimate lap warning - player still needs %s", need);
                    push_rule_banner(overlay::PenaltySeverity::Warning, "2007 TYRE RULE", msg, 6000);
                }
                if (race_finished && !g_rule.finish_checked) {
                    g_rule.finish_checked = true;
                    if (need) {
                        char msg[80];
                        snprintf(msg, sizeof(msg), "Finished dry race without using %s tyres", need);
                        LOG_W("tyre_rule: VIOLATION - player finished dry race without %s compound!", need);
                        push_rule_banner(overlay::PenaltySeverity::BlackFlag, "TYRE RULE BREACH (DSQ)", msg, 10000);
                    }
                }
            }
        }
    }

    if (mode == MfdMode::off) return;

    const bool ticking = (g_mfd.last_tick_us != 0) && (now - g_mfd.last_tick_us < 75000ull);
    const u64 ctl_us = g_ctl_last_us.load();
    const bool ctl_recent = (ctl_us != 0) && (now - ctl_us < 75000ull);
    const bool player_has_car = g_ctl_driving.load() ||
                                (g_driven_in_session.load() && (pit_state == 1 || pit_state == 2));
    const bool active_driving = ctl_recent && player_has_car && ticking && !finished_or_dnf && !is_replaying() &&
                                (pit_state != 3 && pit_state != 4) &&
                                (now >= g_mfd.pause_guard_until_us) &&
                                !overlay::input_captured();

    if (!active_driving) {
        g_mfd.dpad_armed = ((s.gp_dpad & 0xF0u) == 0);
        g_mfd.dpad_hold_dir = 0;
        g_mfd.dpad_hold_since_us = 0;
        g_mfd.dpad_zero_since_us = 0;
        g_kb_tyre_delta.store(0);
        g_kb_tc_step.store(0);
        g_kb_abs_toggle.store(0);
        return;
    }

    // 1) Keyboard shortcuts (F5 tyres, F6 TC, F7 ABS)
    const bool is_menu = (mode == MfdMode::menu);
    if (int d = g_kb_tyre_delta.exchange(0); d != 0) {
        apply_tyre_delta(d, !is_menu);
        if (is_menu) { g_mfd.cursor = 0; push_menu_overlay(car, phys, nullptr, 4500); }
    }
    if (int n = g_kb_tc_step.exchange(0); n > 0) {
        for (int i = 0; i < n; i++) apply_tc_delta(car, phys, +1, true, !is_menu);
        if (is_menu) { g_mfd.cursor = 2; push_menu_overlay(car, phys, nullptr, 4500); }
    }
    if (int n = g_kb_abs_toggle.exchange(0); n > 0) {
        if (n & 1) {
            apply_abs_toggle(player_ctrl, phys, !is_menu);
            if (is_menu) { g_mfd.cursor = 3; push_menu_overlay(car, phys, nullptr, 4500); }
        }
    }

    // 2) Gamepad D-Pad handling while driving (menus, pause, garage and replays are never intercepted)
    //    Uses a strict settle + neutral-release latch so rocker D-Pad cross-talk / release bounce NEVER fires a
    //    second direction:
    //      - Single clean direction must be held steady for 25 ms with no diagonal before firing.
    //      - Any diagonal or completed trigger disarms until ALL 4 directions stay released (0) for 45 ms.
    if (mode == MfdMode::menu || mode == MfdMode::quick) {
        const u8 gp = (u8)(s.gp_dpad & 0xF0u);
        u8 fired = 0;

        if (gp == 0) {
            g_mfd.dpad_hold_dir = 0;
            g_mfd.dpad_hold_since_us = 0;
            if (!g_mfd.dpad_armed) {
                if (g_mfd.dpad_zero_since_us == 0) g_mfd.dpad_zero_since_us = now;
                else if (now - g_mfd.dpad_zero_since_us >= 45000ull) {
                    g_mfd.dpad_armed = true;
                    g_mfd.dpad_zero_since_us = 0;
                }
            }
        } else {
            g_mfd.dpad_zero_since_us = 0;
            if (g_mfd.dpad_armed) {
                if (std::popcount(gp) != 1) {
                    // Diagonal press / rocker tilt: cancel and require clean full release before next input
                    g_mfd.dpad_armed = false;
                    g_mfd.dpad_hold_dir = 0;
                    g_mfd.dpad_hold_since_us = 0;
                } else if (g_mfd.dpad_hold_dir != gp) {
                    if (g_mfd.dpad_hold_dir != 0) {
                        // Jumped directly from one axis to another without releasing: cancel until clean release
                        g_mfd.dpad_armed = false;
                        g_mfd.dpad_hold_dir = 0;
                        g_mfd.dpad_hold_since_us = 0;
                    } else {
                        g_mfd.dpad_hold_dir = gp;
                        g_mfd.dpad_hold_since_us = now;
                    }
                } else if (now - g_mfd.dpad_hold_since_us >= 25000ull) {
                    fired = gp;
                    g_mfd.dpad_armed = false;
                    g_mfd.dpad_hold_dir = 0;
                    g_mfd.dpad_hold_since_us = 0;
                }
            }
        }

        if (fired) {
            if (mode == MfdMode::menu) {
                const bool menu_open = g_mfd.ov.menu_mode && g_mfd.ov.popup_until_us != 0 && now < g_mfd.ov.popup_until_us;
                if (!menu_open) {
                    // 1st press wakes up the Car MFD safely without changing any setting accidentally
                    push_menu_overlay(car, phys, nullptr, 5000);
                } else if (fired & 0x10u) {          // D-Pad Up -> previous row
                    g_mfd.cursor = (g_mfd.cursor + 4) % 5;
                    push_menu_overlay(car, phys, nullptr, 5000);
                } else if (fired & 0x40u) {          // D-Pad Down -> next row
                    g_mfd.cursor = (g_mfd.cursor + 1) % 5;
                    push_menu_overlay(car, phys, nullptr, 5000);
                } else if (fired & 0xA0u) {          // D-Pad Left (0x80) / Right (0x20) -> adjust selected row
                    const int d = (fired & 0x20u) ? +1 : -1;
                    switch (g_mfd.cursor) {
                        case 0: apply_tyre_delta(d, false); break;
                        case 1: apply_bias_delta(car, phys, d); break;
                        case 2: apply_tc_delta(car, phys, d, false, false); break;
                        case 3: apply_abs_toggle(player_ctrl, phys, false); break;
                        case 4:
                            g_mfd.next_fuel_percent = std::clamp(g_mfd.next_fuel_percent + 5 * d, 0, 100);
                            break;
                    }
                    push_menu_overlay(car, phys, nullptr, 5000);
                }
            } else {
                // Quick 1-tap 4-way Pit Tyre mode (UP=SOFT, DOWN=HARD, LEFT=INTER, RIGHT=WET; tap again=AUTO)
                if (fired & 0x10u) set_next_tyre(NextTyre::Soft, true);
                else if (fired & 0x40u) set_next_tyre(NextTyre::Hard, true);
                else if (fired & 0x80u) set_next_tyre(NextTyre::Inter, true);
                else if (fired & 0x20u) set_next_tyre(NextTyre::Wet, true);
            }
        }

        // Strip gamepad D-Pad bits/pressures while driving so steering and original conflicting shortcuts don't fire
        if (gp) {
            s.digital1 &= (u16)~(u16)(gp & ~s.kb_dpad);
            if ((gp & 0x20u) && !(s.kb_dpad & 0x20u)) s.pressure[0] = 0;   // RIGHT
            if ((gp & 0x80u) && !(s.kb_dpad & 0x80u)) s.pressure[1] = 0;   // LEFT
            if ((gp & 0x10u) && !(s.kb_dpad & 0x10u)) s.pressure[2] = 0;   // UP
            if ((gp & 0x40u) && !(s.kb_dpad & 0x40u)) s.pressure[3] = 0;   // DOWN
        }
    } else {
        g_mfd.dpad_armed = ((s.gp_dpad & 0xF0u) == 0);
        g_mfd.dpad_hold_dir = 0;
        g_mfd.dpad_hold_since_us = 0;
        g_mfd.dpad_zero_since_us = 0;
    }
}

// 0x109BF4(physics, f1=target fuel mass): overrides pit fuel target for both
// automatic (0x121AF0 / 0x121B58) and interactive (0x5F8578) race pit stops.
bool pit_fuel_hook(PPUContext& c) {
    const u32 lr = (u32)c.lr;
    const bool is_auto = (lr == 0x121AF0u || lr == 0x121B58u);
    const bool is_interactive = (lr == 0x5F8578u);
    if (mfd_mode() == MfdMode::off || (!is_auto && !is_interactive)) return false;
    const u32 phys = (u32)c.r[3];
    if (!phys || !mem::readable(phys + 4444, 4)) return false;
    const u32 car = ld32(phys + 4444);
    if (!car || !is_human_car(car) || !is_race_session_mfd(car)) return false;
    const float capacity = ldf(phys + 4220);
    const float current = ldf(phys + 2408);
    if (!std::isfinite(capacity) || capacity <= 0.0f ||
        !std::isfinite(current) || current < 0.0f || current > capacity) return false;

    if (is_interactive) {
        if (g_mfd.human_car != car || g_mfd.next_fuel_percent <= 0) return false;
        const float target = capacity * (float)g_mfd.next_fuel_percent / 100.0f;
        if (!std::isfinite(target) || target <= 0.0f || target > capacity) return false;
        if (!g_mfd.interactive_fuel_active) {
            LOG_I("mfd: interactive pit fuel clamp active (target %.2f / %.2f kg, %d%%)",
                  target, capacity, g_mfd.next_fuel_percent);
        }
        g_mfd.interactive_fuel_active = true;
        g_mfd.interactive_fuel_target = target;
        const float req = (float)c.f[1].d;
        // Stop pumping once tank reaches MFD target (never drains existing fuel).
        c.f[1].d = std::min(req, std::max(current, target));
        return false;
    }

    float target = (float)c.f[1].d;
    if (g_mfd.human_car == car && g_mfd.next_fuel_percent > 0) {
        target = capacity * (float)g_mfd.next_fuel_percent / 100.0f;
    } else if (lr == 0x121B58u && mem::readable(car + 159, 1)) {
        // The unplanned-stop path requests fuel to the finish. Reuse the next
        // planned stint load when a strategy entry is still available.
        const unsigned next = ld8(car + 141);
        const unsigned stops = ld8(car + 159);
        if (stops > 4 || next >= stops) return false;
        target = ldf(car + 164 + 4 * next);
    } else {
        return false;
    }
    if (!std::isfinite(target) || target <= 0.0f || target > capacity) return false;
    c.f[1].d = std::max(current, target);
    LOG_I("mfd: pit fuel target %.2f / %.2f, current %.2f", (float)c.f[1].d, capacity, current);
    return false; // Continue through the native capacity clamp/setter.
}

// 0x10D3E8(carPhys, tyre_type, dry_compound, skip_if_unchanged):
// Native tyre mount routine called at session/grid start and on pit stops by both sub_00121870 (auto pit stop,
// lr=0x121A34) and sub_005F833C (interactive pit stop, lr=0x5F84DC).
//   1) Overrides the human player's pit-stop tyre choice when selected via MFD (F1CE_ONTRACK_MFD).
//   2) When F1CE_TYRE_RULE=2007 is enabled, splits AI dry tyres across Soft and Hard at grid start & pit stops
//      (so 100% of AI cars use both dry compounds in dry races) and tracks/enforces the rule for the human player.
bool tyre_mount_hook(PPUContext& c) {
    static thread_local bool inside = false;
    const bool mfd_on = (mfd_mode() != MfdMode::off);
    const bool rule_on = hle_tyre_rule_enabled();
    const bool realistic_2006 = hle_2006_tyres_enabled();
    if (inside || (!mfd_on && !rule_on && !realistic_2006)) return false;

    const u32 lr = (u32)c.lr;
    const bool is_pit = (lr == 0x121A34u || lr == 0x5F84DCu);

    const u32 phys = (u32)c.r[3];
    if (!phys || (phys & 3) || !mem::readable(phys + 4444, 4)) return false;
    const u32 car = ld32(phys + 4444);
    if (!car || (car & 3)) return false;

    const bool human = is_human_car(car);
    const u32 tl = mem::readable(kTrackLogicPtr, 4) ? ld32(kTrackLogicPtr) : 0;
    if (rule_on && tl && tl != g_rule.track_logic) reset_tyre_rule(tl);

    u32 tyre_type = (u32)c.r[4];   // 0=Dry, 1=Inter, 2=Wet
    u32 dry_comp = (u32)c.r[5];    // 0=Hard, 1=Soft
    bool modified = false;

    // 1) Human MFD pit-stop override
    NextTyre mfd_chosen = NextTyre::Auto;
    if (human && is_pit && mfd_on && g_mfd.next_tyre != NextTyre::Auto) {
        mfd_chosen = g_mfd.next_tyre;
        switch (mfd_chosen) {
            case NextTyre::Hard:  tyre_type = 0; dry_comp = 0; modified = true; break;
            case NextTyre::Soft:  tyre_type = 0; dry_comp = 1; modified = true; break;
            case NextTyre::Inter: tyre_type = 1; dry_comp = 0; modified = true; break;
            case NextTyre::Wet:   tyre_type = 2; dry_comp = 0; modified = true; break;
            default: break;
        }
        if (modified) {
            c.r[4] = tyre_type;
            c.r[5] = dry_comp;
            c.r[6] = 0;   // force full mount (reset wear/temp, clear punctures, reload dynamics & tread)
            LOG_I("mfd: pit stop mounting %s tyres (type=%u comp=%u, lr=0x%X)",
                  tyre_label(mfd_chosen), tyre_type, dry_comp, lr);
        }
    }

    if (realistic_2006 && !human && tyre_type == 0 && tl &&
        mem::readable(tl + 2056, 8) && mem::readable(car + 0x9F, 1)) {
        // 0x121898 rotates out the two highest bits before testing bit 61.
        const bool race = (ld64(tl + 2056) & (1ull << 61)) != 0;
        const unsigned stops = ld8(car + 0x9F);
        const u32 compound = !race || stops >= 2 ? 1u : 0u;
        LOG_I("tyre_rule 2006: AI slot %u %s, %u planned stops, %s%s", ld32(car + 0x6C),
              race ? "race" : "non-race", stops, compound ? "Soft" : "Hard", is_pit ? " (pit)" : "");
        if (compound != dry_comp) {
            c.r[5] = compound;  // native 0x10D51C checks the mounted dry compound too
            modified = true;
        }
    }

    // 2) 2007+ Two-Compound Rule: AI dry Soft/Hard assignment (grid start & pit stops) + human compound tracking
    if (rule_on && is_race_session_mfd(car)) {
        const u8 total_stops = mem::readable(car + 0x9F, 1) ? ld8(car + 0x9F) : 0;
        if (total_stops > 0 || is_pit) g_rule.pit_stops_active = true;

        if (!human && tyre_type == 0 && total_stops > 0 && mem::readable(car + 0x6C, 4)) {
            const u32 slot = ld32(car + 0x6C);
            if (slot < 22) {
                if (!is_pit) {
                    // Race grid start: 2/3-stoppers favour Soft (~65%), 1-stoppers favour Hard (~65%)
                    const u32 h = (slot * 2654435761u) ^ g_rule.race_seed;
                    const u32 pct = h % 100u;
                    const u32 soft_chance = (total_stops >= 2) ? 65u : 35u;
                    dry_comp = (pct < soft_chance) ? 1u : 0u;
                    c.r[5] = dry_comp;
                    c.r[6] = 0;
                    modified = true;
                    g_rule.ai_cur_comp[slot] = (u8)dry_comp;
                    if (dry_comp == 1) { g_rule.ai_used_soft[slot] = true; g_rule.ai_start_soft_cnt++; }
                    else { g_rule.ai_used_hard[slot] = true; g_rule.ai_start_hard_cnt++; }
                    if (g_rule.ai_start_soft_cnt + g_rule.ai_start_hard_cnt == 21) {
                        LOG_I("tyre_rule: AI grid split -> %d Soft, %d Hard",
                              g_rule.ai_start_soft_cnt, g_rule.ai_start_hard_cnt);
                    }
                } else if (lr == 0x121A34u) {
                    // AI dry pit stop: guarantee both Soft and Hard are used by the final stop
                    const u8 stops_done = mem::readable(car + 0x8D, 1) ? ld8(car + 0x8D) : 0;
                    const bool final_stop = (stops_done + 1 >= total_stops);
                    if (final_stop) {
                        if (!g_rule.ai_used_soft[slot]) dry_comp = 1u;
                        else if (!g_rule.ai_used_hard[slot]) dry_comp = 0u;
                        else dry_comp = 1u;   // sprint to the flag on Soft if both already used
                    } else {
                        // Intermediate stop (2/3-stoppers): alternate from current compound
                        dry_comp = (g_rule.ai_cur_comp[slot] == 1u) ? 0u : 1u;
                    }
                    c.r[5] = dry_comp;
                    c.r[6] = 0;
                    modified = true;
                    g_rule.ai_cur_comp[slot] = (u8)dry_comp;
                    if (dry_comp == 1) g_rule.ai_used_soft[slot] = true;
                    else g_rule.ai_used_hard[slot] = true;
                    LOG_I("tyre_rule: AI slot %u pit #%u/%u -> %s (used S=%d H=%d)",
                          slot, (u32)stops_done + 1, (u32)total_stops,
                          dry_comp ? "SOFT" : "HARD",
                          g_rule.ai_used_soft[slot] ? 1 : 0, g_rule.ai_used_hard[slot] ? 1 : 0);
                }
            }
        } else if (human) {
            if (tyre_type == 1 || tyre_type == 2) {
                g_rule.wet_waived = true;
                LOG_I("tyre_rule: player fitted %s -> dry two-compound rule waived",
                      tyre_type == 1 ? "INTER" : "WET");
            } else if (tyre_type == 0) {
                if (dry_comp == 1) g_rule.human_used_soft = true;
                else g_rule.human_used_hard = true;
                LOG_I("tyre_rule: player mounted %s (used S=%d H=%d, pit=%d)",
                      dry_comp ? "SOFT" : "HARD",
                      g_rule.human_used_soft ? 1 : 0, g_rule.human_used_hard ? 1 : 0, is_pit ? 1 : 0);
                if (is_pit && g_rule.pit_stops_active && !g_rule.wet_waived &&
                    g_rule.human_used_soft && g_rule.human_used_hard && !g_rule.satisfied_toast) {
                    g_rule.satisfied_toast = true;
                    push_rule_banner(overlay::PenaltySeverity::Info, "2007 TYRE RULE SATISFIED",
                                     "Both Soft & Hard compounds used", 4500);
                }
            }
        }
    }

    if (!modified) return false;

    inside = true;
    if (sub_0010D3E8) sub_0010D3E8(c);
    inside = false;

    if (mfd_chosen != NextTyre::Auto) {
        g_mfd.next_tyre = NextTyre::Auto;
        char note[64];
        snprintf(note, sizeof(note), "Fitted %s tyres!", tyre_label(mfd_chosen));
        if (mfd_mode() == MfdMode::menu) push_menu_overlay(car, phys, note, 4500);
        else push_tyre_overlay(note, 4500);
    }
    return true;
}
