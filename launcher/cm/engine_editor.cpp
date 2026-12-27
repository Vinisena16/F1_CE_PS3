// The engine sound editor (AUDIO > Engine editor): the recordings of each of the game's engines on a rev range, as the
// game mixes them; click one to hear it, adjust it (volume, gain, reverb, fades), export it or put another in its place.
// IMPORT copies an engine from the game into the pack; Save writes the pack's version, which every car with that engine
// plays (no Build). The sound work is in engine_set.cpp; here the page and the player: single recordings, the game's
// way of playing a steady one, and a simplified copy of its mixer.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <random>

#include "../../third_party/imgui-1.93.0/imgui_internal.h"   // ClearActiveID
#include "backend.h"
#include "engine_set.h"
#include "fs.h"
#include "pages.h"

namespace cm {
namespace {
using eng::Piece;
using Pcm = std::shared_ptr<const std::vector<int16_t>>;

// ---------------------------------------------------------------- the open engines
struct Open {
    eng::Set set;
    bool pack = false, dirty = false;   // the pack's version (else the game's, only to listen to); changed since Save
    int sel = 0;
    std::string error;
};
std::map<std::string, Open> g_open;
bool g_zoom = false;

Open& open_set(const std::string& name) {
    auto it = g_open.find(name);
    if (it != g_open.end()) return it->second;
    Open& o = g_open[name];
    if (eng::in_pack(pack()->path, name)) {
        o.pack = eng::load_pack(pack()->path, name, o.set, o.error);
        if (!o.pack) log("engine editor: " + o.error);
    }
    if (!o.pack) {
        std::string err;
        const std::string usr = usrdir();
        if (usr.empty()) err = "Choose the game folder: FOLDERS, top right.";
        else eng::load_game(usr, name, o.set, err);
        if (!err.empty()) o.error = err, o.set.pieces.clear();
    }
    return o;
}

// ---------------------------------------------------------------- the player (SDL's sound thread; its stream's lock)
std::minstd_rand g_rng{20061};
int rnd(int n) { return n > 0 ? (int)(g_rng() % (unsigned)n) : 0; }

// A steady recording as the game plays it (0x5E91C): forwards to a random block of the second half, crossfading into the
// same block backwards, back to a random block of the first half, and so on
struct Voice {
    Pcm pcm;
    int L = 0, half = 0;
    int k = 0, e = 0, k2 = 0, stage = 0, i = 0;
    float a = 0, b = 0;
    double frac = 0, rate = 1, rate_to = 1;
    float gain = 0, gain_to = 0;
    int piece = -1;

    void start(const Piece& p, int index) {
        piece = index;
        pcm = std::make_shared<std::vector<int16_t>>(p.out);
        L = p.samples, half = p.blocks / 2;
        k = 0;
        turn();
        a = step(), b = step();
    }
    void turn() { e = half + rnd(half), k2 = rnd(half), stage = 0, i = (k + 1) * L; }
    float at(int n) const { return n >= 0 && n < (int)pcm->size() ? (*pcm)[(size_t)n] / 32768.0f : 0.0f; }
    float step() {
        for (;;) {
            const float t = (float)i / (float)L * 1.5707963f;
            if (stage == 0) {
                if (i < e * L) return at(i++);
                stage = 1, i = 0;
            } else if (stage == 1) {
                if (i < L) {
                    const float v = at(e * L + i) * std::cos(t) + at(e * L + L - 1 - i) * std::sin(t);
                    i++;
                    return v;
                }
                stage = 2, i = e * L - 1;
            } else if (stage == 2) {
                if (i >= (k2 + 1) * L) return at(i--);
                stage = 3, i = 0;
            } else {
                if (i < L) {
                    const float v = at(k2 * L + L - 1 - i) * std::cos(t) + at(k2 * L + i) * std::sin(t);
                    i++;
                    return v;
                }
                k = k2;
                turn();
            }
        }
    }
    float next() {
        const float v = a + (b - a) * (float)frac;
        rate += (rate_to - rate) * 0.001, gain += (gain_to - gain) * 0.001f;
        for (frac += rate; frac >= 1; frac -= 1) a = b, b = step();
        return v * gain;
    }
};
struct Shot { Pcm pcm; size_t at = 0; float gain = 1; };
enum class Play { NONE, ONCE, GAME, ENGINE };
struct Player {
    SDL_AudioStream* stream = nullptr;
    bool failed = false;
    std::string set;              // whose sounds play
    // under the stream's lock:
    Play mode = Play::NONE;
    int piece = -1;               // ONCE, GAME: which recording
    Pcm pcm;
    size_t at = 0;
    std::vector<Voice> voices;
    std::vector<Shot> shots;
} g_play;
float g_revs = 0.45f, g_throttle = 1, g_tc = 0;   // the mixer's controls

void SDLCALL fill(void*, SDL_AudioStream* stream, int need, int) {
    float buf[512];
    Player& p = g_play;
    for (int left = need / (int)sizeof(float); left > 0;) {
        const int n = std::min(left, 512);
        for (int i = 0; i < n; i++) {
            float v = 0;
            if (p.mode == Play::ONCE) {
                if (p.pcm && p.at < p.pcm->size()) v = (*p.pcm)[p.at++] / 32768.0f;
                else p.mode = Play::NONE;
            }
            for (Voice& x : p.voices) v += x.next();
            for (Shot& s : p.shots)
                if (s.at < s.pcm->size()) v += (*s.pcm)[s.at++] / 32768.0f * s.gain;
            buf[i] = std::clamp(v * 0.8f, -1.0f, 1.0f);
        }
        SDL_PutAudioStreamData(stream, buf, n * (int)sizeof(float));
        left -= n;
    }
}
struct Lock {
    Lock() { SDL_LockAudioStream(g_play.stream); }
    ~Lock() { SDL_UnlockAudioStream(g_play.stream); }
};
bool player_ready() {
    if (g_play.stream) return true;
    if (g_play.failed) return false;
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, eng::RATE};
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) g_play.stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, fill, nullptr);
    if (!g_play.stream) {
        g_play.failed = true;
        message("Sound", std::string("No sound output: ") + SDL_GetError());
        return false;
    }
    return true;
}
Play playing() {
    if (!g_play.stream) return Play::NONE;
    Lock l;
    return g_play.mode;
}
void stop() {
    if (!g_play.stream) return;
    {
        Lock l;
        g_play.mode = Play::NONE;
        g_play.voices.clear();
        g_play.shots.clear();
    }
    SDL_PauseAudioStreamDevice(g_play.stream);
    SDL_ClearAudioStream(g_play.stream);
}
void play_piece(const eng::Set& s, int index, bool as_game, size_t from = 0) {
    music_stop();
    stop();
    if (!player_ready()) return;
    const Piece& p = s.pieces[(size_t)index];
    {
        Lock l;
        g_play.set = s.name;
        g_play.piece = index;
        if (as_game && p.steady()) {
            Voice v;
            v.start(p, index);
            v.gain = v.gain_to = 1;
            g_play.voices.push_back(std::move(v));
            g_play.mode = Play::GAME;
        } else {
            g_play.pcm = std::make_shared<std::vector<int16_t>>(p.out);
            g_play.at = from;
            g_play.mode = Play::ONCE;
        }
    }
    SDL_ResumeAudioStreamDevice(g_play.stream);
}

