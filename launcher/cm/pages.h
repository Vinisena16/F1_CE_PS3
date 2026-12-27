// Pieces of the sections' pages (pages.cpp) that the engine sound editor (engine_editor.cpp) uses too.
#pragma once
#include "cm.h"

namespace cm {
// the list on the left: the filter, the rows, buttons and a note under them; returns the selected row (-1: none)
int left_list(int s, const std::vector<ListRow>& all, const std::vector<std::string>& ids, float x0, float y0, float x1, float y1,
              const std::function<void()>& buttons = nullptr, const char* help = nullptr);
bool detail_begin(const char* id, float x0, float y0, float x1, float y1);   // the right part: a scrolled area with a margin
void detail_end();
void detail_header(const std::string& title, const std::string& sub, const std::string& badge = {});
void empty_page(const std::string& t);
// buttons side by side
struct Row {
    bool first = true;
    bool operator()(const char* id, const std::string& label, Btn st = Btn::DARK, const char* tip = nullptr, bool enabled = true) {
        if (!first) ImGui::SameLine(0, 8 * S);
        first = false;
        return button(id, label, st, 0, nullptr, enabled, tip);
    }
};
// the game's 19 sets of engine recordings: folder, name shown
constexpr int ENGINE_SET_COUNT = 19;
extern const char* const ENGINE_SETS[ENGINE_SET_COUNT][2];
// a car's rev limiter, here and in the engine editor
constexpr int MIN_RPM = 5000, MAX_RPM = 25000;
int team_max_rpm(const std::string& team);   // the TEAMS page's Max RPM (0: not known)
void music_stop();   // the Audio tab's previews (the Python side's player)

// ---------------------------------------------------------------- the engine sound editor (engine_editor.cpp)
std::vector<std::string> engine_editor_ids();   // the rows of its list: a team's onboard set, a classic car's set
void engine_editor_page(float x0, float y0, float x1, float y1);
bool engine_in_pack(const std::string& set);   // the pack has its own version of a set (saved or not)
}  // namespace cm
