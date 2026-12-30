// The launcher's window (Dear ImGui on SDL3's renderer, Windows and Linux): the game menu's look, heavy italic type
// (Exo 2) and carbon bands on a white body, with sections on the left and one row per setting, made for a gamepad as
// much as for the mouse. Up / down picks a row, left / right changes it, ✕ (A, Enter) opens its list or toggles it;
// L1 / R1 (Tab) switch section, △ (Y, F2) picks the game folder, Start (F5) starts the game, ○ (B, Esc) quits.
// The settings themselves: options.cpp; the Steering Wheel section: wheel_page.cpp.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>   // (WinMain on Windows)

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../third_party/imgui-1.93.0/backends/imgui_impl_sdl3.h"
#include "../third_party/imgui-1.93.0/backends/imgui_impl_sdlrenderer3.h"
#include "../third_party/imgui-1.93.0/imgui.h"
#include "../runtime/button_glyphs.h"
#include "../runtime/input_config.h"
#include "ini.h"
#include "input_page.h"
#include "options.h"
#include "ui.h"
#include "version.h"
#include "wheel_page.h"

#include "font_black_italic.h"
#include "font_extrabold_italic.h"
#include "font_medium.h"
#include "font_semibold_italic.h"
#include "logo_png.h"

namespace ui {
// ---------------------------------------------------------------- look
Fonts F;
float S = 1;   // pixels per design unit: the design is 1280x760, scaled to the window (as a game menu)

const ImU32 RED = IM_COL32(211, 47, 47, 255), WHITE = IM_COL32(255, 255, 255, 255);
ImU32 INK = IM_COL32(27, 27, 27, 255), GREY = IM_COL32(154, 154, 154, 255), HELP = IM_COL32(95, 95, 95, 255),
      BODY = WHITE;
namespace {
bool g_dark = false;
}
ImU32 G(int v, int alpha) {
    if (g_dark) v = 36 + (255 - v) * 9 / 10;   // white -> 36 (the body), 27 (ink) -> 241
    return IM_COL32(v, v, v, alpha);
}
void set_theme(bool dark) {
    g_dark = dark;
    INK = G(27);
    GREY = G(154);
    HELP = G(95);
    BODY = G(255);
    ImGuiStyle& s = ImGui::GetStyle();   // (the text field's)
    s.Colors[ImGuiCol_WindowBg] = s.Colors[ImGuiCol_FrameBg] = ImGui::ColorConvertU32ToFloat4(BODY);
    s.Colors[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(G(26));
}

namespace {
SDL_Window* g_window;
SDL_Renderer* g_renderer;
SDL_Texture *g_logo, *g_carbon;
Ini g_ini;
Uint32 g_exit_event;
bool g_quit = false, g_game_running = false;

int g_page = opts::GENERAL;
int g_focus[opts::PAGES] = {};   // the focused row of each section (index among its focusable rows)
bool g_focus_request = true;     // focus g_focus[g_page] (no row has the focus: a section change, a click outside)
bool g_modal_last = false;       // a list or a text edit was open last frame (its ○ / Esc is not Quit)
std::string g_help;              // the focused (else hovered) row's description
const char* g_help_hover = nullptr;

// the button prompts: General > Buttons Style, else those of the last input device
glyphs::Style g_last_input = glyphs::KEYBOARD;
glyphs::Style prompt_style() {
    glyphs::Style s = g_last_input;
    if (const opts::Option* o = opts::find("F1CE_BUTTONS")) glyphs::parse_style(o->choices[o->sel].value, s);
    return s;
}

// the folder picker answers from another thread
std::mutex g_folder_m;
std::string g_folder_pick;
bool g_folder_new = false;

// the open choice list / text edit, under / over the row that opened it
struct List { std::vector<std::string> items; int sel; std::function<void(int)> pick; ImVec2 pos; float w; };
struct Edit { std::function<void(const std::string&)> done; ImVec2 pos; float w; };
List g_list;
Edit g_edit;
bool g_list_on = false, g_list_open_request = false, g_edit_on = false, g_edit_open_request = false;
char g_edit_buf[1024];

// waiting for a key / pad input to bind (input_page.cpp)
struct CaptureState { bool on = false, armed = false; Capture kind; int tag = -1; std::function<void(int)> done; Uint64 t0 = 0; };
CaptureState g_cap;
bool g_pad_quiet = false;   // after a pad capture: pad navigation off until its inputs are let go

std::string upper(const std::string& s) {
    std::string u = s;
    for (char& c : u)
        if ((unsigned char)c < 0x80) c = (char)toupper((unsigned char)c);
    return u;
}

// ---------------------------------------------------------------- textures
// carbon fibre: a 2x2 twill tile, horizontal and vertical tows in a checker, each lit across its width
void make_carbon() {
    constexpr int N = 32, H = N / 2;
    Uint32 px[N * N];
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            const bool horiz = ((x / H) + (y / H)) % 2 == 0;
            const float t = (horiz ? (y % H) : (x % H)) / float(H - 1);
            const float lit = std::sin(t * 3.14159f);   // 0 at the tow's edges, 1 in its middle
            const int v = horiz ? (int)(22 + 26 * lit) : (int)(14 + 14 * lit);
            px[y * N + x] = 0xff000000u | (Uint32)v << 16 | (Uint32)v << 8 | (Uint32)v;
        }
    g_carbon = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, N, N);
    SDL_UpdateTexture(g_carbon, nullptr, px, N * 4);
    SDL_SetTextureScaleMode(g_carbon, SDL_SCALEMODE_LINEAR);
}
void make_logo() {
    SDL_Surface* s = SDL_LoadPNG_IO(SDL_IOFromConstMem(logo_png, logo_png_size), true);
    if (!s) return;
    g_logo = SDL_CreateTextureFromSurface(g_renderer, s);
    SDL_SetTextureScaleMode(g_logo, SDL_SCALEMODE_LINEAR);
    SDL_DestroySurface(s);
}
// Tear down the SDL3 renderer (and its D3D/DXGI swapchain on Windows) while the game runs so capture hooks like
// NVIDIA ShadowPlay attach to f1ce.exe instead of the hidden launcher window, and recreate it when the game exits.
void release_renderer() {
    if (!g_renderer) return;
    if (g_logo) { SDL_DestroyTexture(g_logo); g_logo = nullptr; }
    if (g_carbon) { SDL_DestroyTexture(g_carbon); g_carbon = nullptr; }
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    SDL_DestroyRenderer(g_renderer);
    g_renderer = nullptr;
}
bool restore_renderer() {
    if (g_renderer) return true;
    g_renderer = SDL_CreateRenderer(g_window, nullptr);
    if (!g_renderer) return false;
    SDL_SetRenderVSync(g_renderer, 1);
    ImGui_ImplSDL3_InitForSDLRenderer(g_window, g_renderer);
    ImGui_ImplSDLRenderer3_Init(g_renderer);
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    make_carbon();
    make_logo();
    return true;
}
ImTextureRef tex(SDL_Texture* t) { return ImTextureRef((ImTextureID)(intptr_t)t); }
}  // namespace

// carbon over a rectangle (tiles of 16 design units), with a gloss from the top
void carbon(ImDrawList* dl, ImVec2 a, ImVec2 b, float gloss) {
    dl->AddRectFilled(a, b, IM_COL32(22, 22, 22, 255));
    dl->PushClipRect(a, b, true);
    const float t = 16 * S;
    for (float y = a.y; y < b.y; y += t)
        for (float x = a.x; x < b.x; x += t) dl->AddImage(tex(g_carbon), ImVec2(x, y), ImVec2(x + t, y + t));
    const float mid = a.y + (b.y - a.y) * 0.45f;
    dl->AddRectFilledMultiColor(a, ImVec2(b.x, mid), IM_COL32(255, 255, 255, (int)(26 * gloss)),
                                IM_COL32(255, 255, 255, (int)(26 * gloss)), IM_COL32(255, 255, 255, 0),
                                IM_COL32(255, 255, 255, 0));
    dl->AddRectFilledMultiColor(ImVec2(a.x, mid), b, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 90),
                                IM_COL32(0, 0, 0, 90));
    dl->PopClipRect();
}

void text(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 col, const std::string& s, float wrap) {
    dl->AddText(f, size * S, p, col, s.c_str(), nullptr, wrap);
}
float text_w(ImFont* f, float size, const std::string& s) {
    return f->CalcTextSizeA(size * S, FLT_MAX, 0, s.c_str()).x;
}