// how loud each recording of a layer is at these revs: linear between neighbours
std::vector<float> weights(const std::vector<const Piece*>& l, float x) {
    std::vector<float> w(l.size());
    for (size_t j = 0; j < l.size(); j++) {
        const float at = l[j]->place;
        if (x < at) w[j] = j == 0 ? 1.0f : x <= l[j - 1]->place ? 0.0f : (x - l[j - 1]->place) / (at - l[j - 1]->place);
        else w[j] = j + 1 == l.size() ? 1.0f : x >= l[j + 1]->place ? 0.0f : (l[j + 1]->place - x) / (l[j + 1]->place - at);
    }
    return w;
}
std::vector<std::pair<int, float>> mix_of(const eng::Set& s) {   // recording, volume
    const float c = g_tc * s.settings[eng::TC_VOLUME];
    const float g[3] = {g_throttle * s.settings[eng::ON_VOLUME] * (1 - c), (1 - g_throttle) * s.settings[eng::OFF_VOLUME] * (1 - c), c};
    std::vector<std::pair<int, float>> out;
    for (int k = 0; k < 3; k++) {
        std::vector<const Piece*> l;
        std::vector<int> ids;
        for (int i = 0; i < (int)s.pieces.size(); i++)
            if (s.pieces[(size_t)i].layer == k) l.push_back(&s.pieces[(size_t)i]), ids.push_back(i);
        const std::vector<float> w = weights(l, g_revs);
        for (size_t j = 0; j < l.size(); j++) out.push_back({ids[j], w[j] * g[k]});
    }
    return out;
}
void set_mix(const eng::Set& s, bool at_once = false) {
    const auto m = mix_of(s);
    Lock l;
    for (Voice& v : g_play.voices)
        for (const auto& [id, gain] : m)
            if (id == v.piece) {
                v.gain_to = gain;
                v.rate_to = std::clamp(g_revs / s.pieces[(size_t)id].native(), 0.05, 8.0);
                if (at_once) v.gain = v.gain_to, v.rate = v.rate_to;
            }
}
void start_engine(const eng::Set& s) {
    music_stop();
    stop();
    if (!player_ready()) return;
    {
        Lock l;
        g_play.set = s.name;
        g_play.mode = Play::ENGINE;
        for (int i = 0; i < (int)s.pieces.size(); i++)
            if (s.pieces[(size_t)i].layer < 3) {
                g_play.voices.emplace_back();
                g_play.voices.back().start(s.pieces[(size_t)i], i);
            }
    }
    set_mix(s, true);
    SDL_ResumeAudioStreamDevice(g_play.stream);
}
void gear_change(const eng::Set& s, int layer) {
    std::vector<const Piece*> l;
    for (const Piece& p : s.pieces)
        if (p.layer == layer) l.push_back(&p);
    if (l.empty() || !player_ready()) return;
    if (playing() != Play::ENGINE) music_stop(), stop();
    {
        Lock k;
        const Piece& p = *l[(size_t)rnd((int)l.size())];
        std::erase_if(g_play.shots, [](const Shot& x) { return x.at >= x.pcm->size(); });
        g_play.set = s.name;
        g_play.shots.push_back({std::make_shared<std::vector<int16_t>>(p.out), 0,
                                p.level * s.settings[layer == 5 ? eng::UP_VOLUME : eng::DOWN_VOLUME]});
    }
    SDL_ResumeAudioStreamDevice(g_play.stream);
}
// a recording changed: what plays goes on with the new sound
void refresh_playing(const eng::Set& s, int index) {
    if (!g_play.stream || g_play.set != s.name) return;
    Pcm now = std::make_shared<std::vector<int16_t>>(s.pieces[(size_t)index].out);
    Lock l;
    if (g_play.mode == Play::ONCE && g_play.piece == index) g_play.pcm = now;
    for (Voice& v : g_play.voices)
        if (v.piece == index) v.pcm = now;
}

