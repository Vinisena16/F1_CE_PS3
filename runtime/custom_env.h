// Custom environments (Environment Mode, hle_photo.cpp): the light (a preset and changes to its values: custom_light.cpp), a
// filter over the race's picture, the water drops on the glass. How it works: custom_env.cpp.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "photo.h"
#include "ppu_runtime.h"

namespace custom_env {
struct Settings {
    photo::Filters f;
    float sun = 100;      // sunlight, percent
    int range = 0;        // the sun exposure range: 0 the launcher's option / F9, else range_value()
    int droplets = 1;     // the rain's water drops on the glass
    std::string base;     // the light underneath: afternoon, sunset or a preset folder
    std::map<std::string, std::vector<float>> light;   // its values changed by the player, by their names in the game's files
    bool operator==(const Settings&) const = default;
};
extern Settings cur;      // what is shown (main thread); apply() after a change
void apply();
bool changed();           // cur is not what was loaded or saved last
int range_count();        // choices of Settings::range
std::string range_text(int i);

// ---- files (main thread)
std::string load(bool tt);          // the race's / Time Trial's file into cur; returns its Base ("" when there is none)
void track(bool tt, bool custom, const std::string& base);   // a track is being loaded, with the light `base`: without a
                                    // custom environment cur is the neutral one
void reset();                       // cur as in the original game
bool save(bool tt);                 // cur becomes the race's / Time Trial's custom environment, chosen from now on
void reload();                      // cur as it was when the track was loaded or it was last saved

// ---- the light (custom_light.cpp; main thread)
std::vector<std::string> presets();                     // what Settings::base can be
std::string preset_text(const std::string& base);
void set_base(const std::string& base);                 // the preset as it is, without changes
bool light_known(const std::string& key);
float light(const std::string& key, int i);             // a value in force; i: which of its numbers, -1 the largest
void set_light(const std::string& key, int i, float v); // -1: all of them, in proportion
void clear_light(const std::string& key);               // as in the preset
void sun_angles(float* height, float* heading);         // degrees; Lights.Sun Direction
void set_sun_angles(float height, float heading);
void light_track(bool tt);          // a track is being loaded
void light_view();                  // a race camera was set
bool light_ready();                 // the values of the track loaded are known
void light_apply(PPUContext& c);    // cur.base and cur.light to the game (calls it)
void sun_changed();                 // the sun's colour was written

// ---- the game's hooks (main thread)
void view();                        // the race's camera was set for the frame being built
void queue_flip(u64 n);             // cellGcmSetFlip number n
float exposure_range(float option); // the sun exposure range in force
float exposure_gain();              // EXPOSURE as a factor
void sun();                  // scales the sunlight of the game's environment object
void range_follow();                // F9: the option counts again

// ---- renderers (the RSX thread)
void begin_flip(u64 n);             // flip number n is reached
bool look_due(u32 offset, bool blend, bool depth_test, u64 fh);   // before a draw: the look goes over the picture now
bool streaks(u64 fh);               // the program of the rain's streaks over the picture
bool look_due_flip();               // at the flip: it was not drawn yet
photo::Look look();
float grain_seed();
bool dry_lens();
}  // namespace custom_env
