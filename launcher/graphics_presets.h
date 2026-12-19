// Graphics presets, shared by the launcher (options.cpp) and the game's Display Settings menu (runtime/hle_settings.cpp):
// values of the PRESET_ENVS options (nullptr: the default choice), in the order of PRESET_NAMES; "custom" is the last
// name and has no row here (its values are the [custom preset] section of f1ce_launcher.ini, "" for the default).
// Measured on the 1080p grid (2026-11-10): Low/Medium/Original within noise, High ~-9 fps at 60.
#pragma once

inline const char* const PRESET_ENVS[] = {"F1CE_MSAA",    "F1CE_SHADOW_RES", "F1CE_CUBE_HZ",     "F1CE_CUBE_RES",
                                          "F1CE_TEX_RES", "F1CE_CAR_LOD",    "F1CE_MOTION_BLUR", "F1CE_HEAT_HAZE"};
constexpr int PRESET_N = sizeof(PRESET_ENVS) / sizeof(PRESET_ENVS[0]);
inline const char* const PRESETS[][PRESET_N] = {
    {nullptr, "1", nullptr, "1", nullptr, nullptr, nullptr, nullptr},   // Original
    {"2", "0.5", "15", "0.5", "2", "0.5", "0", "0"},                    // Low
    {"2", "1", "20", "1", "1", nullptr, nullptr, nullptr},              // Medium
    {"8", "2", "0", "2", nullptr, "2", nullptr, nullptr},               // High
};
constexpr int PRESET_CUSTOM = sizeof(PRESETS) / sizeof(PRESETS[0]);
inline const char* const PRESET_NAMES[PRESET_CUSTOM + 1] = {"original", "low", "medium", "high", "custom"};
inline const char* const CUSTOM_SECTION = "custom preset";