// ---------------------------------------------------------------- editing
void changed(Open& o) {
    o.dirty = true;
    mark_dirty();
}
void adjust(Open& o, int index, const eng::Adjust& a) {
    Piece& p = o.set.pieces[(size_t)index];
    if (p.adj == a) return;
    p.adj = a;
    eng::render(p);
    refresh_playing(o.set, index);
    changed(o);
}
void import_engine(const std::string& name) {
    stop();
    const std::string usr = usrdir();
    if (usr.empty()) return message("Game folder", "Choose the game folder first (PS3_GAME, with USRDIR/offline.wad): FOLDERS, top right.");
    Open o;
    std::string err;
    if (!eng::load_game(usr, name, o.set, err)) return message("Import", err);
    o.pack = true;
    const auto it = g_open.find(name);
    if (it != g_open.end() && !it->second.set.pieces.empty()) o.sel = std::min(it->second.sel, (int)o.set.pieces.size() - 1);
    Open& now = g_open[name] = std::move(o);
    changed(now);
    toast("Engine imported");
}
std::string number(int v) {   // 19,300
    std::string s = std::to_string(v);
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert((size_t)i, ",");
    return s;
}
std::string title_of(const eng::Set& s, const Piece& p) {
    return std::string(eng::LAYER_NAMES[p.layer]) + " " + std::to_string(p.index + 1) +
           (p.steady() ? ", recorded at " + number(s.rpm_of(p)) + " rpm" : "");
}
// the new recording is in: its adjustments start again (an exported file already has them in it)
void imported(Open& o, int index, const std::string& file) {
    stop();
    Piece& p = o.set.pieces[(size_t)index];
    p.source = file;
    p.adj = {};
    eng::render(p);
    changed(o);
    log(o.set.name + ": " + title_of(o.set, p) + " <- " + file);
    toast("Recording imported");
}
// "..._5449rpm.wav": the revs in a file's name (0: none)
int rpm_in_name(const std::string& file) {
    const std::string f = lower(file);
    for (size_t at = f.find("rpm"); at != std::string::npos; at = f.find("rpm", at + 1)) {
        size_t e = at;
        while (e > 0 && (f[e - 1] == ' ' || f[e - 1] == '_' || f[e - 1] == '-')) e--;
        size_t b = e;
        while (b > 0 && isdigit((unsigned char)f[b - 1])) b--;
        if (e - b >= 3 && e - b <= 5) return atoi(f.substr(b, e - b).c_str());
    }
    return 0;
}
void fit(const std::string& set, int index, std::shared_ptr<std::vector<int16_t>> pcm, const std::string& file, double rpm) {
    const auto it = g_open.find(set);
    if (it == g_open.end() || !it->second.pack || index >= (int)it->second.set.pieces.size()) return;
    Open& o = it->second;
    Piece p = o.set.pieces[(size_t)index];
    double match = 0;
    std::string err;
    if (!eng::fit_steady(o.set, p, *pcm, rpm, match, err)) return message("Import file", err);
    o.set.pieces[(size_t)index] = std::move(p);
    imported(o, index, file);
}
void import_file(const std::string& set, int index, const std::string& path) {
    if (path.empty()) return;
    Json req = Json::object();
    req["cmd"] = Json::string("engine_decode");
    req["path"] = Json::string(path);
    const int pack_index = A.cur;
    backend::request(req, [set, index, path, pack_index](const Reply& r) {
        if (!r.ok) return message("Import file", r.error);
        const auto it = g_open.find(set);
        if (pack_index != A.cur || it == g_open.end() || !it->second.pack || index >= (int)it->second.set.pieces.size()) return;
        Open& o = it->second;
        Piece& p = o.set.pieces[(size_t)index];
        auto pcm = std::make_shared<std::vector<int16_t>>();
        std::string err;
        if (!eng::read_wav(r.result.str("file"), *pcm, err)) return message("Import file", err);
        const std::string file = file_name(path);
        if (!p.steady()) {
            bool cut = false;
            if (!eng::fit_shot(p, *pcm, cut, err)) return message("Import file", err);
            imported(o, index, file);
            if (cut) message("Import file", "Gear-change sounds can last 1.05 seconds: the end of " + file + " was cut, with a short fade.");
            return;
        }
        // the length of the old one: a recording exported from here and changed in another program
        if ((int)pcm->size() == p.blocks * p.samples) return fit(set, index, pcm, file, 0);
        const int named = rpm_in_name(file), guess = named ? 0 : (int)std::lround(eng::guess_rpm(*pcm, o.set.rpm_of(p)));
        Dialog d;
        d.title = "Engine speed of this recording";
        d.text = "At which revs was " + file + " recorded? The game speeds it up and slows it down from there, so a wrong value plays "
                 "this recording out of tune with the others.\n\n" +
                 std::string(named   ? "The value is from the file's name."
                             : guess ? "If you know the revs, type them. The value here is only a guess from the sound: it expects revs near those of the "
                                     "recording it replaces, and can be far off. Listen to the result with Try the mix."
                                     : "The sound gave no clear value: this is the one of the recording it replaces.") +
                 "\nThe steadiest part is used, up to about a second.";
        d.buttons = {"Import", "Cancel"};
        d.input = true;
        d.input_label = "Revs (rpm)";
        d.value = std::to_string(named ? named : guess ? guess : o.set.rpm_of(p));
        d.done = [set, index, pcm, file](int b, const std::string& v, bool) {
            if (b != 0) return;
            std::string n;
            for (char c : v)
                if (isdigit((unsigned char)c)) n += c;
                else if (c != ',' && c != '.' && c != ' ') return message("Import file", "The revs are a whole number, for example 12500.");
            fit(set, index, pcm, file, n.empty() || n.size() > 6 ? 0 : atoi(n.c_str()));
        };
        dialog(std::move(d));
    });
}
void export_piece(const eng::Set& s, const Piece& p) {
    auto pcm = std::make_shared<std::vector<int16_t>>(p.out);
    save_file("Export recording", eng::file_name_of(s, p), {{"WAV", "wav"}}, [pcm](const std::string& path) {
        if (path.empty()) return;
        const std::string to = lower(path).ends_with(".wav") ? path : path + ".wav";
        if (!eng::write_wav(to, *pcm)) return message("Export", "Could not write " + to);
        log("exported " + to);
        toast("Recording exported");
    });
}
void game_recording(const std::string& set, int index) {   // one recording as the game has it
    eng::Set g;
    std::string err;
    if (usrdir().empty() || !eng::load_game(usrdir(), set, g, err)) return message("The game's recording", err.empty() ? "Choose the game folder first." : err);
    Open& o = open_set(set);
    if (index >= (int)o.set.pieces.size()) return;
    const Piece& p = o.set.pieces[(size_t)index];
    for (Piece& q : g.pieces)
        if (q.layer == p.layer && q.index == p.index) {
            stop();
            q.pitch = (float)(q.pitch * o.set.rpm / g.rpm);   // (the engine's pitch may be another one: Max RPM)
            o.set.pieces[(size_t)index] = q;
            changed(o);
            return;
        }
}

// ---------------------------------------------------------------- drawing
ImU32 colour(int layer, float alpha = 1) {
    static const unsigned char LIGHT_C[4][3] = {{211, 47, 47}, {31, 111, 178}, {154, 100, 0}, {75, 122, 43}},
                               DARK_C[4][3] = {{255, 84, 104}, {95, 176, 240}, {224, 166, 64}, {140, 197, 106}};
    const unsigned char* c = (dark_theme() ? DARK_C : LIGHT_C)[layer >= eng::STEADY ? 3 : std::min(layer, 2)];
    return IM_COL32(c[0], c[1], c[2], (int)(255 * alpha));
}
void panel(ImDrawList* dl, ImVec2 a, ImVec2 b) {
    dl->AddRectFilled(a, b, PANEL);
    dl->AddRect(a, b, G(215), 0, 0, 1 * S);
}
void centred(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 col, const std::string& t) {
    text(dl, f, size, ImVec2(p.x - text_w(f, size, t) / 2, p.y), col, t);
}

