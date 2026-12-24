// HLE: cellSpurs.
//
// Workloads run their policy module (PM) on SPU interpreters, driven by a host-side kernel.
// The kernel/PM interface is being derived from the game's own PM by observation (LS kernel-area
// accesses, kernel-area branches and DMA traffic are logged), so this file starts minimal.
// Tasksets run their tasks on host threads; event flags and queues live in guest memory in the layout the
// task-side library of the game's task ELFs uses, so PPU and SPU sides share them.
#include "kernel.h"
#include "spu.h"

#include <chrono>
#include <unordered_map>
#include <set>
#include <condition_variable>
#include <deque>
#include <map>
#include <vector>
void set_thread_name(const char* name);   // core.cpp
void futex_wait(std::atomic<u32>* a, u32 expected, u32 timeout_ms);   // core.cpp
void futex_wake(std::atomic<u32>* a, u32 n);

double watch_after();   // core.cpp (debug)
u64 dma_count(int k);   // spu.cpp (profiling)
void line_written(u32 ea);         // core.cpp: a write under the lock (fails SPU PUTLLCs on the line)
void joblist_kick(u32 queue, u32 value);   // hle_joblist.cpp (F1CE_JOBLIST_LOG): ready stores, workers entering
extern std::atomic<bool> g_w0tl;           // hle_joblist.cpp (F1CE_W0_TIMELINE): workload runs
void w0tl(char kind, u32 who, u32 a, u32 b, u32 c, u32 d);
void profile_register_thread();   // core.cpp (host profiler)
extern std::atomic<u64> g_pm_skips;           // spu_pm.cpp: job queue skip entries passed (diagnostics)
extern std::atomic<u32> g_pm_skip_run_max;
bool geom_hle_claims(u32 queue);                            // hle_geom.cpp: w1 / w2 outside SPURS (F1CE_GEOM_HLE)
void geom_hle_add(u32 spurs, u32 wid, u32 queue);
u32 geom_hle_run(u32 num, u32 wid, u32 queue, bool (*yield)(u32 wid));
extern thread_local std::atomic<u32>* t_spu_pc_hist;   // spu.cpp (F1CE_WKL_PC_HIST)
extern thread_local u32* t_spu_pc_word;
std::atomic<u32> g_wkl_hist[0x10000];
u32 g_wkl_word[0x10000];
void wkl_hist_dump() {
    if (FILE* f = fopen("wkl_hist.txt", "w")) {
        for (u32 i = 0; i < 0x10000; i++) if (const u32 n = g_wkl_hist[i].load()) fprintf(f, "%05x %u %08x\n", i * 4, n, g_wkl_word[i]);
        fclose(f);
    }
}
void geom_hle_report();
void w0_report();   // w0_cmd.cpp
void geom_hle_dump();
std::atomic<int> g_worker_wid[8] = {-1, -1, -1, -1, -1, -1, -1, -1};   // profiling (F1CE_PROFILE): workload each SPU worker runs

