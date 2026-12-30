// The game's button icons for the controller in use (launcher: General > Buttons Style; F1CE_BUTTONS=xbox, playstation,
// switch, keyboard or wheel, unset: by the controller). The style follows the device that gave input last: a pad by its
// type (SDL's, also behind Steam Input), the keyboard with the keys bound in the launcher, the steering wheel with its
// button numbers; at the start the one connected (the wheel before a pad, the keyboard without either).
//
// The game draws its icons from a few DXT5 textures, which the renderers recognise by their contents when they upload
// them (texture_id) and replace with a picture drawn here at the internal resolution (picture); a change of style drops
// those textures (version), so the icons change on the spot. In offline.wad:
//  - Frontend/Textures/Btn_Cross, _Circle, _Triangle, _Square (32x32): the menus' Select, Back...;
//  - Frontend/Textures/Dualshock_Btn_Layout (1024x512) and Sixaxis (512x256): the Controls screen, the icons beside the
//    actions with the lines from the sticks, and the pad behind them (1 texel each, the pad 257 right and 144 down);
//  - Animations/pitcrew/Overlays/Buttons (256x256): the interactive pit stop.
// The PlayStation style keeps the game's own pictures, except for controls bound to another input in the launcher. The
// textures are stored bottom row first.
#include "buttons.h"

#include <atomic>
#include <mutex>

#include "host.h"
#include "kernel.h"
#include "overlay.h"
#include "rsx.h"

