// Opt-in mid-race Save & Quit / Resume for Career mode (F1CE_CAREER_SUSPEND=1),
// plus sidecar persistence of host-side optional race states (DT penalties, 2006 team
// reliability draws, Career engine DNF marker, MFD pit tyre/fuel target, 2007+ tyre rule)
// across mid-race suspend/resume without altering the PS3 save file format.
//
// Native mechanics unlocked when F1CE_CAREER_SUSPEND=1:
//   1) sub_006032A4 (pause.save_game eligibility): natively returns false immediately when
//      mgr+5140 != 0 (Career flag). Temporarily clearing mgr+5140 while calling the native
//      predicate preserves all native race-state / non-terminal car checks.
//   2) sub_001EBF2C (in-game save resume dispatcher): case 5 (saved by sub_001EBCCC when
//      Career is active) natively discards the stream. Here we first restore career_mgr
//      from profile+0xC060 (0x6800 bytes) via sub_0025B41C so calendar/team/contract/stats
//      stay intact, set game mode 10 (mode_raceweekend_career), and dispatch to sub_0024777C.
//   3) sub_0024777C (suspend loader): natively accepts only modes 8 and 9. For mode 10 we
//      route to sub_002474F4(3, stream, 0), which calls sub_0060E974 -> sub_0060E21C
//      (which natively restores mgr+5140 and the Career player driver 0xA006D293).
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "hle_career_suspend.h"
#include "host.h"
#include "kernel.h"
#include "overlay.h"

namespace fs = std::filesystem;

// (weak: f1ce_online is translated from ONLINE.BIN without these EBOOT-only functions)
__attribute__((weak)) void sub_006032A4(PPUContext& __restrict c);
__attribute__((weak)) void sub_001EBF2C(PPUContext& __restrict c);
__attribute__((weak)) void sub_0024777C(PPUContext& __restrict c);
__attribute__((weak)) void sub_003EBB2C(PPUContext& __restrict c);
__attribute__((weak)) void sub_001E7EA8(PPUContext& __restrict c);
__attribute__((weak)) void sub_001EB6D4(PPUContext& __restrict c);
__attribute__((weak)) void sub_001FD0C8(PPUContext& __restrict c);
__attribute__((weak)) void sub_00019C5C(PPUContext& __restrict c);
__attribute__((weak)) void sub_0001AC10(PPUContext& __restrict c);
__attribute__((weak)) void sub_0001BAC8(PPUContext& __restrict c);
__attribute__((weak)) void sub_0056945C(PPUContext& __restrict c);
__attribute__((weak)) void sub_0056D804(PPUContext& __restrict c);
__attribute__((weak)) void sub_0056D8AC(PPUContext& __restrict c);
__attribute__((weak)) void sub_001E1760(PPUContext& __restrict c);
__attribute__((weak)) void sub_0025B41C(PPUContext& __restrict c);
__attribute__((weak)) void sub_0025B488(PPUContext& __restrict c);
__attribute__((weak)) void sub_002552AC(PPUContext& __restrict c);
__attribute__((weak)) void sub_00576C14(PPUContext& __restrict c);
__attribute__((weak)) void sub_001BFBE8(PPUContext& __restrict c);
__attribute__((weak)) void sub_000FAD18(PPUContext& __restrict c);
__attribute__((weak)) void sub_002474F4(PPUContext& __restrict c);
__attribute__((weak)) void sub_00249950(PPUContext& __restrict c);
__attribute__((weak)) void sub_00249CE4(PPUContext& __restrict c);
__attribute__((weak)) void sub_0024E514(PPUContext& __restrict c);
__attribute__((weak)) void sub_00248B78(PPUContext& __restrict c);
__attribute__((weak)) void sub_00249124(PPUContext& __restrict c);
__attribute__((weak)) void sub_00253BB0(PPUContext& __restrict c);
__attribute__((weak)) void sub_0028EB78(PPUContext& __restrict c);
__attribute__((weak)) void sub_0029064C(PPUContext& __restrict c);
__attribute__((weak)) void sub_00268840(PPUContext& __restrict c);
__attribute__((weak)) void sub_002AFC68(PPUContext& __restrict c);
__attribute__((weak)) void sub_00072BC0(PPUContext& __restrict c);
__attribute__((weak)) void sub_000759F0(PPUContext& __restrict c);