namespace {
// the chrome edge under / over a carbon band
void chrome(ImDrawList* dl, float y, float w, bool top) {
    const float h = 10 * S;
    const ImU32 c0 = IM_COL32(140, 140, 140, 255), c1 = IM_COL32(244, 244, 244, 255), c2 = IM_COL32(181, 181, 181, 255),
                c3 = IM_COL32(233, 233, 233, 255);
    const ImU32 a = top ? c0 : c3, b = top ? c1 : c2, c = top ? c2 : c1, d = top ? c3 : c0;
    dl->AddRectFilledMultiColor(ImVec2(0, y), ImVec2(w, y + h * 0.45f), a, a, b, b);
    dl->AddRectFilledMultiColor(ImVec2(0, y + h * 0.45f), ImVec2(w, y + h * 0.75f), b, b, c, c);
    dl->AddRectFilledMultiColor(ImVec2(0, y + h * 0.75f), ImVec2(w, y + h), c, c, d, d);
}

// a quad q (top left, top right, bottom right, bottom left) shaded from top to bottom
void gradient_quad(ImDrawList* dl, const ImVec2 q[4], ImU32 top, ImU32 bottom) {
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    const ImU32 col[4] = {top, top, bottom, bottom};
    dl->PrimReserve(6, 4);
    const ImDrawIdx i = (ImDrawIdx)dl->_VtxCurrentIdx;
    dl->PrimWriteIdx(i); dl->PrimWriteIdx(i + 1); dl->PrimWriteIdx(i + 2);
    dl->PrimWriteIdx(i); dl->PrimWriteIdx(i + 2); dl->PrimWriteIdx(i + 3);
    for (int k = 0; k < 4; k++) dl->PrimWriteVtx(q[k], uv, col[k]);
}

// a glossy slanted red button face (Start Game): a red gradient, a white sheen on its top half, a thin white outline
void glossy_red(ImDrawList* dl, float x0, float y0, float x1, float y1, float sl, bool hv, bool act) {
    const float ym = (y0 + y1) / 2, slm = sl / 2;   // (the slant's x at the middle)
    const ImVec2 q[4] = {ImVec2(x0 + sl, y0), ImVec2(x1, y0), ImVec2(x1 - sl, y1), ImVec2(x0, y1)};
    const int lift = act ? -30 : hv ? 18 : 0;
    auto rgb = [lift](int r, int g, int b) {
        return IM_COL32(std::clamp(r + lift, 0, 255), std::clamp(g + lift, 0, 255), std::clamp(b + lift, 0, 255), 255);
    };
    gradient_quad(dl, q, rgb(232, 62, 58), rgb(160, 20, 20));
    const ImVec2 sheen[4] = {ImVec2(x0 + sl, y0), ImVec2(x1, y0), ImVec2(x1 - slm, ym), ImVec2(x0 + slm, ym)};
    gradient_quad(dl, sheen, IM_COL32(255, 255, 255, act ? 40 : 95), IM_COL32(255, 255, 255, act ? 6 : 18));
    dl->AddLine(ImVec2(x0 + sl + 2 * S, y0 + 1.5f * S), ImVec2(x1 - 2 * S, y0 + 1.5f * S), IM_COL32(255, 255, 255, 110), 1.0f * S);
    dl->AddPolyline(q, 4, IM_COL32(255, 255, 255, hv ? 235 : 200), ImDrawFlags_Closed, 1.2f * S);
}

// a chevron (two arms), pointing right
void chevron(ImDrawList* dl, ImVec2 o, float w, float h, ImU32 col) {
    const ImVec2 up[4] = {o, ImVec2(o.x + w * 0.45f, o.y), ImVec2(o.x + w, o.y + h / 2), ImVec2(o.x + w * 0.55f, o.y + h / 2)};
    const ImVec2 dn[4] = {ImVec2(o.x + w * 0.55f, o.y + h / 2), ImVec2(o.x + w, o.y + h / 2), ImVec2(o.x + w * 0.45f, o.y + h),
                          ImVec2(o.x, o.y + h)};
    dl->AddConvexPolyFilled(up, 4, col);
    dl->AddConvexPolyFilled(dn, 4, col);
}

// ---------------------------------------------------------------- button prompts
enum Action { A_SECTION, A_CHANGE, A_SELECT, A_FOLDER, A_QUIT, A_START, A_PAGE_START };   // A_PAGE_START: Start in Multiplayer / Start Quick Race
// draws the prompt at p (vertically centred on p.y); returns its width
float prompt(ImDrawList* dl, Action a, ImVec2 p) {
    const float r = 13 * S;
    auto cap = [&](const char* t, ImU32 border, ImU32 col) {   // a key cap / shoulder button
        const float w = std::max(text_w(F.semi, 13, t) + 12 * S, 2 * r);
        dl->AddRect(ImVec2(p.x, p.y - r * 0.8f), ImVec2(p.x + w, p.y + r * 0.8f), border, 4 * S, 0, 2 * S);
        text(dl, F.semi, 13, ImVec2(p.x + (w - text_w(F.semi, 13, t)) / 2, p.y - 8 * S), col, t);
        return w;
    };
    auto ring = [&](ImU32 col) { dl->AddCircle(ImVec2(p.x + r, p.y), r, col, 0, 2 * S); };
    auto ball = [&](ImU32 col, const char* t) {
        dl->AddCircleFilled(ImVec2(p.x + r, p.y), r, col);
        text(dl, F.xbold, 15, ImVec2(p.x + r - text_w(F.xbold, 15, t) / 2, p.y - 10 * S), WHITE, t);
        return 2 * r;
    };
    auto arrows = [&]() {
        const float s = 7 * S;
        dl->AddTriangleFilled(ImVec2(p.x, p.y), ImVec2(p.x + s, p.y - s), ImVec2(p.x + s, p.y + s), RED);
        dl->AddTriangleFilled(ImVec2(p.x + 3 * s, p.y), ImVec2(p.x + 2 * s, p.y - s), ImVec2(p.x + 2 * s, p.y + s), RED);
        return 3 * s;
    };
    const ImU32 cap_c = IM_COL32(158, 158, 158, 255);
    if (a == A_CHANGE) return arrows();
    const glyphs::Style style = prompt_style();
    if (style == glyphs::KEYBOARD) {
        switch (a) {
            case A_SECTION: return cap("TAB", cap_c, WHITE);
            case A_SELECT: return cap("ENTER", cap_c, WHITE);
            case A_FOLDER: return cap("F2", cap_c, WHITE);
            case A_QUIT: return cap("ESC", cap_c, WHITE);
            case A_PAGE_START: return cap("F6", cap_c, WHITE);
            default: return cap("F5", cap_c, WHITE);
        }
    }
    if (style == glyphs::SWITCH || style == glyphs::WHEEL) {
        using namespace inputcfg;
        // (wheel::nav_button: the same buttons of the wheel)
        auto glyph = [&](int pad, int wheel_button) {
            return style == glyphs::SWITCH ? glyphs::pad(style, pad) : glyphs::wheel(wheel::button_of(wheel_button));
        };
        auto put = [&](const glyphs::Glyph& g) { return glyphs::draw_at(dl, F.black, F.semi, p.x, p.y, r, g); };
        switch (a) {
            case A_SECTION: { const float w = put(glyph(B_LSHOULDER, 5)); p.x += w + 4 * S; return w + 4 * S + put(glyph(B_RSHOULDER, 4)); }
            case A_SELECT: return put(glyph(B_SOUTH, 0));
            case A_FOLDER: return put(glyph(B_NORTH, 3));
            case A_QUIT: return put(glyph(B_EAST, 2));
            case A_PAGE_START: return put(glyph(B_WEST, 1));
            default: return put(glyph(B_START, 9));
        }
    }
    if (style == glyphs::XBOX) {
        switch (a) {
            case A_SECTION: { const float w = cap("LB", cap_c, WHITE); p.x += w + 4 * S; return w + 4 * S + cap("RB", cap_c, WHITE); }
            case A_SELECT: return ball(IM_COL32(16, 124, 16, 255), "A");
            case A_FOLDER: return ball(IM_COL32(196, 160, 0, 255), "Y");
            case A_QUIT: return ball(IM_COL32(200, 40, 40, 255), "B");
            case A_PAGE_START: return ball(IM_COL32(30, 100, 210, 255), "X");
            default: {   // the menu button: three lines
                const float w = 2 * r;
                dl->AddRect(ImVec2(p.x, p.y - r * 0.8f), ImVec2(p.x + w, p.y + r * 0.8f), cap_c, 4 * S, 0, 2 * S);
                for (int i = -1; i <= 1; i++)
                    dl->AddLine(ImVec2(p.x + 7 * S, p.y + i * 4 * S), ImVec2(p.x + w - 7 * S, p.y + i * 4 * S), WHITE, 2 * S);
                return w;
            }
        }
    }
    switch (a) {   // PlayStation
        case A_SECTION: { const float w = cap("L1", cap_c, WHITE); p.x += w + 4 * S; return w + 4 * S + cap("R1", cap_c, WHITE); }
        case A_SELECT: {
            const ImU32 c = IM_COL32(100, 181, 246, 255);
            ring(c);
            const float k = r * 0.42f;
            dl->AddLine(ImVec2(p.x + r - k, p.y - k), ImVec2(p.x + r + k, p.y + k), c, 2 * S);
            dl->AddLine(ImVec2(p.x + r - k, p.y + k), ImVec2(p.x + r + k, p.y - k), c, 2 * S);
            return 2 * r;
        }
        case A_FOLDER: {
            const ImU32 c = IM_COL32(129, 199, 132, 255);
            ring(c);
            const float k = r * 0.5f;
            dl->AddTriangle(ImVec2(p.x + r, p.y - k), ImVec2(p.x + r + k, p.y + k * 0.7f), ImVec2(p.x + r - k, p.y + k * 0.7f), c, 2 * S);
            return 2 * r;
        }
        case A_QUIT: {
            const ImU32 c = IM_COL32(229, 115, 115, 255);
            ring(c);
            dl->AddCircle(ImVec2(p.x + r, p.y), r * 0.45f, c, 0, 2 * S);
            return 2 * r;
        }
        case A_PAGE_START: {
            const ImU32 c = IM_COL32(240, 143, 191, 255);
            ring(c);
            const float k = r * 0.42f;
            dl->AddRect(ImVec2(p.x + r - k, p.y - k), ImVec2(p.x + r + k, p.y + k), c, 0, 0, 2 * S);
            return 2 * r;
        }
        default: return cap("OPTIONS", cap_c, WHITE);
    }
}

// (drawn far outside the window, clipped away)
float prompt_width(ImDrawList* dl, Action a) { return prompt(dl, a, ImVec2(-10000, -10000)); }

// ---------------------------------------------------------------- rows

bool key_pressed(ImGuiKey a, ImGuiKey b, ImGuiKey c) {
    return ImGui::IsKeyPressed(a, true) || ImGui::IsKeyPressed(b, true) || ImGui::IsKeyPressed(c, true);
}
}  // namespace