namespace buttons {
namespace {
using namespace inputcfg;
using glyphs::Glyph;
using glyphs::Style;

std::mutex g_m;
Config g_in;                                  // (g_m)
wheelcfg::Config g_wheel;                     // (g_m)
std::atomic<int> g_device{KEYBOARD}, g_pad{glyphs::XBOX};
std::atomic<bool> g_have_pad{false}, g_have_wheel{false};
std::atomic<u32> g_version{1};

int forced_style() {
    static const int v = [] {
        Style s;
        return glyphs::parse_style(getenv("F1CE_BUTTONS"), s) ? (int)s : -1;
    }();
    return v;
}
void set_device(Device d) {
    if (g_device.exchange(d) == d || forced_style() >= 0) return;
    g_version++;
    LOG_I("buttons: %s icons", glyphs::STYLE_KEYS[style()]);
}

// the wheel's button for a pad control (as the G25 the game sees: the paddles are L1 / R1 in Photo Mode and replays)
int wheel_button(int c) {   // (g_m) -1: none
    switch (c) {
        case CROSS: return g_wheel.buttons[0];
        case SQUARE: return g_wheel.buttons[1];
        case CIRCLE: return g_wheel.buttons[2];
        case TRIANGLE: return g_wheel.buttons[3];
        case R1: return g_wheel.buttons[4];
        case L1: return g_wheel.buttons[5];
        case R2: return g_wheel.buttons[6];
        case L2: return g_wheel.buttons[7];
        case SELECT: return g_wheel.buttons[8];
        case START: return g_wheel.buttons[9];
        case R3: return g_wheel.buttons[10];
        case L3: return g_wheel.buttons[11];
        case UP: return g_wheel.buttons[12];
        case DOWN: return g_wheel.buttons[13];
        case LEFT: return g_wheel.buttons[14];
        case RIGHT: return g_wheel.buttons[15];
        default: return -1;
    }
}
}  // namespace

void configure(const Config& in, const wheelcfg::Config& w) {
    {
        std::lock_guard lk(g_m);
        g_in = in;
        g_wheel = w;
    }
    g_version++;
    LOG_I("buttons: %s icons%s", glyphs::STYLE_KEYS[style()], forced() ? " (F1CE_BUTTONS)" : "");
}
void pad_connected(SDL_GamepadType type) {
    const Style s = glyphs::pad_style(type);
    g_have_pad = true;
    if (g_pad.exchange(s) != s) g_version++;
    set_device(PAD);
}
void pad_removed() {
    g_have_pad = false;
    if (g_device == PAD) set_device(g_have_wheel ? WHEEL : KEYBOARD);
}
void wheel_connected(const wheelcfg::Config& w) {
    {
        std::lock_guard lk(g_m);
        g_wheel = w;
    }
    g_version++;
    g_have_wheel = true;
    set_device(WHEEL);
}
void wheel_removed() {
    g_have_wheel = false;
    if (g_device == WHEEL) set_device(g_have_pad ? PAD : KEYBOARD);
}
// debug: F1CE_BUTTONS_TEST=<s>:<style>,... changes the device in use at those times (F1CE_INPUT's clock)
void test_devices() {
    static const char* p = getenv("F1CE_BUTTONS_TEST");
    if (!p || !*p || host::input_time() < atof(p)) return;
    const char *c = strchr(p, ':'), *e = strchr(p, ',');
    const std::string name = !c ? std::string() : e ? std::string(c + 1, e) : std::string(c + 1);
    p = e ? e + 1 : nullptr;
    Style s;
    if (!glyphs::parse_style(name.c_str(), s)) return;
    if (s < glyphs::KEYBOARD && g_pad.exchange(s) != s) g_version++;
    set_device(s == glyphs::KEYBOARD ? KEYBOARD : s == glyphs::WHEEL ? WHEEL : PAD);
}
void used(Device d) {
    if (g_device.load(std::memory_order_relaxed) != d) set_device(d);
}

bool forced() { return forced_style() >= 0; }
Style style() {
    if (forced()) return (Style)forced_style();
    const int d = g_device.load(std::memory_order_relaxed);
    return d == WHEEL ? glyphs::WHEEL : d == PAD ? (Style)g_pad.load(std::memory_order_relaxed) : glyphs::KEYBOARD;
}
Style pad_style() {
    const Style s = style();
    return s != glyphs::KEYBOARD ? s : (Style)g_pad.load(std::memory_order_relaxed);
}
u32 version() { return g_version.load(std::memory_order_relaxed); }

Glyph glyph(Control c, Style s) {
    std::lock_guard lk(g_m);
    if (s == glyphs::KEYBOARD) return glyphs::key(g_in.keys[c][0] ? g_in.keys[c][0] : g_in.keys[c][1]);
    if (s == glyphs::WHEEL) {
        const int b = wheel_button(c);
        if (b < 0 && g_wheel.hat_dpad && c >= UP && c <= RIGHT) return glyphs::make(glyphs::DPAD, "", glyphs::MARK, c - UP);
        return glyphs::wheel(b);
    }
    return c < PAD_CONTROLS ? glyphs::pad(s, g_in.pad[c]) : Glyph{};
}

// ------------------------------------------------------------------ the game's textures
namespace {
enum Id : u32 { NOT_ONE, T_CROSS, T_CIRCLE, T_TRIANGLE, T_SQUARE, T_LAYOUT, T_PAD, T_PIT };

// PlayStation style and the control on its own button: the game's icon is right
bool original(Control c, Style s) {
    static const Config def;
    std::lock_guard lk(g_m);
    return s == glyphs::PLAYSTATION && g_in.pad[c] == def.pad[c];
}

// the icons of a sheet: x0..x1, y0..y1 in texels, top row first
struct Cell { Control c; int x0, y0, x1, y1; };
const Cell LAYOUT[] = {
    {L1, 244, 158, 293, 187}, {L2, 244, 191, 293, 234}, {UP, 259, 237, 293, 273}, {DOWN, 259, 277, 293, 313},
    {RIGHT, 259, 318, 293, 354}, {LEFT, 259, 359, 293, 395}, {R1, 733, 158, 782, 187}, {R2, 733, 191, 782, 234},
    {TRIANGLE, 733, 236, 766, 272}, {CIRCLE, 733, 277, 766, 313}, {SQUARE, 733, 318, 766, 354}, {CROSS, 733, 359, 766, 395},
    {SELECT, 419, 430, 454, 457}, {START, 575, 430, 610, 457}};
const Cell PIT[] = {
    {CROSS, 0, 0, 31, 31}, {CIRCLE, 35, 0, 66, 31}, {TRIANGLE, 70, 0, 101, 31}, {SQUARE, 106, 0, 137, 31},
    {L1, 0, 43, 41, 68}, {R1, 47, 43, 88, 68}, {L2, 97, 43, 139, 82}, {R2, 147, 43, 188, 82}};

// one DXT5 picture as straight RGBA8, rows as stored
void decode_dxt5(const u8* p, u32 w, u32 h, std::vector<u32>& out) {
    out.assign((size_t)w * h, 0);
    for (u32 by = 0; by < h; by += 4)
        for (u32 bx = 0; bx < w; bx += 4, p += 16) {
            u32 a[8] = {p[0], p[1]}, c[4];
            for (u32 i = 1; i < 7; i++)
                a[i + 1] = p[0] > p[1] ? ((7 - i) * p[0] + i * p[1]) / 7 : i < 5 ? ((5 - i) * p[0] + i * p[1]) / 5 : i == 5 ? 0 : 255;
            u64 ai = 0;
            for (int i = 0; i < 6; i++) ai |= (u64)p[2 + i] << (8 * i);
            const u32 c0 = p[8] | p[9] << 8, c1 = p[10] | p[11] << 8, ci = p[12] | p[13] << 8 | p[14] << 16 | (u32)p[15] << 24;
            const u32 r0 = (c0 >> 11) * 255 / 31, g0 = (c0 >> 5 & 63) * 255 / 63, b0 = (c0 & 31) * 255 / 31;
            const u32 r1 = (c1 >> 11) * 255 / 31, g1 = (c1 >> 5 & 63) * 255 / 63, b1 = (c1 & 31) * 255 / 31;
            for (u32 i = 0; i < 4; i++) {
                const u32 k = i == 0 ? 3 : i == 1 ? 0 : i == 2 ? 2 : 1;   // thirds of the first colour
                c[i] = (r0 * k + r1 * (3 - k)) / 3 | (g0 * k + g1 * (3 - k)) / 3 << 8 | (b0 * k + b1 * (3 - k)) / 3 << 16;
            }
            for (u32 y = 0; y < 4 && by + y < h; y++)
                for (u32 x = 0; x < 4 && bx + x < w; x++)
                    out[(size_t)(by + y) * w + bx + x] = c[ci >> (2 * (y * 4 + x)) & 3] | a[ai >> (3 * (y * 4 + x)) & 7] << 24;
        }
}

// a tapered bar: the outline around two circles
void limb(ImDrawList* dl, ImVec2 a, float ra, ImVec2 b, float rb, ImU32 col) {
    const float dx = b.x - a.x, dy = b.y - a.y, len = std::sqrt(dx * dx + dy * dy), PI = 3.14159265f;
    const float at = std::atan2(dy, dx), t = std::acos(std::clamp((ra - rb) / std::max(len, 0.01f), -1.0f, 1.0f));
    dl->PathArcTo(a, ra, at + t, at + 2 * PI - t, 32);
    dl->PathArcTo(b, rb, at - t, at + t, 32);
    dl->PathFillConvex(col);
}

constexpr ImU32 BODY = IM_COL32(0, 0, 0, 255), PART = IM_COL32(64, 64, 64, 255), LINE = IM_COL32(150, 150, 150, 255);

// where the Controls screen's lines start: the sticks of the drawn pad (in the 512x256 pad picture), the pedals and the
// rim of the wheel
struct Callouts { ImVec2 left, right; };
Callouts callouts(Style s) {
    if (s == glyphs::XBOX || s == glyphs::SWITCH) return {{167, 112}, {303, 172}};
    if (s == glyphs::WHEEL) return {{210, 164}, {303, 214}};
    return {{210, 186}, {303, 186}};
}

// the controller of the Controls screen, 512x256 (what the game's Sixaxis picture covers: x 85..428, y 12..245)
void draw_pad(ImDrawList* dl, const overlay::ImageFonts& f, float k, Style s) {
    auto P = [&](float x, float y) { return ImVec2(x * k, y * k); };
    const float t = 1.2f * k;
    if (s == glyphs::KEYBOARD) {
        dl->AddRectFilled(P(88, 60), P(426, 190), BODY, 10 * k);
        dl->AddRect(P(88, 60), P(426, 190), LINE, 10 * k, t);
        // the keys the player uses are lit
        std::vector<int> used;
        {
            std::lock_guard lk(g_m);
            for (int c = 0; c < PAD_CONTROLS; c++)
                for (int sc : g_in.keys[c])
                    if (sc > 0) used.push_back(sc);
        }
        auto cap = [&](float x, float y, float w, int sc) {
            const bool on = std::find(used.begin(), used.end(), sc) != used.end();
            dl->AddRectFilled(P(x, y), P(x + w, y + 17), on ? IM_COL32(211, 47, 47, 255) : PART, 3 * k);
            const Glyph g = glyphs::key(sc);
            const ImVec2 c = P(x + w / 2, y + 8.5f);
            if (g.shape == glyphs::K_ARROW) glyphs::arrow(dl, c, 5 * k, g.dir, glyphs::MARK);
            else if (g.shape == glyphs::CAP && sc) glyphs::text_in(dl, f.semi, c, (w / 2 - 2) * k, 5 * k, 12 * k, glyphs::MARK, g.text);
        };
        static const int ROW1[] = {30, 31, 32, 33, 34, 35, 36, 37, 38, 39}, ROW2[] = {20, 26, 8, 21, 23, 28, 24, 12, 18, 19},
                         ROW3[] = {4, 22, 7, 9, 10, 11, 13, 14, 15}, ROW4[] = {29, 27, 6, 25, 5, 17, 16};
        const float p = 20;
        cap(98, 70, 17, 41);
        for (int i = 0; i < 10; i++) cap(98 + p * (i + 1), 70, 17, ROW1[i]);
        cap(98 + p * 11, 70, 32, 42);
        cap(98, 93, 25, 43);
        for (int i = 0; i < 10; i++) cap(126 + p * i, 93, 17, ROW2[i]);
        cap(98, 116, 31, 57);
        for (int i = 0; i < 9; i++) cap(132 + p * i, 116, 17, ROW3[i]);
        cap(132 + p * 9, 116, 38, 40);
        cap(98, 139, 41, 225);
        for (int i = 0; i < 7; i++) cap(142 + p * i, 139, 17, ROW4[i]);
        cap(142 + p * 7, 139, 68, 229);
        cap(98, 162, 27, 224);
        cap(128, 162, 27, 226);
        cap(158, 162, 100, 44);
        cap(261, 162, 27, 230);
        cap(378, 139, 17, 82);
        cap(358, 162, 17, 80);
        cap(378, 162, 17, 81);
        cap(398, 162, 17, 79);
        return;
    }
    if (s == glyphs::WHEEL) {
        const ImVec2 c = P(256, 98);
        dl->AddCircle(c, 76 * k, BODY, 96, 17 * k);
        dl->AddCircle(c, 84.5f * k, LINE, 96, t);
        dl->AddCircle(c, 67.5f * k, LINE, 96, t);
        limb(dl, P(188, 94), 9 * k, P(256, 98), 22 * k, BODY);
        limb(dl, P(324, 94), 9 * k, P(256, 98), 22 * k, BODY);
        limb(dl, P(256, 166), 9 * k, P(256, 98), 22 * k, BODY);
        dl->AddCircle(c, 19 * k, LINE, 48, t);
        for (int i = 0; i < 3; i++) {
            dl->AddCircleFilled(P(206, 86 + 11.0f * i), 4 * k, PART);
            dl->AddCircleFilled(P(306, 86 + 11.0f * i), 4 * k, PART);
        }
        for (int i = 0; i < 2; i++) {   // the pedals
            const float x = 288.0f + 32 * i;
            dl->AddRectFilled(P(x, 196), P(x + 24, 236), BODY, 4 * k);
            dl->AddRect(P(x, 196), P(x + 24, 236), LINE, 4 * k, t);
            for (int j = 0; j < 3; j++) dl->AddLine(P(x + 6, 206 + 9.0f * j), P(x + 18, 206 + 9.0f * j), PART, 3 * k);
        }
        return;
    }
    // a gamepad: the sticks offset as on Xbox and Switch pads (PlayStation, with rebound controls: the game's own picture)
    const Callouts at = callouts(s);
    const ImVec2 dpad{214, 172}, face{358, 112};
    for (float side : {-1.0f, 1.0f}) {   // triggers, shoulders, grips
        limb(dl, P(256 + side * 112, 36), 13 * k, P(256 + side * 78, 32), 12 * k, BODY);
        limb(dl, P(256 + side * 112, 36), 11 * k, P(256 + side * 78, 32), 10 * k, PART);
        limb(dl, P(256 + side * 122, 58), 13 * k, P(256 + side * 60, 48), 11 * k, BODY);
        limb(dl, P(256 + side * 118, 57), 7 * k, P(256 + side * 66, 48), 6 * k, PART);
        limb(dl, P(256 + side * 98, 112), 58 * k, P(256 + side * 134, 208), 32 * k, BODY);
    }
    dl->AddRectFilled(P(150, 54), P(362, 196), BODY, 26 * k);
    auto stick = [&](ImVec2 c) {
        dl->AddCircleFilled(P(c.x, c.y), 30 * k, BODY, 48);
        dl->AddCircle(P(c.x, c.y), 30 * k, LINE, 48, t);
        dl->AddCircleFilled(P(c.x, c.y), 23 * k, PART, 48);
        dl->AddCircle(P(c.x, c.y), 17 * k, IM_COL32(100, 100, 100, 255), 48, t);
    };
    stick(at.left);
    stick(at.right);
    dl->AddRectFilled(P(dpad.x - 8, dpad.y - 25), P(dpad.x + 8, dpad.y + 25), PART, 3 * k);
    dl->AddRectFilled(P(dpad.x - 25, dpad.y - 8), P(dpad.x + 25, dpad.y + 8), PART, 3 * k);
    for (int d = 0; d < 4; d++) {
        static const float D[4][2] = {{0, -17}, {0, 17}, {-17, 0}, {17, 0}};
        glyphs::arrow(dl, P(dpad.x + D[d][0], dpad.y + D[d][1]), 5 * k, d, LINE);
    }
    static const struct { int in; float x, y; } FACE[] = {{B_SOUTH, 0, 25}, {B_EAST, 25, 0}, {B_WEST, -25, 0}, {B_NORTH, 0, -25}};
    for (const auto& b : FACE) glyphs::draw(dl, f.bold, f.semi, P(face.x + b.x, face.y + b.y), 12.5f * k, 12.5f * k, glyphs::pad(s, b.in));
    glyphs::draw(dl, f.bold, f.semi, P(228, 100), 9 * k, 9 * k, glyphs::pad(s, B_BACK));
    glyphs::draw(dl, f.bold, f.semi, P(284, 100), 9 * k, 9 * k, glyphs::pad(s, B_START));
}

// the icons and lines of the Controls screen, 1024x512
void draw_layout(ImDrawList* dl, const overlay::ImageFonts& f, float k, Style s) {
    const ImVec2 off{257, 144};   // the pad picture's place
    const Callouts at = callouts(s);
    auto P = [&](float x, float y) { return ImVec2(x * k, y * k); };
    auto line = [&](float x0, float y0, float x1, float y1) { dl->AddLine(P(x0, y0), P(x1, y1), BODY, 2 * k); };
    auto icon = [&](Control c, float x, float y, float r) { glyphs::draw(dl, f.bold, f.semi, P(x, y), r * k, r * k, glyph(c, s)); };
    if (s == glyphs::KEYBOARD) {   // the keys on the sticks, at the labels' lines
        bool stick;   // (not bound at first: the d-pad's keys steer too)
        {
            std::lock_guard lk(g_m);
            stick = g_in.keys[LS_LEFT][0] || g_in.keys[LS_LEFT][1] || g_in.keys[LS_RIGHT][0] || g_in.keys[LS_RIGHT][1];
        }
        icon(stick ? LS_LEFT : LEFT, 440, 372, 14);
        icon(stick ? LS_RIGHT : RIGHT, 472, 372, 14);
        line(456, 390, 456, 411);
        line(414, 410, 457, 410);
        icon(RS_UP, 552, 372, 14);
        icon(RS_DOWN, 584, 372, 14);
        line(568, 390, 568, 411);
        line(567, 410, 610, 410);
    } else {
        const float lx = at.left.x + off.x, rx = at.right.x + off.x;
        // (light over the black pad, black below it, as far as each lies on it)
        const float lb = s == glyphs::WHEEL ? at.left.y + off.y : at.left.y + off.y + 23;
        line(lx, lb, lx, 411);
        line(414, 410, lx + 1, 410);
        line(rx, at.right.y + off.y, rx, 411);
        line(rx - 1, 410, 610, 410);
        if (s != glyphs::WHEEL) {
            line(lx, at.left.y + off.y, lx, lb);
            dl->AddLine(P(lx, at.left.y + off.y + 30), P(lx, 348), LINE, 1.2f * k);
        }
    }
    for (const Cell& c : LAYOUT) {
        const Glyph g = glyph(c.c, s);
        const float hw = (c.x1 - c.x0) / 2.0f, hh = std::min((c.y1 - c.y0) / 2.0f, 15.5f), cx = (c.x0 + c.x1) / 2.0f, cy = (c.y0 + c.y1) / 2.0f;
        glyphs::draw(dl, f.bold, f.semi, P(cx, cy), (glyphs::is_cap(g) ? hw : std::min(hw, hh)) * k, hh * k, g);
    }
}
}  // namespace

u32 texture_id(const u8* p, u32 w, u32 h) {
    if (!((w == 32 && h == 32) || (w == 256 && h == 256) || (w == 512 && h == 256) || (w == 1024 && h == 512))) return NOT_ONE;
    u64 x = 14695981039346656037ull;   // (FNV-1a over 8-byte words of the largest level)
    for (u32 i = 0; i < w * h; i += 8) {
        u64 v;
        memcpy(&v, p + i, 8);
        x = (x ^ v) * 1099511628211ull;
    }
    switch (x) {
        case 0x03C5EF0D617FC4FFull: return T_CROSS;
        case 0x4117CCF26815844Cull: return T_CIRCLE;
        case 0x2150703D6075AA22ull: return T_TRIANGLE;
        case 0x9C12F371CF0A17B5ull: return T_SQUARE;
        case 0xABD6A48F17F1FAB9ull: return T_LAYOUT;
        case 0xECC60B2AED71A644ull: return T_PAD;
        case 0x96CC6A49BF0599F5ull: return T_PIT;
        default: return NOT_ONE;
    }
}

bool picture(u32 id, const u8* p, u32 levels, Picture& out) {
    const Style s = style();
    // at the size it has on screen (no larger: the game's menus have no mipmaps to shrink it with)
    int k = std::clamp((int)std::ceil(std::max(rsx::res_scale_x(), rsx::res_scale_y()) - 0.01f), 1, 4);
    u32 w = 32, h = 32;
    std::vector<Cell> cells;   // the sheet's icons to draw over the game's picture
    overlay::ImageDraw draw;
    if (id >= T_CROSS && id <= T_SQUARE) {
        static const Control C[] = {CROSS, CIRCLE, TRIANGLE, SQUARE};
        const Control c = C[id - T_CROSS];
        if (original(c, s)) return false;
        draw = [=](ImDrawList* dl, const overlay::ImageFonts& f) {
            glyphs::draw(dl, f.bold, f.semi, ImVec2(16.0f * k, 16.0f * k), 15.5f * k, 15.5f * k, glyph(c, s));
        };
    } else if (id == T_PAD) {
        if (s == glyphs::PLAYSTATION) return false;
        w = 512; h = 256;
        k = std::min(k, 2);
        draw = [=](ImDrawList* dl, const overlay::ImageFonts& f) { draw_pad(dl, f, (float)k, s); };
    } else if (id == T_LAYOUT && s != glyphs::PLAYSTATION) {
        w = 1024; h = 512;
        k = std::min(k, 2);
        draw = [=](ImDrawList* dl, const overlay::ImageFonts& f) { draw_layout(dl, f, (float)k, s); };
    } else if (id == T_LAYOUT || id == T_PIT) {
        const bool pit = id == T_PIT;
        w = pit ? 256 : 1024; h = pit ? 256 : 512;
        if (!pit) k = std::min(k, 2);
        if (pit) cells.assign(std::begin(PIT), std::end(PIT));
        else cells.assign(std::begin(LAYOUT), std::end(LAYOUT));
        std::erase_if(cells, [&](const Cell& c) { return original(c.c, s); });
        if (cells.empty()) return false;
        draw = [=](ImDrawList* dl, const overlay::ImageFonts& f) {
            for (const Cell& c : cells) {
                const Glyph g = glyph(c.c, s);
                const float hw = (c.x1 - c.x0) / 2.0f - 0.5f, hh = std::min((c.y1 - c.y0) / 2.0f - 0.5f, 16.0f);
                glyphs::draw(dl, f.bold, f.semi, ImVec2((c.x0 + c.x1) / 2.0f * k, (c.y0 + c.y1) / 2.0f * k),
                             (glyphs::is_cap(g) ? hw : std::min(hw, hh)) * k, hh * k, g);
            }
        };
    } else {
        return false;
    }
    std::vector<u32> img;
    const u32 W = w * k, H = h * k;
    overlay::draw_image(W, H, draw, img);
    if (!cells.empty()) {   // the rest of the sheet from the game's picture
        std::vector<u32> own;
        decode_dxt5(p, w, h, own);
        for (u32 y = 0; y < H; y++)
            for (u32 x = 0; x < W; x++) {
                const int ox = (int)(x / k), oy = (int)(y / k);
                bool in = false;
                for (const Cell& c : cells) in |= ox >= c.x0 - 1 && ox <= c.x1 + 1 && oy >= c.y0 - 1 && oy <= c.y1 + 1;
                if (!in) img[(size_t)y * W + x] = own[(size_t)(h - 1 - oy) * w + ox];
            }
    }
    out.levels.clear();
    out.levels.push_back({W, H, {}});
    out.levels[0].px.resize(img.size());
    for (u32 y = 0; y < H; y++) memcpy(&out.levels[0].px[(size_t)y * W], &img[(size_t)(H - 1 - y) * W], W * 4);
    for (u32 l = 1; levels > 1 && std::min(W, H) >> l; l++) {   // mipmaps where the game's texture has them
        const Picture::Level& a = out.levels.back();
        Picture::Level b{a.w / 2, a.h / 2, {}};
        b.px.resize((size_t)b.w * b.h);
        for (u32 y = 0; y < b.h; y++)
            for (u32 x = 0; x < b.w; x++) {
                u32 sum[4] = {};
                for (u32 i = 0; i < 4; i++) {
                    const u32 v = a.px[(size_t)(y * 2 + i / 2) * a.w + x * 2 + i % 2], al = v >> 24;
                    for (int c = 0; c < 3; c++) sum[c] += (v >> (8 * c) & 255) * al;
                    sum[3] += al;
                }
                const u32 d = std::max(sum[3], 1u);
                b.px[(size_t)y * b.w + x] = sum[0] / d | sum[1] / d << 8 | sum[2] / d << 16 | (sum[3] / 4) << 24;
            }
        out.levels.push_back(std::move(b));
    }
    LOG_I("buttons: %s icons in texture %u (%ux%u)", glyphs::STYLE_KEYS[s], id, W, H);
    return true;
}
}  // namespace buttons
