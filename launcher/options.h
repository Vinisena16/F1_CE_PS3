// The launcher's settings, without any interface: the options are environment variables of the game (README,
// "Debugging aids"), kept in f1ce_launcher.ini next to the launcher ([options], [developer], [custom preset], [game];
// the same keys as the Win32 launcher), and the game started with them from the launcher's folder.
#pragma once
#include <atomic>
#include <functional>
#include <string>
#include <vector>

class Ini;

namespace opts {
// TOP_BAND: in no section, set from the launcher's top band (the theme)
enum Page { GENERAL, VIDEO, MODS, ENHANCEMENTS, QUICK_RACE, KEYBOARD, GAMEPAD, WHEEL, MULTIPLAYER, DEVELOPER, PAGES, TOP_BAND = PAGES };
// HEADER: a group title in a page's list; ACTION: a button row (the launcher's own: not saved, not passed)
enum Kind { CHOICE, TOGGLE, TEXT, HEADER, ACTION };

struct Choice { std::string label; const char* value; };   // value nullptr: the variable stays unset
struct Option {
    Page page;
    Kind kind;
    const char* label;
    const char* key;            // the variable ("--name": a command-line switch; "preset": the launcher's own)
    std::vector<Choice> choices;   // CHOICE
    int def = 0;
    const char* help = "";
    const char* on = "1";       // TOGGLE: the variable's value when on
    bool experimental = false;
    // greyed out while the option off_key has the value off_value (still passed: the game ignores it then, or it
    // matters again later, as the window size after F11)
    const char* off_key = nullptr;
    const char* off_value = nullptr;
    // state
    int sel = 0;                // CHOICE: the choice; TOGGLE: 0 / 1
    std::string text;           // TEXT; ACTION: the value shown
    std::string value_label() const;
};

std::vector<Option>& all();
Option* find(const char* key);
bool disabled(const Option& o);
bool dark_theme();   // the theme button of the top band (the launcher's own: "theme" in [options])
void set_dark_theme(bool dark);

// at start: the launcher's folder (the game's executable is there), the season packs and GPUs found
void init(const std::string& exe_dir);
const std::string& exe_dir();
// where the ini, saves, log, MODS and wheel profiles live and the game runs: F1CE_DATA_DIR (set by the Linux
// AppImage, which is read-only), else RECOMPLAUNCHER_DATA (started by RecompLauncher) or recompdata next to the
// launcher (installed by RecompLauncher), else the launcher's folder
const std::string& data_dir();
std::string ini_path();
void load(const Ini& ini);
// Developer Tools: shown, and their options passed to the game, only with F1CE_DEV_MODE=1 ([game] of the ini, or
// the environment)
bool dev_mode();
void save(Ini& ini);
// after the game exits: the settings it saved itself in the ini file (the Sun exposure set with F9) into ini
void game_exited(Ini& ini);

// presets: picking one sets its options; changing one of them makes it Custom (its values kept in the ini)
void changed(Option& o, Ini& ini);

std::string& game_path();
std::string game_path_problem();   // empty: a PS3_GAME folder whose executable decrypts and is the right one
std::string gpu_summary();         // "Vulkan · AMD Radeon RX 6600"

// the game's shader cache (runtime/rsx_common.cpp shader_cache_dir(): F1CE_CACHE_DIR, else shader_cache/ next to the
// executables). Cleaning deletes the compiled shaders (GL program binaries, Vulkan SPIR-V and pipeline cache), which
// belong to one GPU driver; the program database programs.bin (the game's own microcode, shipped with the release)
// and variants.bin (the draw states it is used with) stay, so the next start compiles every shader up front again.
// Returns an error message, or empty. Runs on another thread (thousands of files): total is set once they are listed,
// done counts the ones deleted.
std::string shader_cache_dir();
std::string clean_shader_cache(std::atomic<size_t>& done, std::atomic<size_t>& total);
void update_shader_cache_label();   // the Clean shader cache row's value: the size of what it would delete

// how the game starts: its menus; straight into Multiplayer (f1ce_online, as the game's own menu entry starts it;
// leaving it goes on to the main game); straight into a Quick Race with the QUICK RACE settings (F1CE_QR_START: the
// game takes its menus by itself, runtime/hle_quickrace.cpp)
enum class Start { MENUS, MULTIPLAYER, QUICK_RACE };
// starts the game with the options; returns an error message, or empty when it runs (exited: from another thread)
// (saves the options in the ini first). profile: Quick Race only, the save directory of the profile to load (empty:
// none exists, the game's default settings)
std::string start_game(Ini& ini, std::function<void(unsigned code)> exited, Start how = Start::MENUS,
                       const std::string& profile = {});
// the game's profiles (save directories <title id>...P000, P001, ... in the data folder), oldest first
struct Profile { std::string dir, name; };
std::vector<Profile> profiles();
std::string exit_message(unsigned code);   // why the game stopped (empty: normal exit)
}  // namespace opts
