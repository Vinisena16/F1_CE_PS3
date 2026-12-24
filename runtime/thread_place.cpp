// Which logical processors the busy threads may use.
//
// The renderer is one thread with more work than any other, and it slows down when the second logical processor of its core
// is busy. So one physical core can be kept free of the SPU workers, the SPURS task threads and the pipeline threads.
// By default the renderer is not bound to that core: pinned to one logical processor, it sometimes did not run for 10-30 ms
// while something above its priority held it (not one of our threads: HIGHEST priority did not help), and the flip label the
// vblank handler released was taken a vblank late every 0.25-0.5 s (30 fps average, 1% low ~16 at Silverstone). On Windows
// it gets the core as its ideal processor; Linux has no such hint.
//
// On by default only on Windows with 12 or more logical processors. With 4 cores / 8 threads it cost more than it gave once
// the SPU work had shrunk (measured 2026-12-24: render thread 8.1 -> 8.7 ms per frame, all threads +2.5 ms).
// F1CE_PIN: 0 = all threads left to the system; other values need 4 cores and 8 logical processors in the process's own mask
// (F1CE_CPUS, taskset): 1 = the main PPU thread also gets a processor of its own (6 cores or more, else as 5); 2 = main shares
// the renderer's core; 3 = the renderer is bound to its core (both logical processors); 4 = as 3, and every other thread of
// ours stays off it; 5 = the default placement, on any machine.
#include "kernel.h"

#include <algorithm>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sched.h>
#include <unistd.h>
#endif

namespace {
struct Core {
    std::vector<int> cpus;   // its logical processors, ascending
    long speed = 0;          // performance class (Windows) or highest clock (Linux); 0 = not known
};

struct Plan {
    int mode = 0;              // F1CE_PIN as used: 0 off, 1-5
    bool bound = false;        // the renderer may only run on its core
    std::vector<int> all;      // the processors the process may use
    std::vector<int> others;   // threads with no place of their own
    std::vector<int> render;   // the renderer's core
    std::vector<int> workers;  // SPU workers, task and pipeline threads
    std::vector<int> main;     // the main PPU thread (empty: anywhere)
};

#ifdef _WIN32
std::vector<int> allowed_cpus() {
    DWORD_PTR proc = 0, sys = 0;
    std::vector<int> v;
    // (more than 64 logical processors: the masks only cover one group, leave such machines alone)
    if (GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) > 64 || !GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys)) return v;
    for (int i = 0; i < 64; i++) if (proc >> i & 1) v.push_back(i);
    return v;
}
std::vector<Core> read_cores(const std::vector<int>&) {
    std::vector<Core> cores;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    std::vector<u8> buf(len);
    if (!len || !GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &len)) return cores;
    for (DWORD at = 0; at < len;) {
        auto* e = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf.data() + at);
        Core c;
        c.speed = e->Processor.EfficiencyClass;
        for (int i = 0; i < 64; i++) if ((u64)e->Processor.GroupMask[0].Mask >> i & 1) c.cpus.push_back(i);
        cores.push_back(std::move(c));
        at += e->Size;
    }
    return cores;
}
bool set_affinity(const std::vector<int>& cpus) {
    u64 mask = 0;
    for (int c : cpus) mask |= 1ull << c;
    return SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)mask) != 0;
}
#else
std::vector<int> allowed_cpus() {
    cpu_set_t set;
    CPU_ZERO(&set);
    std::vector<int> v;
    // (of the process's first thread, which place_thread never touches: a new thread starts with its creator's mask)
    if (sched_getaffinity(getpid(), sizeof(set), &set)) return v;
    for (int i = 0; i < CPU_SETSIZE; i++) if (CPU_ISSET(i, &set)) v.push_back(i);
    return v;
}
std::string read_line(int cpu, const char* file) {
    char path[128], buf[256] = "";
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/%s", cpu, file);
    if (FILE* f = fopen(path, "r")) {
        if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
        fclose(f);
    }
    return buf;
}
std::vector<Core> read_cores(const std::vector<int>& allowed) {
    std::vector<Core> cores;
    for (int cpu : allowed) {
        const std::string s = read_line(cpu, "topology/thread_siblings_list");   // "0-1", "0,8" or "3"
        if (s.empty()) return {};
        Core c;
        for (const char* p = s.c_str(); *p >= '0' && *p <= '9';) {
            char* end;
            const long a = strtol(p, &end, 10);
            const long b = *end == '-' ? strtol(end + 1, &end, 10) : a;
            for (long i = a; i <= b && i < CPU_SETSIZE; i++) c.cpus.push_back((int)i);
            p = *end == ',' ? end + 1 : end;
        }
        std::sort(c.cpus.begin(), c.cpus.end());
        if (std::any_of(cores.begin(), cores.end(), [&](const Core& o) { return o.cpus == c.cpus; })) continue;
        c.speed = atol(read_line(cpu, "cpufreq/cpuinfo_max_freq").c_str());
        cores.push_back(std::move(c));
    }
    return cores;
}
bool set_affinity(const std::vector<int>& cpus) {
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c : cpus) CPU_SET(c, &set);
    return sched_setaffinity(0, sizeof(set), &set) == 0;   // (0 = the calling thread)
}
#endif

