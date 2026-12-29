// The Content Manager's look and controls: the launcher's carbon and chrome, slanted buttons, labelled fields in a
// grid, the row lists, picture cards (click: the full picture; Replace / Export / Open, or drop a PNG on it).
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

#include "cm.h"
#include "fs.h"
#include "images.h"
#include "logo_png.h"

namespace cm {
Fonts F;
float S = 1;
const ImU32 RED = IM_COL32(211, 47, 47, 255), RED_DARK = IM_COL32(160, 28, 28, 255), WHITE = IM_COL32(255, 255, 255, 255);
ImU32 INK = IM_COL32(27, 27, 27, 255), GREY = IM_COL32(154, 154, 154, 255), HELP = IM_COL32(95, 95, 95, 255),
      LIGHT = IM_COL32(238, 238, 238, 255), PANEL = IM_COL32(247, 247, 247, 255), BODY = WHITE;

namespace {
SDL_Texture *g_carbon, *g_logo;
float g_field_w = 200;
bool g_dark = false;
}

ImU32 G(int v, int alpha) {
    if (g_dark) v = 36 + (255 - v) * 9 / 10;   // white -> 36 (the body), 27 (ink) -> 241 (as the launcher)
    return IM_COL32(v, v, v, alpha);
}
ImU32 tint(int v) {
    if (!g_dark) return IM_COL32(255, v, v, 255);
    const int g = 36 + (255 - v) * 9 / 10;
    return IM_COL32(g + 40, g, g, 255);
}
bool dark_theme() { return g_dark; }
void set_theme(bool dark) {
    g_dark = dark;
    INK = G(27);
    GREY = G(154);
    HELP = G(95);
    LIGHT = G(238);
    PANEL = G(247);
    BODY = G(255);
    ImGuiStyle& s = ImGui::GetStyle();
    auto c = [](ImU32 u) { return ImGui::ColorConvertU32ToFloat4(u); };
    s.Colors[ImGuiCol_WindowBg] = c(BODY);
    s.Colors[ImGuiCol_PopupBg] = c(G(250));
    s.Colors[ImGuiCol_Text] = c(G(26));
    s.Colors[ImGuiCol_TextDisabled] = c(GREY);
    s.Colors[ImGuiCol_FrameBg] = c(G(240));
    s.Colors[ImGuiCol_ScrollbarGrab] = c(G(191));
    s.Colors[ImGuiCol_Border] = c(dark ? IM_COL32(90, 90, 90, 255) : IM_COL32(23, 23, 23, 255));
}

ImTextureRef tex(SDL_Texture* t) { return ImTextureRef((ImTextureID)(intptr_t)t); }
SDL_Texture* logo_texture() { return g_logo; }

void init_look(SDL_Renderer* r) {
    // carbon fibre: a 2x2 twill tile, horizontal and vertical tows in a checker, each lit across its width
    constexpr int N = 32, H = N / 2;
    Uint32 px[N * N];
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            const bool horiz = ((x / H) + (y / H)) % 2 == 0;
            const float t = (horiz ? (y % H) : (x % H)) / float(H - 1);
            const float lit = std::sin(t * 3.14159f);
            const int v = horiz ? (int)(22 + 26 * lit) : (int)(14 + 14 * lit);
            px[y * N + x] = 0xff000000u | (Uint32)v << 16 | (Uint32)v << 8 | (Uint32)v;
        }
    g_carbon = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, N, N);
    SDL_UpdateTexture(g_carbon, nullptr, px, N * 4);
    SDL_SetTextureScaleMode(g_carbon, SDL_SCALEMODE_LINEAR);
    if (SDL_Surface* s = SDL_LoadPNG_IO(SDL_IOFromConstMem(logo_png, logo_png_size), true)) {
        g_logo = SDL_CreateTextureFromSurface(r, s);
        SDL_SetTextureScaleMode(g_logo, SDL_SCALEMODE_LINEAR);
        SDL_DestroySurface(s);
    }
}

void carbon(ImDrawList* dl, ImVec2 a, ImVec2 b, float gloss) {
    dl->AddRectFilled(a, b, IM_COL32(22, 22, 22, 255));
    dl->PushClipRect(a, b, true);
    const float t = 16 * S;
    for (float y = a.y; y < b.y; y += t)
        for (float x = a.x; x < b.x; x += t) dl->AddImage(tex(g_carbon), ImVec2(x, y), ImVec2(x + t, y + t));
    const float mid = a.y + (b.y - a.y) * 0.45f;
    dl->AddRectFilledMultiColor(a, ImVec2(b.x, mid), IM_COL32(255, 255, 255, (int)(26 * gloss)),
                                IM_COL32(255, 255, 255, (int)(26 * gloss)), IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0));
    dl->AddRectFilledMultiColor(ImVec2(a.x, mid), b, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 90),
                                IM_COL32(0, 0, 0, 90));
    dl->PopClipRect();
}