namespace {

bool g_resumed_career_active = false;
std::atomic<bool> g_saved_ingame_this_run{false};

bool career_suspend_enabled() {
    static const bool enabled = [] {
        if (g_online_image) return false;
        const char* e = getenv("F1CE_CAREER_SUSPEND");
        if (!e || !*e) return false;
        std::string s(e);
        for (char& ch : s) ch = (char)tolower((unsigned char)ch);
        return s == "1" || s == "true" || s == "on" || s == "yes" ||
               s == "autoexit" || s == "2";
    }();
    return enabled;
}

bool career_suspend_autoexit_enabled() {
    static const bool enabled = [] {
        if (g_online_image) return false;
        const char* e = getenv("F1CE_CAREER_SUSPEND");
        if (!e || !*e) return false;
        std::string s(e);
        for (char& ch : s) ch = (char)tolower((unsigned char)ch);
        const bool v = (s == "autoexit" || s == "2");
        if (v) LOG_I("career_suspend: auto-close after successful mid-race save enabled");
        return v;
    }();
    return enabled;
}

}  // namespace

void hle_career_suspend_on_save_ok() {
    if (!career_suspend_autoexit_enabled()) return;
    // only read: career_resume_loop_hook still has to see the save when the resumed race loop returns, or it commits
    // that race as finished while the game shuts down
    if (!g_saved_ingame_this_run.load()) return;
    LOG_I("career_suspend: mid-race auto save finished ok — requesting clean quit");
    host::request_quit();
}

