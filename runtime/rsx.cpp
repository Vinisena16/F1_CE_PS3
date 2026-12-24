// Picks the renderer: Vulkan, or OpenGL with F1CE_RENDERER=opengl and, when nothing is chosen, on a GPU that cannot run
// the Vulkan one. Decided once at start-up, like the window type.
#include "rsx.h"
#include "kernel.h"

#include <cstdlib>
#include <deque>
#include <cstring>

std::atomic<bool> g_rsx_starting{false};

namespace rsx {
bool g_plain_on = false;
bool g_plain[0x800];
void (*g_upload_words)(u32, const u32*, u32, bool) = nullptr;
FrontProf g_fe;

ZpassMode zpass_mode() {
    static const ZpassMode m = [] {
        const char* e = getenv("F1CE_ZPASS_PRECISE");
        if (e && !strcmp(e, "flip")) return ZpassMode::flip;
        if (e && !strcmp(e, "0")) return ZpassMode::late;
        return ZpassMode::lazy;
    }();
    return m;
}
std::atomic<u64> g_frames_done{0};
std::atomic<u64> g_report_oldest{~0ull};
std::atomic<u64> g_report_want{0};
std::atomic<u64> g_gpu_wait_us{0}, g_swap_wait_us{0};
struct PendingReport { u64 frame; u32 ea; };
static std::deque<PendingReport> s_report_frames;   // the pending reports, oldest first (RSX thread only)
static u64 s_reports_issued = 0, s_reports_written = 0;
struct ReportCopy { u64 after; u32 sea, dea, len, lines; s32 pitch_in, pitch_out; };
static std::deque<ReportCopy> s_report_copies;   // deferred copies, in order: each runs once `after` reports are written
void report_issued(u32 ea) {
    const u64 f = g_frames_done.load(std::memory_order_relaxed);
    if (s_report_frames.empty()) g_report_oldest.store(f, std::memory_order_release);
    s_report_frames.push_back({f, ea});
    s_reports_issued++;
}
void report_written(bool publish) {
    if (s_report_frames.empty()) return;
    s_report_frames.pop_front();
    s_reports_written++;
    while (!s_report_copies.empty() && s_report_copies.front().after <= s_reports_written) {
        const ReportCopy& c = s_report_copies.front();
        for (u32 l = 0; l < c.lines; l++) memmove(gmem(c.dea + l * c.pitch_out), gmem(c.sea + l * c.pitch_in), c.len);
        s_report_copies.pop_front();
    }
    if (publish) report_publish();
}
void report_publish() {
    // (after the copies: the PPU reads their results once it sees this. seq_cst: the store must not pass the load of
    // g_report_want, or a PPU just starting to wait sleeps on to its 1 ms timeout)
    g_report_oldest.store(s_report_frames.empty() ? ~0ull : s_report_frames.front().frame, std::memory_order_seq_cst);
    if (g_report_want.load(std::memory_order_seq_cst)) ppu_wake();
}
bool defer_report_copy(u32 sea, u32 dea, u32 len, u32 lines, s32 pitch_in, s32 pitch_out) {
    const u32 end = sea + (lines ? lines - 1 : 0) * pitch_in + len;
    bool waits = !s_report_copies.empty();   // (after an earlier deferred copy, to keep their order)
    for (const PendingReport& r : s_report_frames)
        if (r.ea + 16 > sea && r.ea < end) { waits = true; break; }
    if (!waits) return false;
    s_report_copies.push_back({s_reports_issued, sea, dea, len, lines, pitch_in, pitch_out});
    return true;
}

namespace gl { void init(); void method(u32, u32); void flip(u32, u32, u32, u32); bool report(u32, u32); std::string mem_report(); void zpass_service(); }
#ifdef F1CE_VULKAN
namespace vk { void init(); void method(u32, u32); void flip(u32, u32, u32, u32); bool report(u32, u32); std::string mem_report(); void zpass_service(); bool usable(std::string& why); }

bool use_vulkan() {
    static const bool v = [] {
        const char* e = getenv("F1CE_RENDERER");
        if (e && (!strcmp(e, "opengl") || !strcmp(e, "gl"))) return false;
        if (e && (!strcmp(e, "vulkan") || !strcmp(e, "vk"))) return true;   // (asked for: an error says what is wrong)
        std::string why;
        if (vk::usable(why)) return true;
        LOG_W("rsx: Vulkan cannot be used (%s): OpenGL instead", why.c_str());
        return false;
    }();
    return v;
}

void init() { if (use_vulkan()) vk::init(); else gl::init(); }
void method(u32 m, u32 arg) { if (use_vulkan()) vk::method(m, arg); else gl::method(m, arg); }
void flip(u32 ea, u32 pitch, u32 w, u32 h) { if (use_vulkan()) vk::flip(ea, pitch, w, h); else gl::flip(ea, pitch, w, h); }
bool report(u32 type, u32 ea) { return use_vulkan() ? vk::report(type, ea) : gl::report(type, ea); }
std::string mem_report() { return use_vulkan() ? vk::mem_report() : gl::mem_report(); }
void zpass_service() { if (use_vulkan()) vk::zpass_service(); else gl::zpass_service(); }
#else
bool use_vulkan() {
    static const bool asked = [] {
        const char* e = getenv("F1CE_RENDERER");
        return e && (!strcmp(e, "vulkan") || !strcmp(e, "vk"));
    }();
    if (asked) { static bool once = (LOG_W("F1CE_RENDERER=vulkan: built without F1CE_VULKAN, using OpenGL"), true); (void)once; }
    return false;
}

void init() { use_vulkan(); gl::init(); }
void method(u32 m, u32 arg) { gl::method(m, arg); }
void flip(u32 ea, u32 pitch, u32 w, u32 h) { gl::flip(ea, pitch, w, h); }
bool report(u32 type, u32 ea) { return gl::report(type, ea); }
std::string mem_report() { return gl::mem_report(); }
void zpass_service() { gl::zpass_service(); }
#endif
}  // namespace rsx