void chrome(ImDrawList* dl, float x0, float x1, float y, bool top) {
    const float h = 8 * S;
    const ImU32 c0 = IM_COL32(140, 140, 140, 255), c1 = IM_COL32(244, 244, 244, 255), c2 = IM_COL32(181, 181, 181, 255),
                c3 = IM_COL32(233, 233, 233, 255);
    const ImU32 a = top ? c0 : c3, b = top ? c1 : c2, c = top ? c2 : c1, d = top ? c3 : c0;
    dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(x1, y + h * 0.45f), a, a, b, b);
    dl->AddRectFilledMultiColor(ImVec2(x0, y + h * 0.45f), ImVec2(x1, y + h * 0.75f), b, b, c, c);
    dl->AddRectFilledMultiColor(ImVec2(x0, y + h * 0.75f), ImVec2(x1, y + h), c, c, d, d);
}

void chevron(ImDrawList* dl, ImVec2 o, float w, float h, ImU32 col) {
    const ImVec2 up[4] = {o, ImVec2(o.x + w * 0.45f, o.y), ImVec2(o.x + w, o.y + h / 2), ImVec2(o.x + w * 0.55f, o.y + h / 2)};
    const ImVec2 dn[4] = {ImVec2(o.x + w * 0.55f, o.y + h / 2), ImVec2(o.x + w, o.y + h / 2), ImVec2(o.x + w * 0.45f, o.y + h),
                          ImVec2(o.x, o.y + h)};
    dl->AddConvexPolyFilled(up, 4, col);
    dl->AddConvexPolyFilled(dn, 4, col);
}

void text(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 col, const std::string& s, float wrap) {
    dl->AddText(f, size * S, p, col, s.c_str(), nullptr, wrap);
}
float text_w(ImFont* f, float size, const std::string& s) { return f->CalcTextSizeA(size * S, FLT_MAX, 0, s.c_str()).x; }
float text_h(ImFont* f, float size, const std::string& s, float wrap) {
    return f->CalcTextSizeA(size * S, FLT_MAX, wrap, s.c_str()).y;
}
std::string upper(const std::string& s) {
    std::string u = s;
    for (char& c : u)
        if ((unsigned char)c < 0x80) c = (char)toupper((unsigned char)c);
    return u;
}

// (one picture of 64 x 64 squares, not a rectangle per square: a page of cards would be 100 000 vertices, and the
// renderer's time grows with vertices x draw commands)
void checker(ImDrawList* dl, ImVec2 a, ImVec2 b, float cell) {
    constexpr int N = 64, PX = 8;
    static SDL_Texture* squares = nullptr;
    if (!squares) {
        Pixels p;
        p.w = p.h = N * PX;
        p.px.resize((size_t)p.w * p.h * 4);
        for (int y = 0; y < p.h; y++)
            for (int x = 0; x < p.w; x++) {
                unsigned char* q = &p.px[((size_t)y * p.w + x) * 4];
                q[0] = q[1] = q[2] = (x / PX + y / PX) % 2 ? 255 : 222;
                q[3] = 255;
            }
        squares = images::texture(p);
        if (!squares) return dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 255));
    }
    const float t = N * cell;
    for (float y = a.y; y < b.y; y += t)
        for (float x = a.x; x < b.x; x += t) {
            const ImVec2 e(std::min(x + t, b.x), std::min(y + t, b.y));
            dl->AddImage(tex(squares), ImVec2(x, y), e, ImVec2(0, 0), ImVec2((e.x - x) / t, (e.y - y) / t));
        }
}

void spinner(ImDrawList* dl, ImVec2 c, float r, ImU32 col) {
    const float t = (float)ImGui::GetTime() * 6.0f;
    dl->PathArcTo(c, r, t, t + 4.2f, 24);
    dl->PathStroke(col, 0, std::max(2.0f, r * 0.22f));
}

// ---------------------------------------------------------------- controls
void tooltip(const char* tip) {
    if (!tip || !*tip) return;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * S, 8 * S));
    if (ImGui::BeginTooltip()) {
        ImGui::PushFont(F.medium, 14 * S);
        ImGui::PushTextWrapPos(420 * S);
        ImGui::TextUnformatted(tip);
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        ImGui::EndTooltip();
    }
    ImGui::PopStyleVar();
}
namespace {
void slanted(ImDrawList* dl, ImVec2 a, ImVec2 b, float slant, ImU32 col) {
    const ImVec2 q[4] = {ImVec2(a.x + slant, a.y), ImVec2(b.x, a.y), ImVec2(b.x - slant, b.y), ImVec2(a.x, b.y)};
    dl->AddConvexPolyFilled(q, 4, col);
}
}  // namespace

