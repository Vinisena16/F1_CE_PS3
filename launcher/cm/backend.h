// The Content Manager's Python side (tools/cm_backend.py, tools/season_pack.py) on the Python shipped with it
// (python/ next to the program; else F1CE_PYTHON, else the system's), its tools in cm_tools/ (else the repository's
// tools/). Two kinds of work:
// - requests to the backend, one process kept running: quick answers (a pack's database, the tyre makers);
// - tasks: one season_pack.py process each (template, build, ...), its output line by line, PROGRESS lines as a bar.
// Replies and output are handed over in poll(), on the main thread.
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "json.h"

namespace cm {
struct Reply {
    bool ok = false;
    Json result;
    std::string error;
    std::vector<std::string> log;
};

namespace backend {
void init(const std::string& exe_dir, unsigned wake_event);   // wake_event: pushed when something arrived
std::string python_summary();   // which Python is used (for the log), "" before the first start
std::string tools_dir();
// a request; done is called from poll()
void request(Json req, std::function<void(const Reply&)> done);
bool busy_requests();
// a season_pack.py task: args after the script; the output lines go to line(), then done(exit code)
bool run_task(const std::vector<std::string>& args, std::function<void(const std::string&)> line,
              std::function<void(int)> done, std::string* err);
bool task_running();
void cancel_task();
void poll();       // main thread, each frame
void shutdown();
}  // namespace backend
}  // namespace cm
