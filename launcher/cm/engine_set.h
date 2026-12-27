// An engine's recordings (the game's USRDIR/audio/grainengine/<set>/<name>_ps3.wad + .bin; the format is described in
// tools/engine_sound.py): read from the game or a pack, adjusted, replaced by other recordings, written back. No window
// or sound output here (engine_editor.cpp).
//
// In a pack: AUDIO/ENGINES/<set>/engine.json (the table and each recording's adjustments) + recordings/*.wav (without
// the adjustments), what the editor opens again; AUDIO/ENGINES/USRDIR/audio/grainengine/<set>/ the files the game reads.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cm::eng {
constexpr int RATE = 48000, STEADY = 5, LAYERS = 7;   // layers 0-4: steady recordings; 5, 6: up-shift, down-shift
// The longest piece written: the longest of the game's own sets (its voices take their buffer from the longest one).
// Checked 2026-12-27 in a race with every piece of 18 sets this long: all loaded, the last ones at the race instead of
// at boot (no room there: the game handles it)
constexpr int MAX_PIECE = 50400;
extern const char* const LAYER_NAMES[LAYERS];
extern const char* const LAYER_NOTES[LAYERS];
constexpr int SETTINGS = 19;
extern const char* const SETTING_NAMES[SETTINGS][2];   // name, unit or note
enum Setting { ON_VOLUME, OFF_VOLUME, TC_VOLUME, UP_VOLUME = 5, DOWN_VOLUME = 6 };

struct Adjust {
    float volume = 1;     // level, 1 = as recorded
    float gain = 0;       // dB, into a soft limiter
    float reverb = 0;     // 0..1
    float fade_in = 0, fade_out = 0;   // seconds
    bool operator==(const Adjust&) const = default;
    bool neutral() const { return *this == Adjust{}; }
};

struct Piece {
    int layer = 0, index = 0;      // index: its number in the layer, from 0
    float place = 0;               // steady: where on the rev range it is loudest (1 = the car's last up-shift)
    int blocks = 0, samples = 0;   // steady: blocks of samples each
    float pitch = 0;               // steady: 4096 / native revs (as part of the same range)
    uint32_t gears = 0x1FF;
    float level = 1;               // gear changes: the volume in the table
    std::vector<int16_t> raw;      // the recording
    std::string source;            // the file it was imported from, "" = the game's
    Adjust adj;
    // made by render():
    std::vector<int16_t> out;
    float raw_peak = 0, peak = 0, rms = 0;   // peak: before clipping (> 1: it clips)

    bool steady() const { return layer < STEADY; }
    double native() const { return pitch > 0 ? 4096.0 / pitch : 1; }
    bool changed() const { return !source.empty() || !adj.neutral(); }
};

struct Set {
    std::string name, file;   // folder, file name without extension
    float settings[SETTINGS] = {};
    // The game divides the car's revs by those of its last up-shift (0x4C6280; car + 0x990): 1 on the rev range. The
    // recordings have revs of their own there: 19,300 in the 2006 cars' sets, whose cars shift up at 18,300
    double rpm = 0;           // the recordings' revs at 1
    double car_rpm = 0;       // the car's revs at 1
    double limit = 1;         // the car's limiter on the rev range (a little above 1)
    std::vector<Piece> pieces;   // by layer, then rising revs (the order of the table)
    int count(int layer) const;
    int max_rpm() const;                  // the car's limiter: Max RPM on the TEAMS page
    void set_max_rpm(double max, bool pitch);   // pitch: the sound goes up or down with it; else only the numbers change
    int rpm_of(const Piece& p) const;     // the revs it was recorded at
    int turns_of(const Piece& p) const;   // engine turns in a block
};

bool load_game(const std::string& usrdir, const std::string& name, Set& s, std::string& err);
bool in_pack(const std::string& pack, const std::string& name);
bool load_pack(const std::string& pack, const std::string& name, Set& s, std::string& err);
bool save_pack(const std::string& pack, Set& s, std::string& err);
void remove_from_pack(const std::string& pack, const std::string& name);
// the game's two files
void write_files(const Set& s, std::string& bin, std::string& wad);
bool parse_files(const std::string& bin, const std::string& wad, Set& s, std::string& err);

void render(Piece& p);   // out from raw and the adjustments

// The revs of a steady recording, guessed near the given ones (0: no steady tone found)
double guess_rpm(const std::vector<int16_t>& pcm, double near_rpm);
// Another recording for a steady piece: the steadiest part at these revs, cut into blocks of whole engine turns.
// match: how alike its blocks are (1 = the same)
bool fit_steady(const Set& s, Piece& p, const std::vector<int16_t>& pcm, double rpm, double& match, std::string& err);
// ... for a gear change: cut when too long (cut = true)
bool fit_shot(Piece& p, const std::vector<int16_t>& pcm, bool& cut, std::string& err);

bool read_wav(const std::string& path, std::vector<int16_t>& pcm, std::string& err);   // 48 kHz mono 16-bit only
bool write_wav(const std::string& path, const std::vector<int16_t>& pcm);
std::string file_name_of(const Set& s, const Piece& p);   // "ferrari_onboard_on_throttle_1_5449rpm.wav"
}  // namespace cm::eng
