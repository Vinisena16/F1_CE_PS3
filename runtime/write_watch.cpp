#include "write_watch.h"

#include <algorithm>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#include <cerrno>
#include <ctime>
#endif

namespace ww {
const int g_mode = getenv("F1CE_WRITE_WATCH") ? atoi(getenv("F1CE_WRITE_WATCH")) : 1;
std::atomic<u32> g_ver[1 << 20];
u32 g_budget = 0;
u64 g_clean = 0, g_wrong = 0;

namespace {
constexpr u32 PAGES = 1 << 20;
// Pages written again and again are not worth their faults: after 4 of them the page is refused until it was quiet for
// 20 s (loading a track writes nearly everything, which must not count for ever).
constexpr u32 FAULTS_MAX = 4, FAULTS_FORGET_S = 20;
u8 g_faults[PAGES];
u32 g_fault_s[PAGES];
std::atomic<u64> n_faults{0}, n_refused{0}, n_failed{0};
u64 n_armed = 0;
std::atomic<u32> n_watched{0};   // pages read-only now
u32 g_edges = 0;                 // borders between open and read-only pages: each splits a memory mapping on Linux
u32 g_edges_max = ~0u;

// A spin lock without anything that could allocate or wait on a lock of the C library: the fault handler takes it.
std::atomic<bool> g_held{false};
struct Hold {
    Hold() {
        while (g_held.exchange(true, std::memory_order_acquire))
            for (u32 n = 0; g_held.load(std::memory_order_relaxed); n++) {
                _mm_pause();
                if (n >= 256) { std::this_thread::yield(); n = 0; }
            }
    }
    ~Hold() { g_held.store(false, std::memory_order_release); }
};
struct Range { u32 a, e; };   // pages [a, e) a system call is writing
Range g_host[64];
u32 g_host_top = 0;           // slots in use lie below

u32 seconds() {
#ifdef _WIN32
    return (u32)(GetTickCount64() / 1000);
#else
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u32)t.tv_sec;
#endif
}
bool protect(u32 page, u32 n, bool ro) {
#ifdef _WIN32
    DWORD old;
    return VirtualProtect(g_base + ((u64)page << 12), (size_t)n << 12, ro ? PAGE_READONLY : PAGE_READWRITE, &old);
#else
    return !mprotect(g_base + ((u64)page << 12), (size_t)n << 12, ro ? PROT_READ : PROT_READ | PROT_WRITE);
#endif
}
bool watched(u32 p) { return p < PAGES && (g_ver[p].load(std::memory_order_relaxed) & 1); }
// open <-> watched: the version moves on, before the page opens and before it closes, so that no store ever lands under
// an odd version that stays
void flip_page(u32 p) {
    const u32 before = (p > 0 && watched(p - 1) != watched(p)) + (watched(p) != watched(p + 1));
    g_ver[p].fetch_add(1, std::memory_order_seq_cst);
    const u32 after = (p > 0 && watched(p - 1) != watched(p)) + (watched(p) != watched(p + 1));
    g_edges += after - before;
    if (watched(p)) n_watched.fetch_add(1, std::memory_order_relaxed);
    else n_watched.fetch_sub(1, std::memory_order_relaxed);
}
void open_run(u32 a, u32 e) {   // pages [a, e), all watched
    for (u32 p = a; p < e; p++) flip_page(p);
    if (protect(a, e - a, false)) return;
    // Linux without room for another mapping: the whole read-only run around it, which needs none
    n_failed.fetch_add(1, std::memory_order_relaxed);
    u32 b = a, f = e;
    while (b > 0 && watched(b - 1)) flip_page(--b);
    while (watched(f)) flip_page(f++);
    if (!protect(b, f - b, false)) fatal("write watch: cannot open guest pages %05x-%05x", b, f);
}
u32 edges_limit() {
#ifndef _WIN32
    if (FILE* f = fopen("/proc/sys/vm/max_map_count", "r")) {   // (65530 on many systems; the game itself needs few)
        long long n = 65530;
        if (fscanf(f, "%lld", &n) != 1) n = 65530;
        fclose(f);
        return (u32)std::clamp<long long>(n / 3, 0, 1 << 20);
    }
    return 20000;
#else
    return ~0u;
#endif
}
}  // namespace

