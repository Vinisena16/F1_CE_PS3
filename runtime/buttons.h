// The button icons shown in the game ("Buttons Style", F1CE_BUTTONS; buttons.cpp): which controller they are for, what
// each pad control is called on it, and the pictures the renderers use in place of the game's icon textures.
#pragma once
#include "button_glyphs.h"
#include "ppu_runtime.h"
#include "wheel_config.h"

#include <string>
#include <vector>

namespace buttons {
// ---- the controllers (the window's thread: host_sdl.cpp, wheel_sdl.cpp)
void configure(const inputcfg::Config& in, const wheelcfg::Config& w);   // the keyboard, gamepad and wheel bindings
void pad_connected(SDL_GamepadType type, const char* name);   // the pad in use changed: its icons from now on
void pad_removed();                                // no pad is left
void wheel_connected(const wheelcfg::Config& w, const char* name);   // the wheel and its button numbers
void wheel_removed();
enum Device { KEYBOARD, PAD, WHEEL };
void test_devices();                               // F1CE_BUTTONS_TEST, every pass of the event loop
void used(Device d);                               // it gave input: with the automatic style the icons follow

// ---- what to show (any thread)
glyphs::Style style();       // F1CE_BUTTONS, else the device used last
glyphs::Style pad_style();   // the same for hints about the gamepad while the keyboard was used last
bool forced();               // F1CE_BUTTONS is set
glyphs::Glyph glyph(inputcfg::Control c, glyphs::Style s);   // what triggers this pad control
std::string controller_name(const std::string& game);   // for the Controls menu; game: the game's "SIXAXIS..." text
u32 version();               // changes when any icon does

// ---- the game's icon textures (the renderers)
// which one this DXT5 picture is, 0: none (by its contents, so a mod pack's own icons are left alone)
u32 texture_id(const u8* p, u32 w, u32 h);
struct Picture {
    struct Level { u32 w, h; std::vector<u32> px; };   // RGBA8, straight alpha, rows in the game's order
    std::vector<Level> levels;
};
// the picture to show in its place (p: the game's own); false: the game's own is right (PlayStation style)
bool picture(u32 id, const u8* p, u32 levels, Picture& out);
}  // namespace buttons