namespace {

constexpr u32 kSidecarMagic = 0x46314353u; // "F1CS"
constexpr u32 kSidecarVersion = 4;
constexpr u32 kCareerBlobSize = 0x6800u;

struct SuspendSidecarFile {
    u32 magic = kSidecarMagic;
    u32 version = kSidecarVersion;
    u32 profile_id = 0;
    u32 game_mode = 0;
    SuspendPenaltySnapshot pen{};
    SuspendMfdSnapshot mfd{};
    u8 has_career_blob = 0;
    u8 pad[3] = {};
    u8 career_blob[kCareerBlobSize] = {};
    SuspendWeatherSnapshot weather{};
};
static_assert(offsetof(SuspendSidecarFile, career_blob) + kCareerBlobSize <= offsetof(SuspendSidecarFile, weather),
              "career_blob must stay before weather in SuspendSidecarFile");
static_assert(offsetof(SuspendSidecarFile, weather) < sizeof(SuspendSidecarFile),
              "weather must be at the tail of SuspendSidecarFile");

bool g_loaded_career_blob_valid = false;
u8 g_loaded_career_blob[kCareerBlobSize] = {};

fs::path sidecar_path() {
    if (!g_data_dir.empty()) return fs::path(g_data_dir) / "f1ce_suspend_host.bin";
    return fs::path("ps3_data") / "f1ce_suspend_host.bin";
}

bool capture_live_career_blob(PPUContext& c, u8* out_buf) {
    if (!sub_0001AC10 || !sub_0001BAC8 || !sub_0056D804 || !sub_0056D8AC || !sub_0025B488 || !sub_002552AC)
        return false;
    const u32 career_mgr_ea = (u32)(c.r[2] + (u64)(s64)-18400);
    if (!mem::readable(career_mgr_ea, 4)) return false;
    const u32 career_mgr = ld32(career_mgr_ea);
    if (!career_mgr || !mem::readable(career_mgr, 1) || ld8(career_mgr) == 0) return false;

    PPUContext sub = c;
    sub.r[3] = kCareerBlobSize;
    sub_0001AC10(sub);
    const u32 guest_buf = (u32)sub.r[3];
    if (!guest_buf) return false;

    sub = c;
    sub.r[3] = 0x40; // write stream object
    sub_0001AC10(sub);
    const u32 guest_stream = (u32)sub.r[3];
    if (!guest_stream) {
        sub = c; sub.r[3] = guest_buf; sub_0001BAC8(sub);
        return false;
    }

    // Zero guest_buf before serializing
    for (u32 i = 0; i < kCareerBlobSize; ++i) st8(guest_buf + i, 0);

    sub = c;
    sub.r[3] = guest_stream;
    sub.r[4] = guest_buf;
    sub.r[5] = kCareerBlobSize;
    sub_0056D804(sub);

    sub = c;
    sub.r[3] = career_mgr;
    sub.r[4] = guest_stream;
    sub_0025B488(sub);

    sub = c;
    sub.r[3] = guest_stream;
    sub_002552AC(sub);

    sub = c;
    sub.r[3] = guest_stream;
    sub_0056D8AC(sub);

    for (u32 i = 0; i < kCareerBlobSize; ++i) out_buf[i] = ld8(guest_buf + i);

    sub = c; sub.r[3] = guest_stream; sub_0001BAC8(sub);
    sub = c; sub.r[3] = guest_buf; sub_0001BAC8(sub);
    return true;
}

void save_host_sidecar(PPUContext& c, u32 profile_id, u32 game_mode) {
    SuspendSidecarFile data{};
    data.magic = kSidecarMagic;
    data.version = kSidecarVersion;
    data.profile_id = profile_id;
    data.game_mode = game_mode;
    hle_penalties_export_suspend(data.pen);
    hle_mfd_export_suspend(data.mfd);
    hle_weather_export_suspend(data.weather);
    if (game_mode == 10u) {
        data.has_career_blob = capture_live_career_blob(c, data.career_blob) ? 1 : 0;
    }

    std::error_code ec;
    const fs::path p = sidecar_path();
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) {
        LOG_W("career_suspend: failed to write host sidecar %s", p.string().c_str());
        return;
    }
    out.write(reinterpret_cast<const char*>(&data), sizeof(data));
    LOG_I("career_suspend: saved host optional state sidecar (profile_id=%08x mode=%u career_blob=%u dt=%u rel=%u tyre=%d fuel_laps=%d wing=%u)",
          profile_id, game_mode, (unsigned)data.has_career_blob, (unsigned)data.pen.dt_active,
          (unsigned)data.pen.has_rel_grid, data.mfd.next_tyre, data.mfd.next_fuel_laps,
          (unsigned)data.mfd.next_wing_repair);
}