bool button(const char* id, const std::string& label, Btn style, float w, const char* key, bool enabled, const char* tip) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const std::string t = upper(label);
    const float h = 32 * S, slant = 9 * S, fs = 14;
    const float kw = key ? text_w(F.semi, 11, key) + 12 * S : 0;
    if (w <= 0) w = text_w(F.xbold, fs, t) + 2 * 20 * S + (key ? kw + 10 * S : 0);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("b", ImVec2(w, h));
    ImGui::PopID();
    const bool hv = ImGui::IsItemHovered() && enabled, act = ImGui::IsItemActive() && enabled, foc = ImGui::IsItemFocused();
    if (ImGui::IsItemHovered()) tooltip(tip);
    ImU32 fill = 0, fg = INK;
    switch (style) {
        case Btn::PRIMARY: fill = act ? RED_DARK : hv ? IM_COL32(229, 57, 53, 255) : RED; fg = WHITE; break;
        case Btn::DARK:   // (on the dark body: lighter than it)
            fill = g_dark ? (act ? IM_COL32(40, 40, 40, 255) : hv ? IM_COL32(96, 96, 96, 255) : IM_COL32(74, 74, 74, 255))
                          : (act ? IM_COL32(10, 10, 10, 255) : hv ? IM_COL32(58, 58, 58, 255) : IM_COL32(32, 32, 32, 255));
            fg = WHITE;
            break;
        case Btn::LIGHT: fill = act ? G(200) : hv ? G(218) : G(232); break;
        case Btn::GHOST: fill = act ? IM_COL32(255, 255, 255, 50) : hv ? IM_COL32(255, 255, 255, 30) : IM_COL32(255, 255, 255, 10); fg = WHITE; break;
    }
    if (!enabled) fg = style == Btn::LIGHT ? G(170) : IM_COL32(255, 255, 255, 90);
    if (!enabled && style == Btn::PRIMARY) fill = IM_COL32(190, 120, 120, 255);
    slanted(dl, p, ImVec2(p.x + w, p.y + h), slant, fill);
    if (style == Btn::GHOST) {
        const ImVec2 q[4] = {ImVec2(p.x + slant, p.y), ImVec2(p.x + w, p.y), ImVec2(p.x + w - slant, p.y + h), ImVec2(p.x, p.y + h)};
        dl->AddPolyline(q, 4, IM_COL32(255, 255, 255, enabled ? 110 : 40), ImDrawFlags_Closed, 1.5f * S);
    }
    if (foc && ImGui::GetIO().NavVisible) {
        const ImVec2 q[4] = {ImVec2(p.x + slant, p.y), ImVec2(p.x + w, p.y), ImVec2(p.x + w - slant, p.y + h), ImVec2(p.x, p.y + h)};
        dl->AddPolyline(q, 4, RED, ImDrawFlags_Closed, 2 * S);
    }
    const float tw = text_w(F.xbold, fs, t), tx = p.x + (w - tw - (key ? kw + 10 * S : 0)) / 2;
    text(dl, F.xbold, fs, ImVec2(tx, p.y + (h - fs * S) / 2 - 2 * S), fg, t);
    if (key) {
        const float kx = tx + tw + 10 * S, ky = p.y + h / 2;
        dl->AddRect(ImVec2(kx, ky - 9 * S), ImVec2(kx + kw, ky + 9 * S), (fg & 0x00FFFFFF) | 0x90000000, 3 * S, 0, 1.2f * S);
        text(dl, F.semi, 11, ImVec2(kx + 6 * S, ky - 7.5f * S), fg, key);
    }
    return clicked && enabled;
}

void group_title(const std::string& title, const char* tip) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = 38 * S;
    ImGui::Dummy(ImVec2(w, h));
    const float y = p.y + 12 * S;
    slanted(dl, ImVec2(p.x, y), ImVec2(p.x + 9 * S, y + 18 * S), 4 * S, RED);
    slanted(dl, ImVec2(p.x + 11 * S, y), ImVec2(p.x + 16 * S, y + 18 * S), 3 * S, RED);
    const std::string t = upper(title);
    text(dl, F.black, 17, ImVec2(p.x + 24 * S, y - 2 * S), INK, t);
    float x = p.x + 24 * S + text_w(F.black, 17, t) + 12 * S;
    if (tip) {
        const ImVec2 c(x + 8 * S, y + 9 * S);
        const bool hv = ImGui::IsMouseHoveringRect(ImVec2(c.x - 9 * S, c.y - 9 * S), ImVec2(c.x + 9 * S, c.y + 9 * S));
        dl->AddCircle(c, 8 * S, hv ? RED : GREY, 0, 1.5f * S);
        text(dl, F.xbold, 12, ImVec2(c.x - text_w(F.xbold, 12, "?") / 2, c.y - 7.5f * S), hv ? RED : GREY, "?");
        if (hv) tooltip(tip);
        x += 26 * S;
    }
    dl->AddLine(ImVec2(x, y + 10 * S), ImVec2(p.x + w, y + 10 * S), G(222), 1.0f * S);
}

void note(const std::string& t, ImU32 col) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = text_h(F.medium, 14, t, w);
    text(dl, F.medium, 14, p, col, t, w);
    ImGui::Dummy(ImVec2(w, h + 4 * S));
}

namespace {
int resize_cb(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = (std::string*)d->UserData;
        s->resize((size_t)d->BufTextLen);
        d->Buf = s->data();
    }
    return 0;
}
}  // namespace

bool input_text(const char* id, std::string& s, float w, const char* hint, bool invalid, ImGuiInputTextFlags flags) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = 30 * S;
    ImGui::PushFont(F.medium, 15 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9 * S, (h - 15 * S) / 2 - 1 * S));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, invalid ? tint(228) : G(240));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, invalid ? tint(220) : G(232));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, G(255));
    ImGui::SetNextItemWidth(w);
    const bool changed = hint ? ImGui::InputTextWithHint(id, hint, s.data(), s.capacity() + 1, flags | ImGuiInputTextFlags_CallbackResize, resize_cb, &s)
                              : ImGui::InputText(id, s.data(), s.capacity() + 1, flags | ImGuiInputTextFlags_CallbackResize, resize_cb, &s);
    const bool active = ImGui::IsItemActive();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    ImGui::PopFont();
    const ImVec2 b = ImGui::GetItemRectMax();
    dl->AddRectFilled(ImVec2(p.x, b.y - 2 * S), b, invalid ? RED : active ? RED : G(190));
    return changed;
}