RowOut row_widget(const char* id, const std::string& label, const std::string& value, int index, bool arrows,
                  bool experimental, const char* help, bool* focused_out, bool disabled) {
    RowOut out;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = 36 * S, slant = 10 * S;
    if (g_focus_request && index == g_focus[g_page]) {
        ImGui::SetKeyboardFocusHere();
        g_focus_request = false;
    }
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h), ImGuiButtonFlags_EnableNav);
    const bool focused = ImGui::IsItemFocused(), hovered = ImGui::IsItemHovered();
    out.focused = focused;
    if (focused) {
        g_focus[g_page] = index;
        if (focused_out) *focused_out = true;
        g_help = help ? help : "";
    } else if (hovered) {
        g_help_hover = help;
    }
    // value box: right part of the row, arrows at its ends
    const float vw = std::max(250 * S, w * 0.42f), ax0 = p.x + w - vw - 18 * S, ax1 = p.x + w - 18 * S;
    if (pressed) {
        const float mx = ImGui::GetIO().MousePos.x;
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && arrows && mx >= ax0 && mx < ax0 + 34 * S) out.delta = -1;
        else if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && arrows && mx >= ax1 - 34 * S && mx < ax1) out.delta = 1;
        else out.activated = true;
    }
    if (focused && arrows && !g_list_on && !g_edit_on) {
        if (key_pressed(ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft)) out.delta = -1;
        if (key_pressed(ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight)) out.delta = 1;
    }
    if (disabled) out.delta = 0, out.activated = false;
    // background: a parallelogram, carbon when focused
    const ImVec2 q[4] = {ImVec2(p.x + slant, p.y), ImVec2(p.x + w, p.y), ImVec2(p.x + w - slant, p.y + h), ImVec2(p.x, p.y + h)};
    if (focused) {
        carbon(dl, ImVec2(p.x, p.y), ImVec2(p.x + w, p.y + h), 1);
        dl->AddTriangleFilled(ImVec2(p.x, p.y), ImVec2(p.x + slant, p.y), ImVec2(p.x, p.y + h), BODY);
        dl->AddTriangleFilled(ImVec2(p.x + w, p.y), ImVec2(p.x + w, p.y + h), ImVec2(p.x + w - slant, p.y + h), BODY);
    } else {
        dl->AddConvexPolyFilled(q, 4, hovered ? G(226) : index % 2 ? G(247) : G(238));
    }
    const ImU32 fg = disabled ? GREY : focused ? WHITE : INK;
    text(dl, F.xbold, 17, ImVec2(p.x + 22 * S, p.y + 7 * S), fg, upper(label));
    if (experimental) {
        const std::string t = "EXPERIMENTAL";
        const float bx = ax0 - text_w(F.xbold, 12, t) - 34 * S;
        dl->AddRectFilled(ImVec2(bx, p.y + 9 * S), ImVec2(bx + text_w(F.xbold, 12, t) + 16 * S, p.y + 27 * S),
                          IM_COL32(242, 184, 75, 255));
        text(dl, F.xbold, 12, ImVec2(bx + 8 * S, p.y + 10 * S), IM_COL32(26, 19, 0, 255), t);
    }
    if (arrows) {
        const float s = 7 * S, cy = p.y + h / 2;
        const ImU32 ac = disabled ? GREY : RED;
        dl->AddTriangleFilled(ImVec2(ax0 + 6 * S, cy), ImVec2(ax0 + 6 * S + s * 1.3f, cy - s), ImVec2(ax0 + 6 * S + s * 1.3f, cy + s), ac);
        dl->AddTriangleFilled(ImVec2(ax1 - 6 * S, cy), ImVec2(ax1 - 6 * S - s * 1.3f, cy - s), ImVec2(ax1 - 6 * S - s * 1.3f, cy + s), ac);
    }
    const float vx0 = ax0 + 30 * S, vx1 = ax1 - 30 * S, tw = text_w(F.semi, 18, value);
    dl->PushClipRect(ImVec2(vx0, p.y), ImVec2(vx1, p.y + h), true);
    text(dl, F.semi, 18, ImVec2(tw < vx1 - vx0 ? (vx0 + vx1 - tw) / 2 : vx0, p.y + 6 * S), fg, value);
    dl->PopClipRect();
    return out;
}

void header_widget(const std::string& title) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, 30 * S));
    text(dl, F.black, 15, ImVec2(p.x + 22 * S, p.y + 9 * S), GREY, upper(title));
}

// the value box of the last row (ImGui's last item)
void value_box(ImVec2& pos, float& w) {
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    w = std::max(250 * S, (b.x - a.x) * 0.42f);
    pos = ImVec2(b.x - w - 18 * S, b.y);
}
void open_list(std::vector<std::string> items, int sel, std::function<void(int)> pick) {
    g_list = {std::move(items), sel, std::move(pick), {}, 0};
    value_box(g_list.pos, g_list.w);
    g_list_on = g_list_open_request = true;
}
void open_edit(const std::string& text, std::function<void(const std::string&)> done) {
    g_edit = {std::move(done), {}, 0};
    value_box(g_edit.pos, g_edit.w);
    g_edit.pos.y -= 32 * S;
    snprintf(g_edit_buf, sizeof(g_edit_buf), "%s", text.c_str());
    g_edit_on = g_edit_open_request = true;
}

void start_capture(Capture kind, int tag, std::function<void(int)> done) {
    g_cap = {true, false, kind, tag, std::move(done), SDL_GetTicks()};
}
bool capturing() { return g_cap.on; }
int capture_tag() { return g_cap.on ? g_cap.tag : -1; }

namespace {
void finish_capture(int code) {
    if (!g_cap.on) return;
    auto done = std::move(g_cap.done);
    if (g_cap.kind == Capture::PAD) g_pad_quiet = true;
    g_cap = {};
    done(code);
}
// any button or axis of the open gamepads held
bool pad_active() {
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    bool any = false;
    for (int i = 0; i < n && !any; i++)
        if (SDL_Gamepad* g = SDL_GetGamepadFromID(ids[i])) {
            for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && !any; b++) any = SDL_GetGamepadButton(g, (SDL_GamepadButton)b);
            for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT && !any; a++) any = std::abs(SDL_GetGamepadAxis(g, (SDL_GamepadAxis)a)) > 10000;
        }
    SDL_free(ids);
    return any;
}
// the capture's view of an event; true when it took it (ImGui does not see it)
bool capture_event(const SDL_Event& e) {
    if (!g_cap.on) return false;
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
        if (e.key.scancode == SDL_SCANCODE_ESCAPE) finish_capture(0);
        else if (g_cap.kind == Capture::KEY) finish_capture(e.key.scancode);
        return true;
    }
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        finish_capture(0);
        return true;
    }
    if (g_cap.kind != Capture::PAD) return false;
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (g_cap.armed) finish_capture(1 + e.gbutton.button);
        return true;
    }
    if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        if (g_cap.armed && std::abs(e.gaxis.value) > 20000) {
            const int a = e.gaxis.axis;
            const bool trigger = a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
            finish_capture(inputcfg::AXIS + 2 * a + (trigger || e.gaxis.value > 0 ? 1 : 0));
        }
        return true;
    }
    return e.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
}

