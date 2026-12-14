#include "backend.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include "fs.h"

namespace cm::backend {
namespace {
std::string g_exe_dir, g_tools, g_python_used;
unsigned g_wake = 0;

// what the worker threads hand to the main thread
struct Incoming {
    enum Kind { REPLY, TASK_LINE, TASK_DONE } kind;
    int id = 0;
    Reply reply;
    std::string line;
    int rc = 0;
};
std::mutex g_in_m;
std::deque<Incoming> g_in;

void hand_over(Incoming&& x) {
    {
        std::lock_guard l(g_in_m);
        g_in.push_back(std::move(x));
    }
    SDL_Event e{};
    e.type = g_wake;
    SDL_PushEvent(&e);
}

// ---------------------------------------------------------------- processes
// The Pythons to try, best first. Windows: pythonw.exe (no console window; the pipes still work).
std::vector<std::vector<std::string>> pythons() {
    std::vector<std::vector<std::string>> v;
#ifdef _WIN32
    const std::string own = join(g_exe_dir, "python/pythonw.exe");
#else
    const std::string own = join(g_exe_dir, "python/bin/python3");
#endif
    if (exists(own)) v.push_back({own});
    if (const char* e = SDL_getenv("F1CE_PYTHON"); e && *e) v.push_back({e});
#ifdef _WIN32
    v.push_back({"pyw", "-3"});
    v.push_back({"pythonw"});
#else
    v.push_back({"python3"});
    v.push_back({"python"});
#endif
    return v;
}

SDL_Process* spawn(const std::vector<std::string>& argv, bool with_stdin) {
    std::vector<const char*> a;
    for (const std::string& s : argv) a.push_back(s.c_str());
    a.push_back(nullptr);
    const SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void*)a.data());
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, with_stdin ? SDL_PROCESS_STDIO_APP : SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetBooleanProperty(p, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
    SDL_SetStringProperty(p, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, g_tools.c_str());
    SDL_Process* proc = SDL_CreateProcessWithProperties(p);
    SDL_DestroyProperties(p);
    return proc;
}

// whole lines from a non-blocking stream; false at its end
struct LineReader {
    SDL_IOStream* io;
    std::string buf;
    bool done = false;
    // reads what is there; returns the complete lines
    std::vector<std::string> read() {
        std::vector<std::string> out;
        char tmp[8192];
        for (;;) {
            const size_t n = SDL_ReadIO(io, tmp, sizeof(tmp));
            if (n == 0) {
                if (SDL_GetIOStatus(io) != SDL_IO_STATUS_NOT_READY) done = true;
                break;
            }
            buf.append(tmp, n);
        }
        size_t k;
        while ((k = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, k);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            out.push_back(std::move(line));
            buf.erase(0, k + 1);
        }
        if (done && !buf.empty()) {
            out.push_back(buf);
            buf.clear();
        }
        return out;
    }
};

// out: the output is read meanwhile (its lines added to got): the backend does not read its input while it writes a
// long reply, so both sides would wait for each other (a request sent while one with a big reply runs). No
// SDL_FlushIO: the pipe has no buffer of SDL's, and on Windows it is FlushFileBuffers, which waits until the backend
// has read everything (the same wait for each other: the Audio tab's request right after the tyres one hung both)
bool write_all(SDL_IOStream* io, const std::string& s, LineReader* out = nullptr, std::vector<std::string>* got = nullptr) {
    size_t at = 0;
    for (int tries = 0; at < s.size() && tries < 5000; tries++) {
        const size_t n = SDL_WriteIO(io, s.data() + at, s.size() - at);
        at += n;
        if (at < s.size()) {
            if (n == 0 && SDL_GetIOStatus(io) != SDL_IO_STATUS_NOT_READY) return false;
            if (out)
                for (std::string& l : out->read()) got->push_back(std::move(l));
            SDL_Delay(1);
        }
    }
    return at == s.size();
}

// ---------------------------------------------------------------- the backend process
std::mutex g_out_m;
std::condition_variable g_out_cv;
std::deque<std::string> g_out;          // request lines to send
std::atomic<bool> g_stop{false};
std::thread g_thread;
std::map<int, std::function<void(const Reply&)>> g_pending;   // (main thread)
int g_next_id = 1;

Reply reply_of(const Json& m) {
    Reply r;
    const Json* ok = m.get("ok");
    r.ok = ok && ok->type == Json::BOOL && ok->b;
    if (const Json* v = m.get("result")) r.result = *v;
    r.error = m.str("error");
    if (const Json* lg = m.get("log"); lg && lg->type == Json::ARR)
        for (const Json& x : lg->a) r.log.push_back(x.s);
    return r;
}

void fail_all(const std::string& why, const std::vector<int>& ids) {
    for (int id : ids) {
        Incoming x{Incoming::REPLY, id};
        x.reply.error = why;
        hand_over(std::move(x));
    }
}

void backend_thread() {
    SDL_Process* proc = nullptr;
    LineReader rd{};
    std::vector<int> waiting;   // ids sent, not answered
    std::vector<std::string> noise;   // non-JSON output (a Python error): logged with the next reply
    size_t candidate = 0;
    const auto cands = pythons();
    while (!g_stop) {
        if (!proc) {
            std::unique_lock l(g_out_m);
            g_out_cv.wait_for(l, std::chrono::milliseconds(200), [] { return g_stop || !g_out.empty(); });
            if (g_stop) break;
            if (g_out.empty()) continue;
            l.unlock();
            // start: try the Pythons in turn, each must answer a ping within 20 s
            const std::string script = join(g_tools, "cm_backend.py");
            std::string tried;
            for (; candidate < cands.size() && !proc; candidate++) {
                std::vector<std::string> argv = cands[candidate];
                argv.insert(argv.end(), {"-I", "-u", script});
                SDL_Process* p = spawn(argv, true);
                tried += (tried.empty() ? "" : ", ") + cands[candidate][0];
                if (!p) continue;
                LineReader r{SDL_GetProcessOutput(p)};
                bool ok = write_all(SDL_GetProcessInput(p), "{\"id\":0,\"cmd\":\"ping\"}\n");
                bool pong = false;
                for (Uint64 t0 = SDL_GetTicks(); ok && !pong && SDL_GetTicks() - t0 < 20000 && !r.done && !g_stop;) {
                    for (const std::string& line : r.read())
                        if (line.find("\"pong\"") != std::string::npos) pong = true;
                    if (!pong) SDL_Delay(5);
                }
                if (!pong) {
                    SDL_KillProcess(p, true);
                    SDL_DestroyProcess(p);
                    continue;
                }
                proc = p;
                rd = std::move(r);
                g_python_used = cands[candidate][0];
                break;
            }
            if (!proc) {
                std::vector<int> ids;
                {
                    std::lock_guard lk(g_out_m);
                    for (const std::string& s : g_out) {
                        Json m;
                        if (parse(s, m)) ids.push_back((int)m["id"].i);
                    }
                    g_out.clear();
                }
                fail_all("no Python could run tools/cm_backend.py (tried " + tried + "): reinstall the Content "
                         "Manager, or set F1CE_PYTHON to a Python 3 (3.10 or newer)", ids);
                candidate = 0;   // (try again on the next request)
                continue;
            }
        }
        // send what is waiting
        std::deque<std::string> send;
        {
            std::lock_guard l(g_out_m);
            send.swap(g_out);
        }
        std::vector<std::string> lines;
        for (const std::string& s : send) {
            Json m;
            if (parse(s, m)) waiting.push_back((int)m["id"].i);
            write_all(SDL_GetProcessInput(proc), s + "\n", &rd, &lines);
        }
        // replies
        for (std::string& l : rd.read()) lines.push_back(std::move(l));
        for (const std::string& line : lines) {
            Json m;
            if (line.empty() || line[0] != '{' || !parse(line, m) || !m.has("id")) {
                noise.push_back(line);
                continue;
            }
            const int id = m["id"].type == Json::INT ? (int)m["id"].i : -1;
            std::erase(waiting, id);
            if (id <= 0) continue;   // (the ping)
            Incoming x{Incoming::REPLY, id};
            x.reply = reply_of(m);
            x.reply.log.insert(x.reply.log.begin(), noise.begin(), noise.end());
            noise.clear();
            hand_over(std::move(x));
        }
        if (rd.done) {   // it ended (crashed): the requests it had fail, the next one starts it again
            int rc = 0;
            SDL_WaitProcess(proc, true, &rc);
            SDL_DestroyProcess(proc);
            proc = nullptr;
            std::string why = "the backend stopped (exit code " + std::to_string(rc) + ")";
            for (const std::string& n : noise) why += "\n" + n;
            noise.clear();
            fail_all(why, waiting);
            waiting.clear();
            candidate = 0;
            continue;
        }
        if (waiting.empty()) {
            std::unique_lock l(g_out_m);
            g_out_cv.wait_for(l, std::chrono::milliseconds(50), [] { return g_stop || !g_out.empty(); });
        } else {
            SDL_Delay(2);
        }
    }
    if (proc) {
        SDL_KillProcess(proc, true);
        SDL_WaitProcess(proc, true, nullptr);
        SDL_DestroyProcess(proc);
    }
}

// ---------------------------------------------------------------- tasks
std::atomic<bool> g_task_running{false};
std::atomic<SDL_Process*> g_task_proc{nullptr};
std::thread g_task_thread;
std::function<void(const std::string&)> g_task_line;
std::function<void(int)> g_task_done;
}  // namespace