namespace {
// diagnostics: the first 0x80 bytes of a workload's argument block (job manager control: counters, SPU slots, queue)
void dump_wkl_arg(const char* why, u32 wid, u64 arg) {
    u32 a = (u32)arg & ~15u;
    if (a < 0x10000) return;
    for (u32 k = 0; k < 0x80; k += 32) {
        std::string h;
        for (u32 j = 0; j < 32; j += 4) { char b[12]; snprintf(b, sizeof(b), " %08x", ld32(a + k + j)); h += b; }
        LOG_I("  wkl %u arg (%s) %08x:%s", wid, why, a + k, h.c_str());
    }
}
struct Task { u32 taskset, elf, context, ls_pattern; u64 arg[2]; u64 start_us = 0; };
std::mutex g_spurs_mutex;
std::vector<Task> g_tasks;

constexpr u32 PM_BASE = 0xA00;      // all PM-internal branches resolve inside [0xA00, 0xA00 + size)
constexpr u32 KCTX = 0x100;         // context block handed to the PM in r3

// Kernel-area interface used by the game's PM (derived from its code):
//   ls[0x1C0] u64  SPURS instance EA (target of its atomic updates)
//   ls[0x1DC] u32  id of the workload being run
//   ls[0x1E0] u32  address of the "exit to kernel" service (does not return)
//   ls[0x1E4] u32  address of the poll service: returns in r3 the id the kernel wants to run;
//                  the PM yields when it differs from ls[0x1DC]
//   ls[0x1C8] u32  number of the SPU running the PM (read together with the SPURS EA)
constexpr u32 LS_SPURS_EA = 0x1C0, LS_SPU_NUM = 0x1C8, LS_WKL_ID = 0x1DC, LS_EXIT_PTR = 0x1E0, LS_POLL_PTR = 0x1E4;
constexpr u32 SVC_EXIT = 0x200, SVC_POLL = 0x210;     // our service entry points (handled on the host)

struct Workload {
    u32 pm = 0, size = 0;
    u64 arg = 0;
    bool used = false;
    u32 running = 0;          // SPUs currently executing this workload
    u32 max_contention = 1;   // how many SPUs may run it at once (from cellSpursAddWorkload)
    u64 busy_since = 0;       // time the current set of runs started (running went 0 -> 1)
    u64 last_run = 0;       // time_usec() of the last time it got an SPU
    u64 runs = 0;
    u64 insns = 0;
    bool pm_native = false;   // its PM is the job manager whose functions spu_pm.cpp has natively
    bool hle = false;         // a worker given it runs its jobs in hle_geom.cpp instead of its PM
};

struct SpursState {
    u32 ea = 0, nspus = 0;
    Workload wkl[16];
    std::mutex m;
    bool started = false;
    u32 rr = 0;
};
SpursState g_sp;
// each SPU reports its own number in the kernel context (the job manager keeps per-SPU progress slots);
// F1CE_SPU_NUM=0 forces 0 for every SPU (debugging)
const bool g_spu_num_mode = !(getenv("F1CE_SPU_NUM") && atoi(getenv("F1CE_SPU_NUM")) == 0);
SPUThread* g_spu_by_wkl[16] = {};
std::atomic<u32> g_ready_calls[16];
SPUThread* g_worker_spu[8] = {};   // diagnostics
thread_local int t_worker = -1;    // this host thread's SPU worker (the fault report)
std::atomic<u64> g_task_interp{0};  // instructions the SPURS tasks ran in the interpreter (summed when each task ends)
std::atomic<u64> g_task_runs{0}, g_task_usec{0};   // SPURS task runs and their time (SPURS report)
std::atomic<u64> g_task_load_ns{0}, g_task_wake_usec{0};   // their local store reloads; from the start call to the thread
std::atomic<u64> g_flag_wait_usec{0};   // PPU waits for SPURS event flags
}  // namespace
// SPURS tasks since the last call, in ms: summed run time and local store reloads, and the PPU's waits for event flags (slow frame line)
u32 spurs_task_delta(double& run, double& load, double& wait) {
    static u64 l[4] = {};
    const u64 v[4] = {g_task_runs.load(), g_task_usec.load(), g_task_load_ns.load(), g_flag_wait_usec.load()};
    const u32 n = (u32)(v[0] - l[0]);
    run = (v[1] - l[1]) / 1e3; load = (v[2] - l[2]) / 1e6; wait = (v[3] - l[3]) / 1e3;
    memcpy(l, v, sizeof(l));
    return n;
}
namespace {
std::atomic<u64> g_worker_since[8];   // diagnostics: when each SPU worker's current workload run started (0 = none)
std::atomic<u64> g_worker_busy[8];   // profiling: microseconds each SPU worker spent running workloads   // cellSpursReadyCountStore calls per workload (diagnostics)   // SPU currently running each workload (diagnostics)

// true if another workload has signalled work (ready count > 0) and has no SPU. Workloads that are
// merely polled for work do not count, so a parallel job is not forced to give up its SPU.
// Read without g_sp.m: the PM asks this on every job (the mutex was ~2.7% of the workers' time), and the answer is only
// a hint, so a value one update old is fine (the PM asks again at its next job).
bool others_waiting(u32 self) {
    for (u32 i = 0; i < 16; i++) {
        Workload& w = g_sp.wkl[i];
        if (i != self && std::atomic_ref<bool>(w.used).load(std::memory_order_relaxed) &&
            std::atomic_ref<u32>(w.running).load(std::memory_order_relaxed) == 0 && ld8(g_sp.ea + i) > 0)
            return true;
    }
    return false;
}

u32 spurs_send_event(SPUThread& s, u32 intr, u32 data1);   // below (task support)

// ---- which workload a free worker takes, and how idle workers wait
const bool g_join_idle = getenv("F1CE_SPURS_JOIN_IDLE") != nullptr;   // rule 2 as before 2026-11-07 (A/B)
const bool g_ready_only = getenv("F1CE_SPURS_POLL") == nullptr;       // rule 3
const bool g_spurs_wake = !(getenv("F1CE_SPURS_WAKE") && atoi(getenv("F1CE_SPURS_WAKE")) == 0) && g_ready_only && !g_join_idle &&
                          !getenv("F1CE_SPIN_WAIT");
template <class T> T peek(T& v) { return std::atomic_ref<T>(v).load(std::memory_order_relaxed); }
std::atomic<u32> g_new_mask{0};   // workloads whose first run has not ended (rule 3)
// The scheduler's choice, -1: nothing to run. Called under g_sp.m to choose, and without it as a hint (work_visible):
// one function, so that the two cannot disagree for longer than a race.
int pick_workload(u64 now, int& rule) {
    const u32 rr = peek(g_sp.rr);
    // 1) signalled work first: among workloads with ready count > 0 that may take another SPU
    //    (running < min(ready, max contention)), the one with the fewest SPUs gets it, so that
    //    concurrently signalled workloads share the SPUs instead of one taking them all
    int wid = -1;
    u32 best_running = ~0u;
    for (u32 k = 0; k < 16; k++) {
        const u32 i = (rr + k) % 16;
        Workload& c = g_sp.wkl[i];
        const u32 ready = ld8(g_sp.ea + i);
        if (!ready || !peek(c.used)) continue;
        const u32 running = peek(c.running);
        if (running < std::min(ready, c.max_contention) && running < best_running) { best_running = running; wid = (int)i; rule = 1; }
    }
    if (wid >= 0) return wid;
    // 2) join a workload that has been busy for a while (likely a parallel job) up to its contention, while it
    //    still signals work: a PM clears its ready count when its queue runs dry, and one let into a finished
    //    frame list (ready 0, its last PM still inside) took the next frame's reserved skip entries while main
    //    was building it, before the SPU writers filled them: the frame's jobs were lost and its in-order jobs
    //    waited for ever (the race freeze, 2026-11-07). F1CE_SPURS_JOIN_IDLE=1: the old rule (A/B)
    for (u32 i = 0; i < 16; i++) {
        Workload& c = g_sp.wkl[i];
        if (!peek(c.used) || !(g_join_idle || ld8(g_sp.ea + i) > 0)) continue;
        const u32 running = peek(c.running);
        if (running > 0 && running < c.max_contention && (s64)(now - peek(c.busy_since)) > 1000) { rule = 2; return (int)i; }
    }
    // 3) otherwise round-robin over the workloads that can take another SPU
    //    Like the SPURS kernel, only signalled workloads run (plus one initial run each);
    //    F1CE_SPURS_POLL=1 restores continuous polling of every workload (debugging)
    if (g_ready_only && !g_new_mask.load(std::memory_order_relaxed)) return -1;
    for (u32 k = 0; k < 16; k++) {
        const u32 i = (rr + k) % 16;
        Workload& c = g_sp.wkl[i];
        if (peek(c.used) && peek(c.running) < c.max_contention && (!g_ready_only || peek(c.runs) == 0) && !(c.hle && !ld8(g_sp.ea + i))) {
            rule = 3;   // (an HLE queue only when signalled: hle_geom.cpp grabs without a PM's checks)
            return (int)i;
        }
    }
    return -1;
}

// Idle workers wait on an event count of their own. They used to wait for writes to the ready counts' line: the game
// stores ready counts ~15,000 times a second, most of them unchanged, with ~2,400 runs to start, and every store woke
// every idle worker to take the scheduler's lock and find nothing. Now a count that rises wakes as many workers as it has
// room for. An idle worker first spins for 30 us (one at a time: the gaps between jobs), then sleeps.
//
// No wake-up may get lost, or a workload would wait for a time-out:
//  - a worker counts itself in g_sleepers, reads g_work_seq and only then looks for work; a store writes the count, then
//    moves g_work_seq on, then reads g_sleepers. One of the two sees the other.
//  - a spinner stands for one wake-up, and two stores may both count on the same one; a worker that wakes may find another
//    has taken the work. So whoever picks a workload looks again and wakes the next one (pass_on), and so does a worker
//    before its pause after short runs.
//  - rule 2 becomes true by time alone: while a workload could be joined, one sleeper (the watcher) has a 1 ms time-out.
// The others look every 20 ms all the same; work found only then is counted in the log ("late"), it should stay at 0.
// F1CE_SPURS_WAKE=0: the wait on the line as before.
std::atomic<u32> g_work_seq{0};
std::atomic<int> g_sleepers{0}, g_spinners{0};
std::atomic<bool> g_watcher{false};
std::atomic<u64> g_st_wakes{0}, g_st_sleeps{0}, g_st_late{0}, g_st_picks{0};   // SPURS report

bool work_visible() {
    if (!g_sp.ea) return false;
    if (!ld64(g_sp.ea) && !ld64(g_sp.ea + 8) && !g_new_mask.load(std::memory_order_relaxed)) return false;
    int rule = 0;
    return pick_workload(time_usec(), rule) >= 0;
}
// rule 2 may come to apply to this workload
bool joinable(u32 i) {
    Workload& c = g_sp.wkl[i];
    const u32 running = peek(c.running);
    return peek(c.used) && ld8(g_sp.ea + i) > 0 && running > 0 && running < c.max_contention;
}
bool any_joinable() {
    for (u32 i = 0; i < 16; i++) if (joinable(i)) return true;
    return false;
}
void wake_workers(u32 n) {   // after the change that makes work visible
    if (!n) return;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    g_work_seq.fetch_add(1, std::memory_order_seq_cst);
    n -= std::min<u32>(n, (u32)std::max(0, g_spinners.load(std::memory_order_seq_cst)));
    n = std::min<u32>(n, (u32)std::max(0, g_sleepers.load(std::memory_order_seq_cst)));
    if (!n) return;
    g_st_wakes.fetch_add(n, std::memory_order_relaxed);
    futex_wake(&g_work_seq, n);
}
// workers a workload whose ready count rose has room for; one for the watch when only rule 2 can let another in
u32 workers_wanted(u32 i) {
    Workload& c = g_sp.wkl[i];
    if (!peek(c.used)) return 0;
    const u32 running = peek(c.running), limit = std::min<u32>(ld8(g_sp.ea + i), c.max_contention);
    if (limit > running) return limit - running;
    return joinable(i) && !g_watcher.load(std::memory_order_seq_cst) ? 1 : 0;
}
void pass_on() {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (work_visible() || (!g_watcher.load(std::memory_order_seq_cst) && any_joinable())) wake_workers(1);
}
// A time-out found work that nobody had been woken for. Harmless when the thread that makes it visible has only lost the
// CPU halfway (a worker between leaving a workload and looking again, a store before its wake-up): the log line shows how
// long ago the workload's last run began or ended. Rule 2 (joining a running workload) comes with time alone and is what
// the watcher looks for, so a sleeper that finds it first is not late.
void note_late() {
    const u64 now = time_usec();
    int rule = 0;
    const int i = pick_workload(now, rule);
    if (i < 0 || rule == 2) return;
    g_st_late.fetch_add(1, std::memory_order_relaxed);
    static std::atomic<int> logged{0};
    if (logged.load(std::memory_order_relaxed) >= 20 || logged++ >= 20) return;
    Workload& c = g_sp.wkl[i];
    LOG_I("SPURS scheduler: late, wkl %d by rule %d (ready %u, running %u of %u), its last run began or ended %.2f ms ago", i, rule,
          ld8(g_sp.ea + i), peek(c.running), c.max_contention, (now - peek(c.last_run)) / 1e3);
}
void idle_worker() {
    static const u32 spin_us = getenv("F1CE_SPURS_SPIN_US") ? (u32)atoi(getenv("F1CE_SPURS_SPIN_US")) : 30;
    bool found = false;
    if (g_spinners.fetch_add(1, std::memory_order_seq_cst) < 1 && spin_us) {
        const u64 t0 = time_usec();
        do {
            for (int i = 0; i < 32; i++) _mm_pause();
            found = work_visible();
        } while (!found && time_usec() - t0 < spin_us);
    }
    g_spinners.fetch_sub(1, std::memory_order_seq_cst);
    while (!found) {
        g_sleepers.fetch_add(1, std::memory_order_seq_cst);
        const u32 seq = g_work_seq.load(std::memory_order_seq_cst);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        found = work_visible();
        if (!found) {
            const bool watch = any_joinable() && !g_watcher.exchange(true, std::memory_order_seq_cst);
            futex_wait(&g_work_seq, seq, watch ? 1 : 20);
            if (watch) g_watcher.store(false, std::memory_order_seq_cst);
            g_st_sleeps.fetch_add(1, std::memory_order_relaxed);
            const bool timed_out = g_work_seq.load(std::memory_order_seq_cst) == seq;
            found = work_visible();
            if (found && timed_out && !watch) note_late();
        }
        g_sleepers.fetch_sub(1, std::memory_order_seq_cst);
    }
}

u64 run_workload(SPUThread& spu, u32 wid, const Workload& w) {
    memset(spu.ls, 0, PM_BASE);   // kernel area (no code)
    spu.write_ls(PM_BASE, gmem(w.pm), w.size);   // keeps the decoded PM when it is the same module
    u64 ea = __builtin_bswap64((u64)g_sp.ea);
    memcpy(spu.ls + LS_SPURS_EA, &ea, 8);
    spu.ls32(LS_SPU_NUM, g_spu_num_mode ? spu.id : 0);
    spu.ls32(LS_WKL_ID, wid);
    spu.ls32(LS_EXIT_PTR, SVC_EXIT);
    spu.ls32(LS_POLL_PTR, SVC_POLL);
    memset(spu.gpr, 0, sizeof(spu.gpr));
    spu.set_pref(1, 0x3FFF0);
    spu.set_pref(3, KCTX);
    spu.gpr[4].d[1] = w.arg;
    spu.pc = PM_BASE;
    spu.kernel_limit = PM_BASE;
    spu.pm_native = w.pm_native;
    spu.instructions = 0;
    spu.interrupts = false;
    spu.event_mask = spu.event_stat = spu.stall_stat = 0;
    for (auto& l : spu.stalled) l.active = false;
    spu.on_kernel_call = [wid](SPUThread& s) {
        if (s.pc == SVC_EXIT) { s.halted = true; return true; }
        if (s.pc == SVC_POLL) {
            u32 want = others_waiting(wid) ? (wid + 1) % 16 : wid;
            s.set_pref(3, want);
            s.pc = s.pref(0) & 0x3FFFC;   // return to the caller (link in r0)
            return true;
        }
        std::string tr;   // with F1CE_TRACE_WKL=<wid>: the last blocks run
        if (s.pc_trace)
            for (size_t k = s.pc_trace->size() > 40 ? s.pc_trace->size() - 40 : 0; k < s.pc_trace->size(); k++) {
                char b[8]; snprintf(b, sizeof(b), " %05x", (*s.pc_trace)[k]); tr += b;
            }
        fatal("SPURS wkl %u: PM branched to unknown kernel address %05x (r0=%05x srr0=%05x ints=%d ev=%x/%x)%s", wid, s.pc, s.pref(0),
              s.srr0, s.interrupts, s.event_stat, s.event_mask, tr.c_str());
    };
    // the audio workload prints through the same send_event routine as the tasks (port 15, then two InMbox reads): it
    // waited for ever on the second word, music stopped and main later blocked on audio state (Time Trial load freeze)
    spu.on_send_event = spurs_send_event;
    spu.event_needs_completion = true;
    spu.event_completion_pending = false;
    // the pit-entry job (job manager wkl 5) asserts that interrupts are enabled and stopped with stopd: the job never
    // finished and the PPU waited forever for its completion (freeze entering the pits)
    spu.report_ie = true;
    spu.on_stop = [wid](SPUThread& s, u32 code) {
        LOG_W("SPURS wkl %u: stop 0x%x at %05x", wid, code, s.pc);
        return false;
    };
    // diagnostics: atomic traffic of jobs that run for very long (spin detection)
    // F1CE_SPU_DMA_STATS=1: per worker thread, every 10 s, the DMA sites (workload, pc, command) by count and bytes
    static const bool dma_stats = getenv("F1CE_SPU_DMA_STATS") != nullptr;
    if (dma_stats) spu.on_dma = [wid](SPUThread& s, u32 cmd, u32, u32, u32 size) {
        struct St { u64 n = 0, bytes = 0; };
        thread_local std::unordered_map<u64, St> st;
        thread_local u64 next = time_usec() + 10000000;
        u32 c8 = cmd & 0xFF;
        St& e = st[(u64)wid << 32 | (s.pc & 0x3FFFC) << 8 | c8];
        e.n++;
        e.bytes += (c8 & 0xF4) == 0x44 || (c8 & 0xF4) == 0x24 ? 0 : size;
        if (time_usec() < next) return;
        next = time_usec() + 10000000;
        std::vector<std::pair<u64, u64>> v;
        u64 total = 0;
        for (auto& [k, x] : st) { v.push_back({x.n, k}); total += x.n; }
        std::sort(v.rbegin(), v.rend());
        std::string out;
        for (size_t i = 0; i < v.size() && i < 24; i++) {
            char b[64];
            const St& x = st[v[i].second];
            snprintf(b, sizeof(b), " w%u:%05x:%02x %.0f/s %.0fB", (u32)(v[i].second >> 32), (u32)(v[i].second >> 8) & 0x3FFFF,
                     (u32)v[i].second & 0xFF, x.n / 10.0, x.n ? (double)x.bytes / x.n : 0.0);
            out += b;
        }
        LOG_I("dma stats %s (%.0f/s):%s", s.name.c_str(), total / 10.0, out.c_str());
        st.clear();
    };
    static const bool dma_diag = getenv("F1CE_SPU_DMA_DIAG") != nullptr;   // (a shared counter on every DMA: costly)
    if (dma_diag) spu.on_dma = [wid](SPUThread& s, u32 cmd, u32 lsa, u32 ea, u32 size) {
        static std::atomic<int> budget{60};
        u32 c8 = cmd & 0xFF;
        // diagnostics: the PM's ready-count swap (LS 0x3480: index r3 -> r7 = r3 - 3, value r4 -> r9) on another
        // workload's count; caller 0x2484 = job-triggered signal, 0x2e90 = clear of ls[0x1400]
        if (c8 == 0xB4 && (ea & ~127u) == g_sp.ea && s.pc == 0x3504) {
            u32 idx = s.pref(7) + 3, val = s.pref(9) & 0xFF;
            static std::atomic<int> n{0};
            if (idx != wid && n++ < 60)
                LOG_W("SPURS ready swap: wkl %u sets ready[%u] = %u (caller %05x, ls[0x1400]=%u)", wid, idx, val, s.pref(0), s.ls32(0x1400));
        }
        if (s.instructions < 1000000000ull || budget-- <= 0) return;
        u32 line = ea & ~127u;
        LOG_I("spin wkl %u pc=%05x cmd=%02x lsa=%05x size=%x tag=%u ea=%08x mem: %08x %08x %08x %08x | %08x %08x %08x %08x  ls: %08x %08x %08x %08x",
              wid, s.pc, c8, lsa, size, s.mfc_tag, ea, ld32(line), ld32(line + 4), ld32(line + 8), ld32(line + 12), ld32(line + 16),
              ld32(line + 20), ld32(line + 24), ld32(line + 28), s.ls32((lsa & 0x3FF80)), s.ls32((lsa & 0x3FF80) + 4),
              s.ls32((lsa & 0x3FF80) + 8), s.ls32((lsa & 0x3FF80) + 12));
    };
    // debug (F1CE_W0_TRACE=<runs>, F1CE_W0_TRACE_AFTER=<s>, default 50): every MFC command of that many runs of workload
    // 0 (the frame job list writer) with the bytes it moves, to w0_trace.txt: GET = guest source, PUT = local store
    static const int w0_trace = getenv("F1CE_W0_TRACE") ? atoi(getenv("F1CE_W0_TRACE")) : 0;
    static std::atomic<int> w0_traced{0};
    static FILE* w0_file = nullptr;
    static const u64 w0_after = (u64)((getenv("F1CE_W0_TRACE_AFTER") ? atof(getenv("F1CE_W0_TRACE_AFTER")) : 50) * 1e6);
    static const u64 w0_t0 = time_usec();
    const bool w0_tracing = wid == 0 && w0_trace && time_usec() - w0_t0 > w0_after && w0_traced < w0_trace;
    static thread_local std::string w0_buf;
    if (w0_tracing) {
        auto out = [](const char* f, auto... v) { char b[96]; snprintf(b, sizeof(b), f, v...); w0_buf += b; };
        w0_buf.clear();
        out("spu%u run start pc=%05x\n", spu.id, spu.pc);
        spu.on_dma = [out](SPUThread& s, u32 cmd, u32 lsa, u32 ea, u32 size) {
            const u32 c8 = cmd & 0xFF;
            out("pc=%05x cmd=%02x lsa=%05x ea=%08x size=%x tag=%u", s.pc, c8, lsa, ea, size, s.mfc_tag);
            const bool line = c8 == 0xD0 || (c8 & 0xF0) == 0xB0, get = (c8 & 0xF0) == 0x40 || c8 == 0xD0;
            const bool list = c8 == 0x44 || c8 == 0x24 || c8 == 0x45 || c8 == 0x25;
            if (list) {   // the elements (size, ea), and for a GET the bytes each one brings
                for (u32 k = 0; k < size && k < 0x800; k += 8) {
                    const u32 sz = s.ls32((ea & 0x3FFF8) + k) & 0x7FFF, e = s.ls32((ea & 0x3FFF8) + k + 4);
                    out("\n  [%x @%08x]", sz, e);
                    if (get) for (u32 j = 0; j + 4 <= sz && j < 0x200; j += 4) out("%s%08x", j % 32 ? " " : "\n    ", ld32(e + j));
                }
            } else if (size <= 0x4000) {
                const u32 n = line ? 128 : size, a = line ? ea & ~127u : ea, l = line ? lsa & 0x3FF80 : lsa;
                for (u32 k = 0; k + 4 <= n; k += 4) out("%s%08x", k % 32 ? " " : "\n  ", get ? ld32(a + k) : s.ls32(l + k));
            }
            out("\n");
        };
    }
    // debug: F1CE_TRACE_WKL=<wid> logs the block start addresses of that workload's runs (consecutive repeats merged)
    static const int trace_wkl = getenv("F1CE_TRACE_WKL") ? atoi(getenv("F1CE_TRACE_WKL")) : -1;
    std::vector<u32> trace;
    if ((int)wid == trace_wkl) spu.pc_trace = &trace;
    g_spu_by_wkl[wid] = &spu;
    // debug (F1CE_WKL_PC_HIST=<wid>, with F1CE_SPU_NOBLOCK=1): per-word instruction counts of that workload's runs,
    // written to wkl_hist.txt (address, count, instruction word) with the SPURS report
    static const int hist_wkl = getenv("F1CE_WKL_PC_HIST") ? atoi(getenv("F1CE_WKL_PC_HIST")) : -1;
    if ((int)wid == hist_wkl) { t_spu_pc_hist = g_wkl_hist; t_spu_pc_word = g_wkl_word; }
    spu.run();
    if (w0_tracing) {
        spu.on_dma = nullptr;
        static std::mutex m;
        std::lock_guard lk(m);
        if (!w0_file) w0_file = fopen("w0_trace.txt", "w");
        fprintf(w0_file, "%sspu%u run %d end pc=%05x instructions=%llu\n\n", w0_buf.c_str(), spu.id, w0_traced.load(), spu.pc,
                (unsigned long long)spu.instructions);
        fflush(w0_file);
        w0_traced++;
    }
    t_spu_pc_hist = nullptr; t_spu_pc_word = nullptr;
    g_spu_by_wkl[wid] = nullptr;
    spu.pc_trace = nullptr;
    if ((int)wid == trace_wkl) {
        std::string t;
        u32 last = ~0u, rep = 0;
        auto flush = [&] { if (last == ~0u) return; char b[24]; snprintf(b, sizeof(b), rep > 1 ? " %05x*%u" : " %05x", last, rep); t += b; };
        for (u32 p : trace) { if (p == last) { rep++; continue; } flush(); last = p; rep = 1; }
        flush();
        for (size_t k = 0; k < t.size(); k += 1800) LOG_I("wkl %u trace (%zu blocks): %s", wid, trace.size(), t.substr(k, 1800).c_str());
    }
    return spu.instructions;
}

// Profiling aid (F1CE_SPU_PROFILE=<seconds before start>): samples the workload and SPU pc of every worker each
// millisecond for 10 s. Unlike pc_samples it sees cluster code (pc is the cluster's entry block while it runs).
void spu_profiler(u32 n) {
    sleep_usec((u64)(atof(getenv("F1CE_SPU_PROFILE")) * 1e6));
    std::map<u32, u32> by_pc;   // wid << 20 | pc
    std::map<int, u32> by_wid;
    u32 total = 0;
    // F1CE_SPU_PROFILE_DUMP=<wid>: also saves the LS of a worker running that workload (ls_w<wid>_<n>.bin, 4 times)
    const char* dump_env = getenv("F1CE_SPU_PROFILE_DUMP");
    int dump_wid = dump_env ? atoi(dump_env) : -1, dumps = 0;
    u64 next_dump = time_usec() + 2000000;
    for (u64 end = time_usec() + 10000000; time_usec() < end;) {
        sleep_usec(1000);
        for (u32 k = 0; k < n && k < 8; k++) {
            int wid = g_worker_wid[k].load(std::memory_order_relaxed);
            SPUThread* t = g_worker_spu[k];
            total++;
            by_wid[wid]++;
            if (wid >= 0 && t) by_pc[(u32)wid << 20 | (t->pc & 0x3FFFC)]++;
            if (dump_wid >= 0 && wid == dump_wid && t && dumps < 4 && time_usec() >= next_dump) {
                std::vector<u8> copy(t->ls, t->ls + 0x40000);
                char name[64];
                snprintf(name, sizeof(name), "ls_w%d_%d.bin", wid, dumps++);
                if (FILE* f = fopen(name, "wb")) { fwrite(copy.data(), 1, copy.size(), f); fclose(f); }
                LOG_I("spu profile: LS of worker %u (wkl %d, pc %05x) saved to %s", k, wid, t->pc, name);
                next_dump = time_usec() + 2000000;
            }
        }
    }
    std::string s;
    for (auto& [w, c] : by_wid) { char b[32]; snprintf(b, sizeof(b), " %s%d %.1f%%", w < 0 ? "idle" : "w", w < 0 ? 0 : w, 100.0 * c / total); s += b; }
    LOG_I("spu profile: %u samples:%s", total, s.c_str());
    std::vector<std::pair<u32, u32>> v;
    for (auto& [k, c] : by_pc) v.push_back({c, k});
    std::sort(v.rbegin(), v.rend());
    for (size_t i = 0; i < v.size() && i < 40; i++)
        LOG_I("spu profile %5.1f%% w%u %05x", 100.0 * v[i].first / total, v[i].second >> 20, v[i].second & 0xFFFFF);
    // policy module pcs over all workloads (they share one PM)
    std::map<u32, u32> pm_pc;
    for (auto& [k, c] : by_pc) if ((k & 0xFFFFF) < 0x3580) pm_pc[k & 0xFFFFF] += c;
    v.clear();
    for (auto& [k, c] : pm_pc) v.push_back({c, k});
    std::sort(v.rbegin(), v.rend());
    s.clear();
    for (size_t i = 0; i < v.size() && i < 60; i++) { char b[24]; snprintf(b, sizeof(b), " %05x:%.1f", v[i].second, 100.0 * v[i].first / total); s += b; }
    LOG_I("spu profile pm pcs:%s", s.c_str());
    // per workload: policy module (< 0x3580) against job / task code
    std::map<u32, std::pair<u32, u32>> pm;
    for (auto& [k, c] : by_pc) ((k & 0xFFFFF) < 0x3580 ? pm[k >> 20].first : pm[k >> 20].second) += c;
    s.clear();
    for (auto& [w, p] : pm) { char b[48]; snprintf(b, sizeof(b), " w%u pm %.1f%% code %.1f%%", w, 100.0 * p.first / total, 100.0 * p.second / total); s += b; }
    LOG_I("spu profile by part:%s", s.c_str());
}

// Diagnostics: a workload run longer than 1 s (the 6-CPU rain stall, 2026-11-09: main waited 4.9 s on a queue while
// four SPUs polled in job code) logs each long-running worker's pc and reservation line once per run, and the first
// few save the worker's LS (long_run_w<k>_<n>.bin). Called by the other workers between runs.
static void check_long_runs() {
    static std::atomic<u64> next{0};
    const u64 now = time_usec();
    u64 nx = next.load(std::memory_order_relaxed);
    if (now < nx || !next.compare_exchange_strong(nx, now + 200000)) return;
    static u64 logged_since[8] = {};
    static int dumps = 0;
    for (u32 k = 0; k < 8; k++) {
        const u64 since = g_worker_since[k].load(std::memory_order_relaxed);
        SPUThread* t = g_worker_spu[k];
        if (!since || !t || since > now || now - since < 1000000 || logged_since[k] == since) continue;
        logged_since[k] = since;
        std::string line;
        for (u32 i = 0; i < 128; i += 4) { char b[12]; snprintf(b, sizeof(b), "%s%08x", i % 32 ? " " : " | ", ld32(t->res_addr + i)); line += b; }
        LOG_W("long run: spu%u in wkl %d for %.1f s, pc=%05x instructions=%llu interp=%llu reservation %d @%08x:%s", k,
              g_worker_wid[k].load(), (now - since) / 1e6, t->pc, (unsigned long long)t->instructions,
              (unsigned long long)t->st_interp, t->has_reservation, t->res_addr, line.c_str());
        if (dumps < 8) {
            char name[48];
            snprintf(name, sizeof(name), "long_run_w%u_%d.bin", k, dumps++);
            if (FILE* f = fopen(name, "wb")) { fwrite(t->ls, 1, 0x40000, f); fclose(f); }
        }
    }
}

void spu_worker(u32 num) {
    set_thread_name(("spu w" + std::to_string(num)).c_str());
    place_thread(PLACE_WORKER);
    lower_thread_priority(5);
    if (!getenv("F1CE_HOST_PROFILE_RSX") && !getenv("F1CE_HOST_PROFILE_MAIN") && !getenv("F1CE_HOST_PROFILE_TASKS")) profile_register_thread();
    auto spu = std::make_unique<SPUThread>();
    spu->id = num;
    spu->name = "spurs" + std::to_string(num);
    g_worker_spu[num & 7] = spu.get();
    t_worker = (int)(num & 7);
    u32 idle_streak = 0;
    u64 idle_since = 0;
    LineWait idle_lw;
    static const bool old_idle = getenv("F1CE_SPIN_WAIT") != nullptr;
    for (;;) {
        int wid = -1, rule = 0;
        u32 ready_at_pick = 0;
        Workload w;
        {
            std::lock_guard lk(g_sp.m);
            u64 now = time_usec();
            wid = pick_workload(now, rule);
            if (wid >= 0 && getenv("F1CE_WATCH_LINE") && now / 1e6 >= watch_after()) {
                static std::atomic<int> n{0};
                if (n++ < 60)
                    LOG_I("sched: spu%u picks wkl %d (ready=%u running=%u max=%u)", num, wid, ld8(g_sp.ea + wid),
                          g_sp.wkl[wid].running, g_sp.wkl[wid].max_contention);
            }
            if (wid >= 0) {
                ready_at_pick = ld8(g_sp.ea + wid);
                g_sp.rr = wid + 1;
                if (g_sp.wkl[wid].running == 0) g_sp.wkl[wid].busy_since = now;
                g_sp.wkl[wid].running++;
                g_sp.wkl[wid].last_run = time_usec();
                w = g_sp.wkl[wid];
            }
        }
        if (wid < 0) {
            // nothing ready: block until the ready counts' line is written (SPU atomics, PPU atomics and HLE updates
            // notify; 1 ms at most, which also covers rule 2), after a short spin for the gaps between jobs
            if (g_spurs_wake) { idle_worker(); continue; }
            if (old_idle) { idle_wait(idle_since, 100); continue; }
            const u64 now = time_usec();
            if (!idle_since) idle_since = now;
            if (now - idle_since < 30) { for (int i = 0; i < 16; i++) _mm_pause(); continue; }
            if (!idle_lw.armed) { line_wait_arm(idle_lw, g_sp.ea, g_sp.ea); continue; }   // (checks once more first)
            line_wait_block(idle_lw, 1);
            continue;
        }
        idle_since = 0;
        g_st_picks.fetch_add(1, std::memory_order_relaxed);
        u64 run_t0 = time_usec();
        g_worker_wid[num & 7].store(wid, std::memory_order_relaxed);
        if (g_spurs_wake) pass_on();   // (after g_worker_wid: main's waits for a frame list count the workers inside it)
        g_worker_since[num & 7].store(run_t0, std::memory_order_relaxed);
        joblist_kick((u32)w.arg, num << 12 | rule << 8 | ready_at_pick);
        if (g_w0tl.load(std::memory_order_relaxed)) w0tl('R', num, (u32)wid, (u32)rule, ready_at_pick, 0);
        u64 n = w.hle ? geom_hle_run(num, (u32)wid, (u32)w.arg, others_waiting) : run_workload(*spu, (u32)wid, w);
        if (g_w0tl.load(std::memory_order_relaxed)) w0tl('r', num, (u32)wid, (u32)n, 0, 0);
        g_worker_since[num & 7].store(0, std::memory_order_relaxed);
        g_worker_wid[num & 7].store(-1, std::memory_order_relaxed);
        check_long_runs();
        if (w.runs < 8) {   // diagnostics: rarely run workloads (the pit-entry job manager)
            LOG_I("SPURS wkl %d run %llu on spu%u ended after %llu instructions", wid, (unsigned long long)w.runs + 1, num,
                  (unsigned long long)n);
            dump_wkl_arg("after run", (u32)wid, w.arg);
        }
        g_worker_busy[num & 7] += time_usec() - run_t0;
        {
            std::lock_guard lk(g_sp.m);
            g_sp.wkl[wid].running--;
            if (!g_sp.wkl[wid].runs++) g_new_mask.fetch_and(~(1u << wid), std::memory_order_relaxed);
            g_sp.wkl[wid].insns += n;
            g_sp.wkl[wid].last_run = time_usec();
            static u64 last_report = 0;
            u64 now = time_usec();
            if (now - last_report > 5000000) {
                last_report = now;
                std::string r;
                for (u32 i = 0; i < 16; i++)
                    if (g_sp.wkl[i].used) {
                        char b[64];
                        snprintf(b, sizeof(b), " w%u:%llu/%llu[%u]", i, (unsigned long long)g_sp.wkl[i].runs,
                                 (unsigned long long)g_sp.wkl[i].insns, g_sp.wkl[i].running);
                        r += b;
                    }
                for (u32 i = 0; i < 16; i++)
                    if (SPUThread* t = g_spu_by_wkl[i]) {
                        static bool dumped[16] = {};
                        if (t->instructions > 1000000000ull && !dumped[i]) {
                            dumped[i] = true;
                            char name[32];
                            snprintf(name, sizeof(name), "spu_wkl%u.ls", i);
                            if (FILE* f = fopen(name, "wb")) { fwrite(t->ls, 1, 0x40000, f); fclose(f); }
                            std::map<u32, u32> h;
                            for (u32 k = 0; k < 256; k++) h[t->pc_samples[k] & ~0x3Fu]++;
                            std::string hs;
                            for (auto& [pcv, cnt] : h) { char b[24]; snprintf(b, sizeof(b), " %05x:%u", pcv, cnt); hs += b; }
                            LOG_I("  wkl %u pc histogram (64-byte buckets):%s", i, hs.c_str());
                        }
                        LOG_I("  wkl %u running on %s: pc=%05x instructions=%llu event_mask=%x", i, t->name.c_str(),
                              t->pc, (unsigned long long)t->instructions, t->event_mask);
                    }
                std::string rc;
                for (u32 i = 0; i < 16; i++)
                    if (u32 n = g_ready_calls[i].load()) { char b[24]; snprintf(b, sizeof(b), " w%u:%u", i, n); rc += b; }
                LOG_I("SPURS ready-count stores:%s", rc.c_str());
                if (g_spurs_wake) {
                    static u64 l[4] = {}, l_t = now - 5000000;
                    const u64 c[4] = {g_st_picks.load(), g_st_wakes.load(), g_st_sleeps.load(), g_st_late.load()};
                    const double sec = std::max<u64>(1, now - l_t) / 1e6;
                    LOG_I("SPURS scheduler: %.0f runs/s, %.0f wake-ups/s, %.0f sleeps/s, %llu late", (c[0] - l[0]) / sec, (c[1] - l[1]) / sec,
                          (c[2] - l[2]) / sec, (unsigned long long)(c[3] - l[3]));
                    for (int i = 0; i < 4; i++) l[i] = c[i];
                    l_t = now;
                }
                geom_hle_report(); w0_report(); if (getenv("F1CE_WKL_PC_HIST")) wkl_hist_dump();
                auto dump = [](const char* what, u32 ea, u32 n) {
                    std::string h;
                    for (u32 k = 0; k < n; k += 4) { char b[12]; snprintf(b, sizeof(b), "%s%08x", k % 32 ? " " : " | ", ld32(ea + k)); h += b; }
                    LOG_I("  %s @%08x:%s", what, ea, h.c_str());
                };
                dump("spurs line0", g_sp.ea, 128);
                for (u32 i = 1; i <= 2; i++)
                    if (g_sp.wkl[i].used) dump(i == 1 ? "wkl1 ctrl" : "wkl2 ctrl", (u32)g_sp.wkl[i].arg, 128);
                {
                    static u64 last_busy[8] = {}, last_t = time_usec();
                    u64 dt = std::max<u64>(1, now - last_t);
                    std::string bs;
                    for (u32 k = 0; k < g_sp.nspus && k < 8; k++) {
                        u64 b = g_worker_busy[k].load();
                        char t[16]; snprintf(t, sizeof(t), " %.0f%%", 100.0 * (b - last_busy[k]) / dt); bs += t;
                        last_busy[k] = b;
                    }
                    last_t = now;
                    LOG_I("SPURS worker busy:%s", bs.c_str());
                    {
                        static u64 last[5] = {};
                        u64 cur[5] = {dma_count(0), dma_count(1), dma_count(2), dma_count(3), dma_count(4)};
                        LOG_I("SPU DMA per second: get %.0f put %.0f getllar %.0f putllc %.0f (failed %.0f)", (cur[0] - last[0]) * 1e6 / dt,
                              (cur[1] - last[1]) * 1e6 / dt, (cur[2] - last[2]) * 1e6 / dt, (cur[3] - last[3]) * 1e6 / dt, (cur[4] - last[4]) * 1e6 / dt);
                        for (int k = 0; k < 5; k++) last[k] = cur[k];
                    }
                    // where the workloads spend their instructions: PM code (< 0x3580) vs job code, per workload
                    for (u32 i = 0; i < 16; i++)
                        if (SPUThread* t = g_spu_by_wkl[i]) {
                            u32 pm = 0, job = 0;
                            std::map<u32, u32> h;
                            for (u32 k = 0; k < 256; k++) {
                                u32 pcv = t->pc_samples[k];
                                (pcv < 0x3580 ? pm : job)++;
                                h[pcv & ~0xFFu]++;
                            }
                            std::vector<std::pair<u32, u32>> v;
                            for (auto& [k, c] : h) v.push_back({c, k});
                            std::sort(v.rbegin(), v.rend());
                            std::string hs;
                            for (size_t k = 0; k < v.size() && k < 5; k++) { char b2[24]; snprintf(b2, sizeof(b2), " %05x:%u", v[k].second, v[k].first); hs += b2; }
                            LOG_I("  wkl %u samples: pm %u job %u | top 256-byte ranges:%s", i, pm, job, hs.c_str());
                            static bool dumped_ls[16] = {};
                            if (getenv("F1CE_DUMP_WKL_LS") && !dumped_ls[i]) {   // debug: LS snapshot of a busy workload
                                dumped_ls[i] = true;
                                char fn[32];
                                snprintf(fn, sizeof(fn), "wkl%u_ls.bin", i);
                                if (FILE* f = fopen(fn, "wb")) { fwrite(t->ls, 1, 0x40000, f); fclose(f); }
                                std::string ps;
                                for (u32 k = 0; k < 64; k++) { char b3[8]; snprintf(b3, sizeof(b3), " %05x", t->pc_samples[k]); ps += b3; }
                                LOG_I("  wkl %u pc samples:%s", i, ps.c_str());
                            }
                        }
                }
                {   // code invalidations per second per SPU (code_writes)
                    static u64 last_cw[8] = {};
                    std::string cw;
                    for (u32 k = 0; k < 8; k++)
                        if (SPUThread* t = g_worker_spu[k]) {
                            char b[24]; snprintf(b, sizeof(b), " %llu", (unsigned long long)((t->code_writes - last_cw[k]) / 5));
                            cw += b; last_cw[k] = t->code_writes;
                        }
                    LOG_I("SPU code invalidations per second:%s", cw.c_str());
                    static u64 last_st[6] = {};
                    u64 st[6] = {};
                    for (u32 k = 0; k < 8; k++)
                        if (SPUThread* t = g_worker_spu[k]) {
                            st[0] += t->st_fast; st[1] += t->st_slow; st[2] += t->st_build; st[3] += t->st_interp;
                            st[4] += t->st_slow_tsc; st[5] += t->st_build_tsc;
                        }
                    st[3] += g_task_interp.load(std::memory_order_relaxed);
                    {   // SPURS tasks (a host thread each)
                        static u64 last_runs = 0, last_us = 0;
                        const u64 runs = g_task_runs.load(), us = g_task_usec.load();
                        static u64 load0 = 0, wake0 = 0;
                        const u64 load1 = g_task_load_ns.load(), wake1 = g_task_wake_usec.load(), load = load1 - load0, wake = wake1 - wake0;
                        load0 = load1; wake0 = wake1;
                        const double n = std::max<double>(1, runs - last_runs);
                        LOG_I("SPURS tasks: %.0f runs/s, %.2f cores | us per task: wake %.1f, local store %.1f, run %.1f", (runs - last_runs) / 5.0,
                              (us - last_us) / 5e6, wake / n, load / 1e3 / n, (us - last_us) / n);
                        static u64 last_skips = 0;
                        const u64 skips = g_pm_skips.load();
                        LOG_I("job queue skips: %.0f/s, longest run %u", (skips - last_skips) / 5.0, g_pm_skip_run_max.exchange(0));
                        last_skips = skips;
                        last_runs = runs;
                        last_us = us;
                    }
                    LOG_I("SPU dispatches per second: fast %llu slow %llu rebuilt %llu", (unsigned long long)((st[0] - last_st[0]) / 5),
                          (unsigned long long)((st[1] - last_st[1]) / 5), (unsigned long long)((st[2] - last_st[2]) / 5));
                    {   // time in the slow path, in worker cores (TSC rate measured against the host clock)
                        static u64 tsc0 = __rdtsc(), us0 = time_usec();
                        const u64 tsc1 = __rdtsc(), us1 = time_usec();
                        const double hz = (double)(tsc1 - tsc0) * 1e6 / (double)(us1 - us0), sec = (us1 - us0) / 1e6;
                        LOG_I("SPU slow dispatch time: %.3f cores (rebuilds %.3f)", (st[4] - last_st[4]) / hz / sec,
                              (st[5] - last_st[5]) / hz / sec);
                        tsc0 = tsc1;
                        us0 = us1;
                    }
                    // untranslated code is ~10x slower: a game situation never recorded (rain was) shows up here
                    const u64 interp = (st[3] - last_st[3]) / 5;
                    if (interp > 2000000)
                        LOG_W("SPU: %.1f M interpreted instructions/s - record them with F1CE_SPU_DUMP_BLOCKS and run tools/spu_aot.py",
                              interp / 1e6);
                    for (int k = 0; k < 6; k++) last_st[k] = st[k];
                }
                LOG_I("SPURS runs/instructions:%s  ready=%02x%02x%02x%02x%02x%02x%02x%02x%02x", r.c_str(),
                      ld8(g_sp.ea), ld8(g_sp.ea + 1), ld8(g_sp.ea + 2), ld8(g_sp.ea + 3), ld8(g_sp.ea + 4),
                      ld8(g_sp.ea + 5), ld8(g_sp.ea + 6), ld8(g_sp.ea + 7), ld8(g_sp.ea + 8));
            }
        }
        // a run that found no work is short; back off once every workload had an idle turn
        if (n >= 2000) LOG_T("SPURS wkl %d: busy run, %llu instructions", wid, (unsigned long long)n);
        if (g_spurs_wake && w.hle) {
            // (a geometry queue's n is its jobs, not instructions: every run of them counted as short)
        } else if (n < 2000) {
            if (++idle_streak >= 16) {
                idle_streak = 0;
                if (g_spurs_wake) pass_on();
                sleep_usec(200);
            }
        } else {
            idle_streak = 0;
        }
    }
}
}  // namespace

