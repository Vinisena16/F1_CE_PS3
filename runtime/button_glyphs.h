// The button icons of each kind of controller ("Buttons Style" in the launcher, F1CE_BUTTONS): what an input is called on
// an Xbox, PlayStation or Switch pad, a keyboard or a steering wheel, and how it is drawn. Shared by the game
// (runtime/buttons.cpp: the game's own icons; runtime/overlay.cpp: the hints of the port's overlays) and the launcher
// (launcher/ui.cpp). Header only; needs Dear ImGui's draw lists and SDL's key names.
#pragma once
#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "input_config.h"

namespace glyphs {
enum Style { PLAYSTATION, XBOX, SWITCH, KEYBOARD, WHEEL, STYLES };
inline const char* const STYLE_KEYS[STYLES] = {"playstation", "xbox", "switch", "keyboard", "wheel"};   // F1CE_BUTTONS
// F1CE_BUTTONS (unset or anything else: by the controller): true when it names a style
inline bool parse_style(const char* v, Style& out) {
    for (int i = 0; v && i < STYLES; i++)
        if (!strcmp(v, STYLE_KEYS[i])) { out = (Style)i; return true; }
    return false;
}
// the style of a gamepad (through Steam Input: SDL tells the type of the pad behind Steam's virtual one)
inline Style pad_style(SDL_GamepadType t) {
    switch (t) {
        case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: return PLAYSTATION;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return SWITCH;
        default: return XBOX;
    }
}

enum Shape : unsigned char {
    CROSS, CIRCLE, SQUARE, TRIANGLE,   // PlayStation symbols
    LETTER,                            // a round button with a letter or a number
    CAP,                               // a shoulder button or a key with a text
    DPAD, STICK,                       // dir: 0 up, 1 down, 2 left, 3 right, -1 none; STICK: text L / R
    MENU, VIEW, PLUS, MINUS,           // round, with a mark
    K_ENTER, K_ARROW, K_SPACE, K_BACK, K_SHIFT,   // keys with a mark
};
struct Glyph {
    Shape shape = CAP;
    ImU32 col = IM_COL32(255, 255, 255, 255);
    int dir = -1;
    char text[8] = "-";
};
constexpr ImU32 INK = IM_COL32(18, 18, 18, 255), EDGE = IM_COL32(150, 150, 150, 255), MARK = IM_COL32(255, 255, 255, 255);

inline Glyph make(Shape s, const char* text = "", ImU32 col = MARK, int dir = -1) {
    Glyph g;
    g.shape = s;
    g.col = col;
    g.dir = dir;
    snprintf(g.text, sizeof(g.text), "%s", text);
    return g;
}

// a gamepad input (inputcfg: button or axis half) on a pad of this style
inline Glyph pad(Style s, int in) {
    using namespace inputcfg;
    const bool ps = s == PLAYSTATION, sw = s == SWITCH;
    switch (in) {
        // (by position: SDL's south button is A on an Xbox pad and B on Nintendo's)
        case B_SOUTH: return ps ? make(CROSS, "", IM_COL32(100, 181, 246, 255)) : sw ? make(LETTER, "B") : make(LETTER, "A", IM_COL32(110, 205, 80, 255));
        case B_EAST: return ps ? make(CIRCLE, "", IM_COL32(255, 102, 102, 255)) : sw ? make(LETTER, "A") : make(LETTER, "B", IM_COL32(250, 85, 80, 255));
        case B_WEST: return ps ? make(SQUARE, "", IM_COL32(240, 143, 191, 255)) : sw ? make(LETTER, "Y") : make(LETTER, "X", IM_COL32(75, 160, 255, 255));
        case B_NORTH: return ps ? make(TRIANGLE, "", IM_COL32(70, 210, 150, 255)) : sw ? make(LETTER, "X") : make(LETTER, "Y", IM_COL32(255, 200, 40, 255));
        case B_LSHOULDER: return make(CAP, ps ? "L1" : sw ? "L" : "LB");
        case B_RSHOULDER: return make(CAP, ps ? "R1" : sw ? "R" : "RB");
        case A_LT: return make(CAP, ps ? "L2" : sw ? "ZL" : "LT");
        case A_RT: return make(CAP, ps ? "R2" : sw ? "ZR" : "RT");
        case B_LSTICK: return make(CAP, ps ? "L3" : "LS");
        case B_RSTICK: return make(CAP, ps ? "R3" : "RS");
        case B_START: return ps ? make(CAP, "START") : make(sw ? PLUS : MENU);
        case B_BACK: return ps ? make(CAP, "SELECT") : make(sw ? MINUS : VIEW);
        case B_GUIDE: return make(CAP, ps ? "PS" : "HOME");
        case B_DPAD_UP: case B_DPAD_DOWN: case B_DPAD_LEFT: case B_DPAD_RIGHT: return make(DPAD, "", MARK, in - B_DPAD_UP);
        case A_LX_NEG: return make(STICK, "L", MARK, 2);
        case A_LX_POS: return make(STICK, "L", MARK, 3);
        case A_LY_NEG: return make(STICK, "L", MARK, 0);
        case A_LY_POS: return make(STICK, "L", MARK, 1);
        case A_RX_NEG: return make(STICK, "R", MARK, 2);
        case A_RX_POS: return make(STICK, "R", MARK, 3);
        case A_RY_NEG: return make(STICK, "R", MARK, 0);
        case A_RY_POS: return make(STICK, "R", MARK, 1);
        default: break;
    }
    if (in <= NONE) return Glyph{};
    char b[16];
    snprintf(b, sizeof(b), "%d", is_axis(in) ? (in - AXIS) / 2 : in - 1);
    return make(LETTER, b);
}

// a key, by SDL scancode; 0: not bound
inline Glyph key(int sc) {
    static const struct { int sc; const char* t; } names[] = {
        {SDL_SCANCODE_ESCAPE, "ESC"}, {SDL_SCANCODE_TAB, "TAB"}, {SDL_SCANCODE_CAPSLOCK, "CAPS"}, {SDL_SCANCODE_LCTRL, "CTRL"},
        {SDL_SCANCODE_RCTRL, "CTRL"}, {SDL_SCANCODE_LALT, "ALT"}, {SDL_SCANCODE_RALT, "ALT"}, {SDL_SCANCODE_LGUI, "WIN"},
        {SDL_SCANCODE_RGUI, "WIN"}, {SDL_SCANCODE_DELETE, "DEL"}, {SDL_SCANCODE_INSERT, "INS"}, {SDL_SCANCODE_PAGEUP, "PGUP"},
        {SDL_SCANCODE_PAGEDOWN, "PGDN"}, {SDL_SCANCODE_KP_PLUS, "N+"}, {SDL_SCANCODE_KP_MINUS, "N-"},
        {SDL_SCANCODE_KP_MULTIPLY, "N*"}, {SDL_SCANCODE_KP_DIVIDE, "N/"}, {SDL_SCANCODE_KP_PERIOD, "N."}};
    if (sc <= 0) return Glyph{};
    switch (sc) {
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return make(K_ENTER);
        case SDL_SCANCODE_UP: return make(K_ARROW, "", MARK, 0);
        case SDL_SCANCODE_DOWN: return make(K_ARROW, "", MARK, 1);
        case SDL_SCANCODE_LEFT: return make(K_ARROW, "", MARK, 2);
        case SDL_SCANCODE_RIGHT: return make(K_ARROW, "", MARK, 3);
        case SDL_SCANCODE_SPACE: return make(K_SPACE);
        case SDL_SCANCODE_BACKSPACE: return make(K_BACK);
        case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return make(K_SHIFT);
        default: break;
    }
    for (const auto& n : names)
        if (n.sc == sc) return make(CAP, n.t);
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_0) {   // the number pad
        const char b[3] = {'N', (char)('0' + (sc - SDL_SCANCODE_KP_1 + 1) % 10), 0};
        return make(CAP, b);
    }
    const char* n = SDL_GetScancodeName((SDL_Scancode)sc);
    char b[5] = "?";
    for (int i = 0; n && n[i] && i < 4; i++) {
        b[i] = n[i] >= 'a' && n[i] <= 'z' ? (char)(n[i] - 32) : n[i];
        b[i + 1] = 0;
    }
    return make(CAP, b);
}