Grid grid_begin(int cols_max, float min_col_w, float row_h) {
    Grid g{};
    const float avail = ImGui::GetContentRegionAvail().x;
    g.gap = 18 * S;
    g.cols = std::clamp((int)((avail + g.gap) / (min_col_w * S + g.gap)), 1, std::max(1, cols_max));
    g.col_w = (avail - g.gap * (g.cols - 1)) / g.cols;
    g.row_h = row_h * S;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    g.x0 = p.x;
    g.y0 = p.y;
    g.y_end = p.y;
    return g;
}
void grid_cell(Grid& g) {
    const int c = g.n % g.cols, r = g.n / g.cols;
    ImGui::SetCursorScreenPos(ImVec2(g.x0 + c * (g.col_w + g.gap), g.y0 + r * g.row_h));
    g_field_w = g.col_w;
    g.n++;
    g.y_end = g.y0 + ((g.n + g.cols - 1) / g.cols) * g.row_h;
}
void grid_end(Grid& g) {
    ImGui::SetCursorScreenPos(ImVec2(g.x0, g.y_end));
    ImGui::Dummy(ImVec2(1, 1));
}

namespace {
void field_label(const std::string& label, bool invalid) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    std::string l = upper(label);
    for (char& c : l)
        if (c == '\n') c = ' ';
    dl->PushClipRect(p, ImVec2(p.x + g_field_w, p.y + 18 * S), true);
    text(dl, F.xbold, 11.5f, ImVec2(p.x + 2 * S, p.y + 1 * S), invalid ? RED : G(120), l);
    dl->PopClipRect();
    if (ImGui::IsMouseHoveringRect(p, ImVec2(p.x + g_field_w, p.y + 18 * S)) && text_w(F.xbold, 11.5f, l) > g_field_w)
        tooltip(label.c_str());
    ImGui::Dummy(ImVec2(g_field_w, 18 * S));
}
}  // namespace

bool field_text(const char* id, const std::string& label, std::string& buf, bool invalid, const std::string& err) {
    ImGui::BeginGroup();
    field_label(label, invalid);
    const bool ch = input_text(id, buf, g_field_w, nullptr, invalid);
    if (invalid && !err.empty() && ImGui::IsItemHovered()) tooltip(err.c_str());
    ImGui::EndGroup();
    return ch;
}

bool field_combo(const char* id, const std::string& label, const std::vector<std::string>& items, int& sel,
                 const std::string& shown) {
    ImGui::BeginGroup();
    field_label(label, false);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = g_field_w, h = 30 * S;
    ImGui::PushID(id);
    if (ImGui::InvisibleButton("combo", ImVec2(w, h))) ImGui::OpenPopup("list");
    const bool hv = ImGui::IsItemHovered(), open = ImGui::IsPopupOpen("list");
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), open ? BODY : hv ? G(232) : G(240));
    dl->AddRectFilled(ImVec2(p.x, p.y + h - 2 * S), ImVec2(p.x + w, p.y + h), open ? RED : G(190));
    const std::string cur = !shown.empty() ? shown : sel >= 0 && sel < (int)items.size() ? items[sel] : std::string();
    dl->PushClipRect(p, ImVec2(p.x + w - 26 * S, p.y + h), true);
    text(dl, F.medium, 15, ImVec2(p.x + 9 * S, p.y + (h - 15 * S) / 2 - 1 * S), INK, cur);
    dl->PopClipRect();
    const float ax = p.x + w - 17 * S, ay = p.y + h / 2;
    dl->AddTriangleFilled(ImVec2(ax - 5 * S, ay - 3 * S), ImVec2(ax + 5 * S, ay - 3 * S), ImVec2(ax, ay + 4 * S), RED);
    bool changed = false;
    ImGui::SetNextWindowPos(ImVec2(p.x, p.y + h));
    ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0), ImVec2(std::max(w, 320 * S), 360 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4 * S, 4 * S));
    if (ImGui::BeginPopup("list")) {
        static std::string filter;
        if (ImGui::IsWindowAppearing()) filter.clear();
        if (items.size() > 10) {
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            input_text("##filter", filter, std::max(w, 320 * S) - 8 * S, "Type to filter");
        }
        ImGui::PushFont(F.semi, 15 * S);
        const std::string f = lower(filter);
        for (int i = 0; i < (int)items.size(); i++) {
            if (!f.empty() && lower(items[i]).find(f) == std::string::npos) continue;
            ImGui::PushID(i);
            if (ImGui::Selectable(items[i].c_str(), i == sel, 0, ImVec2(0, 24 * S))) {
                sel = i;
                changed = true;
            }
            if (i == sel && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(0.5f);
            ImGui::PopID();
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}

bool colour_edit(const char* id, unsigned char c[3], float w, float h, const std::function<void()>& on_edit) {
    static std::string open_id;
    static bool edited = false;
    static float buf[3];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    if (ImGui::InvisibleButton("sw", ImVec2(w, h))) {
        for (int k = 0; k < 3; k++) buf[k] = c[k] / 255.0f;
        open_id = id;
        edited = false;
        ImGui::OpenPopup("pick");
    }
    const bool hv = ImGui::IsItemHovered();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(c[0], c[1], c[2], 255), 3 * S);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), hv ? RED : G(150), 3 * S, 0, (hv ? 2.0f : 1.0f) * S);
    bool done = false;
    ImGui::SetNextWindowSize(ImVec2(300 * S, 0));
    if (ImGui::BeginPopup("pick")) {
        ImGui::SetNextItemWidth(280 * S);
        if (ImGui::ColorPicker3("##pick", buf, ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_DisplayRGB)) {
            for (int k = 0; k < 3; k++) c[k] = (unsigned char)std::lround(std::clamp(buf[k], 0.0f, 1.0f) * 255);
            edited = true;
            if (on_edit) on_edit();
        }
        ImGui::EndPopup();
    } else if (open_id == id) {
        done = edited;
        open_id.clear();
        edited = false;
    }
    ImGui::PopID();
    return done;
}