// Watchdog (core.cpp): what each SPU worker runs and the scheduler's view of every workload (racy, diagnostics only).
// The SPURS report above is printed only when a run ends, so a freeze with every worker idle or stuck shows nothing.
SPUThread* spurs_worker_spu(u32 k) { return k < 8 ? g_worker_spu[k] : nullptr; }   // diagnostics (hle_joblist.cpp)
// fault handler (core.cpp): a guest memory fault on an SPU worker thread (a DMA from a bad EA, 0.6.1 Monza crash
// 2026-12-08) logged only the host rip; the worker's workload, MFC registers, GPRs and local store name the job
void spurs_fault_report() {
    if (t_worker < 0) return;
    const u32 k = (u32)t_worker;
    SPUThread* t = g_worker_spu[k];
    if (!t) return;
    LOG_E("fault on spu%u in wkl %d: pc=%05x instructions=%llu | last MFC lsa=%05x ea=%08x size=%x tag=%u", k,
          g_worker_wid[k].load(), t->pc, (unsigned long long)t->instructions, t->mfc_lsa, t->mfc_eal, t->mfc_size,
          t->mfc_tag);
    for (int r = 0; r < 128; r += 4)
        LOG_E("  r%-3d %08x  r%-3d %08x  r%-3d %08x  r%-3d %08x", r, t->gpr[r].w[3], r + 1, t->gpr[r + 1].w[3], r + 2,
              t->gpr[r + 2].w[3], r + 3, t->gpr[r + 3].w[3]);
    geom_hle_dump();
    char name[32];
    snprintf(name, sizeof(name), "spu_crash_w%u.ls", k);
    if (FILE* f = fopen(name, "wb")) { fwrite(t->ls, 1, 0x40000, f); fclose(f); }
}
// SPU workers inside the workload whose argument is the job queue `q` (spu_pm.cpp: the job waits)
u32 spurs_workers_on_queue(u32 q) {
    for (u32 i = 0; i < 16; i++) {
        Workload& w = g_sp.wkl[i];
        if (!std::atomic_ref<bool>(w.used).load(std::memory_order_relaxed) || (u32)w.arg != q) continue;
        u32 n = 0;
        for (u32 k = 0; k < 8; k++) n += g_worker_wid[k].load(std::memory_order_relaxed) == (int)i;
        return n;
    }
    return 0;
}