void init(const std::string& exe_dir, unsigned wake_event) {
    g_exe_dir = exe_dir;
    g_wake = wake_event;
    for (const std::string& c : {join(exe_dir, "cm_tools"), join(exe_dir, "../tools"), join(exe_dir, "../../tools"),
                                 join(exe_dir, "tools")})
        if (exists(join(c, "cm_backend.py"))) {
            std::error_code ec;
            g_tools = U(fs::weakly_canonical(P(c), ec));
            break;
        }
    // the tools print UTF-8 (driver names), whatever the console code page
    SDL_Environment* env = SDL_GetEnvironment();
    SDL_SetEnvironmentVariable(env, "PYTHONIOENCODING", "utf-8", true);
    SDL_SetEnvironmentVariable(env, "PYTHONUTF8", "1", true);
    SDL_SetEnvironmentVariable(env, "PYTHONDONTWRITEBYTECODE", "1", true);
    g_thread = std::thread(backend_thread);
}

std::string python_summary() { return g_python_used; }
std::string tools_dir() { return g_tools; }

void request(Json req, std::function<void(const Reply&)> done) {
    const int id = g_next_id++;
    req["id"] = Json::integer(id);
    g_pending[id] = std::move(done);
    if (g_tools.empty()) {
        Incoming x{Incoming::REPLY, id};
        x.reply.error = "the Content Manager's tools (cm_tools/cm_backend.py) are missing next to the program";
        hand_over(std::move(x));
        return;
    }
    {
        std::lock_guard l(g_out_m);
        g_out.push_back(dump(req, -1));
    }
    g_out_cv.notify_all();
}