int list_rows(const char* id, const std::vector<ListRow>& rows, int sel, bool scroll_to_sel) {
    int clicked = -1;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float h = 42 * S, slant = 8 * S;
    for (int i = 0; i < (int)rows.size(); i++) {
        const ListRow& r = rows[i];
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(i);
        if (ImGui::InvisibleButton(id, ImVec2(w, h))) clicked = i;
        ImGui::PopID();
        if (i == sel && scroll_to_sel) ImGui::SetScrollHereY(0.4f);
        const bool on = i == sel, hv = ImGui::IsItemHovered();
        if (on) {
            ImGui::GetWindowDrawList()->PushClipRect(p, ImVec2(p.x + w, p.y + h), true);
            carbon(dl, p, ImVec2(p.x + w, p.y + h), 1);
            dl->AddTriangleFilled(p, ImVec2(p.x + slant, p.y), ImVec2(p.x, p.y + h), BODY);
            dl->AddTriangleFilled(ImVec2(p.x + w, p.y), ImVec2(p.x + w, p.y + h), ImVec2(p.x + w - slant, p.y + h), BODY);
            dl->PopClipRect();
            chevron(dl, ImVec2(p.x + w - 26 * S, p.y + 13 * S), 11 * S, 16 * S, RED);
        } else {
            slanted(dl, p, ImVec2(p.x + w, p.y + h), slant,
                    hv ? G(222) : i % 2 ? PANEL : LIGHT);
        }
        float x = p.x + 16 * S;
        if (!r.badge.empty()) {
            const float bw = std::max(30 * S, text_w(F.black, 14, r.badge) + 12 * S);
            slanted(dl, ImVec2(x, p.y + 10 * S), ImVec2(x + bw, p.y + h - 10 * S), 5 * S, on ? RED : IM_COL32(60, 60, 60, 255));
            text(dl, F.black, 14, ImVec2(x + (bw - text_w(F.black, 14, r.badge)) / 2, p.y + 12 * S), WHITE, r.badge);
            x += bw + 10 * S;
        }
        const ImU32 fg = on ? WHITE : r.dim ? GREY : INK;
        dl->PushClipRect(ImVec2(x, p.y), ImVec2(p.x + w - (on ? 32 : 10) * S, p.y + h), true);
        if (r.sub.empty()) {
            text(dl, F.xbold, 16, ImVec2(x, p.y + (h - 16 * S) / 2 - 2 * S), fg, r.text);
        } else {
            text(dl, F.xbold, 15.5f, ImVec2(x, p.y + 4 * S), fg, r.text);
            text(dl, F.medium, 12, ImVec2(x, p.y + 23 * S), on ? IM_COL32(190, 190, 190, 255) : G(128), r.sub);
        }
        dl->PopClipRect();
        ImGui::Dummy(ImVec2(0, 2 * S));
    }
    return clicked;
}

// ---------------------------------------------------------------- picture cards
namespace {
struct CardGrid { float x0, y0, cw, gap, row_y, row_h; int cols, n; };
CardGrid g_cg;

std::string chip_of(const std::string& used) {
    if (used.rfind("in game", 0) == 0) return "IN GAME";
    if (used.rfind("garage", 0) == 0) return "GARAGE";
    return upper(used);
}

struct Viewer { bool on = false; std::string path, title; float zoom = 0; ImVec2 pan{0, 0}; bool drag = false; };
Viewer g_view;

void replace_file(const std::string& path, const std::string& src) {
    const std::string ext = lower(src.substr(src.rfind('.') == std::string::npos ? src.size() : src.rfind('.')));
    const Json* info = file_info(path);
    std::string err;
    if (ext == ".dds" && info && info->has("mask")) {
        message("Replace", file_name(path) + " is a greyscale mask: replace it with a PNG.");
        return;
    }
    if (ext == ".dds") {   // used as it is (upside down, as the game stores it)
        if (!copy_file(src, with_ext(path, ".dds"), &err)) return message("Replace", err);
    } else if (ext == ".png") {
        if (!copy_file(src, path, &err)) return message("Replace", err);
        remove_file(with_ext(path, ".dds"));
    } else {
        message("Replace", "Pictures are PNG files (or DDS, used as they are).");
        return;
    }
    images::forget(path);
    log(pack_rel(path) + ": replaced by " + file_name(src) + " (Build to apply)");
    toast(file_name(path) + " replaced: Build to apply");
}

void export_file(const std::string& path) {
    const std::string dds = with_ext(path, ".dds"), src = exists(dds) ? dds : path;
    if (!exists(src)) return;
    const std::string ext = src.substr(src.rfind('.') + 1);
    save_file("Export " + file_name(src), file_name(src), {{"Pictures", ext}}, [src](const std::string& dst) {
        if (dst.empty()) return;
        std::string err;
        if (copy_file(src, dst, &err)) {
            log(pack_rel(src) + ": exported to " + dst);
            toast("Exported " + file_name(src));
        } else {
            message("Export", err);
        }
    });
}

void ask_replace(const std::string& path) {
    pick_file("Replace " + file_name(path), {{"Pictures", "png;dds"}}, [path](const std::string& src) {
        if (!src.empty()) replace_file(path, src);
    });
}

// a small text button over a picture; true when clicked
bool overlay_button(ImDrawList* dl, const char* id, const char* label, ImVec2 p, float w, float h) {
    ImGui::SetCursorScreenPos(p);
    const bool c = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hv = ImGui::IsItemHovered();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), hv ? RED : IM_COL32(20, 20, 20, 225));
    text(dl, F.xbold, 11.5f, ImVec2(p.x + (w - text_w(F.xbold, 11.5f, label)) / 2, p.y + (h - 11.5f * S) / 2 - 1 * S), WHITE, label);
    return c;
}