void spurs_watchdog_report() {
    if (!g_sp.ea) return;
    std::string ws;
    for (u32 k = 0; k < g_sp.nspus && k < 8; k++) {
        SPUThread* t = g_worker_spu[k];
        char b[96];
        snprintf(b, sizeof(b), " spu%u:w%d pc=%05x n=%llu ev=%x/%x", k, g_worker_wid[k].load(), t ? t->pc : 0,
                 t ? (unsigned long long)t->instructions : 0ull, t ? t->event_stat : 0, t ? t->event_mask : 0);
        ws += b;
    }
    LOG_I("  spurs workers:%s", ws.c_str());
    geom_hle_dump();
    const u64 now = time_usec();
    std::string ls;
    for (u32 i = 0; i < 16; i++) {
        Workload& w = g_sp.wkl[i];
        if (!w.used) continue;
        char b[80];
        snprintf(b, sizeof(b), " w%u:ready%u/run%u/max%u/idle%.1fs", i, ld8(g_sp.ea + i), w.running, w.max_contention,
                 w.last_run ? (now - w.last_run) / 1e6 : -1.0);
        ls += b;
    }
    LOG_I("  spurs workloads:%s", ls.c_str());
    for (u32 i = 0; i < 16; i++) {
        Workload& w = g_sp.wkl[i];
        if (!w.used || w.pm != g_sp.wkl[1].pm || !mem::readable((u32)w.arg, 64)) continue;   // job managers: queue head
        std::string h;
        for (u32 k = 0; k < 64; k += 4) { char b[12]; snprintf(b, sizeof(b), " %08x", ld32((u32)w.arg + k)); h += b; }
        LOG_I("  wkl %u ctrl %08x:%s", i, (u32)w.arg, h.c_str());
    }
}