bool busy_requests() { return !g_pending.empty(); }

bool run_task(const std::vector<std::string>& args, std::function<void(const std::string&)> line,
              std::function<void(int)> done, std::string* err) {
    if (g_task_running) {
        if (err) *err = "still working on the previous task";
        return false;
    }
    if (g_tools.empty()) {
        if (err) *err = "the Content Manager's tools (cm_tools/season_pack.py) are missing next to the program";
        return false;
    }
    if (g_task_thread.joinable()) g_task_thread.join();
    // the Python the backend uses (it answered), else the first that starts
    std::vector<std::vector<std::string>> cands = pythons();
    if (!g_python_used.empty())
        for (size_t k = 0; k < cands.size(); k++)
            if (cands[k][0] == g_python_used) std::rotate(cands.begin(), cands.begin() + (long)k, cands.begin() + (long)k + 1);
    SDL_Process* proc = nullptr;
    for (const auto& c : cands) {
        std::vector<std::string> argv = c;
        argv.insert(argv.end(), {"-I", "-u", join(g_tools, "season_pack.py")});
        argv.insert(argv.end(), args.begin(), args.end());
        if ((proc = spawn(argv, false))) break;
    }
    if (!proc) {
        if (err) *err = std::string("could not start Python: ") + SDL_GetError();
        return false;
    }
    g_task_line = std::move(line);
    g_task_done = std::move(done);
    g_task_running = true;
    g_task_proc = proc;
    g_task_thread = std::thread([proc] {
        LineReader rd{SDL_GetProcessOutput(proc)};
        while (!rd.done) {
            const auto lines = rd.read();
            for (const std::string& l : lines) hand_over({Incoming::TASK_LINE, 0, {}, l});
            if (lines.empty()) SDL_Delay(15);
        }
        int rc = -1;
        SDL_WaitProcess(proc, true, &rc);
        g_task_proc = nullptr;
        SDL_DestroyProcess(proc);
        hand_over({Incoming::TASK_DONE, 0, {}, {}, rc});
    });
    return true;
}

bool task_running() { return g_task_running; }

void cancel_task() {
    if (SDL_Process* p = g_task_proc.load()) SDL_KillProcess(p, true);
}

void poll() {
    std::deque<Incoming> in;
    {
        std::lock_guard l(g_in_m);
        in.swap(g_in);
    }
    for (Incoming& x : in) {
        if (x.kind == Incoming::REPLY) {
            auto it = g_pending.find(x.id);
            if (it == g_pending.end()) continue;
            auto done = std::move(it->second);
            g_pending.erase(it);
            if (done) done(x.reply);
        } else if (x.kind == Incoming::TASK_LINE) {
            if (g_task_line) g_task_line(x.line);
        } else {
            g_task_running = false;
            auto done = std::move(g_task_done);
            g_task_line = nullptr;
            if (done) done(x.rc);
        }
    }
}

void shutdown() {
    g_stop = true;
    g_out_cv.notify_all();
    if (g_thread.joinable()) g_thread.join();
    cancel_task();
    if (g_task_thread.joinable()) g_task_thread.join();
}
}  // namespace cm::backend