void load_host_sidecar(u32 expected_profile_id, u32 expected_save_type) {
    g_loaded_career_blob_valid = false;
    const fs::path p = sidecar_path();
    std::ifstream in(p, std::ios::binary);
    if (!in) return;
    SuspendSidecarFile data{};
    in.read(reinterpret_cast<char*>(&data), sizeof(data));
    const std::streamsize got = in.gcount();
    const std::streamsize min_v3_size = (std::streamsize)offsetof(SuspendSidecarFile, weather);
    const std::streamsize hdr_size = (std::streamsize)offsetof(SuspendSidecarFile, pen);

    const bool magic_ok = (got >= hdr_size && data.magic == kSidecarMagic);
    const bool exact_current = (magic_ok && data.version == kSidecarVersion && got >= (std::streamsize)sizeof(data));
    const bool legacy_compatible = (magic_ok && (data.version == 3u || data.version == 4u) && got >= min_v3_size);

    if (!exact_current && !legacy_compatible) {
        LOG_W("career_suspend: ignoring invalid/old host sidecar (magic=%08x ver=%u expected_ver=%u got=%lld expected=%zu min_v3=%lld)",
              data.magic, data.version, kSidecarVersion, (long long)got, sizeof(data), (long long)min_v3_size);
        overlay::show_note("WARNING: Old mid-race save sidecar ignored (career fallback active)", 5000000);
        return;
    }
    if (expected_profile_id && data.profile_id != expected_profile_id) {
        LOG_I("career_suspend: host sidecar profile_id mismatch (%08x != %08x), skipping",
              data.profile_id, expected_profile_id);
        return;
    }
    hle_penalties_import_suspend(data.pen);
    hle_mfd_import_suspend(data.mfd);
    if (exact_current && data.weather.valid) {
        hle_weather_import_suspend(data.weather);
    } else if (!exact_current) {
        LOG_I("career_suspend: migrated legacy sidecar v%u (%lld/%zu bytes), preserving career_blob/pen/mfd (weather reset)",
              data.version, (long long)got, sizeof(data));
    }
    if (data.has_career_blob) {
        std::memcpy(g_loaded_career_blob, data.career_blob, kCareerBlobSize);
        g_loaded_career_blob_valid = true;
    }
    LOG_I("career_suspend: restored host optional state sidecar (profile_id=%08x type=%u mode=%u ver=%u career_blob=%u dt=%u rel=%u tyre=%d fuel_laps=%d wing=%u)",
          data.profile_id, expected_save_type, data.game_mode, data.version, (unsigned)data.has_career_blob,
          (unsigned)data.pen.dt_active, (unsigned)data.pen.has_rel_grid, data.mfd.next_tyre,
          data.mfd.next_fuel_laps, (unsigned)data.mfd.next_wing_repair);
}

void delete_host_sidecar() {
    std::error_code ec;
    const fs::path p = sidecar_path();
    if (fs::remove(p, ec)) {
        LOG_I("career_suspend: deleted host sidecar %s", p.string().c_str());
    }
}

void destroy_native_stream(PPUContext& c, u32 stream) {
    if (!stream || !mem::readable(stream, 4)) return;
    const u32 vt = ld32(stream);
    if (!vt || !mem::readable(vt + 24, 4)) return;
    const u32 opd = ld32(vt + 24);
    if (!opd || !mem::readable(opd, 8)) return;
    const u32 fn = ld32(opd);
    const u32 toc = ld32(opd + 4);
    PPUContext d = c;
    d.r[3] = stream;
    d.r[2] = toc;
    call_indirect(d, fn);
}

} // namespace

// Hook 0x6032A4: allow pause.save_game in Career race when F1CE_CAREER_SUSPEND=1.
bool career_save_enabled_hook(PPUContext& c) {
    static thread_local bool inside = false;
    if (inside || !career_suspend_enabled() || !sub_006032A4) return false;
    const u32 mgr = (u32)c.r[3];
    if (!mgr || !mem::readable(mgr + 5140, 4)) return false;
    const u32 career_flag = ld32(mgr + 5140);
    if (career_flag == 0) return false;

    inside = true;
    st32(mgr + 5140, 0);
    sub_006032A4(c);
    st32(mgr + 5140, career_flag);
    inside = false;
    return true;
}

// Hook 0x3EBB2C: snapshot host-side optional states when SaveInGame runs.
bool ingame_save_host_hook(PPUContext& c) {
    static thread_local bool inside = false;
    if (inside || !career_suspend_enabled() || !sub_003EBB2C) return false;
    const u32 mode_ctx = (u32)c.r[4];
    const u32 game_mode = (mode_ctx && mem::readable(mode_ctx, 4)) ? ld32(mode_ctx) : 0;

    inside = true;
    sub_003EBB2C(c);
    inside = false;

    u32 profile_id = 0;
    if (sub_001EB6D4) {
        PPUContext p = c;
        sub_001EB6D4(p);
        const u32 profile = (u32)p.r[3];
        if (profile && mem::readable(profile + 24, 8)) {
            profile_id = (u32)ld64(profile + 24);
        }
    }
    save_host_sidecar(c, profile_id, game_mode);
    g_saved_ingame_this_run = true;
    return true;
}

