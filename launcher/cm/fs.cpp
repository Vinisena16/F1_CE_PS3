#include "fs.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace cm {
std::string join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return a.back() == '/' || a.back() == '\\' ? a + b : a + "/" + b;
}
std::string file_name(const std::string& p) {
    const size_t k = p.find_last_of("/\\");
    return k == std::string::npos ? p : p.substr(k + 1);
}
std::string stem(const std::string& p) {
    const std::string n = file_name(p);
    const size_t k = n.rfind('.');
    return k == std::string::npos || k == 0 ? n : n.substr(0, k);
}
std::string parent(const std::string& p) {
    const size_t k = p.find_last_of("/\\");
    return k == std::string::npos ? std::string() : p.substr(0, k);
}
std::string with_ext(const std::string& p, const std::string& ext) {
    const size_t slash = p.find_last_of("/\\"), dot = p.rfind('.');
    return (dot == std::string::npos || (slash != std::string::npos && dot < slash) ? p : p.substr(0, dot)) + ext;
}
std::string lower(std::string s) {
    for (char& c : s)
        if ((unsigned char)c < 0x80) c = (char)tolower((unsigned char)c);
    return s;
}
bool exists(const std::string& p) {
    std::error_code ec;
    return !p.empty() && fs::exists(P(p), ec);
}
bool is_dir(const std::string& p) {
    std::error_code ec;
    return !p.empty() && fs::is_directory(P(p), ec);
}
int64_t mtime(const std::string& p) {
    std::error_code ec;
    const auto t = fs::last_write_time(P(p), ec);
    return ec ? 0 : (int64_t)t.time_since_epoch().count();
}
namespace {
using Clock = std::chrono::steady_clock;
struct Seen {
    int64_t mtime = 0;
    uint64_t id = 0;   // (a file unseen and asked about again while the worker was looking has another one)
    Clock::time_point looked, asked;
};
struct SeenFiles {
    std::mutex m;
    std::unordered_map<std::string, Seen> files;
    uint64_t next = 1;
    bool running = false;
};
SeenFiles& seen_files() {
    static SeenFiles* s = new SeenFiles;   // (never freed: the worker runs until the process ends)
    return *s;
}
void look_again() {
    SeenFiles& s = seen_files();
    std::vector<std::pair<std::string, uint64_t>> todo;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        todo.clear();
        {
            std::lock_guard l(s.m);
            const auto now = Clock::now();
            for (auto it = s.files.begin(); it != s.files.end();) {
                const auto unused = now - it->second.asked;
                if (unused > std::chrono::seconds(60)) {
                    it = s.files.erase(it);
                    continue;
                }
                if (unused < std::chrono::seconds(3)) todo.push_back({it->first, it->second.id});
                ++it;
            }
        }
        for (const auto& [path, id] : todo) {
            const int64_t t = mtime(path);
            std::lock_guard l(s.m);
            if (auto it = s.files.find(path); it != s.files.end() && it->second.id == id) it->second.mtime = t, it->second.looked = Clock::now();
        }
    }
}
}  // namespace
int64_t seen(const std::string& p) {
    if (p.empty()) return 0;
    SeenFiles& s = seen_files();
    const auto now = Clock::now();
    {
        std::lock_guard l(s.m);
        if (!s.running) s.running = true, std::thread(look_again).detach();
        if (auto it = s.files.find(p); it != s.files.end() && now - it->second.looked < std::chrono::seconds(5)) {
            it->second.asked = now;
            return it->second.mtime;
        }
    }
    const int64_t t = mtime(p);   // the first time, or not asked about for a while
    std::lock_guard l(s.m);
    s.files[p] = {t, s.next++, now, now};
    return t;
}
void unsee(const std::string& p) {
    std::lock_guard l(seen_files().m);
    seen_files().files.erase(p);
}
namespace {
std::vector<std::string> list(const std::string& p, bool dirs) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(P(p), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2) != dirs) continue;
        const std::string n = U(it->path().filename());
        if (!n.empty() && n[0] != '.') out.push_back(n);
    }
    std::sort(out.begin(), out.end());
    return out;
}
}  // namespace
std::vector<std::string> list_dirs(const std::string& p) { return list(p, true); }
std::vector<std::string> list_files(const std::string& p) { return list(p, false); }
bool copy_file(const std::string& from, const std::string& to, std::string* err) {
    std::error_code ec;
    fs::create_directories(P(parent(to)), ec);
    ec.clear();
    fs::copy_file(P(from), P(to), fs::copy_options::overwrite_existing, ec);
    unsee(to);
    if (ec && err) *err = ec.message();
    return !ec;
}
bool remove_file(const std::string& p) {
    std::error_code ec;
    const bool gone = fs::remove(P(p), ec);
    unsee(p);
    return gone;
}
void open_in_shell(const std::string& p) {
    std::error_code ec;
    std::string url = U(fs::absolute(P(p), ec));
    std::string enc;   // file URL: spaces and non-ASCII escaped
    for (unsigned char c : url) {
        if (isalnum(c) || strchr("/-_.~:", c)) enc += (char)c;
        else {
            char b[4];
            snprintf(b, sizeof(b), "%%%02X", c);
            enc += b;
        }
    }
    SDL_OpenURL(("file:///" + (enc.size() && enc[0] == '/' ? enc.substr(1) : enc)).c_str());
}
}  // namespace cm