// the rev range: a row per layer, a peak per recording; the gear changes as boxes as long as they last
void draw_map(Open& o) {
    const eng::Set& s = o.set;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    std::vector<int> steady, shots;
    for (int l = 0; l < eng::LAYERS; l++)
        if (s.count(l)) (l < eng::STEADY ? steady : shots).push_back(l);
    const float w = ImGui::GetContentRegionAvail().x, rh = 66 * S, sh = 34 * S, top = 12 * S, axis = 30 * S;
    const float h = top + rh * (float)steady.size() + axis + sh * (float)shots.size() + 10 * S;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    panel(dl, p, ImVec2(p.x + w, p.y + h));
    const float x0 = p.x + 190 * S, x1 = p.x + w - 34 * S;
    auto X = [&](float v) { return x0 + (x1 - x0) * v; };
    const float ay = p.y + top + rh * (float)steady.size();
    for (int i = 0; i <= 5; i++) {
        dl->AddLine(ImVec2(X(i / 5.0f), p.y + top), ImVec2(X(i / 5.0f), ay + 4 * S), G(215), 1 * S);
        centred(dl, F.medium, 12, ImVec2(X(i / 5.0f), ay + 7 * S), GREY, number((int)std::lround(s.car_rpm * i / 5)));
    }
    text(dl, F.medium, 12, ImVec2(p.x + 14 * S, ay + 7 * S), GREY, "Car's revs (rpm)");
    auto mark = [&](const Piece& q, ImVec2 at) {   // changed in this pack
        if (q.changed()) dl->AddCircle(at, 8.5f * S, INK, 0, 1.6f * S);
    };
    for (size_t k = 0; k < steady.size(); k++) {
        std::vector<int> ids;
        std::vector<const Piece*> l;
        for (int i = 0; i < (int)s.pieces.size(); i++)
            if (s.pieces[(size_t)i].layer == steady[k]) ids.push_back(i), l.push_back(&s.pieces[(size_t)i]);
        const float y = p.y + top + rh * (float)k, base = y + rh - 6 * S, peak = y + 22 * S;
        text(dl, F.xbold, 14, ImVec2(p.x + 14 * S, y + 32 * S), INK, eng::LAYER_NAMES[steady[k]]);
        ImGui::SetCursorScreenPos(ImVec2(x0 - 8 * S, y));
        ImGui::PushID(steady[k]);
        const bool click = ImGui::InvisibleButton("layer", ImVec2(x1 - x0 + 16 * S, rh - 2 * S));
        ImGui::PopID();
        int over = -1;
        if (ImGui::IsItemHovered() || click) {   // the loudest one at these revs
            const std::vector<float> at = weights(l, std::clamp((ImGui::GetIO().MousePos.x - x0) / (x1 - x0), 0.0f, 1.0f));
            over = (int)(std::max_element(at.begin(), at.end()) - at.begin());
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        for (int pass = 0; pass < 2; pass++)   // (the selected one over the others)
            for (int j = 0; j < (int)l.size(); j++) {
                const bool sel = ids[(size_t)j] == o.sel;
                if (sel != (pass == 1)) continue;
                const bool first = j == 0, last = j + 1 == (int)l.size();
                std::vector<ImVec2> q;
                if (first) q.push_back(ImVec2(X(0), base)), q.push_back(ImVec2(X(0), peak));
                else q.push_back(ImVec2(X(l[(size_t)j - 1]->place), base));
                q.push_back(ImVec2(X(l[(size_t)j]->place), peak));
                if (last) q.push_back(ImVec2(X(1), peak)), q.push_back(ImVec2(X(1), base));
                else q.push_back(ImVec2(X(l[(size_t)j + 1]->place), base));
                dl->AddConvexPolyFilled(q.data(), (int)q.size(), colour(steady[k], sel ? 0.55f : j == over ? 0.32f : 0.13f));
                dl->AddPolyline(q.data(), (int)q.size(), colour(steady[k]), ImDrawFlags_Closed, (sel ? 2.0f : 1.0f) * S);
            }
        for (int j = 0; j < (int)l.size(); j++) {
            const ImVec2 at(X(l[(size_t)j]->place), peak);
            dl->AddCircleFilled(at, 5.5f * S, colour(steady[k]));
            mark(*l[(size_t)j], at);
            const bool sel = ids[(size_t)j] == o.sel;
            centred(dl, sel ? F.black : F.medium, sel ? 14 : 12, ImVec2(at.x, peak - (sel ? 24 : 22) * S), sel ? INK : GREY, std::to_string(j + 1));
        }
        if (over >= 0) tooltip(title_of(s, *l[(size_t)over]).c_str());
        if (click && over >= 0) {
            if (playing() != Play::ENGINE) stop();
            o.sel = ids[(size_t)over];
        }
    }
    for (size_t k = 0; k < shots.size(); k++) {
        const float y = ay + axis + sh * (float)k;
        text(dl, F.xbold, 14, ImVec2(p.x + 14 * S, y + 5 * S), INK, eng::LAYER_NAMES[shots[k]]);
        float total = 0;
        for (const Piece& q : s.pieces)
            if (q.layer == shots[k]) total += (float)q.out.size() / eng::RATE;
        const float scale = std::min(300 * S, (x1 - x0 - 8 * 6 * S) / std::max(total, 0.1f));
        float x = x0;
        for (int i = 0; i < (int)s.pieces.size(); i++) {
            const Piece& q = s.pieces[(size_t)i];
            if (q.layer != shots[k]) continue;
            const float bw = std::max(18 * S, (float)q.out.size() / eng::RATE * scale);
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            ImGui::PushID(1000 + i);
            if (ImGui::InvisibleButton("shot", ImVec2(bw, 26 * S))) {
                if (playing() != Play::ENGINE) stop();
                o.sel = i;
            }
            ImGui::PopID();
            const bool hv = ImGui::IsItemHovered(), sel = i == o.sel;
            if (hv) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand), tooltip(title_of(s, q).c_str());
            const ImVec2 b(x + bw, y + 26 * S);
            dl->AddRectFilled(ImVec2(x, y), b, colour(q.layer, sel ? 0.55f : hv ? 0.32f : 0.13f), 3 * S);
            dl->AddRect(ImVec2(x, y), b, q.changed() ? INK : colour(q.layer), 3 * S, 0, (sel || q.changed() ? 2.0f : 1.0f) * S);
            centred(dl, sel ? F.black : F.medium, 13, ImVec2(x + bw / 2, y + 5 * S), sel ? INK : GREY, std::to_string(q.index + 1));
            x += bw + 6 * S;
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
    ImGui::Dummy(ImVec2(w, 6 * S));
}

// the sound of the selected recording with its blocks; behind it, faint, without the adjustments. A click plays from there
void draw_wave(Open& o) {
    const eng::Set& s = o.set;
    const Piece& q = s.pieces[(size_t)o.sel];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = 170 * S;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool click = ImGui::InvisibleButton("wave", ImVec2(w, h));
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    panel(dl, p, ImVec2(p.x + w, p.y + h));
    const bool zoom = g_zoom && q.steady();
    const int len = zoom ? 2 * q.samples : (int)q.out.size();
    if (len <= 0) return;
    dl->PushClipRect(p, ImVec2(p.x + w, p.y + h), true);
    if (q.steady())
        for (int b = 0; b * q.samples < len; b++) {
            const float x = p.x + (float)b * (float)q.samples / (float)len * w, x2 = x + (float)q.samples / (float)len * w;
            if (b % 2) dl->AddRectFilled(ImVec2(x, p.y), ImVec2(x2, p.y + h), G(225, 130));
            text(dl, F.medium, 11, ImVec2(x + 5 * S, p.y + 3 * S), GREY, std::to_string(b + 1));
        }
    const float mid = p.y + h / 2 + 4 * S, top = std::max({q.raw_peak, std::min(q.peak, 1.0f), 0.02f}), half = (h / 2 - 16 * S) / top / 32768;
    const float px = std::max(1.0f, std::floor(S));
    auto wave = [&](const std::vector<int16_t>& v, ImU32 col) {
        for (float x = 0; x < w; x += px) {
            const int a = (int)((double)x / w * len), b = std::max(a + 1, (int)((double)(x + px) / w * len));
            int lo = 32767, hi = -32768;
            for (int i = a; i <= b && i < (int)v.size(); i++) lo = std::min(lo, (int)v[(size_t)i]), hi = std::max(hi, (int)v[(size_t)i]);
            if (lo > hi) break;
            dl->AddRectFilled(ImVec2(p.x + x, mid - (float)hi * half), ImVec2(p.x + x + px, std::max(mid - (float)lo * half, mid - (float)hi * half + 1)), col);
        }
    };
    if (!q.adj.neutral()) wave(q.raw, G(170));
    wave(q.out, colour(q.layer, q.adj.neutral() ? 1.0f : 0.85f));
    if (g_play.stream && g_play.set == s.name) {
        Lock l;
        if (g_play.mode == Play::ONCE && g_play.piece == o.sel && (int)g_play.at < len) {
            const float x = p.x + (float)g_play.at / (float)len * w;
            dl->AddRectFilled(ImVec2(x, p.y), ImVec2(x + 2 * S, p.y + h), INK);
        }
    }
    dl->PopClipRect();
    if (click) play_piece(s, o.sel, false, (size_t)std::clamp((ImGui::GetIO().MousePos.x - p.x) / w * (float)len, 0.0f, (float)len - 1));
}

// label, slider, value; Ctrl+click types a value, a double click puts it back to def
bool slider(const char* id, const std::string& label, float& v, float lo, float hi, float def, const char* format, const char* tip, bool enabled = true) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = std::min(ImGui::GetContentRegionAvail().x, 900 * S), lw = 170 * S, h = 28 * S;
    text(dl, F.xbold, 14, ImVec2(p.x, p.y + 6 * S), enabled ? INK : G(150), label);
    ImGui::SetCursorScreenPos(ImVec2(p.x + lw, p.y));
    ImGui::PushFont(F.medium, 14 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8 * S, (h - 14 * S) / 2));
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 12 * S);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, G(232));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, G(224));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, G(224));
    ImGui::PushStyleColor(ImGuiCol_Text, INK);
    ImGui::SetNextItemWidth(w - lw);
    ImGui::BeginDisabled(!enabled);
    const float before = v;
    ImGui::SliderFloat(id, &v, lo, hi, format, ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) v = def, ImGui::ClearActiveID();
    ImGui::EndDisabled();
    if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !ImGui::IsItemActive()) tooltip(tip);
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + 6 * S));
    ImGui::Dummy(ImVec2(w, 0));
    return v != before;
}