std::string text(const std::vector<int>& cpus) {
    std::string s;
    for (int c : cpus) s += (s.empty() ? "" : ",") + std::to_string(c);
    return s;
}

Plan make_plan() {
    Plan p;
    const char* e = getenv("F1CE_PIN");
    if (e && e[0] == '0') { LOG_I("threads: placement off (F1CE_PIN=0)"); return p; }
    p.all = allowed_cpus();
#ifdef _WIN32
    const bool by_default = p.all.size() >= 12;
#else
    const bool by_default = false;
#endif
    if (!e && !by_default) { LOG_I("threads: placement off (default here, %zu logical processors)", p.all.size()); return p; }
    std::vector<Core> cores = read_cores(p.all);
    // whole cores only: one whose other half is outside the process's mask belongs to somebody else
    auto has = [&](int c) { return std::binary_search(p.all.begin(), p.all.end(), c); };
    std::erase_if(cores, [&](const Core& c) { return c.cpus.empty() || !std::all_of(c.cpus.begin(), c.cpus.end(), has); });
    if (cores.size() < 4 || p.all.size() < 8) {
        LOG_I("threads: placement off (%zu whole cores, %zu logical processors)", cores.size(), p.all.size());
        return p;
    }
    // the last of the fast cores: the system's own work tends to sit on the first ones, and the last cores of a processor
    // with two kinds are the slow ones. (Equal cores can differ by a few percent in their highest clock.)
    long top = 0;
    for (auto& c : cores) top = std::max(top, c.speed);
    std::erase_if(cores, [&](const Core& c) {
#ifdef _WIN32
        return c.speed < top;
#else
        return c.speed < top / 10 * 9;
#endif
    });
    std::sort(cores.begin(), cores.end(), [](const Core& a, const Core& b) { return a.cpus[0] < b.cpus[0]; });
    p.mode = e && e[0] >= '1' && e[0] <= '4' ? e[0] - '0' : 5;
    if (p.mode == 1 && cores.size() < 6) p.mode = 5;
    p.bound = p.mode == 3 || p.mode == 4;
    p.render = cores.back().cpus;
    if (p.mode == 1) p.main = {cores[cores.size() - 2].cpus[0]};
    if (p.mode == 2) p.main = p.render;
    for (int c : p.all) {
        const bool taken = std::count(p.render.begin(), p.render.end(), c) ||
                           (p.mode == 1 && std::count(cores[cores.size() - 2].cpus.begin(), cores[cores.size() - 2].cpus.end(), c));
        if (!taken) p.workers.push_back(c);
    }
    p.others = p.mode == 4 ? p.workers : p.all;
    LOG_I("threads: processors %s kept for the renderer%s, SPU workers on %s", text(p.render).c_str(),
          p.mode == 1 ? " (main has its own)" : p.mode == 2 ? " and main" : p.mode == 3 ? " (bound to them)" : p.mode == 4 ? " alone" : "", text(p.workers).c_str());
    return p;
}
const Plan& plan() {
    static const Plan p = make_plan();
    return p;
}

std::atomic<u32> g_frames{0}, g_on_core{0};
}  // namespace

// Called by the thread itself, at its start.
void place_thread(ThreadPlace kind) {
    const Plan& p = plan();
    if (!p.mode) return;
    bool ok = true;
    switch (kind) {
    case PLACE_RENDERER:
        if (p.bound) { ok = set_affinity(p.render); break; }
#ifdef _WIN32
    {
        PROCESSOR_NUMBER n = {0, (BYTE)p.render[0], 0};
        ok = SetThreadIdealProcessorEx(GetCurrentThread(), &n, nullptr);
        break;
    }
#endif
    case PLACE_ANYWHERE: ok = set_affinity(p.others); break;
    case PLACE_MAIN: if (!p.main.empty()) ok = set_affinity(p.main); break;
    case PLACE_WORKER: ok = set_affinity(p.workers); break;
    }
    if (!ok) LOG_W("threads: placement %d refused", (int)kind);
}

// set_thread_name calls this: on Linux a new thread takes over the processors of the thread that started it (main or the
// renderer, where they are bound), and F1CE_PIN=4 keeps every thread off the renderer's core
void place_undo_inherited() {
    const Plan& p = plan();
#ifdef _WIN32
    if (p.mode == 4) place_thread(PLACE_ANYWHERE);
#else
    if (p.bound || !p.main.empty()) place_thread(PLACE_ANYWHERE);
#endif
}

// Once per flip on the render thread: how often it is found on the core kept for it (with the "thread cpu:" line)
void place_sample() {
    const Plan& p = plan();
    if (!p.mode) return;
#ifdef _WIN32
    const int cpu = (int)GetCurrentProcessorNumber();
#else
    const int cpu = sched_getcpu();
#endif
    g_frames++;
    g_on_core += std::count(p.render.begin(), p.render.end(), cpu) != 0;
}
void place_report() {
    const u32 n = g_frames.exchange(0), k = g_on_core.exchange(0);
    if (n) LOG_I("threads: renderer on its core in %.0f%% of %u frames", 100.0 * k / n, n);
}