// Hook 0x1E7EA8: delete host-side sidecar when an in-game save is discarded.
bool ingame_delete_host_hook(PPUContext& c) {
    static thread_local bool inside = false;
    if (inside || !career_suspend_enabled() || !sub_001E7EA8) return false;
    inside = true;
    sub_001E7EA8(c);
    inside = false;
    delete_host_sidecar();
    return true;
}

// Hook 0x24777C: allow suspend loader to route mode 10 (mode_raceweekend_career) to type 3 restore.
bool career_resume_loader_hook(PPUContext& c) {
    if (!career_suspend_enabled()) return false;
    const u32 mode = (u32)c.r[3];
    if (mode != 10u) return false;
    if (!sub_00576C14 || !sub_001BFBE8 || !sub_000FAD18 || !sub_002474F4) return false;

    const u32 stream = (u32)c.r[4];
    LOG_I("career_suspend: routing native resume mode 10 to sub_002474F4(type=3, stream=%08x)", stream);

    PPUContext sub = c;
    sub_00576C14(sub);
    sub.r[3] = 0;
    sub_001BFBE8(sub);
    sub_000FAD18(sub);
    sub.r[3] = 3; // type 3 = restore with season_obj (*(r2-12892)); sub_0060E21C restores mgr+5140=1 & Career driver
    sub.r[4] = stream;
    sub.r[5] = 0;
    sub_002474F4(sub);
    c.r[3] = sub.r[3];
    return true;
}