void facts(const std::vector<std::pair<std::string, std::string>>& f) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const int cols = std::max(1, (int)(w / (190 * S)));
    for (int i = 0; i < (int)f.size(); i++) {
        const ImVec2 q(p.x + w / (float)cols * (float)(i % cols), p.y + 40 * S * (float)(i / cols));
        text(dl, F.medium, 12, q, GREY, f[(size_t)i].first);
        text(dl, F.xbold, 14, ImVec2(q.x, q.y + 15 * S), INK, f[(size_t)i].second);
    }
    ImGui::Dummy(ImVec2(w, 40 * S * (float)(((int)f.size() + cols - 1) / cols) + 4 * S));
}

template <class... T>
std::string form(const char* f, T... v) {
    char b[160];
    snprintf(b, sizeof b, f, v...);
    return b;
}

// the cars that play a set, from the pack's choices (Engines)
std::string used_by(const std::string& set) {
    std::string inside, outside;
    for (const std::string& t : A.season.race_teams) {
        const Json *own = A.season.engine_own.get(t), *now = A.season.engines.get(t);
        const Json* row = find_row("teams", t);
        const std::string name = row ? team_name(*row) : t;
        auto uses = [&](const char* k) {
            const std::string mine = own ? own->str(k) : "";
            return (now ? now->str(k, mine) : mine) == set;
        };
        if (uses("onboard")) inside += (inside.empty() ? "" : ", ") + name;
        if (uses("outside")) outside += (outside.empty() ? "" : ", ") + name;
    }
    std::string t;
    if (!inside.empty()) t = "When you drive: " + inside + ".";
    if (!outside.empty()) t += (t.empty() ? "" : "   ") + std::string("As other cars and on TV cameras: ") + outside + ".";
    for (const char* c : {"t51", "fw06", "fw18", "rs01", "ra272", "alfa158"})
        if (set.rfind(c, 0) == 0) t = "The classic car it is named after." + (t.empty() ? "" : "   " + t);
    return t.empty() ? "No car in this pack plays it: choose it for a team on the Engines tab." : t;
}