// the picture fitted into a box (aspect kept), with its state
void picture(ImDrawList* dl, const std::string& path, ImVec2 a, ImVec2 b, bool full) {
    checker(dl, a, b, 8 * S);
    const std::string dds = with_ext(path, ".dds");
    if (!path.empty() && seen(dds)) {
        const char* t = "DDS FILE";
        text(dl, F.black, 18, ImVec2((a.x + b.x - text_w(F.black, 18, t)) / 2, (a.y + b.y) / 2 - 20 * S), HELP, t);
        const char* t2 = "used as it is by Build";
        text(dl, F.medium, 12, ImVec2((a.x + b.x - text_w(F.medium, 12, t2)) / 2, (a.y + b.y) / 2 + 2 * S), HELP, t2);
        return;
    }
    const images::Image& im = images::get(path, full);
    if (im.state == images::READY && im.tex) {
        const float bw = b.x - a.x, bh = b.y - a.y, k = std::min(bw / im.w, bh / im.h);
        const float w = im.w * k, h = im.h * k;
        const ImVec2 o(a.x + (bw - w) / 2, a.y + (bh - h) / 2);
        dl->AddImage(tex(im.tex), o, ImVec2(o.x + w, o.y + h));
    } else if (im.state == images::LOADING) {
        spinner(dl, ImVec2((a.x + b.x) / 2, (a.y + b.y) / 2), 12 * S, RED);
    } else {
        const char* t = path.empty() ? "NONE" : im.error == "missing" ? "NOT IN THIS PACK" : "CANNOT READ";
        text(dl, F.black, 16, ImVec2((a.x + b.x - text_w(F.black, 16, t)) / 2, (a.y + b.y) / 2 - 10 * S),
             IM_COL32(170, 170, 170, 255), t);
    }
}
}  // namespace

void card_grid_begin(float card_w, int multiple) {
    const float avail = ImGui::GetContentRegionAvail().x;
    g_cg.gap = 14 * S;
    g_cg.cols = std::max(1, (int)((avail + g_cg.gap) / (card_w * S + g_cg.gap)));
    if (multiple > 1) g_cg.cols = std::max(multiple, g_cg.cols / multiple * multiple);   // (pairs stay on one row)
    g_cg.cw = (avail - g_cg.gap * (g_cg.cols - 1)) / g_cg.cols;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    g_cg.x0 = p.x;
    g_cg.y0 = g_cg.row_y = p.y;
    g_cg.row_h = 0;
    g_cg.n = 0;
}