// a steering wheel's button (SDL's index, -1: not assigned), numbered from 1 as in the launcher's Steering Wheel page
inline Glyph wheel(int button) {
    if (button < 0) return Glyph{};
    char b[16];
    snprintf(b, sizeof(b), "%d", button + 1);
    return make(LETTER, b);
}

// ------------------------------------------------------------------ drawing
// centred text in a box (half width, half height), as large as fits up to `size`
inline void text_in(ImDrawList* dl, ImFont* f, ImVec2 c, float hw, float hh, float size, ImU32 col, const char* t) {
    const float w = f->CalcTextSizeA(size, 1e9f, 0, t).x;
    size = std::min(size, hh * 2 / 0.72f);   // (capitals are 0.7 of the size)
    if (w > 0) size = std::min(size, size * hw * 2 / f->CalcTextSizeA(size, 1e9f, 0, t).x);
    dl->AddText(f, size, ImVec2(c.x - f->CalcTextSizeA(size, 1e9f, 0, t).x / 2, c.y - size * 0.62f), col, t);
}
inline void arrow(ImDrawList* dl, ImVec2 c, float r, int dir, ImU32 col) {   // a filled triangle
    static const float D[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
    const float dx = D[dir & 3][0] * r, dy = D[dir & 3][1] * r;
    dl->AddTriangleFilled(ImVec2(c.x + dx, c.y + dy), ImVec2(c.x - dx * 0.6f - dy, c.y - dy * 0.6f + dx),
                          ImVec2(c.x - dx * 0.6f + dy, c.y - dy * 0.6f - dx), col);
}
inline bool is_cap(const Glyph& g) { return g.shape == CAP || g.shape >= K_ENTER; }

// draws the glyph centred at c within hw x hh (half sizes); bold: numbers and letters, semi: longer texts
inline void draw(ImDrawList* dl, ImFont* bold, ImFont* semi, ImVec2 c, float hw, float hh, const Glyph& g) {
    const float r = std::min(hw, hh), edge = std::max(1.0f, r * 0.1f), th = std::max(1.5f, r * 0.2f);
    auto line = [&](float x0, float y0, float x1, float y1) {   // in units of r
        dl->AddLine(ImVec2(c.x + x0 * r, c.y + y0 * r), ImVec2(c.x + x1 * r, c.y + y1 * r), g.col, th);
    };
    if (is_cap(g)) {
        const float h = g.shape == CAP && hw <= hh ? hh * 0.86f : hh * 0.92f, round = r * 0.3f;
        dl->AddRectFilled(ImVec2(c.x - hw, c.y - h), ImVec2(c.x + hw, c.y + h), INK, round);
        dl->AddRect(ImVec2(c.x - hw + edge / 2, c.y - h + edge / 2), ImVec2(c.x + hw - edge / 2, c.y + h - edge / 2), EDGE, round, edge);
        switch (g.shape) {
            case K_ARROW: arrow(dl, c, r * 0.5f, g.dir, g.col); break;
            case K_ENTER:
                line(0.5f, -0.45f, 0.5f, 0.2f);
                line(0.55f, 0.15f, -0.2f, 0.15f);
                arrow(dl, ImVec2(c.x - r * 0.3f, c.y + r * 0.15f), r * 0.34f, 2, g.col);
                break;
            case K_BACK:
                line(0.6f, 0, -0.2f, 0);
                arrow(dl, ImVec2(c.x - r * 0.3f, c.y), r * 0.38f, 2, g.col);
                break;
            case K_SPACE:
                line(-0.55f, 0.35f, 0.55f, 0.35f);
                line(-0.5f, 0.35f, -0.5f, 0);
                line(0.5f, 0.35f, 0.5f, 0);
                break;
            case K_SHIFT:
                arrow(dl, ImVec2(c.x, c.y - r * 0.15f), r * 0.5f, 0, g.col);
                dl->AddRectFilled(ImVec2(c.x - r * 0.22f, c.y + r * 0.1f), ImVec2(c.x + r * 0.22f, c.y + r * 0.55f), g.col);
                break;
            default: {
                const bool one = !g.text[1];
                text_in(dl, one ? bold : semi, c, hw - edge - r * (one ? 0.1f : 0.12f), h * 0.62f, r * 1.5f, g.col, g.text);
            }
        }
        return;
    }
    if (g.shape == DPAD) {   // the cross, with the pressed arm lit
        const float a = r * 0.34f, b = r * 0.98f, o = edge;
        auto plus = [&](float k, ImU32 col) {
            dl->AddRectFilled(ImVec2(c.x - a - k, c.y - b - k), ImVec2(c.x + a + k, c.y + b + k), col, r * 0.12f);
            dl->AddRectFilled(ImVec2(c.x - b - k, c.y - a - k), ImVec2(c.x + b + k, c.y + a + k), col, r * 0.12f);
        };
        plus(0, EDGE);
        plus(-o, INK);
        static const float D[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        if (g.dir >= 0) arrow(dl, ImVec2(c.x + D[g.dir][0] * r * 0.55f, c.y + D[g.dir][1] * r * 0.55f), r * 0.32f, g.dir, g.col);
        return;
    }
    // round buttons
    dl->AddCircleFilled(c, r, INK, 48);
    dl->AddCircle(c, r - edge / 2, EDGE, 48, edge);
    switch (g.shape) {
        case CROSS: line(-0.4f, -0.4f, 0.4f, 0.4f); line(-0.4f, 0.4f, 0.4f, -0.4f); break;
        case CIRCLE: dl->AddCircle(c, r * 0.46f, g.col, 32, th); break;
        case SQUARE: dl->AddRect(ImVec2(c.x - r * 0.42f, c.y - r * 0.42f), ImVec2(c.x + r * 0.42f, c.y + r * 0.42f), g.col, 0, th); break;
        case TRIANGLE:
            dl->AddTriangle(ImVec2(c.x, c.y - r * 0.55f), ImVec2(c.x + r * 0.5f, c.y + r * 0.33f), ImVec2(c.x - r * 0.5f, c.y + r * 0.33f), g.col, th);
            break;
        case MENU: for (int i = -1; i <= 1; i++) line(-0.45f, i * 0.34f, 0.45f, i * 0.34f); break;
        case VIEW:
            dl->AddRect(ImVec2(c.x - r * 0.5f, c.y - r * 0.45f), ImVec2(c.x + r * 0.18f, c.y + r * 0.12f), g.col, 0, th * 0.75f);
            dl->AddRectFilled(ImVec2(c.x - r * 0.2f, c.y - r * 0.14f), ImVec2(c.x + r * 0.52f, c.y + r * 0.47f), g.col);
            break;
        case PLUS: line(0, -0.5f, 0, 0.5f); line(-0.5f, 0, 0.5f, 0); break;
        case MINUS: line(-0.5f, 0, 0.5f, 0); break;
        case STICK: {
            static const float D[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
            text_in(dl, bold, c, r * 0.4f, r * 0.36f, r * 1.2f, g.col, g.text);
            if (g.dir >= 0) arrow(dl, ImVec2(c.x + D[g.dir][0] * r * 0.72f, c.y + D[g.dir][1] * r * 0.72f), r * 0.2f, g.dir, g.col);
            break;
        }
        default: text_in(dl, bold, c, r * (g.text[1] ? 0.66f : 0.6f), r * 0.55f, r * 1.55f, g.col, g.text);
    }
}

// in a line of text: the glyph's left edge at x, centred on cy, 2 * hh high; returns its width
inline float width(ImFont* semi, float hh, const Glyph& g) {
    if (g.shape != CAP) return 2 * hh;
    return std::max(2 * hh, semi->CalcTextSizeA(hh * 1.3f, 1e9f, 0, g.text).x + hh * 0.9f);
}
inline float draw_at(ImDrawList* dl, ImFont* bold, ImFont* semi, float x, float cy, float hh, const Glyph& g) {
    const float w = width(semi, hh, g);
    draw(dl, bold, semi, ImVec2(x + w / 2, cy), w / 2, hh, g);
    return w;
}
}  // namespace glyphs