void recording_panel(const std::string& name, Open& o) {
    eng::Set& s = o.set;
    const int n = (int)s.pieces.size(), index = o.sel = std::clamp(o.sel, 0, n - 1);
    const Piece& p = s.pieces[(size_t)index];
    group_title(title_of(s, p));
    note(std::string(eng::LAYER_NOTES[p.layer]) + (p.source.empty() ? "" : "   Imported from " + p.source + "."));
    const Play now = g_play.set == name ? playing() : Play::NONE;
    {
        Row row;
        if (row("once", "Play as recorded", now == Play::ONCE ? Btn::PRIMARY : Btn::DARK, "From start to end (or click the wave to play from there)")) play_piece(s, index, false);
        if (p.steady() && row("game", "Play as the game does", now == Play::GAME ? Btn::PRIMARY : Btn::DARK, "Back and forth between random blocks, for as long as the revs stay there"))
            play_piece(s, index, true);
        if (row("stop", "Stop", Btn::LIGHT, nullptr, now != Play::NONE)) stop();
        if (p.steady() && row("zoom", g_zoom ? "Show all blocks" : "Zoom to 2 blocks", Btn::LIGHT)) g_zoom = !g_zoom;
        if (row("prev", "Previous", Btn::LIGHT)) stop(), o.sel = (index + n - 1) % n;
        if (row("next", "Next", Btn::LIGHT)) stop(), o.sel = (index + 1) % n;
    }
    ImGui::Dummy(ImVec2(0, 4 * S));
    if (o.sel != index) return;   // (another one from the next frame)
    draw_wave(o);
    ImGui::Dummy(ImVec2(0, 4 * S));
    std::vector<std::pair<std::string, std::string>> f = {{"Length", form("%.2f s", (double)p.out.size() / eng::RATE)}};
    if (p.steady()) {
        f.push_back({"Loudest at", number((int)std::lround(p.place * s.car_rpm)) + " rpm"});
        f.push_back({"Played there at", form("%.0f%% of recorded speed", 100 * p.place / p.native())});
        f.push_back({"Blocks", form("%d of %.1f ms", p.blocks, p.samples * 1000.0 / eng::RATE)});
        f.push_back({"Turns per block", std::to_string(s.turns_of(p))});
        std::string gears;
        for (int b = 0; b < 9; b++)
            if (p.gears >> b & 1) gears += std::string(gears.empty() ? "" : " ") + "RN1234567"[b];
        f.push_back({"Gears", (p.gears & 0x1FF) == 0x1FF ? "all" : gears});
    }
    f.push_back({"Average level", p.rms > 1e-5f ? form("%.1f dB", 20 * std::log10(p.rms)) : "silent"});
    facts(f);

    // the adjustments
    const char* need = o.pack ? nullptr : "IMPORT this engine first (top of the page)";
    eng::Adjust a = p.adj;
    float volume = a.volume * 100, reverb = a.reverb * 100, in = a.fade_in * 1000, out = a.fade_out * 1000;
    const float longest = std::min(1000.0f, std::floor((float)p.raw.size() * 1000 / eng::RATE));
    if (slider("##volume", "Volume", volume, 0, 200, 100, "%.0f %%", need ? need : "How loud it is, 100% as recorded. Double click: back to 100%. Ctrl+click: type a value.", o.pack)) a.volume = volume / 100;
    if (slider("##gain", "Gain", a.gain, -24, 24, 0, "%+.1f dB", need ? need : "Drives the sound harder: peaks are rounded off instead of crackling, so it gets denser as it gets louder.", o.pack) && std::fabs(a.gain) < 0.05f) a.gain = 0;
    if (slider("##reverb", "Reverb", reverb, 0, 100, 0, "%.0f %%", need ? need : "The echo of a small room. Gear changes get up to 0.4 seconds longer for it to fade.", o.pack)) a.reverb = reverb / 100;
    if (slider("##fadein", "Fade-in", in, 0, longest, 0, "%.0f ms", need ? need : "From silence at the start.", o.pack)) a.fade_in = in / 1000;
    if (slider("##fadeout", "Fade-out", out, 0, longest, 0, "%.0f ms", need ? need : "To silence at the end.", o.pack)) a.fade_out = out / 1000;
    if (o.pack) adjust(o, index, a);
    if (p.peak > 1.0f) note(form("Too loud: the peaks are cut off (%.1f dB over). Lower Volume; Gain does not cut them.", 20 * std::log10(p.peak)), RED);
    if (p.steady() && (p.adj.fade_in > 0 || p.adj.fade_out > 0))
        note("The game plays a steady recording back and forth, so these fades are heard again and again, not once. Listen with Play as the game does.");
    ImGui::Dummy(ImVec2(0, 4 * S));
    Row row;
    if (row("export", "Export WAV...", Btn::DARK, "This recording as you hear it, adjustments included (48 kHz mono 16-bit)")) export_piece(s, p);
    if (row("import", "Import file...", Btn::PRIMARY, need ? need : "Another recording in its place: WAV, MP3, FLAC or OGG (or drop a file on this page)", o.pack))
        pick_file("Recording for " + title_of(s, p), {{"Audio files", "wav;mp3;flac;ogg"}}, [name, index](const std::string& path) { import_file(name, index, path); });
    if (row("layer", "Adjust the whole row", Btn::LIGHT, need ? need : "The same volume, gain, reverb and fades for every recording of this row", o.pack && n > 1)) {
        const eng::Adjust all = p.adj;
        const int layer = p.layer;
        for (int i = 0; i < n; i++)
            if (s.pieces[(size_t)i].layer == layer) adjust(o, i, all);
    }
    if (row("reset", "Reset adjustments", Btn::LIGHT, nullptr, o.pack && !p.adj.neutral())) adjust(o, index, {});
    if (row("orig", "Game's recording", Btn::LIGHT, "This recording as the game has it", o.pack && p.changed())) game_recording(name, index);
}

void mixer_panel(const std::string& name, Open& o) {
    const eng::Set& s = o.set;
    group_title("Try the mix", "A simplified copy of the game's mixer, with this engine's own settings. Gear changes play only their sound here; in "
                               "the game the revs also swing. Distance, echo and the car's other sounds are left out.");
    const bool on = g_play.set == name && playing() == Play::ENGINE;
    {
        Row row;
        if (row("engine", on ? "Stop engine" : "Start engine", on ? Btn::PRIMARY : Btn::DARK)) on ? stop() : start_engine(s);
        if (row("up", "Up-shift", Btn::LIGHT, nullptr, s.count(5) > 0)) gear_change(s, 5);
        if (row("down", "Down-shift", Btn::LIGHT, nullptr, s.count(6) > 0)) gear_change(s, 6);
    }
    ImGui::Dummy(ImVec2(0, 4 * S));
    const float one = (float)s.car_rpm;
    float rpm = g_revs * one, throttle = g_throttle * 100, tc = g_tc * 100;
    if (slider("##revs", "Revs", rpm, one * 0.15f, (float)s.max_rpm(), one * 0.45f, "%.0f rpm", "The car's revs, up to its limiter")) g_revs = rpm / one;
    if (slider("##throttle", "Throttle", throttle, 0, 100, 100, "%.0f %%", nullptr)) g_throttle = throttle / 100;
    if (!s.count(2)) g_tc = 0;
    else if (slider("##tc", "Traction control", tc, 0, 100, 0, "%.0f %%", nullptr)) g_tc = tc / 100;
    if (on) set_mix(s);
    std::string heard;
    for (const auto& [id, v] : mix_of(s))
        if (v > 0.02f) heard += (heard.empty() ? "" : ", ") + std::string(eng::LAYER_NAMES[s.pieces[(size_t)id].layer]) + " " +
                                std::to_string(s.pieces[(size_t)id].index + 1) + form(" (%.0f%%)", 100 * v);
    note("Mixing now: " + heard);
}

