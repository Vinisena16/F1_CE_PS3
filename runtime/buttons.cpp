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
// The PlayStation style keeps the game's own pictures, except for controls bound to another input in the launcher and the
// pad itself with a DualSense. The other pads and the wheel are the pictures of runtime/controllers
// (tools/controller_art.py). The textures are stored bottom row first.
// The menus' "SIXAXIS WIRELESS CONTROLLER" becomes the controller's name (controller_name; hook in hle_frontend.cpp).
#include "buttons.h"

#include <atomic>
#include <mutex>

#include "host.h"
#include "kernel.h"
#include "overlay.h"
#include "pad_dualsense_png.h"   // runtime/controllers (CMakeLists.txt)
#include "pad_switch_png.h"
#include "pad_wheel_png.h"
#include "pad_xbox_png.h"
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
std::atomic<int> g_ps{3};                     // which PlayStation pad: 3 (or none), 4, 5
std::string g_pad_name, g_wheel_name;         // (g_m) as shown on the Controls screen, empty: by the style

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

// a device's own name as the menu shows it: capitals; empty for the names drivers give any pad
std::string shown_name(const char* name) {
    std::string n;
    for (const char* p = name; p && *p && n.size() < 40; p++)
        if (*p >= ' ' && *p <= '~') n += *p >= 'a' && *p <= 'z' ? (char)(*p - 32) : *p;
    while (!n.empty() && n.back() == ' ') n.pop_back();
    auto has = [&](const char* t) { return n.find(t) != std::string::npos; };
    if (has("XINPUT") || has("VIRTUAL") || n == "CONTROLLER" || n == "GAMEPAD") return {};
    if ((has("XBOX") || has("X-BOX")) && n.rfind("XBOX", 0) != 0) return has("360") ? "XBOX 360 CONTROLLER" : "";
    return n;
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
void pad_connected(SDL_GamepadType type, const char* name) {
    const Style s = glyphs::pad_style(type);
    const int ps = type == SDL_GAMEPAD_TYPE_PS5 ? 5 : type == SDL_GAMEPAD_TYPE_PS4 ? 4 : 3;
    {
        std::lock_guard lk(g_m);
        g_pad_name = s == glyphs::XBOX ? shown_name(name) : std::string();
        if (s == glyphs::SWITCH && type != SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO) g_pad_name = "NINTENDO JOY-CON";
    }
    g_have_pad = true;
    const bool changed = g_pad.exchange(s) != s;
    if (g_ps.exchange(ps) != ps || changed) g_version++;
    set_device(PAD);
}
void pad_removed() {
    g_have_pad = false;
    if (g_device == PAD) set_device(g_have_wheel ? WHEEL : KEYBOARD);
}
void wheel_connected(const wheelcfg::Config& w, const char* name) {
    {
        std::lock_guard lk(g_m);
        g_wheel = w;
        g_wheel_name = shown_name(name);
    }
    g_version++;
    g_have_wheel = true;
    set_device(WHEEL);
}
void wheel_removed() {
    g_have_wheel = false;
    if (g_device == WHEEL) set_device(g_have_pad ? PAD : KEYBOARD);
}
// debug: F1CE_BUTTONS_TEST=<s>:<style>,... changes the device in use at those times (F1CE_INPUT's clock); also
// dualsense and dualshock4
void test_devices() {
    static const char* p = getenv("F1CE_BUTTONS_TEST");
    if (!p || !*p || host::input_time() < atof(p)) return;
    const char *c = strchr(p, ':'), *e = strchr(p, ',');
    const std::string name = !c ? std::string() : e ? std::string(c + 1, e) : std::string(c + 1);
    p = e ? e + 1 : nullptr;
    if (name == "dualsense") return pad_connected(SDL_GAMEPAD_TYPE_PS5, nullptr);
    if (name == "dualshock4") return pad_connected(SDL_GAMEPAD_TYPE_PS4, nullptr);
    Style s;
    if (!glyphs::parse_style(name.c_str(), s)) return;
    if (s < glyphs::KEYBOARD) return pad_connected(s == glyphs::XBOX ? SDL_GAMEPAD_TYPE_XBOXONE : s == glyphs::SWITCH ? SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO : SDL_GAMEPAD_TYPE_PS3, nullptr);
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
// the controller's name for the Controls menu. game: the game's text in its language, "SIXAXIS(TM) WIRELESS CONTROLLER"
std::string controller_name(const std::string& game) {
    static const char SIXAXIS[] = "SIXAXIS\xE2\x84\xA2";
    const Style s = style();
    std::lock_guard lk(g_m);
    if (s == glyphs::PLAYSTATION) {
        const int ps = g_ps;
        size_t at = game.find(SIXAXIS), n = sizeof(SIXAXIS) - 1;
        if (at == std::string::npos) at = game.find("SIXAXIS"), n = 7;   // (the Japanese text)
        if (ps == 3 || at == std::string::npos) return game;
        return std::string(game).replace(at, n, ps == 5 ? "DUALSENSE\xE2\x84\xA2" : "DUALSHOCK\xC2\xAE" "4");
    }
    if (s == glyphs::XBOX) return g_pad == glyphs::XBOX && !g_pad_name.empty() ? g_pad_name : "XBOX CONTROLLER";
    if (s == glyphs::SWITCH) return g_pad == glyphs::SWITCH && !g_pad_name.empty() ? g_pad_name : "NINTENDO SWITCH PRO CONTROLLER";
    if (s == glyphs::WHEEL && g_have_wheel && !g_wheel_name.empty()) return g_wheel_name;
    // the language, by the game's text
    static const struct { const char *mark, *keyboard, *wheel; } WORDS[] = {
        {"WIRELESS-CONTROLLER", "TASTATUR", "LENKRAD"}, {"SANS FIL", "CLAVIER", "VOLANT"},
        {"CONTROLLER WIRELESS", "TASTIERA", "VOLANTE"}, {"MANDO", "TECLADO", "VOLANTE"}, {"SEM FIO", "TECLADO", "VOLANTE"},
        {"LANGATON", "N\xC3\x84PP\xC3\x84IMIST\xC3\x96", "OHJAUSPY\xC3\x96R\xC3\x84"}};
    for (const auto& w : WORDS)
        if (game.find(w.mark) != std::string::npos) return s == glyphs::KEYBOARD ? w.keyboard : w.wheel;
    return s == glyphs::KEYBOARD ? "KEYBOARD" : "STEERING WHEEL";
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

constexpr ImU32 BODY = IM_COL32(0, 0, 0, 255), PART = IM_COL32(64, 64, 64, 255), LINE = IM_COL32(150, 150, 150, 255),
                CALLOUT = IM_COL32(225, 228, 232, 255);

// the pictures of the controllers (tools/controller_art.py): the 512x256 of the game's Sixaxis picture at twice the size
enum Art { A_XBOX, A_SWITCH, A_DUALSENSE, A_WHEEL, ARTS, NO_ART = ARTS };
Art art_of(Style s) {   // NO_ART: the keyboard, drawn below, and the game's own pad
    return s == glyphs::XBOX ? A_XBOX : s == glyphs::SWITCH ? A_SWITCH : s == glyphs::WHEEL ? A_WHEEL
         : s == glyphs::PLAYSTATION && g_ps == 5 ? A_DUALSENSE : NO_ART;
}
constexpr int ART_W = 1024, ART_H = 512;
const std::vector<u32>& art_pixels(Art a) {   // straight RGBA8, top row first (the renderer's thread)
    static const struct { const unsigned char* p; unsigned n; } FILES[ARTS] = {
        {pad_xbox_png, pad_xbox_png_size}, {pad_switch_png, pad_switch_png_size}, {pad_dualsense_png, pad_dualsense_png_size},
        {pad_wheel_png, pad_wheel_png_size}};
    static std::vector<u32> px[ARTS];
    std::vector<u32>& out = px[a];
    if (!out.empty()) return out;
    out.assign((size_t)ART_W * ART_H, 0);
    SDL_Surface* const png = SDL_LoadPNG_IO(SDL_IOFromConstMem(FILES[a].p, FILES[a].n), true);
    SDL_Surface* const s = png ? SDL_ConvertSurface(png, SDL_PIXELFORMAT_RGBA32) : nullptr;
    if (s && s->w == ART_W && s->h == ART_H)
        for (int y = 0; y < ART_H; y++) memcpy(&out[(size_t)y * ART_W], (const u8*)s->pixels + (size_t)y * s->pitch, ART_W * 4);
    else LOG_W("buttons: controller picture %d: %s", (int)a, SDL_GetError());
    SDL_DestroySurface(s);
    SDL_DestroySurface(png);
    return out;
}

// where the Controls screen's lines start, in the 512x256 pad picture: the sticks (as controller_art.py prints them),
// the wheel's rim and the pedals
struct Callouts { ImVec2 left, right; };
Callouts callouts(Art a) {
    switch (a) {
        case A_XBOX: return {{169, 76}, {301, 127}};
        case A_SWITCH: return {{164, 82}, {301, 127}};
        case A_DUALSENSE: return {{201.5f, 127.5f}, {311.5f, 127.5f}};
        default: return {{195, 184}, {338, 226}};
    }
}

// the keyboard of the Controls screen, 512x256 (what the game's Sixaxis picture covers: x 85..428, y 12..245)
void draw_keyboard(ImDrawList* dl, const overlay::ImageFonts& f, float k) {
    auto P = [&](float x, float y) { return ImVec2(x * k, y * k); };
    dl->AddRectFilled(P(88, 60), P(426, 192), IM_COL32(8, 9, 10, 255), 9 * k);   // the case: its front edge, the top, a lit rim
    dl->AddRectFilled(P(88, 60), P(426, 188), IM_COL32(52, 56, 60, 255), 9 * k);
    dl->AddRectFilled(P(89, 61.5f), P(425, 187), IM_COL32(34, 37, 40, 255), 8 * k);
    dl->AddRectFilled(P(94, 66), P(420, 183), IM_COL32(12, 13, 14, 255), 5 * k);   // the well of the keys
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
        // (the key's sides, darker below, and its dished top)
        dl->AddRectFilled(P(x, y), P(x + w, y + 18), on ? IM_COL32(110, 16, 16, 255) : IM_COL32(30, 32, 35, 255), 3 * k);
        dl->AddRectFilled(P(x, y), P(x + w, y + 9), on ? IM_COL32(236, 92, 84, 255) : IM_COL32(104, 109, 114, 255), 3 * k);
        dl->AddRectFilled(P(x + 0.7f, y + 0.9f), P(x + w - 0.7f, y + 16), on ? IM_COL32(168, 30, 30, 255) : IM_COL32(52, 55, 59, 255), 2.6f * k);
        dl->AddRectFilled(P(x + 2, y + 1.5f), P(x + w - 2, y + 14), on ? IM_COL32(211, 47, 47, 255) : IM_COL32(68, 72, 76, 255), 2.4f * k);
        const Glyph g = glyphs::key(sc);
        const ImVec2 c = P(x + w / 2, y + 7.8f);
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
}

// the lines from the sticks to the labels: light over the pad, black below it
void draw_lines(ImDrawList* dl, float k, Art a) {
    const Callouts at = callouts(a);
    const std::vector<u32>& px = art_pixels(a);
    for (int side = 0; side < 2; side++) {
        const ImVec2 p = side ? at.right : at.left;
        int end = (int)p.y * 2;   // the pad's lower edge there
        while (end < ART_H && px[(size_t)end * ART_W + (int)p.x * 2] >> 24 >= 128) end++;
        const float x = p.x + 257, y = p.y + 144, edge = std::min(end / 2.0f + 144, 411.0f), to = side ? 610.0f : 414.0f;
        dl->AddLine(ImVec2(x * k, edge * k), ImVec2(x * k, 411 * k), BODY, 2 * k);
        dl->AddLine(ImVec2(to * k, 410 * k), ImVec2((side ? x - 1 : x + 1) * k, 410 * k), BODY, 2 * k);
        dl->AddLine(ImVec2(x * k, y * k), ImVec2(x * k, edge * k), CALLOUT, 1.6f * k);
        dl->AddCircleFilled(ImVec2(x * k, y * k), 3 * k, CALLOUT, 24);
    }
}

// the icons and lines of the Controls screen, 1024x512
void draw_layout(ImDrawList* dl, const overlay::ImageFonts& f, float k, Style s) {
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
        draw_lines(dl, k, art_of(s));
    }
    for (const Cell& c : LAYOUT) {
        const Glyph g = glyph(c.c, s);
        const float hw = (c.x1 - c.x0) / 2.0f, hh = std::min((c.y1 - c.y0) / 2.0f, 15.5f), cx = (c.x0 + c.x1) / 2.0f, cy = (c.y0 + c.y1) / 2.0f;
        glyphs::draw(dl, f.bold, f.semi, P(cx, cy), (glyphs::is_cap(g) ? hw : std::min(hw, hh)) * k, hh * k, g);
    }
}

Picture::Level halve(const Picture::Level& a) {   // half the size, the colours weighted by their alpha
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
    return b;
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
    const Art art = art_of(s);
    // at the size it has on screen (no larger: the game's menus have no mipmaps to shrink it with)
    int k = std::clamp((int)std::ceil(std::max(rsx::res_scale_x(), rsx::res_scale_y()) - 0.01f), 1, 4);
    u32 w = 32, h = 32;
    std::vector<Cell> cells;   // the sheet's icons to draw over the game's picture
    bool lines = false;        // and its lines, for another pad's sticks
    overlay::ImageDraw draw;
    if (id >= T_CROSS && id <= T_SQUARE) {
        static const Control C[] = {CROSS, CIRCLE, TRIANGLE, SQUARE};
        const Control c = C[id - T_CROSS];
        if (original(c, s)) return false;
        draw = [=](ImDrawList* dl, const overlay::ImageFonts& f) {
            glyphs::draw(dl, f.bold, f.semi, ImVec2(16.0f * k, 16.0f * k), 15.5f * k, 15.5f * k, glyph(c, s));
        };
    } else if (id == T_PAD) {
        if (s == glyphs::PLAYSTATION && art == NO_ART) return false;
        w = 512; h = 256;
        k = std::min(k, 2);
        draw = [=](ImDrawList* dl, const overlay::ImageFonts& f) { draw_keyboard(dl, f, (float)k); };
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
        lines = !pit && art != NO_ART;
        if (cells.empty() && !lines) return false;
        draw = [=](ImDrawList* dl, const overlay::ImageFonts& f) {
            if (lines) draw_lines(dl, (float)k, art);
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
    if (id == T_PAD && art != NO_ART) {
        img = art_pixels(art);
        if (k == 1) img = halve({ART_W, ART_H, std::move(img)}).px;
    } else {
        overlay::draw_image(W, H, draw, img);
    }
    if (!cells.empty() || lines) {   // the rest of the sheet from the game's picture
        std::vector<u32> own;
        decode_dxt5(p, w, h, own);
        for (u32 y = 0; y < H; y++)
            for (u32 x = 0; x < W; x++) {
                const int ox = (int)(x / k), oy = (int)(y / k);
                bool in = false;
                for (const Cell& c : cells) in |= ox >= c.x0 - 1 && ox <= c.x1 + 1 && oy >= c.y0 - 1 && oy <= c.y1 + 1;
                in |= lines && oy >= 300 && oy <= 415 && ((ox >= 405 && ox <= 475) || (ox >= 545 && ox <= 615));
                if (!in) img[(size_t)y * W + x] = own[(size_t)(h - 1 - oy) * w + ox];
            }
    }
    out.levels.clear();
    out.levels.push_back({W, H, {}});
    out.levels[0].px.resize(img.size());
    for (u32 y = 0; y < H; y++) memcpy(&out.levels[0].px[(size_t)y * W], &img[(size_t)(H - 1 - y) * W], W * 4);
    for (u32 l = 1; levels > 1 && std::min(W, H) >> l; l++) {   // mipmaps where the game's texture has them
        Picture::Level b = halve(out.levels.back());
        out.levels.push_back(std::move(b));
    }
    LOG_I("buttons: %s icons in texture %u (%ux%u)", glyphs::STYLE_KEYS[s], id, W, H);
    return true;
}
}  // namespace buttons