// the wheel's buttons work the launcher as a pad's do, sent to ImGui as the keyboard's keys for the same (its gamepad keys
// belong to SDL's gamepads); not in the Steering Wheel section, where they are tried and assigned
void wheel_event(const SDL_Event& e) {
    static ImGuiKey dpad[4] = {};   // held through the hat
    ImGuiIO& io = ImGui::GetIO();
    static const ImGuiKey ARROWS[4] = {ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow};
    auto section = [&](bool back, bool down) {
        if (back) io.AddKeyEvent(ImGuiMod_Shift, down);
        io.AddKeyEvent(ImGuiKey_Tab, down);
    };
    const bool button = e.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN || e.type == SDL_EVENT_JOYSTICK_BUTTON_UP;
    if (!button && e.type != SDL_EVENT_JOYSTICK_HAT_MOTION) return;
    if (!wheel::is_wheel(button ? e.jbutton.which : e.jhat.which)) return;
    const bool off = g_page == opts::WHEEL || g_game_running;
    if (button) {
        const bool down = e.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN;
        if (down) g_last_input = glyphs::WHEEL;
        if (off && down) return;   // (a release always goes through)
        switch (const int b = wheel::nav_button(e.jbutton.button)) {
            case 0: io.AddKeyEvent(ImGuiKey_Enter, down); break;
            case 1: io.AddKeyEvent(ImGuiKey_F6, down); break;
            case 2: io.AddKeyEvent(ImGuiKey_Escape, down); break;
            case 3: io.AddKeyEvent(ImGuiKey_F2, down); break;
            case 4: section(false, down); break;
            case 5: section(true, down); break;
            case 9: io.AddKeyEvent(ImGuiKey_F5, down); break;
            case 12: case 13: case 14: case 15: io.AddKeyEvent(ARROWS[b - 12], down); break;
            default: break;
        }
        return;
    }
    static const Uint8 HAT[4] = {SDL_HAT_UP, SDL_HAT_DOWN, SDL_HAT_LEFT, SDL_HAT_RIGHT};
    if (e.jhat.value) g_last_input = glyphs::WHEEL;
    for (int i = 0; i < 4; i++) {
        const bool down = !off && wheel::hat_navigates() && (e.jhat.value & HAT[i]);
        if (down != (dpad[i] != ImGuiKey_None)) io.AddKeyEvent(ARROWS[i], down);
        dpad[i] = down ? ARROWS[i] : ImGuiKey_None;
    }
}

void clean_shaders();   // (the Clean shader cache row's dialog, below)

// one row per option of the section from row index first; returns the index after the last one
int option_rows(int page, int first) {
    int index = first;
    for (opts::Option& o : opts::all()) {
        if (o.page != page) continue;
        if (o.kind == opts::HEADER) {
            header_widget(o.label);
            continue;
        }
        ImGui::PushID(&o);
        const RowOut r = row_widget("row", o.label, o.value_label(), index++, o.kind != opts::TEXT && o.kind != opts::ACTION,
                                    o.experimental, o.help, nullptr, opts::disabled(o));
        if (r.delta && o.kind == opts::CHOICE) {
            o.sel = (o.sel + r.delta + (int)o.choices.size()) % (int)o.choices.size();
            opts::changed(o, g_ini);
        } else if (r.delta && o.kind == opts::TOGGLE) {
            o.sel = !o.sel;
        } else if (r.activated) {
            if (o.kind == opts::TOGGLE || (o.kind == opts::CHOICE && o.choices.size() == 2)) {
                o.sel = o.kind == opts::TOGGLE ? !o.sel : 1 - o.sel;
                if (o.kind == opts::CHOICE) opts::changed(o, g_ini);
            } else if (o.kind == opts::CHOICE) {
                std::vector<std::string> items;
                for (const opts::Choice& c : o.choices) items.push_back(c.label);
                open_list(items, o.sel, [&o](int i) {
                    o.sel = i;
                    opts::changed(o, g_ini);
                });
            } else if (o.kind == opts::TEXT) {
                open_edit(o.text, [&o](const std::string& t) { o.text = t; });
            } else if (o.kind == opts::ACTION && !strcmp(o.key, "clean_shaders")) {
                clean_shaders();
            }
        }
        ImGui::PopID();
    }
    return index;
}

// the open choice list, under its row (above it when there is no room)
void choice_list() {
    if (!g_list_on) return;
    if (g_list_open_request) {
        ImGui::OpenPopup("choices");
        g_list_open_request = false;
    }
    const float row_h = 34 * S;
    const int n = (int)g_list.items.size();
    const float h = std::min(n, 9) * (row_h + 2 * S) + 12 * S;
    ImVec2 pos = g_list.pos;
    if (pos.y + h > ImGui::GetIO().DisplaySize.y) pos.y = std::max(0.0f, pos.y - 36 * S - h);
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(g_list.w, h));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, G(250));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(22, 22, 22, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 2 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * S, 6 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 2 * S));
    if (ImGui::BeginPopup("choices", ImGuiWindowFlags_NoScrollbar)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        int picked = -1;
        for (int i = 0; i < n; i++) {
            ImGui::PushID(i);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            if (ImGui::InvisibleButton("c", ImVec2(w, row_h), ImGuiButtonFlags_EnableNav)) picked = i;
            if (ImGui::IsWindowAppearing() && i == g_list.sel) {
                ImGui::SetItemDefaultFocus();
                ImGui::SetScrollHereY(0.5f);
            }
            const bool f = ImGui::IsItemFocused(), hv = ImGui::IsItemHovered();
            if (f) carbon(dl, p, ImVec2(p.x + w, p.y + row_h), 1);
            else if (hv) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + row_h), G(226));
            const std::string& t = g_list.items[i];
            ImFont* font = i == g_list.sel ? F.xbold : F.semi;
            const float tw = text_w(font, 17, t);
            dl->PushClipRect(p, ImVec2(p.x + w, p.y + row_h), true);
            text(dl, font, 17, ImVec2(tw < w - 12 * S ? p.x + (w - tw) / 2 : p.x + 6 * S, p.y + 6 * S), f ? WHITE : INK, t);
            dl->PopClipRect();
            ImGui::PopID();
        }
        if (picked >= 0) {
            ImGui::CloseCurrentPopup();
            g_list_on = false;
            g_focus_request = true;
            g_list.pick(picked);
        }
        ImGui::EndPopup();
    } else {
        g_list_on = false;
        g_focus_request = true;
    }
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

// the open text field, over its row's value box: Enter keeps it, Esc or a click elsewhere drops it
void text_edit() {
    if (!g_edit_on) return;
    if (g_edit_open_request) ImGui::OpenPopup("edit");
    ImGui::SetNextWindowPos(g_edit.pos);
    ImGui::SetNextWindowSize(ImVec2(g_edit.w, 0));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, G(255));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(22, 22, 22, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, G(255));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 2 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4 * S, 4 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6 * S, 4 * S));
    if (ImGui::BeginPopup("edit", ImGuiWindowFlags_NoScrollbar)) {
        ImGui::PushFont(F.medium, 16 * S);
        ImGui::SetNextItemWidth(-1);
        if (g_edit_open_request) ImGui::SetKeyboardFocusHere();
        if (ImGui::InputText("##edit", g_edit_buf, sizeof(g_edit_buf),
                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
            g_edit.done(g_edit_buf);
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    if (!g_edit_open_request && !ImGui::IsPopupOpen("edit")) {
        g_edit_on = false;
        g_focus_request = true;
    }
    g_edit_open_request = false;
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
}

void pick_folder() {
    static const std::string start = opts::game_path();
    SDL_ShowOpenFolderDialog(
        [](void*, const char* const* list, int) {
            if (!list || !list[0]) return;
            std::lock_guard<std::mutex> l(g_folder_m);
            g_folder_pick = list[0];
            g_folder_new = true;
        },
        nullptr, g_window, opts::game_path().c_str(), false);
}

void save_all() {
    opts::save(g_ini);
    input::save(g_ini);
    wheel::save(g_ini);
    g_ini.set("game", "window_maximized", (SDL_GetWindowFlags(g_window) & SDL_WINDOW_MAXIMIZED) ? "1" : "0");
    g_ini.save(opts::ini_path());
}

void start_game(opts::Start how = opts::Start::MENUS, const std::string& profile = {}) {
    save_all();
    wheel::release();   // (the game opens the wheel's force feedback itself; one process at a time)
    const std::string err = opts::start_game(g_ini, [](unsigned code) {
        SDL_Event e{};
        e.type = g_exit_event;
        e.user.code = (Sint32)code;
        SDL_PushEvent(&e);
    }, how, profile);
    if (!err.empty()) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "F1 CE", err.c_str(), g_window);
        wheel::resume();
        return;
    }
    g_game_running = true;
    SDL_HideWindow(g_window);
}