bool on_fault(u32 ea) {
    const u32 p = ea >> 12;
    Hold h;
    const u32 v = g_ver[p].load(std::memory_order_relaxed);
    if (!v) return false;        // never watched: a real fault
    if (!(v & 1)) return true;   // another thread opened it meanwhile
    const u32 now = seconds();
    if (now - g_fault_s[p] >= FAULTS_FORGET_S) g_faults[p] = 0;
    if (g_faults[p] < 255) g_faults[p]++;
    g_fault_s[p] = now;
#ifndef _WIN32
    const int err = errno;
#endif
    open_run(p, p + 1);
#ifndef _WIN32
    errno = err;
#endif
    n_faults.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool arm(u32 ea, u32 n) {
    const u32 a = ea >> 12, e = ((ea + n - 1) >> 12) + 1;
    const u32 now = seconds();
    Hold h;
    bool ok = n && e > a && g_edges < g_edges_max;
    for (u32 i = 0; ok && i < g_host_top; i++) ok = !(g_host[i].a < e && a < g_host[i].e);
    for (u32 p = a; ok && p < e; p++) ok = g_faults[p] < FAULTS_MAX || now - g_fault_s[p] >= FAULTS_FORGET_S;
    if (!ok) { n_refused.fetch_add(1, std::memory_order_relaxed); return false; }
    for (u32 p = a; p < e;) {
        if (watched(p)) { p++; continue; }
        u32 q = p;
        while (q < e && !watched(q)) flip_page(q++);
        if (!protect(p, q - p, true)) {
            n_failed.fetch_add(1, std::memory_order_relaxed);
            open_run(p, q);   // (some of it may have changed)
            return false;
        }
        p = q;
    }
    n_armed++;
    return true;
}

static void open_locked(u32 a, u32 e) {
    for (u32 p = a; p < e;) {
        if (!watched(p)) { p++; continue; }
        u32 q = p;
        while (q < e && watched(q)) q++;
        open_run(p, q);
        p = q;
    }
}
void open(u32 ea, u32 n) {
    if (!n || !n_watched.load(std::memory_order_relaxed)) return;
    Hold h;
    open_locked(ea >> 12, ((ea + n - 1) >> 12) + 1);
}

HostWrite::HostWrite(u32 ea, u64 n) : slot(-1) {
    if (!g_mode || !n) return;
    const u32 a = ea >> 12, e = (u32)std::min<u64>(((u64)ea + n + 0xFFF) >> 12, PAGES);
    for (;;) {
        {
            Hold h;
            for (u32 i = 0; i < 64 && slot < 0; i++)
                if (i >= g_host_top || g_host[i].a == g_host[i].e) slot = (int)i;
            if (slot >= 0) {
                g_host[slot] = {a, e};
                g_host_top = std::max(g_host_top, (u32)slot + 1);
                open_locked(a, e);
                return;
            }
        }
        std::this_thread::yield();   // (64 system calls at once: not reached)
    }
}
HostWrite::~HostWrite() {
    if (slot < 0) return;
    Hold h;
    g_host[slot] = {0, 0};
    while (g_host_top && g_host[g_host_top - 1].a == g_host[g_host_top - 1].e) g_host_top--;
}

void Watch::wrong(u32 ea, u32 n) {
    if (g_wrong++ < 20) LOG_W("write watch check: %08x+%x changed without a fault", ea, n);
}

void frame() {
    if (!g_mode) return;
    static const u32 per_frame = getenv("F1CE_WRITE_WATCH_BUDGET") ? (u32)atoi(getenv("F1CE_WRITE_WATCH_BUDGET")) : 64;
    if (g_edges_max == ~0u) g_edges_max = edges_limit() - 1;
    g_budget = per_frame;
    static u32 frames = 0;
    static u64 last[4] = {};
    if (++frames % 300) return;
    const u64 v[4] = {n_armed, n_faults.load(), n_refused.load(), g_clean};
    LOG_I("write watch: %u pages watched in %u runs, +%llu regions armed, +%llu faults, +%llu refused, %.0f answers per frame%s, %llu calls failed",
          n_watched.load(), (g_edges + 1) / 2, (unsigned long long)(v[0] - last[0]), (unsigned long long)(v[1] - last[1]),
          (unsigned long long)(v[2] - last[2]), (v[3] - last[3]) / 300.0, g_mode == 2 ? (g_wrong ? ", CHECK FAILED" : ", check ok") : "",
          (unsigned long long)n_failed.load());
    if (g_mode == 2) LOG_I("write watch check: %llu answers, %llu wrong", (unsigned long long)g_clean, (unsigned long long)g_wrong);
    memcpy(last, v, sizeof(v));
}
}  // namespace ww