void settings_table(const eng::Set& s) {
    group_title("Settings stored with the engine", "How the engine reacts. The names come from reading the game's code, they are not the developers' own.");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = std::min(ImGui::GetContentRegionAvail().x, 900 * S), rh = 24 * S;
    int n = 0;
    for (int i = 0; i < eng::SETTINGS; i++) {
        if (i == 3 || i == 4) continue;   // (0 in every set)
        const float y = p.y + rh * (float)n;
        if (n++ % 2 == 0) dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w, y + rh), PANEL);
        text(dl, F.medium, 14, ImVec2(p.x + 10 * S, y + 4 * S), INK, eng::SETTING_NAMES[i][0]);
        const std::string v = form("%.4g", s.settings[i]);
        text(dl, F.xbold, 14, ImVec2(p.x + 400 * S - text_w(F.xbold, 14, v), y + 4 * S), INK, v);
        text(dl, F.medium, 13, ImVec2(p.x + 412 * S, y + 5 * S), GREY, eng::SETTING_NAMES[i][1]);
    }
    ImGui::Dummy(ImVec2(w, rh * (float)n + 4 * S));
}

void max_rpm_dialog(const std::string& name, const std::string& v) {
    const int now = open_set(name).set.max_rpm();
    Dialog d;
    d.title = "Max RPM";
    d.text = "The revs of the limiter, the same number as Max RPM on the TEAMS page (set it there too, for each car: this one is only for the sound).\n\n"
             "Change the pitch: at its limiter the engine sounds higher or lower, by as much as the revs change.\n"
             "Keep the pitch: the sound stays the same, only the numbers of the graph change.";
    d.buttons = {"Change the pitch", "Keep the pitch", "Cancel"};
    d.input = true;
    d.input_label = "Max RPM (now " + number(now) + ")";
    d.value = v.empty() ? std::to_string(now) : v;
    d.done = [name](int b, const std::string& t, bool) {
        const auto it = g_open.find(name);
        if (b == 2 || it == g_open.end() || !it->second.pack) return;
        std::string n;
        bool ok = true;
        for (char c : t)
            if (isdigit((unsigned char)c)) n += c;
            else if (c != ',' && c != '.' && c != ' ') ok = false;
        const int max = ok && !n.empty() && n.size() < 7 ? atoi(n.c_str()) : 0;
        if (max < MIN_RPM || max > MAX_RPM) return message("Max RPM", "Whole numbers from " + number(MIN_RPM) + " to " + number(MAX_RPM) + " can be used.");
        Open& o = it->second;
        if (max == o.set.max_rpm()) return;
        o.set.set_max_rpm(max, b == 0);
        changed(o);
        toast(b == 0 ? "Max RPM and pitch changed" : "Max RPM changed");
    };
    dialog(std::move(d));
}
// the cars that play this engine and have another limiter on the TEAMS page
std::string other_limits(const std::string& name, const eng::Set& s) {
    std::string out;
    for (const std::string& t : A.season.race_teams) {
        const Json *own = A.season.engine_own.get(t), *now = A.season.engines.get(t);
        const std::string mine = own ? own->str("onboard") : "";
        const int max = team_max_rpm(t);
        if ((now ? now->str("onboard", mine) : mine) != name || !max || std::abs(max - s.max_rpm()) <= 1) continue;
        const Json* row = find_row("teams", t);
        out += (out.empty() ? "" : ", ") + (row ? team_name(*row) : t) + " " + number(max);
    }
    return out;
}

// tests: F1CE_CM_ENGINE="demo" (IMPORT, and adjustments on the first recordings) or an audio file (IMPORT, then this
// file in place of the first recording)
void test_mode(const std::string& name) {
    static const char* t = SDL_getenv("F1CE_CM_ENGINE");
    if (!t || !*t) return;
    const std::string what = t;
    t = nullptr;
    import_engine(name);
    Open& o = open_set(name);
    if (!o.pack || o.set.pieces.size() < 2) return;
    if (what != "demo") return import_file(name, 0, what);
    adjust(o, 0, {0.6f, 6, 0.4f, 0.1f, 0.2f});
    adjust(o, 1, {2.0f, 0, 0, 0, 0});
}
}  // namespace

bool engine_in_pack(const std::string& set) {
    const auto it = g_open.find(set);
    if (it != g_open.end()) return it->second.pack;
    static std::map<std::string, bool> known;   // (asked every frame by the lists)
    static std::string of;
    static Uint64 at = 0;
    if (!pack()) return false;
    if (of != pack()->path || SDL_GetTicks() - at > 2000) known.clear(), of = pack()->path, at = SDL_GetTicks();
    const auto k = known.find(set);
    return k != known.end() ? k->second : known[set] = eng::in_pack(pack()->path, set);
}
void engine_editor_stop() {
    if (g_play.stream && !SDL_AudioStreamDevicePaused(g_play.stream)) stop();
}
bool engine_editor_playing() {
    if (!g_play.stream || SDL_AudioStreamDevicePaused(g_play.stream)) return false;
    Lock l;
    return g_play.mode != Play::NONE;
}
void engine_editor_reset() {
    engine_editor_stop();
    g_open.clear();
}
void engine_editor_quit() {
    if (g_play.stream) SDL_DestroyAudioStream(g_play.stream);
    g_play.stream = nullptr;
}
bool engine_editor_save(std::string* err) {
    for (auto& [name, o] : g_open)
        if (o.dirty && o.pack) {
            if (!eng::save_pack(pack()->path, o.set, *err)) return false;
            o.dirty = false;
            log(pack()->name + ": engine " + name + " saved (AUDIO/ENGINES)");
        }
    return true;
}

namespace {
// "Ferrari (onboard)", "Ferrari (outside)": one row, two tabs. A classic car has one set for both
const std::string ONBOARD = " (onboard)", OUTSIDE = " (outside)";
bool g_outside = false;   // the tab, kept from team to team
std::string set_named(const std::string& name) {
    for (const auto& es : ENGINE_SETS)
        if (name == es[1]) return es[0];
    return {};
}
std::string shown_name(const std::string& set) {
    for (const auto& es : ENGINE_SETS)
        if (set == es[0]) return es[1];
    return set;
}
std::string team_of(const std::string& shown) {   // without the ending; "" for a classic car
    for (const std::string& end : {ONBOARD, OUTSIDE})
        if (shown.ends_with(end)) return shown.substr(0, shown.size() - end.size());
    return {};
}
}  // namespace
std::vector<std::string> engine_editor_ids() {
    std::vector<std::string> ids;
    for (const auto& es : ENGINE_SETS)
        if (!std::string(es[1]).ends_with(OUTSIDE)) ids.push_back(es[0]);
    return ids;
}