// ---------------------------------------------------------------- dialogs: START QUICK RACE's profile, Clean shader cache
struct Dialog {
    bool on = false, open_request = false;
    std::string title, message;
    std::vector<std::string> items;   // the last item cancels
    std::function<void(int)> pick;    // an item but the last one picked
};
Dialog g_pd;

// One profile: the race starts with it. Several: a dialog picks one. None: a dialog says the race has the game's
// default settings. (The game itself would open its Manage Profiles menu, or create a profile.)
void start_quick_race() {
    const std::vector<opts::Profile> ps = opts::profiles();
    if (ps.size() == 1) {
        start_game(opts::Start::QUICK_RACE, ps[0].dir);
        return;
    }
    g_pd = {};
    std::vector<std::string> dirs;   // dirs[i]: the profile of items[i] ("": no profile)
    if (ps.empty()) {
        g_pd.title = "NO PROFILE FOUND";
        g_pd.message = "The Quick Race starts with the game's default settings, without the options or progress of a "
                       "profile.";
        g_pd.items = {"START QUICK RACE"};
        dirs = {""};
    } else {
        g_pd.title = "CHOOSE A PROFILE";
        g_pd.message = "The Quick Race starts with this profile's options.";
        for (const opts::Profile& p : ps) {
            g_pd.items.push_back(p.name);
            dirs.push_back(p.dir);
        }
    }
    g_pd.items.push_back("CANCEL");
    g_pd.pick = [dirs](int i) { start_game(opts::Start::QUICK_RACE, dirs[i]); };
    g_pd.on = g_pd.open_request = true;
}

// the cleaning itself runs on a thread (thousands of files: seconds); a dialog shows its progress meanwhile
struct Cleaning {
    bool on = false;
    std::thread thread;
    std::atomic<size_t> done{0}, total{0};
    std::atomic<bool> finished{false};
    std::string err;   // (written before finished)
};
Cleaning g_clean;

void clean_shaders() {
    g_pd = {};
    g_pd.title = "CLEAN SHADER CACHE";
    g_pd.message = "Deletes the compiled shaders in " + opts::shader_cache_dir() + ". The next start compiles them "
                   "all again before the menus.";
    g_pd.items = {"CLEAN", "CANCEL"};
    g_pd.pick = [](int) {
        g_clean.done = g_clean.total = 0;
        g_clean.finished = false;
        g_clean.on = true;
        g_clean.thread = std::thread([] {
            g_clean.err = opts::clean_shader_cache(g_clean.done, g_clean.total);
            g_clean.finished = true;
        });
    };
    g_pd.on = g_pd.open_request = true;
}

// the progress dialog, centred over the window, until the thread has finished (no cancel: half a cache is no use)
void clean_progress() {
    if (!g_clean.on) return;
    if (!ImGui::IsPopupOpen("cleaning")) ImGui::OpenPopup("cleaning");
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(ds.x / 2, ds.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(560 * S, 0));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, G(250));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(22, 22, 22, 255));
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, IM_COL32(0, 0, 0, 120));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 2 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18 * S, 16 * S));
    bool ended = false;
    if (ImGui::BeginPopupModal("cleaning", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
                                                        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float cw = ImGui::GetContentRegionAvail().x;
        ImVec2 p = ImGui::GetCursorScreenPos();
        text(dl, F.black, 22, p, INK, "CLEANING SHADER CACHE");
        ImGui::Dummy(ImVec2(cw, 34 * S));
        const size_t done = g_clean.done, total = g_clean.total;
        char line[96];
        if (!total) snprintf(line, sizeof(line), "Listing the files...");
        else snprintf(line, sizeof(line), "Deleting %zu / %zu files. Please wait.", done, total);
        p = ImGui::GetCursorScreenPos();
        text(dl, F.medium, 15, p, HELP, line);
        ImGui::Dummy(ImVec2(cw, 26 * S));
        // the bar: grey track, red fill; while listing, a red block sweeping across
        p = ImGui::GetCursorScreenPos();
        const float bh = 14 * S;
        dl->AddRectFilled(p, ImVec2(p.x + cw, p.y + bh), G(226));
        if (total) {
            dl->AddRectFilled(p, ImVec2(p.x + cw * (float)done / (float)total, p.y + bh), RED);
        } else {
            const float t = (float)fmod(ImGui::GetTime() * 0.8, 1.0), bw = cw * 0.25f;
            const float x0 = p.x + (cw + bw) * t - bw;
            dl->AddRectFilled(ImVec2(std::max(x0, p.x), p.y), ImVec2(std::min(x0 + bw, p.x + cw), p.y + bh), RED);
        }
        ImGui::Dummy(ImVec2(cw, bh + 4 * S));
        if (g_clean.finished) {
            ImGui::CloseCurrentPopup();
            ended = true;
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(3);
    if (ended) {
        g_clean.thread.join();
        g_clean.on = false;
        g_focus_request = true;
        opts::update_shader_cache_label();
        const std::string& err = g_clean.err;
        SDL_ShowSimpleMessageBox(err.empty() ? SDL_MESSAGEBOX_INFORMATION : SDL_MESSAGEBOX_ERROR, "F1 CE",
                                 err.empty() ? "Shader cache cleaned." : err.c_str(), g_window);
    }
}

// the dialog, centred over the window; Esc / ○ cancels
void profile_dialog() {
    if (!g_pd.on) return;
    if (g_pd.open_request) {
        ImGui::OpenPopup("profile");
        g_pd.open_request = false;
    }
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    const float w = 560 * S, row_h = 40 * S;
    ImGui::SetNextWindowPos(ImVec2(ds.x / 2, ds.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, 0));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, G(250));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(22, 22, 22, 255));
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, IM_COL32(0, 0, 0, 120));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 2 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18 * S, 16 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 4 * S));
    if (ImGui::BeginPopupModal("profile", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
                                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float cw = ImGui::GetContentRegionAvail().x;
        ImVec2 p = ImGui::GetCursorScreenPos();
        text(dl, F.black, 22, p, INK, g_pd.title);
        ImGui::Dummy(ImVec2(cw, 34 * S));
        p = ImGui::GetCursorScreenPos();
        const float mh = F.medium->CalcTextSizeA(15 * S, FLT_MAX, cw, g_pd.message.c_str()).y;
        text(dl, F.medium, 15, p, HELP, g_pd.message, cw);
        ImGui::Dummy(ImVec2(cw, mh + 12 * S));
        int picked = -1;
        const int n = (int)g_pd.items.size();
        for (int i = 0; i < n; i++) {
            ImGui::PushID(i);
            const ImVec2 q = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("i", ImVec2(cw, row_h), ImGuiButtonFlags_EnableNav)) picked = i;
            if (ImGui::IsWindowAppearing() && i == 0) ImGui::SetItemDefaultFocus();
            const bool f = ImGui::IsItemFocused(), hv = ImGui::IsItemHovered();
            if (f) carbon(dl, q, ImVec2(q.x + cw, q.y + row_h), 1);
            else if (hv) dl->AddRectFilled(q, ImVec2(q.x + cw, q.y + row_h), G(226));
            const std::string& t = g_pd.items[i];
            ImFont* font = i == n - 1 ? F.semi : F.xbold;
            text(dl, font, 18, ImVec2(q.x + (cw - text_w(font, 18, t)) / 2, q.y + 8 * S), f ? WHITE : INK, t);
            ImGui::PopID();
        }
        const bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
        if (picked >= 0 || cancel) {
            ImGui::CloseCurrentPopup();
            g_pd.on = false;
            g_focus_request = true;
        }
        ImGui::EndPopup();
        if (picked >= 0 && picked < n - 1) g_pd.pick(picked);
    } else {
        g_pd.on = false;
    }
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
}

// ---------------------------------------------------------------- the frame
const char* const SECTION_NAMES[opts::PAGES] = {"GENERAL", "VIDEO",          "MODS",        "ENHANCEMENTS", "QUICK RACE",
                                                "KEYBOARD", "GAMEPAD", "STEERING WHEEL", "MULTIPLAYER", "DEVELOPER"};
std::vector<int> sections() {
    std::vector<int> v;
    for (int i = 0; i < opts::PAGES; i++)
        if (i != opts::DEVELOPER || opts::dev_mode()) v.push_back(i);
    return v;
}
void step_section(int d) {
    const std::vector<int> v = sections();
    const int at = (int)(std::find(v.begin(), v.end(), g_page) - v.begin());
    g_page = v[(at + d + (int)v.size()) % (int)v.size()];
    g_focus_request = true;
}

