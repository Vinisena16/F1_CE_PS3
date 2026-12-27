#include "engine_set.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "fs.h"
#include "json.h"

namespace cm::eng {
const char* const LAYER_NAMES[LAYERS] = {"On throttle", "Off throttle", "Traction control", "Passing: coming closer",
                                         "Passing: going away", "Up-shift", "Down-shift"};
const char* const LAYER_NOTES[LAYERS] = {
    "Volume follows the throttle.", "Lifting: takes over as the throttle closes.", "Mixed in while the driving aid cuts the power.",
    "Very close to the camera at high revs, approaching.", "The same, after it has passed.", "One picked at random at each gear up.",
    "One picked at random at each gear down."};
const char* const SETTING_NAMES[SETTINGS][2] = {
    {"Volume on throttle", ""}, {"Volume off throttle", ""}, {"Traction control layer", "how much of it replaces the other two"},
    {"Not seen used", "0 in every set"}, {"Not seen used", "0 in every set"}, {"Up-shift volume", ""}, {"Down-shift volume", ""},
    {"Volume rise time", "s"}, {"Volume fall time", "s"}, {"Off to on throttle time", "s"}, {"On to off throttle time", "s"},
    {"Passing layers fade time", "s"}, {"Up-shift time", "s"}, {"Down-shift time", "s"}, {"Down-shift: rev rise time", "s"},
    {"Shifts: rev fall time", "s"}, {"Rev wobble after an up-shift: depth", ""}, {"Rev wobble: speed", ""}, {"Rev wobble: time", "s"}};

namespace {
const char* const FILE_NAMES[LAYERS] = {"on_throttle", "off_throttle", "traction", "near", "away", "upshift", "downshift"};
constexpr int MIN_BLOCK = 1120, MAX_BLOCK = 5544, BLOCK_STEP = 28;   // the game's own sets: 1120..5544, multiples of 28
constexpr int MIN_BLOCKS = 8, MAX_BLOCKS = 15;                       // ... 8..15 blocks
constexpr double PI = 3.14159265358979323846;

uint32_t rd32(const std::string& d, size_t at) {
    const auto* b = (const unsigned char*)d.data() + at;
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}
float rdf(const std::string& d, size_t at) {
    const uint32_t v = rd32(d, at);
    float f;
    memcpy(&f, &v, 4);
    return f;
}
void wr32(std::string& d, uint32_t v) {
    for (int k = 24; k >= 0; k -= 8) d += (char)(v >> k & 0xFF);
}
void wrf(std::string& d, float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    wr32(d, v);
}
int16_t to16(double v) { return (int16_t)std::clamp(std::lround(v * 32768.0), -32768L, 32767L); }

std::string set_dir(const std::string& pack, const std::string& name) { return join(pack, "AUDIO/ENGINES/" + name); }
std::string game_dir(const std::string& pack, const std::string& name) {
    return join(pack, "AUDIO/ENGINES/USRDIR/audio/grainengine/" + name);
}
std::string piece_file(const Piece& p) { return std::string(FILE_NAMES[p.layer]) + "_" + std::to_string(p.index + 1) + ".wav"; }

// Engine turns in most blocks of a set: 16, the older classics 8 (tools/engine_sound.py)
int usual_turns(const std::string& name) {
    for (const char* n : {"alfa158_onboard", "t51_onboard", "fw06_onboard", "rs01_onboard", "ra272_onboard"})
        if (name == n) return 8;
    return 16;
}

// ---------------------------------------------------------------- reverb: a small room (8 combs, 4 all-passes: Freeverb's)
std::vector<float> room(const std::vector<float>& x) {
    static const int COMBS[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617}, PASSES[4] = {556, 441, 341, 225};
    constexpr float FEEDBACK = 0.80f, DAMP = 0.30f;
    std::vector<float> y(x.size(), 0.0f);
    for (int len : COMBS) {
        std::vector<float> d((size_t)std::lround(len * RATE / 44100.0), 0.0f);
        float low = 0;
        for (size_t i = 0, at = 0; i < x.size(); i++) {
            const float o = d[at];
            low = o * (1 - DAMP) + low * DAMP;
            d[at] = x[i] + low * FEEDBACK;
            y[i] += o;
            if (++at == d.size()) at = 0;
        }
    }
    for (int len : PASSES) {
        std::vector<float> d((size_t)std::lround(len * RATE / 44100.0), 0.0f);
        for (size_t i = 0, at = 0; i < y.size(); i++) {
            const float o = d[at], in = y[i];
            d[at] = in + o * 0.5f;
            y[i] = o - in;
            if (++at == d.size()) at = 0;
        }
    }
    return y;
}
double rms_of(const float* v, size_t n) {
    double e = 0;
    for (size_t i = 0; i < n; i++) e += (double)v[i] * v[i];
    return n ? std::sqrt(e / (double)n) : 0;
}

// linear up to 0.7, then bending towards 1: louder without the crackle of clipping
float soft_limit(float v) {
    const float a = std::fabs(v);
    return a <= 0.7f ? v : std::copysign(0.7f + 0.3f * std::tanh((a - 0.7f) / 0.3f), v);
}

// how alike x[0..n) and the same moved by lag are: -1..1
double likeness(const float* x, int lag, int n, int step = 1) {
    double ab = 0, aa = 0, bb = 0;
    for (int i = 0; i < n; i += step) {
        const double a = x[i], b = x[i + lag];
        ab += a * b, aa += a * a, bb += b * b;
    }
    return aa > 1e-9 && bb > 1e-9 ? ab / std::sqrt(aa * bb) : 0;
}
std::vector<float> to_float(const std::vector<int16_t>& v) {
    std::vector<float> f(v.size());
    for (size_t i = 0; i < v.size(); i++) f[i] = v[i] / 32768.0f;
    return f;
}
// a quarter of the rate (each value the mean of 4): for the searches
std::vector<float> quarter(const std::vector<float>& x) {
    std::vector<float> q(x.size() / 4);
    for (size_t i = 0; i < q.size(); i++) q[i] = (x[4 * i] + x[4 * i + 1] + x[4 * i + 2] + x[4 * i + 3]) / 4;
    return q;
}
// x at a place between samples (windowed sinc)
float at_point(const std::vector<float>& x, double t) {
    constexpr int HALF = 16;
    const int c = (int)std::floor(t);
    const double f = t - c;
    if (f < 1e-9) return c >= 0 && c < (int)x.size() ? x[(size_t)c] : 0.0f;
    double sum = 0, norm = 0;
    for (int k = -HALF + 1; k <= HALF; k++) {
        const double d = k - f, w = std::sin(PI * d) / (PI * d) * (0.5 + 0.5 * std::cos(PI * d / HALF));
        norm += w;
        if (c + k >= 0 && c + k < (int)x.size()) sum += w * x[(size_t)(c + k)];
    }
    return (float)(sum / norm);
}
void number_pieces(Set& s) {
    int n[LAYERS] = {};
    for (Piece& p : s.pieces) p.index = n[p.layer]++;
}
// the revs of the car a set is made for: last up-shift, limiter (dynamics.bin)
void game_revs(Set& s) {
    static const struct { const char* set; double shift, limit; } CARS[] = {
        {"torrorosso", 16700, 16807}, {"t51", 8500, 8594}, {"fw06", 11100, 11459}, {"fw18", 17000, 17189},
        {"rs01", 12000, 12223}, {"ra272", 12300, 12319}, {"alfa158", 8500, 8594}};
    s.car_rpm = 18300, s.limit = 18698 / 18300.0;
    for (const auto& c : CARS)
        if (s.name.rfind(c.set, 0) == 0) s.car_rpm = c.shift, s.limit = c.limit / c.shift;
}
}  // namespace

int Set::count(int layer) const {
    return (int)std::count_if(pieces.begin(), pieces.end(), [layer](const Piece& p) { return p.layer == layer; });
}
int Set::max_rpm() const { return (int)std::lround(car_rpm * limit); }
void Set::set_max_rpm(double max, bool pitch) {
    const double by = max / (car_rpm * limit);
    car_rpm *= by;
    if (!pitch) return;
    rpm *= by;
    for (Piece& p : pieces)
        if (p.steady()) p.pitch = (float)(p.pitch * by);
}
int Set::rpm_of(const Piece& p) const { return p.steady() ? (int)std::lround(p.native() * rpm) : 0; }
int Set::turns_of(const Piece& p) const { return p.steady() ? (int)std::lround(p.native() * rpm * p.samples / RATE / 60) : 0; }

// ---------------------------------------------------------------- the game's files
bool parse_files(const std::string& bin, const std::string& wad, Set& s, std::string& err) {
    err = "not an engine sound table";
    if (bin.size() < 0x6C || rd32(bin, 0) != 5 || rd32(bin, 4) != 2 || rd32(bin, 8) != 0x4C) return false;
    for (int i = 0; i < SETTINGS; i++) s.settings[i] = rdf(bin, 12 + 4 * (size_t)i);
    s.pieces.clear();
    const size_t total = wad.size() / 2;
    auto cut = [&](Piece& p, size_t start, size_t length) {
        if (start > total || length > total - start) return false;
        p.raw.resize(length);
        for (size_t i = 0; i < length; i++) {
            const auto* b = (const unsigned char*)wad.data() + 2 * (start + i);
            p.raw[i] = (int16_t)(b[0] << 8 | b[1]);
        }
        return true;
    };
    err = "a damaged engine sound table";
    size_t at = 0x6C;
    for (int l = 0; l < STEADY; l++) {
        const uint32_t n = rd32(bin, 0x58 + 4 * (size_t)l);
        if (n > 64) return false;
        for (uint32_t i = 0; i < n; i++, at += 24) {
            if (at + 24 > bin.size()) return false;
            Piece p;
            p.layer = l;
            p.place = rdf(bin, at);
            const uint32_t blocks = rd32(bin, at + 4), samples = rd32(bin, at + 8);
            p.pitch = rdf(bin, at + 12);
            p.gears = rd32(bin, at + 20);
            if (!blocks || !samples || blocks > 0x80000 || samples > 0x80000 || !(p.pitch > 0)) return false;
            p.blocks = (int)blocks, p.samples = (int)samples;
            if (!cut(p, rd32(bin, at + 16), (size_t)blocks * samples)) return false;
            s.pieces.push_back(std::move(p));
        }
    }
    for (int l = STEADY; l < LAYERS; l++, at += 100) {
        if (at + 100 > bin.size()) return false;
        const uint32_t n = rd32(bin, at);
        if (n > 8) return false;
        for (uint32_t i = 0; i < n; i++) {
            Piece p;
            p.layer = l;
            p.level = rdf(bin, at + 8 + 12 * i);
            if (!cut(p, rd32(bin, at + 12 + 12 * i), (size_t)rd32(bin, at + 4 + 12 * i) + 1)) return false;
            s.pieces.push_back(std::move(p));
        }
    }
    number_pieces(s);
    std::vector<double> ratios;
    for (const Piece& p : s.pieces)
        if (p.steady()) ratios.push_back(p.pitch / p.samples);
    if (ratios.empty()) return false;
    std::sort(ratios.begin(), ratios.end());
    s.rpm = usual_turns(s.name) * (double)RATE * 60 / 4096 * ratios[ratios.size() / 2];
    game_revs(s);
    for (Piece& p : s.pieces) render(p);
    err.clear();
    return true;
}

void write_files(const Set& s, std::string& bin, std::string& wad) {
    bin.clear();
    wad.clear();
    wr32(bin, 5), wr32(bin, 2), wr32(bin, 0x4C);
    for (float f : s.settings) wrf(bin, f);
    for (int l = 0; l < STEADY; l++) wr32(bin, (uint32_t)s.count(l));
    // the pieces one after the other, each from a multiple of 64 samples
    auto put = [&](const std::vector<int16_t>& v) {
        while (wad.size() % 128) wad += '\0';
        const uint32_t start = (uint32_t)(wad.size() / 2);
        for (int16_t x : v) wad += (char)((uint16_t)x >> 8), wad += (char)(x & 0xFF);
        return start;
    };
    for (int l = 0; l < STEADY; l++)
        for (const Piece& p : s.pieces)
            if (p.layer == l) {
                wrf(bin, p.place), wr32(bin, (uint32_t)p.blocks), wr32(bin, (uint32_t)p.samples), wrf(bin, p.pitch);
                wr32(bin, put(p.out)), wr32(bin, p.gears);
            }
    for (int l = STEADY; l < LAYERS; l++) {
        const size_t from = bin.size();
        wr32(bin, (uint32_t)s.count(l));
        for (const Piece& p : s.pieces)
            if (p.layer == l) wr32(bin, (uint32_t)p.out.size() - 1), wrf(bin, p.level), wr32(bin, put(p.out));
        bin.resize(from + 100, '\0');
    }
    while (wad.size() % 128) wad += '\0';
}

bool load_game(const std::string& usrdir, const std::string& name, Set& s, std::string& err) {
    const std::string dir = join(usrdir, "audio/grainengine/" + name);
    s = {};
    s.name = name;
    for (const std::string& f : list_files(dir))
        if (lower(f).ends_with(".bin")) s.file = stem(f);
    std::string bin, wad;
    if (s.file.empty() || !read_file(join(dir, s.file + ".bin"), bin) || !read_file(join(dir, s.file + ".wad"), wad)) {
        err = "the game folder has no engine recordings " + name;
        return false;
    }
    if (parse_files(bin, wad, s, err)) return true;
    err = name + ": " + err;
    return false;
}

// ---------------------------------------------------------------- in a pack
bool in_pack(const std::string& pack, const std::string& name) { return exists(join(set_dir(pack, name), "engine.json")); }

bool load_pack(const std::string& pack, const std::string& name, Set& s, std::string& err) {
    const std::string dir = set_dir(pack, name);
    std::string t;
    Json j;
    s = {};
    s.name = name;
    if (!read_file(join(dir, "engine.json"), t) || !parse(t, j, &err)) {
        err = "AUDIO/ENGINES/" + name + "/engine.json cannot be read" + (err.empty() ? "" : ": " + err);
        return false;
    }
    auto num = [](const Json& o, const char* k, double def) {
        const Json* v = o.get(k);
        return v && v->is_num() ? v->num() : def;
    };
    s.file = j.str("file");
    s.rpm = num(j, "recordings_rpm", 0);
    game_revs(s);
    if (const double max = num(j, "max_rpm", 0); max >= 1000 && max <= 100000) s.set_max_rpm(max, false);
    const Json *st = j.get("settings"), *ps = j.get("recordings");
    if (s.file.empty() || s.file.find_first_of("/\\:") != std::string::npos || s.rpm <= 0 || !st || st->a.size() != SETTINGS || !ps || ps->a.empty()) {
        err = "AUDIO/ENGINES/" + name + "/engine.json is not complete";
        return false;
    }
    for (size_t i = 0; i < SETTINGS; i++) s.settings[i] = (float)st->a[i].num();
    for (const Json& r : ps->a) {
        Piece p;
        const std::string layer = r.str("layer");
        p.layer = (int)(std::find(std::begin(FILE_NAMES), std::end(FILE_NAMES), layer) - std::begin(FILE_NAMES));
        p.source = r.str("imported");
        p.adj.volume = std::clamp((float)num(r, "volume", 1), 0.0f, 2.0f);
        p.adj.gain = std::clamp((float)num(r, "gain_db", 0), -24.0f, 24.0f);
        p.adj.reverb = std::clamp((float)num(r, "reverb", 0), 0.0f, 1.0f);
        p.adj.fade_in = std::clamp((float)num(r, "fade_in", 0), 0.0f, 2.0f);
        p.adj.fade_out = std::clamp((float)num(r, "fade_out", 0), 0.0f, 2.0f);
        bool ok = p.layer < LAYERS;
        if (ok && p.steady()) {
            p.place = (float)num(r, "place", 0);
            p.blocks = (int)num(r, "blocks", 0);
            p.samples = (int)num(r, "block_samples", 0);
            p.pitch = (float)num(r, "pitch", 0);
            p.gears = (uint32_t)num(r, "gears", 0x1FF);
            ok = p.blocks > 1 && p.samples > 0 && p.blocks < 0x80000 / p.samples && p.pitch > 0;
        } else if (ok) {
            p.level = (float)num(r, "level", 1);
        }
        const std::string file = r.str("file");
        if (!ok || file.empty() || file.find_first_of("/\\:") != std::string::npos) {
            err = "AUDIO/ENGINES/" + name + "/engine.json: a recording is not valid";
            return false;
        }
        if (!read_wav(join(dir, "recordings/" + file), p.raw, err)) return false;
        if (p.raw.empty() || (p.steady() ? (int)p.raw.size() != p.blocks * p.samples : (int)p.raw.size() > MAX_PIECE)) {
            err = "AUDIO/ENGINES/" + name + "/recordings/" + file + " has another length now. Change recordings with Import file, not in this folder.";
            return false;
        }
        render(p);
        s.pieces.push_back(std::move(p));
    }
    std::stable_sort(s.pieces.begin(), s.pieces.end(), [](const Piece& a, const Piece& b) { return a.layer < b.layer; });
    number_pieces(s);
    return true;
}

bool save_pack(const std::string& pack, Set& s, std::string& err) {
    const std::string dir = set_dir(pack, s.name), out = game_dir(pack, s.name);
    std::error_code ec;
    fs::create_directories(P(join(dir, "recordings")), ec);
    fs::create_directories(P(out), ec);
    Json j = Json::object(), st = Json::array(), ps = Json::array();
    for (float f : s.settings) st.a.push_back(Json::number(f));
    bool ok = true;
    for (const Piece& p : s.pieces) {
        Json r = Json::object();
        r["layer"] = Json::string(FILE_NAMES[p.layer]);
        r["file"] = Json::string(piece_file(p));
        if (!p.source.empty()) r["imported"] = Json::string(p.source);
        if (p.steady()) {
            r["place"] = Json::number(p.place);
            r["blocks"] = Json::integer(p.blocks);
            r["block_samples"] = Json::integer(p.samples);
            r["pitch"] = Json::number(p.pitch);
            r["gears"] = Json::integer(p.gears);
        } else {
            r["level"] = Json::number(p.level);
        }
        r["volume"] = Json::number(p.adj.volume);
        r["gain_db"] = Json::number(p.adj.gain);
        r["reverb"] = Json::number(p.adj.reverb);
        r["fade_in"] = Json::number(p.adj.fade_in);
        r["fade_out"] = Json::number(p.adj.fade_out);
        ps.a.push_back(std::move(r));
        ok = ok && write_wav(join(dir, "recordings/" + piece_file(p)), p.raw);
    }
    j["set"] = Json::string(s.name);
    j["file"] = Json::string(s.file);
    j["max_rpm"] = Json::number(s.car_rpm * s.limit);
    j["recordings_rpm"] = Json::number(s.rpm);
    j["settings"] = std::move(st);
    j["recordings"] = std::move(ps);
    std::string bin, wad;
    write_files(s, bin, wad);
    ok = ok && write_file(join(dir, "engine.json"), dump(j, 1, false)) && write_file(join(out, s.file + ".wad"), wad) &&
         write_file(join(out, s.file + ".bin"), bin);
    if (!ok) err = "could not write the files in " + dir;
    return ok;
}

void remove_from_pack(const std::string& pack, const std::string& name) {
    if (name.empty() || name.find_first_of("/\\:.") != std::string::npos) return;
    std::error_code ec;
    fs::remove_all(P(set_dir(pack, name)), ec);
    fs::remove_all(P(game_dir(pack, name)), ec);
}

// ---------------------------------------------------------------- the adjustments
void render(Piece& p) {
    auto measure = [&](const std::vector<float>& v) {
        p.peak = 0;
        for (float x : v) p.peak = std::max(p.peak, std::fabs(x));
    };
    std::vector<float> x = to_float(p.raw);
    measure(x);
    p.raw_peak = p.peak;
    if (p.adj.neutral()) {
        p.out = p.raw;
        p.rms = (float)rms_of(x.data(), x.size());
        return;
    }
    const Adjust& a = p.adj;
    if (a.gain != 0) {
        const float g = std::pow(10.0f, a.gain / 20);
        for (float& v : x) v = soft_limit(v * g);
    }
    if (a.reverb > 0 && !x.empty()) {
        // a steady piece goes on forever in the game: the room is already sounding when it begins (the piece is run
        // through it before). A gear change gets a longer end for the echo to die in.
        size_t before = 0;
        const size_t dry = x.size();
        std::vector<float> in;
        if (p.steady())
            for (; before < (size_t)RATE * 3 / 2; before += dry) in.insert(in.end(), x.begin(), x.end());
        in.insert(in.end(), x.begin(), x.end());
        if (!p.steady()) {
            const size_t longer = std::max(dry, std::min((size_t)MAX_PIECE, dry + (size_t)(RATE * 0.4)));
            in.resize(longer / 4 * 4 >= dry ? longer / 4 * 4 : longer, 0.0f);
        }
        const std::vector<float> wet = room(in);
        const double rd = rms_of(x.data(), dry), rw = rms_of(wet.data() + before, dry);
        const float w = rw > 1e-9 ? (float)(rd / rw) * a.reverb : 0, d = 1 - 0.4f * a.reverb;
        x.resize(in.size() - before, 0.0f);
        for (size_t i = 0; i < x.size(); i++) x[i] = x[i] * d + wet[before + i] * w;
        const size_t end = x.size() - dry;   // (the added end always reaches silence)
        for (size_t i = 0; i < end; i++) x[dry + i] *= (float)(0.5 + 0.5 * std::cos(PI * (double)(i + 1) / (double)end));
    }
    const size_t fi = std::min(x.size(), (size_t)(a.fade_in * RATE)), fo = std::min(x.size(), (size_t)(a.fade_out * RATE));
    for (size_t i = 0; i < fi; i++) x[i] *= (float)(0.5 - 0.5 * std::cos(PI * (double)i / (double)fi));
    for (size_t i = 0; i < fo; i++) x[x.size() - 1 - i] *= (float)(0.5 - 0.5 * std::cos(PI * (double)i / (double)fo));
    if (a.volume != 1)
        for (float& v : x) v *= a.volume;
    measure(x);
    p.rms = (float)rms_of(x.data(), x.size());
    p.out.resize(x.size());
    for (size_t i = 0; i < x.size(); i++) p.out[i] = to16(x[i]);
}

// ---------------------------------------------------------------- other recordings
double guess_rpm(const std::vector<int16_t>& pcm, double near_rpm) {
    std::vector<float> all = to_float(pcm);
    // the middle second
    if (all.size() > (size_t)RATE) all = std::vector<float>(all.begin() + (long)(all.size() - RATE) / 2, all.begin() + (long)(all.size() + RATE) / 2);
    const std::vector<float> x = quarter(all);
    const double qr = RATE / 4.0;
    // one engine cycle is 2 turns: the shortest lag about as alike as the best one
    const int lo = (int)(120 / (near_rpm * 1.6) * qr), hi = (int)(120 / (near_rpm * 0.62) * qr);
    if (lo < 4 || (int)x.size() < 6 * hi) return 0;
    std::vector<double> r((size_t)(hi - lo + 3));
    // (measured over 4 cycles at once: 4 times finer, and no single firing decides it)
    auto like = [&](double lag) {
        double sum = 0;
        for (int k = 1; k <= 4; k++) sum += likeness(x.data(), (int)std::lround(lag * k), (int)x.size() - (int)std::lround(lag * k) - 1);
        return sum / 4;
    };
    double best = 0, at = 0;
    for (double lag = lo; lag <= hi; lag += 0.25) best = std::max(best, like(lag));
    if (best < 0.25) return 0;
    // of the lags nearly as good, the one nearest to the expected revs
    const double want = 120 / near_rpm * qr;
    for (double lag = lo; lag <= hi; lag += 0.25)
        if (like(lag) >= best * 0.98 && (at == 0 || std::fabs(std::log(lag / want)) < std::fabs(std::log(at / want)))) at = lag;
    return 120 / at * qr;
}

bool fit_steady(const Set& s, Piece& p, const std::vector<int16_t>& pcm, double rpm, double& match, std::string& err) {
    // the same length as before: a recording exported from here and changed elsewhere, its blocks still fit
    match = 1;
    if ((int)pcm.size() == p.blocks * p.samples) {
        p.raw = pcm;
        return true;
    }
    if (!(rpm >= 1100 && rpm <= 25000)) {
        err = "Engine speeds from 1,100 to 25,000 rpm can be used.";
        return false;
    }
    // blocks of as many turns as fit the sizes the game's own sets have, the recording long enough for 8 of them
    int turns = 0;
    double len = 0;
    for (int t : {16, 8, 4, 2}) {
        len = t * 60.0 * RATE / rpm;
        if (len <= MAX_BLOCK - BLOCK_STEP && len >= MIN_BLOCK * 0.95 && len * (MIN_BLOCKS + 0.6) <= (double)pcm.size()) {
            turns = t;
            break;
        }
    }
    if (!turns) {
        double shortest = 0;
        for (int t : {2, 4, 8, 16})
            if (const double l = t * 60.0 * RATE / rpm; l >= MIN_BLOCK * 0.95 && !shortest) shortest = l * (MIN_BLOCKS + 0.6) / RATE;
        char b[160];
        snprintf(b, sizeof b, "The recording is too short: at %d rpm it takes at least %.1f seconds of steady engine sound (it has %.1f).",
                 (int)std::lround(rpm), std::ceil(shortest * 10) / 10, (double)pcm.size() / RATE);
        err = b;
        return false;
    }
    std::vector<float> x = to_float(pcm);
    if (x.size() > (size_t)RATE * 90) x.resize((size_t)RATE * 90);
    // (no longer than the old one, or 0.75 s: the game loads its engines at boot into about 20 MB, its own take 18.6)
    const int longest = std::clamp(std::max(p.blocks * p.samples, RATE * 3 / 4), (int)(len * MIN_BLOCKS) + BLOCK_STEP * MIN_BLOCKS, MAX_PIECE);
    const int blocks = std::min({MAX_BLOCKS, (int)((double)x.size() / len - 0.5), std::max(MIN_BLOCKS, (int)(longest / len))});
    // the part where a block is most like the next one, and the block length that makes it so: within 1.5 % of
    // these revs, the nearer the better (engine sounds repeat only roughly: a free search would wander off tune)
    const std::vector<float> q = quarter(x);
    const int ql = (int)(len / 4), qn = (int)(len * (blocks - 1) / 4), lo = (int)(ql * 0.985), hi = (int)(ql * 1.015) + 1;
    auto off = [len](double lag) { return 0.15 * std::fabs(lag / len - 1) / 0.015; };
    double loudest = 0;
    struct Try { int start; double like, rms; int lag; };
    std::vector<Try> tries;
    for (int st = 0; st + qn + hi < (int)q.size(); st += std::max(1, (int)(RATE / 4 * 0.05))) {
        Try t{st, -1, rms_of(q.data() + st, (size_t)qn), ql};
        for (int lag = lo; lag <= hi; lag++)
            if (const double l = likeness(q.data() + st, lag, qn, 2) - off(lag * 4); l > t.like) t.like = l, t.lag = lag;
        loudest = std::max(loudest, t.rms);
        tries.push_back(t);
    }
    const Try* best = nullptr;
    for (const Try& t : tries)
        if (t.rms > loudest * 0.5 && (!best || t.like > best->like)) best = &t;
    if (!best || loudest < 1e-4) {
        err = "Nothing to hear in this recording.";
        return false;
    }
    // the exact length, at the full rate
    const int from = best->start * 4, n = (int)(len * (blocks - 1)) - 8;
    int lag = best->lag * 4;
    double top = -2;
    for (int l = best->lag * 4 - 6; l <= best->lag * 4 + 6; l++)
        if (from + n + l < (int)x.size())
            if (const double v = likeness(x.data() + from, l, n); v - off(l) > top) top = v - off(l), match = v, lag = l;
    double exact = lag;
    if (from + n + lag + 1 < (int)x.size()) {
        const double a = likeness(x.data() + from, lag - 1, n), c = likeness(x.data() + from, lag + 1, n), d = a - 2 * match + c;
        if (d < -1e-12) exact += std::clamp(0.5 * (a - c) / d, -0.5, 0.5);
    }
    // played a hair faster or slower so that a block is a multiple of 28 samples, as in the game's own sets
    const int block = std::clamp((int)std::lround(exact / BLOCK_STEP) * BLOCK_STEP, MIN_BLOCK, MAX_BLOCK);
    const int count = std::min(blocks, MAX_PIECE / block);
    const double step = exact / block;
    std::vector<int16_t> out((size_t)(block * count));
    for (size_t i = 0; i < out.size(); i++) out[i] = to16(at_point(x, from + (double)i * step));
    p.raw = std::move(out);
    p.blocks = count;
    p.samples = block;
    p.pitch = (float)(4096 / (turns * 60.0 * RATE / block / s.rpm));
    return true;
}

bool fit_shot(Piece& p, const std::vector<int16_t>& pcm, bool& cut, std::string& err) {
    cut = (int)pcm.size() > MAX_PIECE;
    if (pcm.size() < 256) {
        err = "The recording is empty.";
        return false;
    }
    p.raw.assign(pcm.begin(), pcm.begin() + std::min((long)pcm.size() / 4 * 4, (long)MAX_PIECE));
    if (cut)
        for (size_t i = 0, n = RATE / 20; i < n; i++) p.raw[p.raw.size() - 1 - i] = (int16_t)(p.raw[p.raw.size() - 1 - i] * (double)i / (double)n);
    return true;
}

// ---------------------------------------------------------------- WAV
bool read_wav(const std::string& path, std::vector<int16_t>& pcm, std::string& err) {
    std::string d;
    err = file_name(path) + " cannot be read";
    if (!read_file(path, d) || d.size() < 12 || d.compare(0, 4, "RIFF") || d.compare(8, 4, "WAVE")) return false;
    auto le = [&](size_t at, int n) {
        uint32_t v = 0;
        for (int k = 0; k < n; k++) v |= (uint32_t)(unsigned char)d[at + (size_t)k] << 8 * k;
        return v;
    };
    bool format = false;
    for (size_t at = 12; at + 8 <= d.size();) {
        const size_t n = std::min((size_t)le(at + 4, 4), d.size() - at - 8);
        if (!d.compare(at, 4, "fmt ") && n >= 16) format = le(at + 8, 2) == 1 && le(at + 10, 2) == 1 && le(at + 12, 4) == RATE && le(at + 22, 2) == 16;
        if (!d.compare(at, 4, "data")) {
            if (!format) {
                err = file_name(path) + " is not a 48 kHz mono 16-bit WAV";
                return false;
            }
            pcm.resize(n / 2);
            for (size_t i = 0; i < pcm.size(); i++) pcm[i] = (int16_t)le(at + 8 + 2 * i, 2);
            err.clear();
            return true;
        }
        at += 8 + n + (n & 1);
    }
    return false;
}

bool write_wav(const std::string& path, const std::vector<int16_t>& pcm) {
    std::string d;
    auto le = [&](uint32_t v, int n) {
        for (int k = 0; k < n; k++) d += (char)(v >> 8 * k & 0xFF);
    };
    const uint32_t n = (uint32_t)pcm.size() * 2;
    d.reserve(44 + n);
    d += "RIFF", le(36 + n, 4), d += "WAVEfmt ", le(16, 4), le(1, 2), le(1, 2), le(RATE, 4), le(RATE * 2, 4), le(2, 2), le(16, 2);
    d += "data", le(n, 4);
    for (int16_t v : pcm) le((uint16_t)v, 2);
    return write_file(path, d);
}

std::string file_name_of(const Set& s, const Piece& p) {
    return s.name + "_" + FILE_NAMES[p.layer] + "_" + std::to_string(p.index + 1) +
           (p.steady() ? "_" + std::to_string(s.rpm_of(p)) + "rpm" : "") + ".wav";
}
}  // namespace cm::eng