// spu.cpp: an SPU stored the instance's first line (its first 16 bytes before and after)
void spurs_line_stored(const u8* was, const u8* now) {
    if (!g_spurs_wake || !memcmp(was, now, 16)) return;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    u32 n = 0;
    for (u32 i = 0; i < 16; i++) if (now[i] > was[i]) n += workers_wanted(i);
    wake_workers(n);
}
u32 g_spurs_line = 1;   // the instance's first line, its ready counts (spu.cpp: F1CE_W0_TIMELINE; 1 = none)
HLE_FUNC(cellSpursInitialize) {
    LOG_I("cellSpursInitialize(spurs=%08llx, nSpus=%lld, prio=%lld)", (unsigned long long)ARG(0), (long long)ARG(1),
          (long long)ARG(2));
    std::lock_guard lk(g_sp.m);
    g_sp.ea = (u32)ARG(0);
    g_spurs_line = g_sp.ea & ~127u;
    g_sp.nspus = (u32)ARG(1);
    RET(CELL_OK);
}
HLE_FUNC(cellSpursFinalize) { RET(CELL_OK); }
// CellSpursInfo (280 bytes): nSpus, spuThreadGroupPriority, ppuThreadPriority, exitIfNoWork, spurs2, ...,
// spuThreadGroup @0x24, spuThreads[8] @0x28, handler threads @0x48/0x4c, namePrefix[16] @0x50, prefix len @0x60
HLE_FUNC(cellSpursGetInfo) {
    u32 p = (u32)ARG(1);
    memset(gmem(p), 0, 280);
    st32(p + 0x00, 5);
    st32(p + 0x04, 250);
    st32(p + 0x08, 128);
    st32(p + 0x24, 0x04000100);
    for (u32 i = 0; i < 5; i++) st32(p + 0x28 + i * 4, 0x02000100 + i);
    gstr_write(p + 0x50, "spurs", 16);
    st32(p + 0x60, 5);
    RET(CELL_OK);
}
HLE_FUNC(cellSpursSetPriorities) { RET(CELL_OK); }
// cellSpursReadyCountStore(spurs, wid, value)
HLE_FUNC(cellSpursReadyCountStore) {
    u32 wid = (u32)ARG(1);
    if (wid >= 16 || (u32)ARG(0) != g_sp.ea) {
        LOG_W("cellSpursReadyCountStore(spurs=%08llx, wid=%llu, %llu): unexpected arguments", (unsigned long long)ARG(0),
              (unsigned long long)ARG(1), (unsigned long long)ARG(2));
        RET(CELL_EINVAL);
    }
    {
        // per-workload ready counters live in the first line of the SPURS instance (the PM
        // updates them with atomic DMA), so publish the value there under the reservation lock
        const u32 value = std::min<u32>((u32)ARG(2), 255);
        std::unique_lock lk(atomic_lock(g_sp.ea));
        const bool rose = value > ld8(g_sp.ea + wid);
        st8(g_sp.ea + wid, (u8)value);
        line_written(g_sp.ea);   // even an unchanged value: a PM deciding "no work" on the old line must retry
        if (g_w0tl.load(std::memory_order_relaxed))
            w0tl('Y', 255, ld32(g_sp.ea), ld32(g_sp.ea + 4), ld32(g_sp.ea + 8), ld32(g_sp.ea + 12));
        lk.unlock();
        if (g_spurs_wake && rose) {
            std::atomic_thread_fence(std::memory_order_seq_cst);
            wake_workers(workers_wanted(wid));
        }
    }
    joblist_kick((u32)g_sp.wkl[wid].arg, (u32)ARG(2));
    if (g_ready_calls[wid]++ < 20) {
        LOG_I("cellSpursReadyCountStore(spurs=%08llx, wid=%u, %u) t=%.2fs", (unsigned long long)ARG(0), wid, (u32)ARG(2),
              time_usec() / 1e6);
        dump_wkl_arg("ready store", wid, g_sp.wkl[wid].arg);
        // the first queued job's descriptor (entry at +0x20: u32 header, u32 EA)
        u32 job = ld32((u32)g_sp.wkl[wid].arg + 0x24);
        if (job >= 0x10000 && (job & 0xF) == 0) dump_wkl_arg("first job", wid, job);
    }
    RET(CELL_OK);
}
HLE_FUNC(cellSpursRequestIdleSpu) { RET(CELL_OK); }
HLE_FUNC(cellSpursAttachLv2EventQueue) { RET(CELL_OK); }
HLE_FUNC(cellSpursDetachLv2EventQueue) { RET(CELL_OK); }
HLE_FUNC(cellSpursSetExceptionEventHandler) { RET(CELL_OK); }
// cellSpursAddWorkload(spurs, u32* wid, pm, size, arg, priority*, minContention, maxContention)
HLE_FUNC(cellSpursAddWorkload) {
    std::lock_guard lk(g_sp.m);
    u32 wid = 0;
    while (wid < 16 && g_sp.wkl[wid].used) wid++;
    if (wid == 16) RET((s32)0x80410709);
    Workload& w = g_sp.wkl[wid];
    w = {};
    w.pm = (u32)ARG(2);
    w.size = (u32)ARG(3);
    w.max_contention = std::clamp<u32>((u32)ARG(7), 1, std::max(1u, g_sp.nspus));
    w.arg = ARG(4);
    w.pm_native = g_pm_native && spu_pm_image_ok(gmem(w.pm), w.size);
    st32((u32)ARG(1), wid);
    LOG_I("SPURS workload %u: pm=%08x size=%x arg=%016llx contention %llu..%llu%s", wid, w.pm, w.size,
          (unsigned long long)w.arg, (unsigned long long)ARG(6), (unsigned long long)ARG(7), w.pm_native ? " (native job manager)" : "");
    if (!g_sp.started) {
        g_sp.started = true;
        // F1CE_SPURS_SPUS overrides the number of SPU workers (debugging)
        u32 n = std::max(1u, g_sp.nspus);
        if (const char* e = getenv("F1CE_SPURS_SPUS")) n = std::max(1, atoi(e));
        for (u32 i = 0; i < n; i++) std::thread(spu_worker, i).detach();
        if (getenv("F1CE_SPU_PROFILE")) std::thread(spu_profiler, n).detach();
    }
    if (w.pm_native && geom_hle_claims((u32)w.arg)) {
        w.hle = true;
        geom_hle_add(g_sp.ea, wid, (u32)w.arg);
    }
    g_new_mask.fetch_or(1u << wid, std::memory_order_relaxed);
    std::atomic_ref<bool>(w.used).store(true, std::memory_order_release);
    if (g_spurs_wake) wake_workers(w.max_contention);
    RET(CELL_OK);
}
HLE_FUNC(cellSpursRemoveWorkload) { RET(CELL_OK); }
HLE_FUNC(cellSpursShutdownWorkload) { RET(CELL_OK); }
HLE_FUNC(cellSpursWaitForWorkloadShutdown) { RET(CELL_OK); }
// Taskset structure (in guest memory, as the task-side library in the game's task ELFs reads it):
//   +0x00 running, +0x10 ready, +0x20 pending ready, +0x30 enabled, +0x40 signalled, +0x50 waiting
//   (128-bit task masks), +0x60 u64 SPURS EA, +0x68 u64 taskset argument, +0x74 u32 workload id
//   (a task signalling another one also raises bit 0x8000 >> wid of the u16 at SPURS +0x70 when wid < 16)
HLE_FUNC(cellSpursCreateTaskset) {
    u32 ts = (u32)ARG(1);
    LOG_I("cellSpursCreateTaskset(spurs=%08x, taskset=%08x, arg=%016llx)", (u32)ARG(0), ts, (unsigned long long)ARG(2));
    memset(gmem(ts), 0, 0x80);
    st64(ts + 0x60, (u32)ARG(0));
    st64(ts + 0x68, ARG(2));
    st32(ts + 0x74, 0x10);   // no SPURS workload behind it: tasks run on host threads
    RET(CELL_OK);
}
HLE_FUNC(cellSpursShutdownTaskset) { RET(CELL_OK); }
HLE_FUNC(cellSpursJoinTaskset) { RET(CELL_OK); }