void frame() {
    const ImGuiIO& io = ImGui::GetIO();
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    S = std::max(std::min(W / 1280.0f, H / 760.0f), 0.3f);
    if (opts::dark_theme() != g_dark) set_theme(opts::dark_theme());   // (the theme button)
    const bool modal = g_list_on || g_edit_on || g_pd.on || g_clean.on || g_modal_last || g_cap.on || g_pad_quiet;

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                      ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoBackground |
                                      ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), ImVec2(W, H), BODY);

    // global buttons (not while a list or a text field has them)
    if (!modal) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || (ImGui::IsKeyPressed(ImGuiKey_Tab, false) && !io.KeyShift))
            step_section(1);
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || (ImGui::IsKeyPressed(ImGuiKey_Tab, false) && io.KeyShift))
            step_section(-1);
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false) || ImGui::IsKeyPressed(ImGuiKey_F2, false)) pick_folder();
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) g_quit = true;
    }

    // top band: logo, name, version, wheel and GPU
    const float top_h = 92 * S, bot_h = 86 * S, body_y = top_h + 10 * S, body_y1 = H - bot_h - 10 * S;
    carbon(dl, ImVec2(0, 0), ImVec2(W, top_h), 1);
    chrome(dl, top_h, W, true);
    float x = 28 * S;
    if (g_logo) {
        dl->AddImage(tex(g_logo), ImVec2(x, 8 * S), ImVec2(x + 76 * S, 84 * S));
        x += 76 * S + 16 * S;
    }
    text(dl, F.black, 30, ImVec2(x, 26 * S), WHITE, "FORMULA ONE");
    x += text_w(F.black, 30, "FORMULA ONE") + 18 * S;
    text(dl, F.semi, 18, ImVec2(x, 35 * S), IM_COL32(189, 189, 189, 255), "CHAMPIONSHIP EDITION");
    {
        const std::string ver = "LAUNCHER v" F1CE_VERSION_SHORT;
        std::string status = wheel::name();
        status += (status.empty() ? "" : " · ") + opts::gpu_summary();
        text(dl, F.xbold, 13, ImVec2(W - 44 * S - text_w(F.xbold, 13, ver), 24 * S), WHITE, ver);
        text(dl, F.semi, 15, ImVec2(W - 44 * S - text_w(F.semi, 15, status), 46 * S), IM_COL32(158, 158, 158, 255), status);
        // the Content Manager (season packs, helmet packs), when it is next to the launcher: a click or F3 opens it
        static const std::string cm = [] {
            const char* b = SDL_GetBasePath();
#ifdef _WIN32
            const std::string p = std::string(b ? b : "") + "f1ce_content_manager.exe";
#else
            const std::string p = std::string(b ? b : "") + "f1ce_content_manager";
#endif
            SDL_PathInfo info;
            return SDL_GetPathInfo(p.c_str(), &info) ? p : std::string();
        }();
        // a slanted button of the band from its right edge (key: the keyboard key shown in it, or nullptr); right
        // moves to its left
        float right = W - 44 * S - std::max(text_w(F.xbold, 13, ver), text_w(F.semi, 15, status)) - 36 * S;
        auto band_button = [&](const char* id, const char* label, const char* key, const char* help) {
            const float bw = text_w(F.xbold, 15, label) + 40 * S + (key ? text_w(F.semi, 11, key) + 20 * S : 0), bh = 38 * S;
            const float bx = right - bw, by = (top_h - bh) / 2, sl = 10 * S;
            if (bx <= x + 60 * S) return false;
            right = bx - 12 * S;
            ImGui::SetCursorScreenPos(ImVec2(bx, by));
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            const bool clicked = ImGui::InvisibleButton(id, ImVec2(bw, bh));
            ImGui::PopItemFlag();
            const bool hv = ImGui::IsItemHovered();
            if (hv) g_help_hover = help;
            const ImVec2 q[4] = {ImVec2(bx + sl, by), ImVec2(bx + bw, by), ImVec2(bx + bw - sl, by + bh), ImVec2(bx, by + bh)};
            dl->AddConvexPolyFilled(q, 4, IM_COL32(255, 255, 255, hv ? 34 : 12));
            dl->AddPolyline(q, 4, IM_COL32(255, 255, 255, 100), ImDrawFlags_Closed, 1.5f * S);
            text(dl, F.xbold, 15, ImVec2(bx + 20 * S, by + 9 * S), WHITE, label);
            if (key) {
                const float kx = bx + 20 * S + text_w(F.xbold, 15, label) + 10 * S, kw = text_w(F.semi, 11, key) + 12 * S;
                dl->AddRect(ImVec2(kx, by + 10 * S), ImVec2(kx + kw, by + 28 * S), IM_COL32(158, 158, 158, 255), 3 * S, 0, 1.2f * S);
                text(dl, F.semi, 11, ImVec2(kx + 6 * S, by + 11.5f * S), WHITE, key);
            }
            return clicked;
        };
        if (!cm.empty()) {
            const float r0 = right;
            const bool clicked = band_button("cm", "CONTENT MANAGER", "F3",
                                             "Opens the Content Manager: season packs (teams, drivers, liveries, pictures) and player helmet packs.");
            if (clicked || (right != r0 && !modal && ImGui::IsKeyPressed(ImGuiKey_F3, false))) {   // (F3: when shown)
                save_all();   // (the game folder it reads from f1ce_launcher.ini)
                // the folder of MODS, PLAYER_HELMETS and f1ce_launcher.ini: the launcher's, or the data folder it uses
                const std::string& dir = opts::data_dir();
                const char* args[] = {cm.c_str(), dir.c_str(), nullptr};
                const SDL_PropertiesID p = SDL_CreateProperties();
                SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void*)args);
                SDL_SetBooleanProperty(p, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
                SDL_Process* proc = SDL_CreateProcessWithProperties(p);
                SDL_DestroyProperties(p);
                if (proc) SDL_DestroyProcess(proc);   // (it runs on its own)
                else SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "F1 CE", SDL_GetError(), g_window);
            }
        }
        // the theme (Dark / Light), as in the Content Manager: saved at once, the Content Manager starts with it
        if (band_button("theme", opts::dark_theme() ? "LIGHT" : "DARK", nullptr,
                        opts::dark_theme() ? "Switches the launcher to the light theme (white body)."
                                           : "Switches the launcher to the dark theme (dark grey body).")) {
            opts::set_dark_theme(!opts::dark_theme());
            save_all();
        }
    }

    // body: chevrons and sections on the left
    chevron(dl, ImVec2(40 * S, body_y + 30 * S), 300 * S, std::min(470 * S, body_y1 - body_y - 60 * S), G(240));
    chevron(dl, ImVec2(200 * S, body_y + 30 * S), 300 * S, std::min(470 * S, body_y1 - body_y - 60 * S), G(245));
    {
        const std::vector<int> list = sections();
        const float item_h = std::min(54 * S, (body_y1 - body_y - 40 * S) / list.size() - 8 * S), gap = 8 * S;
        const float total = list.size() * item_h + (list.size() - 1) * gap;
        float y = (body_y + body_y1 - total) / 2;
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        for (int i : list) {
            ImGui::SetCursorScreenPos(ImVec2(70 * S, y));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("section", ImVec2(330 * S, item_h)) && g_page != i) {
                g_page = i;
                g_focus_request = true;
            }
            const bool sel = i == g_page, hv = ImGui::IsItemHovered();
            ImGui::PopID();
            const float k = std::min(item_h / (54 * S), 1.0f);   // (smaller in a short window)
            const float size = (sel ? 40 : 32) * k;
            if (sel) chevron(dl, ImVec2(70 * S, y + (item_h - 26 * S * k) / 2), 18 * S * k, 26 * S * k, RED);
            const float ty = y + (item_h - size * S) / 2 - 2 * S;
            text(dl, F.black, size, ImVec2(114 * S + 2 * S, ty + 2 * S), IM_COL32(0, 0, 0, 30), SECTION_NAMES[i]);
            text(dl, F.black, size, ImVec2(114 * S, ty), sel ? G(17) : hv ? G(110) : GREY,
                 SECTION_NAMES[i]);
            y += item_h + gap;
        }
        ImGui::PopItemFlag();
    }

    // the section's rows, scrolled; position and description under them
    g_help.clear();
    g_help_hover = nullptr;
    const float rx = 420 * S, rw = W - rx - 56 * S, ry = body_y + 22 * S, help_h = 74 * S;
    // the section's own start button: Start in Multiplayer, Start Quick Race
    const bool page_button = g_page == opts::MULTIPLAYER || g_page == opts::QUICK_RACE;
    const float button_h = page_button ? 64 * S : 0;   // (under the rows, bottom right)
    ImGui::SetCursorScreenPos(ImVec2(rx, ry));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 3 * S));
    ImGui::BeginChild(SECTION_NAMES[g_page], ImVec2(rw, body_y1 - ry - help_h - button_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
    int rows = 0;
    const bool focus_first = g_focus_request && g_focus[g_page] == 0;
    wheel::frame(g_page == opts::WHEEL);
    if (g_page == opts::WHEEL) rows = wheel::rows();
    else if (g_page == opts::KEYBOARD) rows = input::keyboard_rows(0);
    else if (g_page == opts::GAMEPAD) rows = input::gamepad_rows(option_rows(opts::GAMEPAD, 0));
    else rows = option_rows(g_page, 0);
    if (focus_first) ImGui::SetScrollY(0);   // (the first row: the top of the section shows, the wheel's live view too)
    const float scroll = ImGui::GetScrollY(), scroll_max = ImGui::GetScrollMaxY();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    if (g_focus_request && rows == 0) g_focus_request = false;
    if (page_button) {   // a click, F6 / □ (X on Xbox pads)
        const bool online = g_page == opts::MULTIPLAYER;
        const char* label = online ? "START IN MULTIPLAYER" : "START QUICK RACE";
        const float pw = prompt_width(dl, A_PAGE_START), bh = 48 * S, slant = 12 * S;
        const float bw = pw + 14 * S + text_w(F.xbold, 19, label) + 2 * 26 * S;
        const float x1 = rx + rw - 18 * S, x0 = x1 - bw, y1 = body_y1 - help_h - 8 * S, y0 = y1 - bh;
        ImGui::SetCursorScreenPos(ImVec2(x0, y0));
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        const bool clicked = ImGui::InvisibleButton("page_start", ImVec2(bw, bh));
        ImGui::PopItemFlag();
        const bool hv = ImGui::IsItemHovered();
        if (hv)
            g_help_hover = online ? "Starts the game straight in its Multiplayer menu, with the settings above. Leaving "
                                    "Multiplayer goes on to the main game."
                                  : "Starts the game straight into a Quick Race, with the settings above (Game menu: "
                                    "the profile's last choice): your profile is loaded and the race waits on its Grid "
                                    "setup screen. After the race the game's menus are yours.";
        carbon(dl, ImVec2(x0, y0), ImVec2(x1, y1), 1);
        dl->AddTriangleFilled(ImVec2(x0, y0), ImVec2(x0 + slant, y0), ImVec2(x0, y1), BODY);
        dl->AddTriangleFilled(ImVec2(x1, y0), ImVec2(x1, y1), ImVec2(x1 - slant, y1), BODY);
        dl->AddLine(ImVec2(x0 + slant, y1 - 2 * S), ImVec2(x1 - slant - 2 * S, y1 - 2 * S), RED, 3 * S);
        if (hv) dl->AddRectFilled(ImVec2(x0 + slant, y0), ImVec2(x1 - slant, y1 - 4 * S), IM_COL32(255, 255, 255, 28));
        const float cy = (y0 + y1) / 2 - 1 * S, px = x0 + 26 * S;
        prompt(dl, A_PAGE_START, ImVec2(px, cy));
        text(dl, F.xbold, 19, ImVec2(px + pw + 14 * S, cy - 12 * S), WHITE, label);
        const bool key = !modal && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false) || ImGui::IsKeyPressed(ImGuiKey_F6, false));
        if (clicked || key) {
            if (online) start_game(opts::Start::MULTIPLAYER);
            else start_quick_race();
        }
    }
    {
        const float hy = body_y1 - help_h + 6 * S;
        char pos[32];
        snprintf(pos, sizeof(pos), "%d / %d", std::min(g_focus[g_page] + 1, rows), rows);
        text(dl, F.xbold, 14, ImVec2(rx + 18 * S, hy), GREY, pos);
        if (scroll < scroll_max - 1) {
            const int more = (int)std::ceil((scroll_max - scroll) / (39 * S));
            const std::string m = std::to_string(more) + " MORE";
            const float mw = text_w(F.xbold, 14, m);
            text(dl, F.xbold, 14, ImVec2(rx + rw - 36 * S - mw, hy), GREY, m);
            const float tx = rx + rw - 28 * S, ty = hy + 6 * S, s = 5 * S;
            dl->AddTriangleFilled(ImVec2(tx, ty), ImVec2(tx + 2 * s, ty), ImVec2(tx + s, ty + s * 1.4f), GREY);
        }
        std::string help = g_help.empty() && g_help_hover ? g_help_hover : g_help;
        float y = hy + 22 * S;
        if (const std::string problem = opts::game_path_problem(); !problem.empty()) {
            const std::string line = "GAME FOLDER: " + problem;
            text(dl, F.xbold, 14, ImVec2(rx + 18 * S, y), RED, line, rw - 36 * S);
            y += F.xbold->CalcTextSizeA(14 * S, FLT_MAX, rw - 36 * S, line.c_str()).y + 4 * S;   // (wraps)
        }
        text(dl, F.medium, 14, ImVec2(rx + 18 * S, y), HELP, help, rw - 36 * S);
    }

    // bottom band: the buttons
    chrome(dl, body_y1, W, false);
    carbon(dl, ImVec2(0, H - bot_h), ImVec2(W, H), 0.8f);
    {
        const float cy = H - bot_h / 2;
        float bx = 44 * S;
        auto hint = [&](Action a, const char* label) {
            bx += prompt(dl, a, ImVec2(bx, cy)) + 10 * S;
            text(dl, F.xbold, 19, ImVec2(bx, cy - 12 * S), WHITE, label);
            bx += text_w(F.xbold, 19, label) + 30 * S;
        };
        hint(A_SECTION, "SECTION");
        hint(A_CHANGE, "CHANGE");
        hint(A_SELECT, "SELECT");
        const float left_end = bx;
        // right: start, quit (clickable)
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        // returns its left edge; sets clicked. red: a slanted red fill (Start Game, as the Content Manager's Build)
        auto button = [&](Action a, const char* label, float right, bool red = false) {
            const float pw = prompt_width(dl, a);
            const float w = pw + 10 * S + text_w(F.xbold, 19, label);
            const float pad = red ? 22 * S : 8 * S, l = right - w - (red ? pad - 8 * S : 0);
            ImGui::SetCursorScreenPos(ImVec2(l - pad, cy - 22 * S));
            ImGui::PushID(label);
            const bool clicked = ImGui::InvisibleButton("b", ImVec2(w + 2 * pad, 44 * S));
            const bool hv = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
            if (red) {
                glossy_red(dl, l - pad, cy - 22 * S, l + w + pad, cy + 22 * S, 12 * S, hv, act);
            } else if (hv) {
                dl->AddRectFilled(ImVec2(l - 8 * S, cy - 22 * S), ImVec2(right + 8 * S, cy + 22 * S), IM_COL32(255, 255, 255, 28), 4 * S);
            }
            ImGui::PopID();
            prompt(dl, a, ImVec2(l, cy));
            const ImVec2 tp(l + pw + 10 * S, cy - 12 * S);
            if (red)   // (a thin black outline: the label drawn black around itself)
                for (int k = 0; k < 8; k++) {
                    const float a = k * 3.14159265f / 4, o = 1.3f * S;
                    text(dl, F.xbold, 19, ImVec2(tp.x + o * std::cos(a), tp.y + o * std::sin(a)), IM_COL32(0, 0, 0, 255), label);
                }
            text(dl, F.xbold, 19, tp, WHITE, label);
            return std::make_pair(l, clicked);
        };
        auto [start_l, start_clicked] = button(A_START, "START GAME", W - 44 * S, true);
        auto [quit_l, quit_clicked] = button(A_QUIT, "QUIT", start_l - 48 * S);
        if (start_clicked) start_game();
        if (quit_clicked) g_quit = true;
        // the game folder, between them: △ or a click picks it
        const float fx0 = left_end + 10 * S, fx1 = quit_l - 30 * S;
        if (fx1 - fx0 > 200 * S) {
            const std::string problem = opts::game_path_problem();
            const float bw = std::min(fx1 - fx0, 470 * S), bx0 = (fx0 + fx1 - bw) / 2;
            ImGui::SetCursorScreenPos(ImVec2(bx0, cy - 26 * S));
            const bool clicked = ImGui::InvisibleButton("folder", ImVec2(bw, 52 * S));
            const bool hv = ImGui::IsItemHovered();
            dl->AddRectFilled(ImVec2(bx0, cy - 26 * S), ImVec2(bx0 + bw, cy + 26 * S), IM_COL32(255, 255, 255, hv ? 28 : 15));
            dl->AddRect(ImVec2(bx0, cy - 26 * S), ImVec2(bx0 + bw, cy + 26 * S),
                        problem.empty() ? IM_COL32(255, 255, 255, 36) : RED, 0, 0, problem.empty() ? 1 : 2 * S);
            const float pw = prompt_width(dl, A_FOLDER);
            const float px = bx0 + bw - 16 * S - text_w(F.xbold, 16, "CHANGE") - 10 * S - pw;
            prompt(dl, A_FOLDER, ImVec2(px, cy));
            text(dl, F.xbold, 16, ImVec2(px + pw + 10 * S, cy - 10 * S), WHITE, "CHANGE");
            text(dl, F.xbold, 11, ImVec2(bx0 + 16 * S, cy - 19 * S), problem.empty() ? IM_COL32(158, 158, 158, 255) : RED,
                 problem.empty() ? "GAME FOLDER (PS3_GAME)" : "GAME FOLDER (PS3_GAME): NOT USABLE");
            dl->PushClipRect(ImVec2(bx0, cy - 26 * S), ImVec2(px - 10 * S, cy + 26 * S), true);
            text(dl, F.medium, 14, ImVec2(bx0 + 16 * S, cy - 3 * S), WHITE, opts::game_path());
            dl->PopClipRect();
            if (clicked) pick_folder();
        }
        ImGui::PopItemFlag();
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
    choice_list();
    text_edit();
    profile_dialog();
    clean_progress();
    // start: the gamepad's Start, F5 (also while nothing is modal)
    if (!modal && (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) || ImGui::IsKeyPressed(ImGuiKey_F5, false))) start_game();
    g_modal_last = g_list_on || g_edit_on || g_pd.on || g_clean.on;
}