void card(const Card& c) {
    if (g_cg.n && g_cg.n % g_cg.cols == 0) {
        g_cg.row_y += g_cg.row_h + g_cg.gap;
        g_cg.row_h = 0;
    }
    const int col = g_cg.n % g_cg.cols;
    g_cg.n++;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = g_cg.cw, title_h = 26 * S, thumb_h = std::round(w * 0.62f);
    const ImVec2 p(g_cg.x0 + col * (w + g_cg.gap), g_cg.row_y);
    // the info under the picture: file name, where the game uses it, the note
    std::vector<std::string> chips;
    std::string name_line;
    const bool has = !c.path.empty() && (seen(c.path) || seen(with_ext(c.path, ".dds")));
    if (!c.path.empty()) {
        name_line = has ? file_name(c.path) : file_name(c.path) + ": not in this pack";
        if (const Json* info = file_info(c.path))
            if (const Json* u = info->get("used"))
                for (const Json& x : u->a) chips.push_back(x.s);
    } else if (c.note.empty()) {
        name_line = "this car has none";
    }
    const float pad = 8 * S, iw = w - 2 * pad;
    float info_h = pad;
    if (!name_line.empty()) info_h += 17 * S;
    if (!chips.empty()) info_h += 22 * S;
    if (!c.note.empty()) info_h += text_h(F.medium, 12.5f, c.note, iw) + 3 * S;
    info_h += pad;
    const float h = title_h + thumb_h + info_h;
    g_cg.row_h = std::max(g_cg.row_h, h);
    // (the card's number too: two cards of a page can show the same file, as a decal sheet shared by the LODs)
    static int frame = -1, count = 0;
    if (frame != ImGui::GetFrameCount()) frame = ImGui::GetFrameCount(), count = 0;
    const int number = count++;
    if (!ImGui::IsRectVisible(p, ImVec2(p.x + w, p.y + h))) {   // scrolled out: only its picture, read ahead
        if (has && !seen(with_ext(c.path, ".dds"))) images::get(c.path);
        return;
    }

    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), BODY);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), G(222), 0, 0, 1.0f * S);
    carbon(dl, p, ImVec2(p.x + w, p.y + title_h), 1);
    dl->AddTriangleFilled(ImVec2(p.x + w - 22 * S, p.y + title_h), ImVec2(p.x + w, p.y + title_h - 22 * S),
                          ImVec2(p.x + w, p.y + title_h), RED);
    dl->PushClipRect(p, ImVec2(p.x + w - 20 * S, p.y + title_h), true);
    text(dl, F.xbold, 12.5f, ImVec2(p.x + pad, p.y + 5.5f * S), WHITE, upper(c.title));
    dl->PopClipRect();
    // the picture: a click shows it at full size; Replace / Export / Open over it
    const ImVec2 ta(p.x + 1 * S, p.y + title_h), tb(p.x + w - 1 * S, p.y + title_h + thumb_h);
    picture(dl, c.path, ta, tb, false);
    ImGui::PushID((std::to_string(number) + (c.path.empty() ? c.title : c.path)).c_str());
    ImGui::SetCursorScreenPos(ta);
    const bool clicked = ImGui::InvisibleButton("pic", ImVec2(tb.x - ta.x, tb.y - ta.y));
    const bool hv = ImGui::IsItemHovered() || ImGui::IsMouseHoveringRect(ta, tb);
    bool used_button = false;
    if (hv && !c.path.empty()) {
        const float bh = 24 * S, by = tb.y - bh - 6 * S;
        const int nb = (c.replace ? 1 : 0) + (has ? 2 : 0);
        const float bw = std::min(86 * S, (tb.x - ta.x - 12 * S - (nb - 1) * 4 * S) / std::max(1, nb));
        float bx = ta.x + 6 * S;
        if (c.replace && overlay_button(dl, "rep", "REPLACE", ImVec2(bx, by), bw, bh)) ask_replace(c.path), used_button = true;
        if (c.replace) bx += bw + 4 * S;
        if (has && overlay_button(dl, "exp", "EXPORT", ImVec2(bx, by), bw, bh)) export_file(c.path), used_button = true;
        if (has) bx += bw + 4 * S;
        if (has && overlay_button(dl, "open", "OPEN", ImVec2(bx, by), bw, bh)) open_in_shell(c.path), used_button = true;
        if (ImGui::IsItemHovered() || used_button) {}
    }
    if (clicked && has && !used_button) open_viewer(c.path, c.title);
    if (c.replace && !c.path.empty()) {
        const std::string path = c.path;
        drop_target(ta, tb, [path](const std::string& src) {
            confirm("Replace picture", "Replace " + file_name(path) + " with " + file_name(src) + "?", "REPLACE",
                    [path, src] { replace_file(path, src); });
        });
        if (drop_hover(ta, tb)) {
            dl->AddRectFilled(ta, tb, IM_COL32(211, 47, 47, 70));
            dl->AddRect(ta, tb, RED, 0, 0, 3 * S);
            const char* t = "DROP TO REPLACE";
            text(dl, F.black, 16, ImVec2((ta.x + tb.x - text_w(F.black, 16, t)) / 2, (ta.y + tb.y) / 2 - 10 * S), WHITE, t);
        }
    }
    ImGui::PopID();
    // info
    float y = tb.y + pad;
    if (!name_line.empty()) {
        dl->PushClipRect(ImVec2(p.x, y), ImVec2(p.x + w - pad, y + 17 * S), true);
        text(dl, F.semi, 13, ImVec2(p.x + pad, y), has ? INK : RED, name_line);
        dl->PopClipRect();
        if (ImGui::IsMouseHoveringRect(ImVec2(p.x, y), ImVec2(p.x + w, y + 17 * S)) && pack_rel(c.path).size())
            ImGui::SetTooltip("%s", pack_rel(c.path).c_str());
        y += 17 * S;
    }
    if (!chips.empty()) {
        float x = p.x + pad;
        std::string all;
        for (const std::string& u : chips) {
            const std::string t = chip_of(u);
            const float cw = text_w(F.xbold, 10.5f, t) + 12 * S;
            if (x + cw > p.x + w - pad) break;
            const bool game = t == "IN GAME";
            dl->AddRectFilled(ImVec2(x, y + 3 * S), ImVec2(x + cw, y + 19 * S), game ? IM_COL32(33, 33, 33, 255) : G(228), 2 * S);
            text(dl, F.xbold, 10.5f, ImVec2(x + 6 * S, y + 4.5f * S), game ? WHITE : INK, t);
            x += cw + 4 * S;
            all += (all.empty() ? "Used: " : ", ") + u;
        }
        if (ImGui::IsMouseHoveringRect(ImVec2(p.x, y), ImVec2(p.x + w, y + 22 * S))) ImGui::SetTooltip("%s", all.c_str());
        y += 22 * S;
    }
    if (!c.note.empty()) text(dl, F.medium, 12.5f, ImVec2(p.x + pad, y + 1 * S), HELP, c.note, iw);
}