namespace {
// Task kernel interface (derived from the task ELFs' runtime): the task reads the SPURS EA from
// ls[0x1C0] (and a DMA tag from ls[0x1CC]); its exit path calls the u32 at [ls[0x2FB8] + 0xC4].
constexpr u32 TASK_BASE = 0x3000, LS_TASK_TABLE = 0x2FB8, TASK_TABLE = 0x2E00, SVC_TASK_EXIT = 0x220;

// Finished task contexts are kept per ELF and reused: the game starts ~200 tasks per second from a few ELFs, and a
// reused context keeps its decoded SPU blocks (the reload below rewrites only the 128-byte lines that differ).
std::mutex g_task_pool_m;
std::unordered_multimap<u32, std::unique_ptr<SPUThread>> g_task_pool;   // task ELF EA -> idle context

std::unique_ptr<SPUThread> take_task_context(u32 elf) {
    {
        std::lock_guard lk(g_task_pool_m);
        if (auto it = g_task_pool.find(elf); it != g_task_pool.end()) {
            auto spu = std::move(it->second);
            g_task_pool.erase(it);
            SPUThread& s = *spu;
            memset(s.gpr, 0, sizeof(s.gpr));
            s.mfc_lsa = s.mfc_eah = s.mfc_eal = s.mfc_size = s.mfc_tag = 0;
            s.tag_mask = s.atomic_stat = s.event_mask = s.event_stat = s.dec_start = s.srr0 = s.stall_stat = 0;
            s.dec_time = 0;
            s.interrupts = s.has_reservation = s.in_mbox_valid = s.out_mbox_valid = false;
            s.event_completion_pending = false;
            for (auto& l : s.stalled) l = {};
            s.snr[0] = s.snr[1] = 0;
            s.instructions = 0;
            return spu;
        }
    }
    auto spu = std::make_unique<SPUThread>();
    memset(spu->ls, 0, 0x40000);
    // debug: F1CE_SPU_NOAOT_TASK=<elf hex> runs the tasks of that ELF in the interpreter (AOT against interpreter)
    static const char* noaot = getenv("F1CE_SPU_NOAOT_TASK");
    if (noaot && (u32)strtoul(noaot, nullptr, 16) == elf) spu->no_aot = true;
    return spu;
}

// sys_spu_thread_send_event from SPURS tasks / workloads (OutIntrMbox = port << 24 | data0, OutMbox = data1): not
// connected to an lv2 event queue here, so the request is acknowledged (CELL_OK) and logged. Without a reply the SPU
// waited forever on its second mailbox write, its task never finished and the PPU waited on an event flag that
// task would have set (freeze in the race).
// Prints (data1 -> saved registers, r4 first = format string) are logged with their text.
u32 spurs_send_event(SPUThread& s, u32 intr, u32 data1) {
    static std::atomic<int> n{0};
    if (n++ < 50) {
        u32 p = __builtin_bswap32(*(u32*)(s.ls + (data1 & 0x3FFF0))) & 0x3FFFF;
        LOG_I("SPU %s: send_event port %u data0=%06x data1=%08x at %05x (acknowledged) print: %.80s", s.name.c_str(), intr >> 24,
              intr & 0xFFFFFF, data1, s.pc, (const char*)s.ls + p);
    }
    return 0;
}

// Freeze diagnostics: tasks run on host threads, invisible to the PPU watchdog. When a PPU thread stays in an event
// flag wait for 3 s, dump_flag_stall logs the live tasks, the last finished ones and the flags and queues created last,
// and saves the live tasks' local stores (freeze_task<tid>.bin in the working directory).
struct LiveTask { SPUThread* spu; Task t; u64 start; };
struct DoneTask { u32 tid, elf, r3; u64 arg0, arg1, instr, t; };
std::mutex g_live_m;
std::map<u32, LiveTask> g_live;
DoneTask g_done[16];
u32 g_done_pos = 0;
std::mutex g_sync_m;
std::deque<std::pair<u32, char>> g_sync_objs;   // recent flags ('F') and queues ('Q')
void note_sync_obj(u32 ea, char kind) {
    std::lock_guard lk(g_sync_m);
    g_sync_objs.push_back({ea, kind});
    while (g_sync_objs.size() > 16) g_sync_objs.pop_front();
}
void dump_flag_stall(u32 f, u16 mask, u32 mode) {
    LOG_W("freeze: PPU waits on event flag %08x for 3 s (mask %04x mode %u, bits %04x)", f, mask, mode, ld16(f));
    u64 now = time_usec();
    {
        std::lock_guard lk(g_live_m);
        LOG_W("freeze: %zu live tasks, %zu tasks created", g_live.size(), g_tasks.size());
        for (auto& [tid, l] : g_live) {
            SPUThread& s = *l.spu;
            u32 pc0 = s.pc; u64 i0 = s.instructions;
            sleep_usec(20000);
            LOG_W("freeze: task %u elf=%08x arg=%016llx%016llx age %llu ms pc=%05x -> %05x instr %llu -> %llu halted=%d tag_mask=%x stall=%x res=%d/%08x mbox in=%d out=%d",
                  tid, l.t.elf, (unsigned long long)l.t.arg[0], (unsigned long long)l.t.arg[1], (unsigned long long)((now - l.start) / 1000),
                  pc0, s.pc, (unsigned long long)i0, (unsigned long long)s.instructions, (int)s.halted, s.tag_mask, s.stall_stat,
                  (int)s.has_reservation, s.res_addr, (int)s.in_mbox_valid, (int)s.out_mbox_valid);
            char fn[64];
            snprintf(fn, sizeof(fn), "freeze_task%u.bin", tid);
            if (FILE* o = fopen(fn, "wb")) { fwrite(s.ls, 1, 0x40000, o); fclose(o); }
        }
        for (u32 i = 0; i < 16; i++) {
            const DoneTask& e = g_done[(g_done_pos + i) % 16];
            if (e.elf) LOG_W("freeze: finished task %u elf=%08x arg=%016llx%016llx r3=%x instr=%llu, %llu ms ago", e.tid, e.elf,
                             (unsigned long long)e.arg0, (unsigned long long)e.arg1, e.r3, (unsigned long long)e.instr, (unsigned long long)((now - e.t) / 1000));
        }
    }
    std::lock_guard lk(g_sync_m);
    for (auto [ea, kind] : g_sync_objs) {
        std::string l;
        for (u32 o = 0; o < 0x40; o += 4) { char b[12]; snprintf(b, sizeof(b), " %08x", ld32(ea + o)); l += b; }
        LOG_W("freeze: %c %08x:%s", kind, ea, l.c_str());
    }
}

// A task's local store at its start: zeroed + its PT_LOAD segments (SPU ELF: entry at 0x18, program headers at 0x1C, count
// at 0x2C). Built once per ELF (they never change): rebuilding it for every run cost ~15 us of the ~25 us each task
// spent before its first instruction, and the race start runs ~900 TerrainCollider tasks back to back.
struct TaskImage {
    std::unique_ptr<u8[]> ls;
    // Local store lines a start always restores (load_task_image): the writable segments, and every line outside them that
    // was once found changed after a run (stack, buffers).
    std::atomic<u64> lines[32] = {};
    u64 heap[32] = {};   // lines between the last segment and the stack: the task's heap, left as it is
    std::atomic<u32> starts{0};
};
TaskImage& task_image(u32 elf) {
    static std::mutex m;
    static std::unordered_map<u32, TaskImage> images;   // (references stay valid)
    std::lock_guard lk(m);
    TaskImage& ti = images[elf];
    std::unique_ptr<u8[]>& img = ti.ls;
    if (!img) {
        img = std::make_unique<u8[]>(0x40000);
        memset(img.get(), 0, 0x40000);
        const u32 phoff = ld32(elf + 0x1C), phnum = ld16(elf + 0x2C);
        for (u32 i = 0; i < phnum; i++) {
            const u32 ph = elf + phoff + i * 32;
            if (ld32(ph) != 1) continue;
            const u32 off = ld32(ph + 4), vaddr = ld32(ph + 8), filesz = ld32(ph + 16);
            memcpy(img.get() + vaddr, gmem(elf + off), filesz);
            const u32 memsz = ld32(ph + 20);
            if ((ld32(ph + 24) & 2) && memsz)   // PF_W
                for (u32 l = vaddr >> 7; l <= (vaddr + memsz - 1) >> 7 && l < 2048; l++) ti.lines[l >> 6] |= 1ull << (l & 63);
        }
        u32 end = 0;
        for (u32 i = 0; i < phnum; i++) {
            const u32 ph = elf + phoff + i * 32;
            if (ld32(ph) == 1) end = std::max(end, ld32(ph + 8) + ld32(ph + 20));
        }
        for (u32 l = (end + 127) >> 7; l < 0x3F000 >> 7; l++) ti.heap[l >> 6] |= 1ull << (l & 63);
        // F1CE_STUCK_TEST=1 (debug): TerrainCollider gives up after 2 pops instead of 100000, so it reaches its STUCK message
        if (getenv("F1CE_STUCK_TEST") && elf == 0x10082500) { u32 w = __builtin_bswap32(0x42000151); memcpy(img.get() + 0xE288, &w, 4); }
    }
    return ti;
}

// Puts a pooled context's local store back to the ELF's image. Comparing all 2048 lines at every start read 512 KB (42-60
// us, ~900 times in the two frames of a race start). Now: always the lines of TaskImage::lines, and one eighth of the
// others in turn; a line found changed there joins the list. The heap (TaskImage::heap) keeps the last run's data: no segment
// covers it, so a console never clears it between tasks either. F1CE_TASK_LOAD=0: all lines every time; 2: all, counting
// what 1 would miss; 3: as 1, the heap too; 4: as 1, with the heap full of garbage (a task that reads it before writing shows).
bool restore_line(SPUThread& s, const u8* img, u32 l) {
    const u8 *a = s.ls + l * 128, *b = img + l * 128;
    u64 d = 0;
    for (u32 i = 0; i < 16; i++) { u64 x, y; memcpy(&x, a + i * 8, 8); memcpy(&y, b + i * 8, 8); d |= x ^ y; }
    if (!d) return false;
    s.write_ls(l * 128, b, 128);
    return true;
}
void load_task_image(SPUThread& s, u32 elf) {
    static const int mode = getenv("F1CE_TASK_LOAD") ? atoi(getenv("F1CE_TASK_LOAD")) : 1;
    TaskImage& ti = task_image(elf);
    const u8* img = ti.ls.get();
    const u32 turn = s.task_loads++, start = ti.starts.fetch_add(1, std::memory_order_relaxed);
    if (mode == 0) {
        for (u32 l = 0; l < 2048; l++)
            if (memcmp(s.ls + l * 128, img + l * 128, 128)) s.write_ls(l * 128, img + l * 128, 128);
        return;
    }
    if (mode == 4) {
        u8 junk[128];
        memset(junk, 0xFE, sizeof(junk));   // (as floats: -1.7e38)
        for (u32 l = 0; l < 2048; l++) if (ti.heap[l >> 6] >> (l & 63) & 1) s.write_ls(l * 128, junk, 128);
    }
    const bool all = turn == 0 || start < 100 || mode == 2;
    for (u32 w = 0; w < 32; w++) {
        const u64 skip = mode == 1 || mode == 4 ? ti.heap[w] : 0, known = ti.lines[w].load(std::memory_order_relaxed);
        for (u64 m = known; m; m &= m - 1) restore_line(s, img, w * 64 + __builtin_ctzll(m));
        if (!all && (w & 7) != (turn & 7)) continue;
        u64 found = 0;
        for (u64 m = ~(known | skip); m; m &= m - 1)
            if (restore_line(s, img, w * 64 + __builtin_ctzll(m)) && turn) found |= m & -m;
        if (!found) continue;
        ti.lines[w].fetch_or(found, std::memory_order_relaxed);
        if (start < 100) continue;
        static std::atomic<int> logged{0};
        if (logged++ < 40)
            LOG_I("SPURS task elf %08x: start %u found changed local store lines %016llx at %05x (now restored at every start)", elf, start,
                  (unsigned long long)found, w * 64 * 128);
    }
    if (mode == 2 && start % 5000 == 0) {
        u32 n = 0;
        std::string r;   // ranges
        for (u32 l = 0, from = 0; l <= 2048; l++) {
            const auto on = [&](u32 k) { return k < 2048 && (ti.lines[k >> 6].load() >> (k & 63) & 1); };
            n += on(l);
            if (on(l) && (!l || !on(l - 1))) from = l;
            if (l && !on(l) && on(l - 1)) { char b[24]; snprintf(b, sizeof(b), " %05x-%05x", from * 128, l * 128 - 1); r += b; }
        }
        LOG_I("task load check: elf %08x, %u starts, %u of 2048 lines restored every time:%s", elf, start, n, r.c_str());
    }
}

void run_task(u32 tid, Task t) {
    set_thread_name("spu task");
    static thread_local bool placed = false;
    if (!placed) { placed = true; place_thread(PLACE_WORKER); }
    auto spu = take_task_context(t.elf);
    {
        std::lock_guard lk(g_live_m);
        g_live[tid] = {spu.get(), t, time_usec()};
    }
    // TerrainCollider prints through send_event (data1 -> saved registers, r4 first = format string) when a queue pop
    // keeps failing, for instance while another task is preempted between PopBegin and PopEnd, more likely in heavy
    // scenes (Monaco grid). The routine waits for a second mailbox word from the PPU-side handler, which never came:
    // the task hung, main waited on its flag for ever (freeze with SPURS workloads 0-2 and 4 idle).
    spu->on_send_event = spurs_send_event;
    spu->event_needs_completion = true;
    spu->report_ie = true;
    spu->id = 8 + tid;
    spu->name = "task" + std::to_string(tid);
    const u32 entry = ld32(t.elf + 0x18);
    {
        const auto t0 = std::chrono::steady_clock::now();
        if (t.start_us) g_task_wake_usec.fetch_add(time_usec() - t.start_us, std::memory_order_relaxed);
        load_task_image(*spu, t.elf);
        g_task_load_ns.fetch_add((u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(),
                                 std::memory_order_relaxed);
    }
    u64 spurs = __builtin_bswap64(ld64(t.taskset + 0x60));
    memcpy(spu->ls + 0x1C0, &spurs, 8);
    spu->ls32(0x1CC, 0);
    spu->ls32(LS_TASK_TABLE, TASK_TABLE);
    spu->ls32(TASK_TABLE + 0xC4, SVC_TASK_EXIT);
    // entry registers: r3 = task argument (16 bytes), r4 = taskset argument
    for (int k = 0; k < 8; k++) {
        spu->gpr[3].b[15 - k] = (u8)(t.arg[0] >> (56 - 8 * k));
        spu->gpr[3].b[7 - k] = (u8)(t.arg[1] >> (56 - 8 * k));
    }
    spu->gpr[4].d[1] = ld64(t.taskset + 0x68);
    spu->set_pref(1, 0x3FFF0);
    spu->pc = entry;
    spu->kernel_limit = TASK_BASE;
    spu->on_kernel_call = [tid](SPUThread& s) {
        if (s.pc == SVC_TASK_EXIT) {
            static std::atomic<int> logged{0};
            if (logged++ < 30) LOG_I("SPURS task %u: exit (r3=%x) after %llu instructions", tid, s.pref(3), (unsigned long long)s.instructions);
            s.halted = true;
            return true;
        }
        fatal("SPURS task %u: branch to unknown kernel address %05x (r0=%05x)", tid, s.pc, s.pref(0));
    };
    spu->on_stop = [tid](SPUThread& s, u32 code) {
        LOG_W("SPURS task %u: stop 0x%x at %05x", tid, code, s.pc);
        return false;
    };
    // diagnostics (F1CE_TASK_DMA_LOG): each distinct (pc, command, 128-byte line) DMA of the tasks once
    // (F1CE_TASK_DMA_LOG=<elf hex> limits it to the tasks of that ELF)
    static const char* dma_env = getenv("F1CE_TASK_DMA_LOG");
    static const u32 dma_elf = dma_env ? (u32)strtoul(dma_env, nullptr, 16) : 0;
    if (dma_env && (dma_elf <= 1 || dma_elf == t.elf)) spu->on_dma = [tid](SPUThread& s, u32 cmd, u32 lsa, u32 ea, u32 size) {
        static std::mutex m;
        static std::set<u64> seen;
        u64 key = ((u64)s.pc << 40) ^ ((u64)(cmd & 0xFF) << 32) ^ (ea & ~127u);
        std::lock_guard lk(m);
        if (seen.size() < 2000 && seen.insert(key).second) {
            std::string words;   // small transfers (parameter blocks): their data too
            for (u32 o = 0; size <= 0x80 && o < size; o += 4) { char b[12]; snprintf(b, sizeof(b), " %08x", ld32(ea + o)); words += b; }
            LOG_I("task %u dma pc=%05x cmd=%02x lsa=%05x ea=%08x size=%x%s", tid, s.pc, cmd & 0xFF, lsa, ea, size, words.c_str());
        }
    };
    static std::atomic<int> logged{0};
    if (logged++ < 30)
        LOG_I("SPURS task %u: start elf=%08x entry=%05x arg=%016llx%016llx", tid, t.elf, entry, (unsigned long long)t.arg[0],
              (unsigned long long)t.arg[1]);
    const u64 task_t0 = time_usec();
    spu->run();
    const u64 task_us = time_usec() - task_t0;
    static std::atomic<int> long_logged{0};
    if (task_us > 20000 && long_logged++ < 50)   // (main often waits for a task's flag: a long one is a frame hitch)
        LOG_I("SPURS task %u: long run %.1f ms, %llu instructions (%llu interpreted), elf=%08x arg=%016llx%016llx", tid,
              task_us / 1e3, (unsigned long long)spu->instructions, (unsigned long long)spu->st_interp, t.elf,
              (unsigned long long)t.arg[0], (unsigned long long)t.arg[1]);
    g_task_runs.fetch_add(1, std::memory_order_relaxed);
    g_task_usec.fetch_add(task_us, std::memory_order_relaxed);
    g_task_interp.fetch_add(spu->st_interp, std::memory_order_relaxed);   // (SPURS report: untranslated code)
    spu->st_interp = 0;
    {
        std::lock_guard lk(g_live_m);
        g_live.erase(tid);
        g_done[g_done_pos++ % 16] = {tid, t.elf, spu->pref(3), t.arg[0], t.arg[1], spu->instructions, time_usec()};
    }
    std::lock_guard lk(g_task_pool_m);
    g_task_pool.emplace(t.elf, std::move(spu));
}

// Task threads are kept and reused: a new task wakes an idle one (creating a thread per task cost tens of microseconds
// each, ~500 times per second, on the path of main's waits for the tasks' flags). A thread is created only when none is
// idle, so a task that waits for another (queues between tasks) never holds the next one back.
std::mutex g_task_q_m;
std::condition_variable g_task_q_cv;
std::deque<std::pair<u32, Task>> g_task_q;
u32 g_task_idle = 0;
void task_thread() {
    raise_thread_priority();
    if (getenv("F1CE_HOST_PROFILE_TASKS")) profile_register_thread();   // (the host profiler samples the task threads only)
    for (;;) {
        std::pair<u32, Task> job;
        {
            std::unique_lock lk(g_task_q_m);
            g_task_idle++;
            g_task_q_cv.wait(lk, [] { return !g_task_q.empty(); });
            g_task_idle--;
            job = g_task_q.front();
            g_task_q.pop_front();
        }
        run_task(job.first, job.second);
    }
}
void start_task(u32 tid, const Task& t) {
    static const bool per_task = getenv("F1CE_TASK_THREADS") != nullptr;   // debug: a new thread per task, as before
    if (per_task) { std::thread(run_task, tid, t).detach(); return; }
    bool spawn;
    {
        std::lock_guard lk(g_task_q_m);
        spawn = g_task_idle <= g_task_q.size();   // every idle thread already has a task waiting for it
        g_task_q.push_back({tid, t});
    }
    if (spawn) std::thread(task_thread).detach();
    else g_task_q_cv.notify_one();
}
}  // namespace

// cellSpursCreateTask(taskset, u32* tid, elf, context, size, lsPattern*, argument*)
HLE_FUNC(cellSpursCreateTask) {
    std::lock_guard lk(g_spurs_mutex);
    Task t{(u32)ARG(0), (u32)ARG(2), (u32)ARG(3), (u32)ARG(5), {0, 0}};
    if (ARG(6)) { t.arg[0] = ld64((u32)ARG(6)); t.arg[1] = ld64((u32)ARG(6) + 8); }
    u32 tid = (u32)g_tasks.size();
    g_tasks.push_back(t);
    t.start_us = time_usec();
    st32((u32)ARG(1), tid);
    start_task(tid, t);
    RET(CELL_OK);
}

// event flags
// CellSpursEventFlag (128 bytes, layout as used by the task-side library in the game's task ELFs):
//   +0x00 u16 event bits, +0x04 u16 bits a PPU waiter wants, +0x06 its wait mode, +0x07 notification pending,
//   +0x0C SPU port for the PPU notification, +0x0E direction (0 SPU2SPU, 1 SPU2PPU, 2 PPU2SPU), +0x0F clear mode
//   (0 = auto-clear the bits a wait consumed), +0x30 bits pending for the waiter.
// The PPU side never registers itself as a waiter (+0x04 stays 0): an SPU then just ORs its bits into +0x00,
// which the PPU wait below polls under the reservation mutex.

// _cellSpursEventFlagInitialize(spurs, taskset, eventFlag*, clearMode, direction) (one of spurs/taskset is null)
HLE_FUNC(_cellSpursEventFlagInitialize) {
    u32 f = (u32)ARG(2);
    LOG_I("_cellSpursEventFlagInitialize(spurs=%08x, taskset=%08x, flag=%08x, clear=%u, direction=%u)", (u32)ARG(0),
          (u32)ARG(1), f, (u32)ARG(3), (u32)ARG(4));
    note_sync_obj(f, 'F');
    std::lock_guard lk(atomic_lock(f));
    memset(gmem(f), 0, 128);
    st8(f + 0x0E, (u8)ARG(4));
    st8(f + 0x0F, (u8)ARG(3));
    line_written(f);
    RET(CELL_OK);
}
HLE_FUNC(cellSpursEventFlagAttachLv2EventQueue) { RET(CELL_OK); }
HLE_FUNC(cellSpursEventFlagDetachLv2EventQueue) { RET(CELL_OK); }
HLE_FUNC(cellSpursEventFlagSet) {
    u32 f = (u32)ARG(0);
    std::lock_guard lk(atomic_lock(f));
    st16(f, ld16(f) | (u16)ARG(1));
    line_written(f);
    RET(CELL_OK);
}
HLE_FUNC(cellSpursEventFlagClear) {
    u32 f = (u32)ARG(0);
    std::lock_guard lk(atomic_lock(f));
    st16(f, ld16(f) & ~(u16)ARG(1));
    line_written(f);
    RET(CELL_OK);
}
// cellSpursEventFlagWait(eventFlag, u16* mask, mode)  mode: 0 = AND, 1 = OR; *mask receives the event bits
// waits of the PPU-side SPURS calls: the first call arms on the object's line (the loop checks once more), later ones block
// until the line is written (SPU or PPU atomics, HLE updates) or 1 ms passed; F1CE_SPIN_WAIT=1: the old 50 us spin
static void line_block(LineWait& lw, u32 ea) {
    static const bool old_spin = getenv("F1CE_SPIN_WAIT") != nullptr;
    if (old_spin) { sleep_usec(50); return; }
    if (!lw.armed) { line_wait_arm(lw, ea, ea); return; }
    line_wait_block(lw, 1);
}

static s32 flag_wait(u32 f, u32 mask_ptr, u32 mode, bool block) {
    u16 mask = ld16(mask_ptr);
    u64 wait_start = 0;
    LineWait lw;
    struct Rel { LineWait& w; ~Rel() { line_wait_release(w); } } rel{lw};
    bool dumped = false;
    for (u64 spins = 0;; spins++) {
        if (block && !dumped && spins >= 64) {
            if (!wait_start) wait_start = time_usec();
            else if (time_usec() - wait_start > 3000000) { dumped = true; dump_flag_stall(f, mask, mode); }
        }
        {
            std::lock_guard lk(atomic_lock(f));
            u16 ev = ld16(f);
            if (mode == 0 ? (ev & mask) == mask : (ev & mask) != 0) {
                st16(mask_ptr, ev);
                if (ld8(f + 0x0F) == 0) { st16(f, ev & ~mask); line_written(f); }   // CELL_SPURS_EVENT_FLAG_CLEAR_AUTO
                return CELL_OK;
            }
        }
        if (!block) return (s32)0x80410901;   // CELL_SPURS_TASK_ERROR_AGAIN
        if (spins < 64) std::this_thread::yield();
        else line_block(lw, f);
    }
}
HLE_FUNC(cellSpursEventFlagWait) {
    const u64 t0 = time_usec();
    const s32 r = flag_wait((u32)ARG(0), (u32)ARG(1), (u32)ARG(2), true);
    g_flag_wait_usec.fetch_add(time_usec() - t0, std::memory_order_relaxed);
    RET(r);
}
HLE_FUNC(cellSpursEventFlagTryWait) { RET(flag_wait((u32)ARG(0), (u32)ARG(1), (u32)ARG(2), false)); }
HLE_FUNC(cellSpursEventFlagGetClearMode) { st32((u32)ARG(1), ld8((u32)ARG(0) + 0x0F)); RET(CELL_OK); }
HLE_FUNC(cellSpursEventFlagGetDirection) { st32((u32)ARG(1), ld8((u32)ARG(0) + 0x0E)); RET(CELL_OK); }

// queues
// CellSpursQueue (128 bytes, layout as used by the task-side library in the game's task ELFs):
//   +0x00 pop counter, +0x04 push counter (both modulo 2 * depth; stored as ~value while an operation is in
//   progress), +0x08 element size, +0x0C depth, +0x10 u64 buffer EA, +0x1C direction (0 SPU2SPU, 1 SPU2PPU,
//   2 PPU2SPU), +0x20 flag byte. Items = (push - pop) mod 2*depth; an element lives at buffer + (counter % depth) * size.
// PPU-side operations update it under the reservation mutex, so SPU getllar/putllc loops see the changes.
namespace {
u32 qcount(u32 pop, u32 push, u32 depth) { return push >= pop ? push - pop : push + 2 * depth - pop; }

// push (pop_side = false) or pop (true) one element between the queue buffer and guest memory at `data`
s32 queue_op(u32 q, u32 data, bool blocking, bool pop_side) {
    {   // diagnostics: PPU-side operations per queue
        static std::mutex m;
        static std::map<u32, std::pair<u64, u64>> ops;
        static u64 total = 0;
        std::lock_guard lk(m);
        auto& o = ops[q];
        (pop_side ? o.second : o.first)++;
        if (++total % 20000 == 1) {
            std::string r;
            for (auto& [k, v] : ops) { char b[64]; snprintf(b, sizeof(b), " %08x:push%llu/pop%llu", k, (unsigned long long)v.first, (unsigned long long)v.second); r += b; }
            LOG_I("SPURS queues (PPU side):%s", r.c_str());
        }
    }
    LineWait lw;
    struct Rel { LineWait& w; ~Rel() { line_wait_release(w); } } rel{lw};
    for (u64 spins = 0;; spins++) {
        {
            std::lock_guard lk(atomic_lock(q));
            u32 pop = ld32(q), push = ld32(q + 4), size = ld32(q + 8), depth = ld32(q + 12);
            u64 buf = ld64(q + 16);
            if (!depth) return (s32)0x80410902;   // not initialised
            bool busy = (s32)pop < 0 || (s32)push < 0;
            u32 n = qcount(pop, push, depth);
            if (!busy && (pop_side ? n > 0 : n < depth)) {
                u32 c = pop_side ? pop : push;
                u32 elem = (u32)buf + (c % depth) * size;
                if (pop_side) memcpy(gmem(data), gmem(elem), size);
                else memcpy(gmem(elem), gmem(data), size);
                st32(q + (pop_side ? 0 : 4), (c + 1) % (2 * depth));
                line_written(q);
                return CELL_OK;
            }
        }
        if (!blocking) return (s32)0x80410901;   // CELL_SPURS_TASK_ERROR_AGAIN
        if (spins < 64) std::this_thread::yield();
        else line_block(lw, q);
    }
}
}  // namespace

// _cellSpursQueueInitialize(spurs, taskset, queue*, buffer, size, depth, direction) (one of spurs/taskset is null)
HLE_FUNC(_cellSpursQueueInitialize) {
    u32 q = (u32)ARG(2);
    LOG_I("_cellSpursQueueInitialize(spurs=%08x, taskset=%08x, queue=%08x, buffer=%08x, size=%u, depth=%u, direction=%u)",
          (u32)ARG(0), (u32)ARG(1), q, (u32)ARG(3), (u32)ARG(4), (u32)ARG(5), (u32)ARG(6));
    note_sync_obj(q, 'Q');
    std::lock_guard lk(atomic_lock(q));
    memset(gmem(q), 0, 128);
    st32(q + 8, (u32)ARG(4));
    st32(q + 12, (u32)ARG(5));
    st64(q + 16, (u32)ARG(3));
    st32(q + 0x1C, (u32)ARG(6));
    line_written(q);
    RET(CELL_OK);
}
HLE_FUNC(cellSpursQueueAttachLv2EventQueue) { RET(CELL_OK); }
HLE_FUNC(cellSpursQueueDetachLv2EventQueue) { RET(CELL_OK); }
HLE_FUNC(cellSpursQueueClear) {
    u32 q = (u32)ARG(0);
    std::lock_guard lk(atomic_lock(q));
    st32(q, 0);
    st32(q + 4, 0);
    line_written(q);
    RET(CELL_OK);
}
// cellSpursQueuePushBody(queue, buffer, isBlocking)
HLE_FUNC(cellSpursQueuePushBody) { RET(queue_op((u32)ARG(0), (u32)ARG(1), ARG(2) != 0, false)); }
// cellSpursQueuePopBody(queue, buffer, isBlocking)
HLE_FUNC(cellSpursQueuePopBody) { RET(queue_op((u32)ARG(0), (u32)ARG(1), ARG(2) != 0, true)); }
