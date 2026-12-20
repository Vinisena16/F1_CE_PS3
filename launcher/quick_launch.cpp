// F1CE Quick Launch: starts the game with the launcher's settings (f1ce_launcher.ini) without opening the launcher's
// window, for a desktop or Steam shortcut. No usable game folder: a message says so and opens the launcher to pick it.
// It waits for the game, as the launcher does, to report how it stopped (options.cpp exit_message).
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>   // (WinMain on Windows)

#include <condition_variable>
#include <mutex>
#include <string>

#include "ini.h"
#include "options.h"

namespace {
const char* const TITLE = "F1 CE Quick Launch";

void error(const std::string& m) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, TITLE, m.c_str(), nullptr); }

// the launcher next to this program: the build's name, else the release's (in a build folder f1ce_launcher is the old
// Win32 launcher)
bool open_launcher(const std::string& dir) {
#ifdef _WIN32
    const char* const names[] = {"f1ce_launcher_new.exe", "f1ce_launcher.exe"};
#else
    const char* const names[] = {"f1ce_launcher_new", "f1ce_launcher"};
#endif
    for (const char* n : names) {
        const std::string p = dir + "/" + n;
        SDL_PathInfo info;
        if (!SDL_GetPathInfo(p.c_str(), &info)) continue;
        const char* args[] = {p.c_str(), nullptr};
        const SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void*)args);
        SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
        SDL_Process* proc = SDL_CreateProcessWithProperties(props);
        SDL_DestroyProperties(props);
        if (!proc) continue;
        SDL_DestroyProcess(proc);   // (it runs on its own)
        return true;
    }
    return false;
}
}  // namespace

int main(int, char**) {
    const char* base = SDL_GetBasePath();
    std::string dir = base ? base : ".";
    while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    opts::init(dir);
    Ini ini;
    ini.load(opts::ini_path());
    opts::load(ini);

    if (const std::string problem = opts::game_path_problem(); !problem.empty()) {
        const std::string path = opts::game_path().empty() ? "(not set)" : opts::game_path();
        const std::string m = "The game folder is not set or is wrong:\n" + path + "\n" + problem +
                              "\n\nIn the launcher, click GAME FOLDER at the bottom (or press F2) and choose the "
                              "game's PS3_GAME folder. Quick Launch uses it from then on.";
        const SDL_MessageBoxButtonData buttons[] = {
            {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Open Launcher"},
            {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"},
        };
        const SDL_MessageBoxData box{SDL_MESSAGEBOX_ERROR, nullptr, TITLE, m.c_str(), SDL_arraysize(buttons), buttons, nullptr};
        int pressed = 0;
        if (SDL_ShowMessageBox(&box, &pressed) && pressed == 1 && !open_launcher(dir))
            error("The launcher (f1ce_launcher) was not found next to Quick Launch, in " + dir + ".");
        return 1;
    }

    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    unsigned code = 0;
    const std::string err = opts::start_game(ini, [&](unsigned c) {
        std::lock_guard<std::mutex> l(m);
        code = c;
        done = true;
        cv.notify_one();
    });
    if (!err.empty()) {
        error(err);
        return 1;
    }
    std::unique_lock<std::mutex> l(m);
    cv.wait(l, [&] { return done; });
    if (const std::string e = opts::exit_message(code); !e.empty()) error(e);
    return 0;
}