// Hook 0x1EBF2C: restore host sidecar for mid-race resumes (types 3/4/5) and handle case 5 (in-game Career).
bool career_resume_dispatch_hook(PPUContext& c) {
    static thread_local bool inside = false;
    if (inside || !career_suspend_enabled() || !sub_001EBF2C) return false;

    const u32 type_ptr_ea = (u32)(c.r[2] + (u64)(s64)-18452);
    if (!mem::readable(type_ptr_ea, 4)) return false;
    const u32 type_ptr = ld32(type_ptr_ea);
    if (!type_ptr || !mem::readable(type_ptr, 4)) return false;
    const u32 save_type = ld32(type_ptr);

    // Restore host optional state sidecar for RaceWeekend (3), Season (4), and Career (5) mid-race resumes.
    if (save_type == 3u || save_type == 4u || save_type == 5u) {
        u32 profile_id = 0;
        const u32 profile = (u32)c.r[3];
        if (profile && mem::readable(profile + 24, 8)) {
            profile_id = (u32)ld64(profile + 24);
        }
        load_host_sidecar(profile_id, save_type);
    }

    if (save_type == 3u || save_type == 4u) {
        // Let native sub_001EBF2C load the GP/Season suspend stream, then immediately apply
        // and clear any pending suspended weather so it can never leak into a later new race.
        inside = true;
        sub_001EBF2C(c);
        inside = false;
        hle_weather_apply_pending_resume();
        return true;
    }

    if (save_type != 5u) {
        return false; // let native sub_001EBF2C handle cases 0..2, 6..7
    }

    // Case 5: In-game Career resume!
    const u32 stream_ptr_ea = (u32)(c.r[2] + (u64)(s64)-18456);
    const u32 career_mgr_ea = (u32)(c.r[2] + (u64)(s64)-18400);
    const u32 mode_shadow_ea = (u32)(c.r[2] + (u64)(s64)-18388);
    if (!mem::readable(stream_ptr_ea, 4) || !mem::readable(career_mgr_ea, 4) || !mem::readable(mode_shadow_ea, 4)) {
        return false;
    }

    const u32 stream_ptr = ld32(stream_ptr_ea);
    const u32 in_game_stream = (stream_ptr && mem::readable(stream_ptr, 4)) ? ld32(stream_ptr) : 0;
    const u32 career_mgr = ld32(career_mgr_ea);
    const u32 mode_shadow = ld32(mode_shadow_ea);
    const u32 profile = (u32)c.r[3];

    if (!in_game_stream || !career_mgr || !profile || !sub_001FD0C8 || !sub_0024777C) {
        LOG_W("career_suspend: missing stream/career_mgr/profile on case 5 resume, falling back");
        return false;
    }

    // 1) Restore Career progression (including the active GP event queued by Advance Time!).
    //    Prefer the live mid-race Career blob from our sidecar; fall back to profile+0xC060.
    const u32 career_valid_ea = profile + 0x10000u - 16334u; // +0xC032
    const u32 career_blob_ea  = profile + 0x10000u - 16288u; // +0xC060, size 0x6800
    if (mem::readable(career_mgr, 1) && ld8(career_mgr) == 0 &&
        sub_00019C5C && sub_0056945C && sub_001E1760 && sub_0025B41C) {
        u32 src_blob_ea = 0;
        u32 temp_guest_buf = 0;
        if (g_loaded_career_blob_valid && sub_0001AC10 && sub_0001BAC8) {
            PPUContext al = c;
            al.r[3] = kCareerBlobSize;
            sub_0001AC10(al);
            temp_guest_buf = (u32)al.r[3];
            if (temp_guest_buf) {
                for (u32 i = 0; i < kCareerBlobSize; ++i) st8(temp_guest_buf + i, g_loaded_career_blob[i]);
                src_blob_ea = temp_guest_buf;
                LOG_I("career_suspend: deserializing LIVE mid-race Career progression from sidecar before mode 10 race resume");
            }
        }
        if (!src_blob_ea && mem::readable(career_valid_ea, 1) && ld8(career_valid_ea) == 1) {
            src_blob_ea = career_blob_ea;
            LOG_I("career_suspend: deserializing Career progression from profile+0xC060 (fallback) before mode 10 race resume");
        }
        if (src_blob_ea) {
            PPUContext sub = c;
            sub.r[3] = 0x24;
            sub_00019C5C(sub);
            const u32 career_stream = (u32)sub.r[3];
            if (career_stream) {
                sub = c;
                sub.r[3] = career_stream;
                sub.r[4] = src_blob_ea;
                sub.r[5] = kCareerBlobSize;
                sub.r[6] = 0;
                sub_0056945C(sub);

                sub = c;
                sub_001FD0C8(sub);
                sub.r[4] = 1;
                sub_001E1760(sub);

                sub = c;
                sub.r[3] = career_mgr;
                sub.r[4] = career_stream;
                sub_0025B41C(sub);

                destroy_native_stream(c, career_stream);
            }
        }
        if (temp_guest_buf) {
            PPUContext fr = c;
            fr.r[3] = temp_guest_buf;
            sub_0001BAC8(fr);
        }
        g_loaded_career_blob_valid = false;
    } else {
        LOG_I("career_suspend: Career manager already active (flag=%u)",
              mem::readable(career_mgr, 1) ? (unsigned)ld8(career_mgr) : 0u);
    }

    // 2) Set active game mode = 10 (mode_raceweekend_career), mirroring case 4 (mode 9) in sub_001EBF2C.
    {
        PPUContext sub = c;
        sub_001FD0C8(sub);
        const u32 ctx = (u32)sub.r[3];
        if (ctx && mem::readable(ctx, 4)) st32(ctx, 10u);
        if (mode_shadow && mem::readable(mode_shadow, 4)) st32(mode_shadow, 10u);
    }

    // 2b) Pre-queue the 4 native GP post-race handlers (sub_002AFC68) BEFORE resuming the race.
    //     Each handler's constructor (sub_002BD62C -> sub_0057AD40) subscribes to the 0x26C and
    //     0x430 race-result packets published on chequered flag / retirement. Because the queue
    //     (*(TOC-12696)) is in-memory only and not stored in Career's 0x6800 blob, restarting the
    //     game leaves it empty; queuing *after* the race finishes leaves the handlers with 0 results.
    {
        const u32 post_queue_ea = (u32)(c.r[2] + (u64)(s64)-12696);
        if (sub_002AFC68 && mem::readable(post_queue_ea, 4)) {
            const u32 post_queue = ld32(post_queue_ea);
            const u32 q_before = (post_queue && mem::readable(post_queue + 8, 4)) ? ld32(post_queue + 8) : 0;
            if (q_before == 0) {
                PPUContext rq = c;
                sub_002AFC68(rq);
                const u32 q_after = (post_queue && mem::readable(post_queue + 8, 4)) ? ld32(post_queue + 8) : 0;
                LOG_I("career_suspend: pre-queued GP post-race handlers before race resume (%u -> %u)",
                      q_before, q_after);
            }
        }
    }

    // 3) Dispatch to sub_0024777C(10, in_game_stream) -> career_resume_loader_hook -> sub_002474F4(3, stream, 0).
    LOG_I("career_suspend: resuming suspended Career race (mode=10, stream=%08x)", in_game_stream);
    {
        PPUContext sub = c;
        sub.r[3] = 10u;
        sub.r[4] = in_game_stream;
        sub_0024777C(sub);
    }

    // 3b) sub_0060E974 (0x60EC4C) zeroes RaceWeekend+5136 on mid-race resume because stock PS3
    //     only allowed mid-race suspend in standalone GP (no season object). Restore +5136=1
    //     (and +5140=1) whenever season_obj (+5156) is valid so sub_00606538 commits all 22
    //     car results, fastest lap, and finish status to Career on chequered flag.
    hle_weather_apply_pending_resume();
    if (mem::readable(0x100DE2A0, 4)) {
        const u32 mgr = ld32(0x100DE2A0);
        if (mgr && mem::readable(mgr + 5136, 24)) {
            const u32 season_obj = ld32(mgr + 5156);
            const u32 prev_5136  = ld32(mgr + 5136);
            const u32 prev_5140  = ld32(mgr + 5140);
            if (season_obj != 0) {
                st32(mgr + 5136, 1u);
                if (prev_5140 == 0) st32(mgr + 5140, 1u);
                LOG_I("career_suspend: restored RaceWeekend season link (mgr=%08x season=%08x +5136:%u->1 +5140:%u->1)",
                      mgr, season_obj, prev_5136, prev_5140);
            }
        }
    }

    // 4) Clean up in_game_stream and reset loader state, mirroring L_1EC02C in sub_001EBF2C.
    destroy_native_stream(c, in_game_stream);
    st32(stream_ptr, 0);
    st32(type_ptr, 8u);
    g_resumed_career_active = true;
    c.r[3] = 0; // return 0, matching cases 3 and 4 (mid-race resume)
    return true;
}