void style() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = s.FrameRounding = s.PopupRounding = s.ChildRounding = 0;
    s.Colors[ImGuiCol_NavCursor] = ImVec4(0, 0, 0, 0);   // (the focused row is drawn in carbon instead)
    s.Colors[ImGuiCol_TextSelectedBg] = ImVec4(0.83f, 0.18f, 0.18f, 0.35f);
    set_theme(opts::dark_theme());   // (window, text field and text colours)
    s.FramePadding = ImVec2(8, 4);
}
ImFont* add_font(const unsigned char* data, unsigned size) {
    ImFontConfig c;
    c.FontDataOwnedByAtlas = false;
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF((void*)data, (int)size, 18.0f, &c);
}
}  // namespace

int run() {
    const char* base = SDL_GetBasePath();
    opts::init(base ? base : ".");
    g_ini.load(opts::ini_path());
    opts::load(g_ini);
    input::load(g_ini);

#ifdef _WIN32
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "101");   // (f1ce_launcher.rc)
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "101");
#endif
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "F1 CE", SDL_GetError(), nullptr);
        return 1;
    }
    // 1280x760 at the display's scale, within its usable area
    const SDL_DisplayID disp = SDL_GetPrimaryDisplay();
    float scale = SDL_GetDisplayContentScale(disp);
    if (scale <= 0) scale = 1;
    SDL_Rect usable{0, 0, 1280, 760};
    SDL_GetDisplayUsableBounds(disp, &usable);
    const float fit = std::min({scale, usable.w * 0.92f / 1280, usable.h * 0.9f / 760});
    g_window = SDL_CreateWindow("Formula One: Championship Edition", (int)(1280 * fit), (int)(760 * fit),
                                SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_SetWindowMinimumSize(g_window, 640, 380);
    g_renderer = SDL_CreateRenderer(g_window, nullptr);
    if (!g_window || !g_renderer) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "F1 CE", SDL_GetError(), nullptr);
        return 1;
    }
    SDL_SetRenderVSync(g_renderer, 1);
    g_exit_event = SDL_RegisterEvents(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.ConfigNavCursorVisibleAlways = true;   // (drawn transparent: the focused row is the cursor)
    F.black = add_font(font_black_italic, font_black_italic_size);
    F.xbold = add_font(font_extrabold_italic, font_extrabold_italic_size);
    F.semi = add_font(font_semibold_italic, font_semibold_italic_size);
    F.medium = add_font(font_medium, font_medium_size);
    io.FontDefault = F.medium;
    style();
    ImGui_ImplSDL3_InitForSDLRenderer(g_window, g_renderer);
    ImGui_ImplSDLRenderer3_Init(g_renderer);
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    make_carbon();
    make_logo();

    int frames = 0, idle = 0;
    bool shown = false;
    auto handle = [&](const SDL_Event& e) {
        if (g_renderer && capture_event(e)) return;
        if (g_renderer) ImGui_ImplSDL3_ProcessEvent(&e);
        switch (e.type) {
            case SDL_EVENT_QUIT: g_quit = true; break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED: if (e.window.windowID == SDL_GetWindowID(g_window)) g_quit = true; break;
            case SDL_EVENT_KEY_DOWN: case SDL_EVENT_MOUSE_BUTTON_DOWN: g_last_input = glyphs::KEYBOARD; break;
            case SDL_EVENT_GAMEPAD_ADDED: g_last_input = glyphs::pad_style(SDL_GetGamepadTypeForID(e.gdevice.which)); break;
            case SDL_EVENT_GAMEPAD_REMOVED: g_last_input = glyphs::KEYBOARD; break;
            case SDL_EVENT_JOYSTICK_BUTTON_DOWN: case SDL_EVENT_JOYSTICK_BUTTON_UP: case SDL_EVENT_JOYSTICK_HAT_MOTION:
                if (g_renderer) wheel_event(e);
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
                if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && std::abs(e.gaxis.value) < 16000) break;
                const SDL_JoystickID id = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? e.gbutton.which : e.gaxis.which;
                g_last_input = glyphs::pad_style(SDL_GetGamepadTypeForID(id));
                break;
            }
            default:
                if (e.type == g_exit_event) {
                    g_game_running = false;
                    opts::game_exited(g_ini);
                    if (!restore_renderer()) {
                        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "F1 CE", SDL_GetError(), nullptr);
                        g_quit = true;
                        break;
                    }
                    SDL_ShowWindow(g_window);
                    SDL_RaiseWindow(g_window);
                    wheel::resume();
                    if (const std::string m = opts::exit_message((unsigned)e.user.code); !m.empty())
                        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "F1 CE", m.c_str(), g_window);
                }
        }
    };
    while (!g_quit) {
        SDL_Event e;
        bool any = false;
        // idle: wait for input (a few frames after the last one: ImGui settles hover and nav), unless the wheel's
        // live views are on screen
        const bool live = (g_page == opts::WHEEL && !g_game_running) || g_clean.on;   // (or the cleaning's progress)
        if ((g_game_running || (idle > 4 && !live)) && SDL_WaitEventTimeout(&e, g_game_running ? -1 : 500)) {
            handle(e);
            any = true;
        }
        while (SDL_PollEvent(&e)) {
            handle(e);
            any = true;
        }
        if (g_quit) break;
        idle = any ? 0 : idle + 1;
        if (g_game_running || !g_renderer) continue;
        {
            std::lock_guard<std::mutex> l(g_folder_m);
            if (g_folder_new) {
                opts::game_path() = g_folder_pick;
                g_folder_new = false;
            }
        }
        // the wheel is opened by its own thread: its prompts from then on, as in the game (runtime/buttons.cpp)
        if (static bool had = false; wheel::connected() != had) {
            had = !had;
            if (had) g_last_input = glyphs::WHEEL;
            else if (g_last_input == glyphs::WHEEL) g_last_input = glyphs::KEYBOARD;
        }
        if (g_cap.on && g_cap.kind == Capture::PAD && !g_cap.armed && !pad_active()) g_cap.armed = true;
        if (g_cap.on && SDL_GetTicks() - g_cap.t0 > 8000) finish_capture(0);
        if (g_pad_quiet && !g_cap.on && !pad_active()) g_pad_quiet = false;
        const bool pad_nav = !(g_cap.on && g_cap.kind == Capture::PAD) && !g_pad_quiet;
        if (pad_nav) io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        else io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);   // (Tab switches section)
        frame();
        ImGui::PopItemFlag();
        ImGui::Render();
        if (g_game_running) {   // start_game() fired during frame(): drop the D3D renderer immediately
            release_renderer();
            continue;
        }
        const ImVec4 bg = ImGui::ColorConvertU32ToFloat4(BODY);
        SDL_SetRenderDrawColorFloat(g_renderer, bg.x, bg.y, bg.z, 1);
        SDL_RenderClear(g_renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), g_renderer);
        SDL_RenderPresent(g_renderer);
        if (!shown) {   // (after the first frame: no white flash)
            if (g_ini.get_int("game", "window_maximized", 0)) SDL_MaximizeWindow(g_window);
            SDL_ShowWindow(g_window);
            shown = true;
        }
        if (++frames == 2) {   // gamepads and the wheel after the window shows (DirectInput takes its time)
            SDL_InitSubSystem(SDL_INIT_GAMEPAD);
            wheel::start(g_ini);
        }
    }
    if (g_clean.thread.joinable()) g_clean.thread.join();   // (the window closed while cleaning)
    save_all();
    wheel::release();
    release_renderer();
    ImGui::DestroyContext();
    SDL_DestroyWindow(g_window);
    SDL_Quit();
    return 0;
}
}  // namespace ui

int main(int, char**) { return ui::run(); }
