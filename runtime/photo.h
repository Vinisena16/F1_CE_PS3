// Photo Mode (hle_photo.cpp; how it works is described there). The interface to the renderers, the overlay, the input
// layer and the game hooks.
#pragma once
#include "host.h"
#include "ppu_runtime.h"

#include <string>
#include <vector>

namespace photo {
bool active();        // Photo Mode or Environment Mode is on: the scene stands still, the pad and keyboard belong to it (any thread)
bool environment();   // it is Environment Mode (custom_env.h): the picture as the race shows it, no multiple exposure
void request_toggle();   // the P key (any thread); acts in a replay or while the pause menu is open

// ---- game side (the main PPU thread)
bool ticks(PPUContext& c);              // before the frame's ticks: true = Photo Mode has the frame (0 ticks)
void car_substep(u32 car);              // a physics substep of a car starts: its pose is noted (for its velocity)
void projection(u32 matrix);            // a picture camera's projection matrix was built: lens and pixel shift
void exposure(double& target, double& adapted, float geometry, float range);   // the scene luminance (hle_exposure.cpp)
bool lod0_only();                       // CAR DETAIL is LOD0 ONLY: every car at its level of detail 0 (car_lod_hook)
bool lua(const std::string& name, bool& value);   // os.getenv("F1CE_PHOTO:<what>") of the pause menu's patch
void pad_filter(host::PadState& s);     // what the game reads of the pad and the wheel's buttons: nothing
void wheel_filter(u32& buttons);
bool replay_latch(u32 buttons);          // Photo Mode was just left and its last button is still held: not one for the replay bar
void queue_flip(u64 n);                 // cellGcmSetFlip number n: what this frame is for Photo Mode

// the game's cameras (playercam_update_hook)
enum { CAM_GAME = -2, CAM_OWN = -1 };   // camera_id: as without this mode; the replay's own; else a race camera id
int camera_id();
u32 camera_car();                       // the physics car the camera belongs to, 0: the one it is on
void note_camera(int id, bool replay);  // what it shows, noted while the mode is off

// ---- renderer side (the RSX thread)
struct Frame {
    enum State : u8 { OFF, LIVE, SAMPLE, HOLD };   // LIVE: shown alone; SAMPLE: averaged with those before it; HOLD: the
    State state = OFF;                             // picture is finished, the frame is not looked at
    u32 index = 0, count = 1;                      // sample number (0 = the LIVE frames) of how many
    u32 picture = 0;                               // changes with each new picture (camera or setting changed)
    float jx = 0, jy = 0;                          // where the picture was shifted, in its pixels (right, up)
};
void begin_flip(u64 n);     // the renderer reaches flip number n
const Frame& frame();       // of the flip being shown
bool skip_present();        // this sample does not need to reach the screen (the display's refresh is the limit then)
bool turbo();               // samples are being drawn: no frame limit (hle_gcm.cpp's vblank)
bool hide_draw(u32 offset, bool blend, bool depth_test, u64 fh);   // the game's interface (as rsx::hud_draw) is left out
bool dry_lens();            // the rain's water drops on the glass are left out (gfx_skip_program)
void lost();                // the averaged picture was lost (new size): start again
bool capture_due(u32 have);   // the picture shown (have samples) is to be saved now
void captured(std::vector<u32>&& argb, u32 w, u32 h);      // host ARGB, top row first: written as a PNG in the background

// The look: fragment shader constants (photo_glsl() in rsx_common.cpp), the picture in linear light
struct Look {
    float sharpen = 0, contrast = 1, saturation = 1, vignette = 0;
    float lift[3] = {}, grain = 0;
    float gain[3] = {1, 1, 1};
    float gamma[3] = {1, 1, 1};
    float sepia = 0;               // 0..1: the brown of what saturation takes the colour from
};
Look look();

// The rows of the FILTERS tab, for a photo and for a custom environment (custom_env.h)
struct Filters {
    int filter = 0;
    float strength = 100, ev = 0, contrast = 100, saturation = 100, temp = 0, vignette = 0, grain = 0, sharp = 0;
    bool operator==(const Filters&) const = default;
};
Look make_look(const Filters& f);        // (without ev, which acts on the scene luminance)
const char* filter_name(int i);
int filter_index(const std::string& name);   // 0 (NONE) when unknown
}  // namespace photo