void card_grid_end() {
    const float y = g_cg.row_y + g_cg.row_h;
    ImGui::SetCursorScreenPos(ImVec2(g_cg.x0, y));
    ImGui::Dummy(ImVec2(1, 6 * S));
}

void replace_picture(const std::string& path, const std::string& src) { replace_file(path, src); }
void ask_replace_picture(const std::string& path) { ask_replace(path); }

// ---------------------------------------------------------------- the full picture
void open_viewer(const std::string& path, const std::string& title) { g_view = {true, path, title, 0, {0, 0}, false}; }
bool viewer_open() { return g_view.on; }

void viewer() {
    if (!g_view.on) return;
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 ds = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ds);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("viewer", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetWindowFocus();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(12, 12, 12, 238));
    const images::Image& im = images::get(g_view.path, true);
    const float top = 64 * S, bottom = 40 * S;
    const ImVec2 area0(24 * S, top), area1(ds.x - 24 * S, ds.y - bottom);
    ImGui::SetCursorScreenPos(area0);
    ImGui::InvisibleButton("canvas", ImVec2(area1.x - area0.x, area1.y - area0.y));
    const bool hv = ImGui::IsItemHovered();
    if (im.state == images::READY && im.tex) {
        const float fit = std::min((area1.x - area0.x) / im.w, (area1.y - area0.y) / im.h);
        if (g_view.zoom <= 0) g_view.zoom = std::min(fit, 4.0f);
        if (hv && io.MouseWheel != 0) {   // the point under the mouse stays there
            const float k = io.MouseWheel > 0 ? 1.15f : 1 / 1.15f, nz = std::clamp(g_view.zoom * k, fit * 0.25f, 32.0f);
            const ImVec2 c((area0.x + area1.x) / 2 + g_view.pan.x, (area0.y + area1.y) / 2 + g_view.pan.y);
            const ImVec2 m = io.MousePos;
            g_view.pan.x += (m.x - c.x) * (1 - nz / g_view.zoom);
            g_view.pan.y += (m.y - c.y) * (1 - nz / g_view.zoom);
            g_view.zoom = nz;
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0)) {
            g_view.pan.x += io.MouseDelta.x;
            g_view.pan.y += io.MouseDelta.y;
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) g_view.zoom = 0, g_view.pan = {0, 0};
        const float w = im.w * g_view.zoom, h = im.h * g_view.zoom;
        const ImVec2 o((area0.x + area1.x - w) / 2 + g_view.pan.x, (area0.y + area1.y - h) / 2 + g_view.pan.y);
        dl->PushClipRect(area0, area1, true);
        checker(dl, o, ImVec2(o.x + w, o.y + h), 12 * S);
        dl->AddImage(tex(im.tex), o, ImVec2(o.x + w, o.y + h));
        dl->AddRect(ImVec2(o.x - 1, o.y - 1), ImVec2(o.x + w + 1, o.y + h + 1), IM_COL32(255, 255, 255, 60));
        dl->PopClipRect();
    } else if (im.state == images::LOADING) {
        spinner(dl, ImVec2(ds.x / 2, ds.y / 2), 20 * S, RED);
    }
    // top: title, file, size, buttons
    carbon(dl, ImVec2(0, 0), ImVec2(ds.x, top - 8 * S), 1);
    chrome(dl, 0, ds.x, top - 8 * S, true);
    text(dl, F.black, 22, ImVec2(24 * S, 8 * S), WHITE, upper(g_view.title));
    char sz[64] = "";
    if (im.w) snprintf(sz, sizeof(sz), "   %d x %d   %.0f%%", im.w, im.h, g_view.zoom * 100);
    text(dl, F.medium, 13, ImVec2(24 * S, 34 * S), IM_COL32(180, 180, 180, 255), pack_rel(g_view.path) + sz);
    float bx = ds.x - 24 * S;
    auto top_button = [&](const char* id, const char* label, Btn style, const char* key) {
        const float w = text_w(F.xbold, 14, label) + 40 * S + (key ? text_w(F.semi, 11, key) + 22 * S : 0);
        bx -= w;
        ImGui::SetCursorScreenPos(ImVec2(bx, 12 * S));
        bx -= 10 * S;
        return button(id, label, style, w, key);
    };
    if (top_button("vclose", "Close", Btn::GHOST, "ESC") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
        ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        g_view.on = false;
    const std::string path = g_view.path;
    if (top_button("vopen", "Open", Btn::GHOST, nullptr)) open_in_shell(path);
    if (top_button("vexp", "Export", Btn::GHOST, nullptr)) export_file(path);
    if (top_button("vrep", "Replace", Btn::PRIMARY, nullptr)) ask_replace(path);
    const char* hint = "MOUSE WHEEL: ZOOM   ·   DRAG: MOVE   ·   DOUBLE CLICK: FIT";
    text(dl, F.xbold, 12, ImVec2((ds.x - text_w(F.xbold, 12, hint)) / 2, ds.y - bottom + 12 * S), IM_COL32(150, 150, 150, 255), hint);
    ImGui::End();
    ImGui::PopStyleVar();
}
}  // namespace cm