// Hook 0x24D870: when a resumed Career race ends (not via another Save & Quit), run the
// native Career post-race progression (from sub_00249CE4 0x249F10..0x249F3C) and enter
// the Career calendar loop (sub_00249CE4) instead of dropping back to the Main Menu.
bool career_resume_loop_hook(PPUContext& c) {
    static thread_local bool inside = false;
    if (inside || !career_suspend_enabled() || !sub_00249950) return false;

    g_resumed_career_active = false;
    g_saved_ingame_this_run = false;

    inside = true;
    const u64 saved_lr = c.lr;
    const u64 saved_r2 = c.r[2];
    sub_00249950(c);
    c.lr = saved_lr;
    c.r[2] = saved_r2;
    inside = false;

    if (g_resumed_career_active) {
        const bool saved_again = g_saved_ingame_this_run.exchange(false);
        g_resumed_career_active = false;

        if (!saved_again) {
            LOG_I("career_suspend: resumed Career race finished — committing Career results and entering Career calendar");
            PPUContext post = c;
            if (sub_00248B78) sub_00248B78(post);
            if (sub_00249124) sub_00249124(post);
            const u32 arg_253bb0_ea = (u32)(c.r[2] + (u64)(s64)-12700);
            if (sub_00253BB0 && mem::readable(arg_253bb0_ea, 4)) {
                post.r[3] = ld32(arg_253bb0_ea);
                sub_00253BB0(post);
            }
            if (sub_0028EB78) sub_0028EB78(post);
            if (sub_0029064C) sub_0029064C(post);
            const u32 arg_268840_ea = (u32)(c.r[2] + (u64)(s64)-12696);
            if (sub_00268840 && mem::readable(arg_268840_ea, 4)) {
                const u32 post_queue = ld32(arg_268840_ea);
                const u32 q_before = (post_queue && mem::readable(post_queue + 8, 4)) ? ld32(post_queue + 8) : 0;
                // The post-race callback queue (*(TOC-12696)) is in-memory only and NOT serialized
                // inside Career's 0x6800 blob (stock PS3 never saved mid-race). If the player closed
                // the game and restarted before resuming, this queue is empty and sub_00268840 would
                // skip all GP post-race commits (race count, finish count, standings, team emails).
                // Re-queue the 4 native GP post-race handlers via sub_002AFC68 when empty.
                if (q_before == 0 && sub_002AFC68) {
                    PPUContext rq = c;
                    sub_002AFC68(rq);
                    const u32 q_after = (post_queue && mem::readable(post_queue + 8, 4)) ? ld32(post_queue + 8) : 0;
                    LOG_I("career_suspend: post_race_queue was empty after restart — re-queued GP post-race handlers (%u -> %u)",
                          q_before, q_after);
                } else {
                    LOG_I("career_suspend: draining %u native post_race_queue handler(s)", q_before);
                }
                post.r[3] = post_queue;
                sub_00268840(post);
            }
            // Register all 12 Career Lua libraries (inbox, calendar, contract, stats, etc.)
            // just as sub_0024E3D4 (0x24E3EC..0x24E480) does before entering Career Frontend.
            if (sub_00072BC0 && sub_000759F0) {
                PPUContext reg = c;
                sub_00072BC0(reg);
                for (int off = -12652; off <= -12608; off += 4) {
                    const u32 ea = (u32)(c.r[2] + (u64)(s64)off);
                    if (mem::readable(ea, 4)) {
                        reg.r[3] = ld32(ea);
                        sub_000759F0(reg);
                    }
                }
            }
            if (sub_00249CE4) {
                PPUContext cal = c;
                sub_00249CE4(cal);
            }
            // Run native Career exit teardown (unregisters the 12 Career Lua libraries and clears
            // in-memory inbox/news/career subsystems) so re-entering Career without restarting
            // never appends loaded emails/news onto stale in-memory lists.
            if (sub_0024E514) {
                PPUContext td = c;
                sub_0024E514(td);
            }
            // Only remove the host sidecar if the player actually saved Career progress
            // (clearing profile+27550), so closing without saving still allows a clean retry.
            if (sub_001EB6D4) {
                PPUContext p = c;
                sub_001EB6D4(p);
                const u32 prof = (u32)p.r[3];
                if (prof && mem::readable(prof + 27550, 1) && ld8(prof + 27550) == 0) {
                    delete_host_sidecar();
                }
            }
        } else {
            LOG_I("career_suspend: resumed Career race saved again — returning to Main Menu without advancing Career");
            if (career_suspend_autoexit_enabled()) {
                LOG_I("career_suspend: auto-close requested after mid-race save");
                host::request_quit();
            }
        }
    } else if (g_saved_ingame_this_run) {
        g_saved_ingame_this_run = false;
        if (career_suspend_autoexit_enabled()) {
            LOG_I("career_suspend: first mid-race save completed — requesting clean quit");
            host::request_quit();
        }
    }

    c.r[3] = 0;
    return true;
}

// Hook 0x24DBBC: Lua's post-run_game_mode cleanup calls sub_00248B78 unconditionally.
// After a resumed Career race already ran sub_00248B78 and entered/exited sub_00249CE4,
// the active game manager (*0x100DE2A0) is already NULL; skip the redundant second call.
bool career_resume_cleanup_hook(PPUContext& c) {
    if (!career_suspend_enabled()) return false;
    if (!mem::readable(0x100DE2A0, 4) || ld32(0x100DE2A0) == 0) {
        c.r[3] = 0;
        return true;
    }
    return false;
}