void engine_editor_page(float x0, float y0, float x1, float y1) {
    const float lw = std::clamp((x1 - x0) * 0.22f, 230 * S, 320 * S), gap = 22 * S;
    std::vector<ListRow> rows;
    const std::vector<std::string> ids = engine_editor_ids();
    if (const std::string shown = shown_name(A.sel[AUDIO]); shown.ends_with(OUTSIDE))   // (opened with an outside set)
        A.sel[AUDIO] = set_named(team_of(shown) + ONBOARD), g_outside = true;
    for (const std::string& id : ids) {
        const std::string shown = shown_name(id), team = team_of(shown), out = team.empty() ? "" : set_named(team + OUTSIDE);
        rows.push_back({team.empty() ? shown : team, out.empty() ? id : id + ", " + out,
                        engine_in_pack(id) || (!out.empty() && engine_in_pack(out)) ? "PACK" : ""});
    }
    const int sel = left_list(AUDIO, rows, ids, x0, y0, x0 + lw, y1, nullptr, "PACK: this pack has its own version.");
    if (!detail_begin("detail", x0 + lw + gap, y0, x1, y1)) return detail_end();
    if (sel < 0) {
        empty_page("No engine found");
        return detail_end();
    }
    const std::string inside = ids[(size_t)sel], team = team_of(shown_name(inside)), outside = team.empty() ? "" : set_named(team + OUTSIDE);
    detail_header(rows[(size_t)sel].text, team.empty() ? "One engine, heard from inside and outside." : "");
    if (!team.empty()) {
        auto label = [](const char* t, const std::string& set) { return std::string(t) + (!set.empty() && engine_in_pack(set) ? "   ·   PACK" : ""); };
        const bool out = g_outside && !outside.empty();
        Row row;
        if (row("tab_in", label("Onboard", inside), out ? Btn::LIGHT : Btn::PRIMARY, "Heard from inside: the car you drive")) g_outside = false;
        if (row("tab_out", label("Outside", outside), out ? Btn::PRIMARY : Btn::LIGHT,
                outside.empty() ? "The game has no outside recordings for this team: from outside it plays the Williams ones" : "Heard from outside: other cars, TV cameras", !outside.empty()))
            g_outside = true;
    }
    const std::string name = g_outside && !outside.empty() ? outside : inside, title = shown_name(name);
    if (!g_play.set.empty() && g_play.set != name) engine_editor_stop(), g_play.set.clear();
    test_mode(name);
    ImGui::PushID(name.c_str());
    Open& o = open_set(name);
    note(used_by(name));
    {
        Row row;
        if (row("importall", o.pack ? "Import again" : "Import", o.pack ? Btn::LIGHT : Btn::PRIMARY, "The game's own recordings and data of this engine, copied into the pack to edit")) {
            if (o.pack) confirm("Import again", "Start again from the game's own " + title + " recordings? The changes made to this engine in the pack are lost at the next Save.",
                                "Import again", [name] { import_engine(name); });
            else import_engine(name);
        }
        if (row("remove", "Remove from the pack", Btn::LIGHT, "The game's own engine again", o.pack))
            confirm("Remove from the pack", "Delete this pack's version of " + title + "? Its recordings and adjustments are deleted now; the game plays its own engine again.",
                    "Delete", [name] {
                        stop();
                        eng::remove_from_pack(pack()->path, name);
                        g_open.erase(name);
                    });
        if (row("folder", "Open folder", Btn::LIGHT, "The pack's files of this engine (after Save)", eng::in_pack(pack()->path, name)))
            open_in_shell(pack_path("AUDIO/ENGINES/" + name));
    }
    if (!o.error.empty()) note(o.error, RED);
    if (o.set.pieces.empty()) {
        ImGui::PopID();
        return detail_end();
    }
    note(o.pack ? "Save writes this engine into the pack: no Build needed. Every car that plays it changes. Not used online."
                : "These are the game's own recordings, to listen to and export. IMPORT copies them into the pack: then they can be changed.");
    int steady = 0, sum = 0;
    for (const Piece& p : o.set.pieces) steady += p.steady(), sum += (int)p.out.size();
    group_title("Recordings by engine speed", "The game has no long engine recording: it mixes short pieces, each held at one steady engine speed. Every row is a layer, "
                                              "every peak a recording, at the revs where it is loudest. Ringed: changed in this pack. The revs a recording was made "
                                              "at can differ from the car's: the game then plays it a little faster or slower.");
    note(std::to_string(steady) + " steady recordings and " + std::to_string((int)o.set.pieces.size() - steady) + " gear-change sounds, " +
         form("%.1f seconds in all. Click one to hear, adjust, export or replace it.", (double)sum / eng::RATE));
    {
        Row row;
        if (row("maxrpm", "Max RPM: " + number(o.set.max_rpm()) + "...", Btn::DARK,
                o.pack ? "The revs of the car's limiter, with or without another pitch" : "IMPORT this engine first (top of the page)", o.pack))
            max_rpm_dialog(name, "");
    }
    note("The graph ends at the car's last up-shift, " + number((int)std::lround(o.set.car_rpm)) + " rpm; the limiter is at " + number(o.set.max_rpm()) +
         ". A car with other revs plays the same range up to its own last up-shift.");
    if (const std::string other = other_limits(name, o.set); !other.empty())
        note("Max RPM on the TEAMS page is different: " + other + ". Set the same number here if the sound should follow it.");
    draw_map(o);
    recording_panel(name, o);
    ImGui::Dummy(ImVec2(0, 8 * S));
    mixer_panel(name, o);
    ImGui::Dummy(ImVec2(0, 8 * S));
    settings_table(o.set);
    group_title("What a new recording needs");
    note("Steady revs: one engine speed held for about a second (half a second at high revs). In a longer file the steadiest part is found and used, "
         "but a sweep or a lap with changing revs has none.");
    note("Two versions: pulling (on throttle) and lifting (off throttle), at several engine speeds.");
    note("Close and dry: no wind, crowd, other cars or gear changes. The piece repeats for as long as the revs stay there.");
    note("Gear changes separately, as sounds of up to 1.05 seconds.");
    ImGui::PopID();
    // a file dropped anywhere on the page replaces the selected recording
    if (o.pack) {
        const ImVec2 wa = ImGui::GetWindowPos(), wb = ImVec2(wa.x + ImGui::GetWindowWidth(), wa.y + ImGui::GetWindowHeight());
        drop_target(wa, wb, [name, index = o.sel](const std::string& path) { import_file(name, index, path); });
        if (drop_hover(wa, wb)) ImGui::GetWindowDrawList()->AddRect(wa, wb, RED, 0, 0, 3 * S);
    }
    detail_end();
}
}  // namespace cm
