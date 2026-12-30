// The launcher's Steering Wheel section (wheel_page.cpp): the [wheel] settings of runtime/wheel_config.h as rows,
// with the wheel's live input above them and force-feedback tests; the wheel itself: wheel_device.cpp.
#pragma once
#include <SDL3/SDL_joystick.h>

#include <string>

class Ini;

namespace wheel {
void start(const Ini& ini);   // loads [wheel] and starts the wheel's thread (SDL's joystick subsystem must run)
void save(Ini& ini);
void frame(bool visible);     // every frame, before rows(): the wheel's state, live updates while visible
int rows();                   // draws the section's rows (in the rows child); returns how many can take the focus
void release();               // before the game starts: closes the wheel (the game owns its force feedback)
void resume();                // after the game: opens it again
std::string name();           // the open wheel's name, or empty
bool connected();                     // the wheel that is set up is open and switched on
// the wheel as a controller of the launcher (ui.cpp); buttons by wheelcfg::BUTTON_KEYS
bool is_wheel(SDL_JoystickID id);     // the wheel that is set up, switched on and no gamepad to SDL
int button_of(int control);           // the wheel's button for a control, -1: none
int nav_button(int button);           // the control on a wheel's button, -1: none
bool hat_navigates();                 // the hat is the d-pad
}  // namespace wheel
