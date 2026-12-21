#pragma once

#include <cstdint>

struct SuspendReliabilitySlot {
    uint8_t valid = 0;
    uint8_t fault = 0;        // reliability2006::Fault
    uint8_t activated_id = 0; // 0=none, 1=engine, 2=gearbox, 3=suspension
    uint8_t result_logged = 0;
    double fraction = 0.0;
};

struct SuspendPenaltySnapshot {
    uint8_t valid = 0;
    uint8_t dt_active = 0;
    uint8_t in_pit_lane = 0;
    uint8_t dq_issued = 0;
    uint8_t gb_active = 0;
    uint8_t gb_must_yield_pos = 0;
    uint8_t career_engine_dnf = 0;
    uint8_t player_engine_blown = 0;
    int32_t warnings = 0;
    int32_t dt_deadline_lap = 0;
    int32_t last_banner_laps_left = -999;
    int32_t gb_entry_pos = 0;
    float gb_remaining_s = 0.0f;
    float gb_initial_s = 0.0f;
    uint8_t has_rel_grid = 0;
    uint8_t pad[3] = {};
    SuspendReliabilitySlot rel[22] = {};
};

struct SuspendMfdSnapshot {
    uint8_t valid = 0;
    uint8_t user_tc_override = 0;
    uint8_t user_tc_slot = 0;
    uint8_t user_abs_override = 0;
    uint8_t user_abs_on = 0;
    uint8_t pit_stops_active = 0;
    uint8_t human_used_hard = 0;
    uint8_t human_used_soft = 0;
    uint8_t wet_waived = 0;
    uint8_t satisfied_toast = 0;
    uint8_t late_warn_shown = 0;
    uint8_t finish_checked = 0;
    uint8_t next_wing_repair = 0;
    int32_t cursor = 0;
    int32_t next_tyre = 0;
    int32_t next_fuel_laps = 0;
    float user_tc_val = 0.0f;
    uint8_t ai_used_hard[22] = {};
    uint8_t ai_used_soft[22] = {};
    uint8_t ai_cur_comp[22] = {};
    int32_t ai_start_soft_cnt = 0;
    int32_t ai_start_hard_cnt = 0;
};

struct SuspendWeatherSnapshot {
    uint8_t valid = 0;
    uint8_t pad[3] = {};
    float wetness = 0.0f;
    uint8_t race_slot[752] = {};
};

void hle_penalties_export_suspend(SuspendPenaltySnapshot& out);
void hle_penalties_import_suspend(const SuspendPenaltySnapshot& in);
void hle_mfd_export_suspend(SuspendMfdSnapshot& out);
void hle_mfd_import_suspend(const SuspendMfdSnapshot& in);
void hle_weather_export_suspend(SuspendWeatherSnapshot& out);
void hle_weather_import_suspend(const SuspendWeatherSnapshot& in);
void hle_weather_apply_pending_resume();
void hle_career_suspend_on_save_ok();
