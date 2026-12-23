// Which guest memory was written, told by the memory protection instead of by hashing (write_watch.cpp). The renderer
// watches vertex, index and texture memory that has not changed for a while: its pages become read-only, the first store
// to one faults, and the fault opens the page and moves its version on.
#pragma once
#include <atomic>

#include "kernel.h"

namespace rsx { u64 hash_range(const u8* p, u32 bytes, u32 step); }   // rsx_common.cpp

namespace ww {
extern const int g_mode;   // F1CE_WRITE_WATCH: 1 (default), 0 off, 2 = check: every "not written" compared with a full hash
extern std::atomic<u32> g_ver[1 << 20];   // per 4 KB guest page: odd = watched (read-only), even = open; only ever grows
extern u32 g_budget;                      // regions that may still be armed this frame (render thread)
extern u64 g_clean, g_wrong;              // (render thread)

bool on_fault(u32 ea);         // fault handler, a write inside guest memory: true = run the store again
bool arm(u32 ea, u32 n);       // the pages read-only; false: refused (written too often, a system call writes there...)
void open(u32 ea, u32 n);      // writable again, without a fault for each page
void frame();                  // render thread, every flip: the budget, the report

// A system call that writes guest memory does not fault on a read-only page, it fails. Hold this around it: the pages
// are open and stay open until it ends.
struct HostWrite {
    HostWrite(u32 ea, u64 n);
    ~HostWrite();
    HostWrite(const HostWrite&) = delete;
    int slot;
};

inline u64 sum(u32 ea, u32 n) {   // 0: a page is open; else a number that grows when any of them was opened in between
    u64 s = 0;
    for (u32 p = ea >> 12, e = (ea + n - 1) >> 12; p <= e; p++) {
        const u32 v = g_ver[p].load(std::memory_order_acquire);
        if (!(v & 1)) return 0;
        s += v;
    }
    return s;
}

// The state of one region, kept beside its hash. Use: written() -> hash in full; clean() -> nothing to do; else
// s = begin(...), hash the region, and when it did not change keep(s, ...).
struct Watch {
    u64 at = 0;      // sum() from before the last hash; 0: not watched
    u64 again = 0;   // refused: not before this frame
    u64 full = 0;    // check mode: the whole region's hash
    bool written(u32 ea, u32 n) const { return at && at != sum(ea, n); }
    bool clean(u32 ea, u32 n) {
        if (!at || at != sum(ea, n)) return false;
        g_clean++;
        if (g_mode == 2 && rsx::hash_range(gmem(ea), n, 8) != full && at == sum(ea, n)) wrong(ea, n);
        return true;
    }
    // quiet: frames since the region last changed. Whatever is stored after this shows in sum(), whatever was stored
    // before is in the hash the caller takes now.
    u64 begin(u32 ea, u32 n, u64 quiet, u64 frame) {
        if (!g_budget || quiet <= 120 || frame < again) return 0;
        g_budget--;
        if (!arm(ea, n)) { again = frame + 600; return 0; }
        return sum(ea, n);
    }
    void keep(u64 s, u32 ea, u32 n) {
        at = s;
        if (s && g_mode == 2) full = rsx::hash_range(gmem(ea), n, 8);
    }
    static void wrong(u32 ea, u32 n);
};
}  // namespace ww
