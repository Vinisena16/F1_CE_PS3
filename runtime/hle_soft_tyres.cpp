// Opt-in visual differentiation for Dry Soft tyres (F1CE_SOFT_TYRE_VISUALS).
//
// In the stock game, Dry Hard and Dry Soft tyres share the exact same tread and sidewall textures
// (Default_TyreTred_Dry_Blur0_{CA,N,S}.gtf and Default_SideWall_{BS,M}_Blur0..3.gtf).
// Each car's WheelTexMgr (at CarVisual + 0x32E0) holds:
//   +0x00..+0x0F : sidewall Texture*[4] (Blur0..3)
//   +0x1C..+0x3F : tred CA Texture*[3][3] (Dry/Inter/Wet)
//   +0x40..+0x63 : tred S  Texture*[3][3]
//   +0x64..+0x87 : tred N  Texture*[3][3]
//   +0x8C..+0x9B : per-wheel active tred CA Texture*[4]
//   +0x9C..+0xAB : per-wheel active tred S  Texture*[4]
//   +0xAC..+0xBB : per-wheel active tred N  Texture*[4]
//   +0xBC..+0xCB : per-wheel active sidewall Texture*[4]
//   +0xDC (220)  : CarInfo* (entities.bin record; +0x00 string pool base, +0x124 tred offset, +0x128 sidewall offset)
//
// When F1CE_SOFT_TYRE_VISUALS is enabled (2007, 2009, or pack):
//  - mods.cpp injects synthesized Soft GTFs (2007: white painted inner groove on DrySoft CA;
//    2009: green sidewall ring on SideWall_{BS,M}_Soft_Blur0..3) or uses custom Soft GTFs from the active pack.
//  - wheel_tex_load_hook (0x2E639C) loads any available Soft Texture* handles via the game's own loader
//    and stores them in a host-side map keyed by WheelTexMgr address (zero change to guest struct layouts).
//  - wheel_tex_destroy_hook (0x2E3ED4) releases those Soft Texture* handles with the exact refcount/dtor sequence.
//  - wheel_tex_update_hook (0x3082DC) swaps the per-wheel active pointers at +0x8C..+0xCB whenever a car is
//    running Dry Soft (tyreType == 0 && phys+2489 == 0 && phys+2490 == 1), preserving exact blur levels (0..3),
//    pit-stop compound switches, and Wet/Inter/classic-car textures untouched.
#include <array>
#include <bit>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "kernel.h"
#include "mods.h"

__attribute__((weak)) void sub_002E639C(PPUContext& __restrict c);
__attribute__((weak)) void sub_002E3ED4(PPUContext& __restrict c);
__attribute__((weak)) void sub_003082DC(PPUContext& __restrict c);
__attribute__((weak)) void sub_0041C46C(PPUContext& __restrict c);
__attribute__((weak)) void sub_00418394(PPUContext& __restrict c);
__attribute__((weak)) void sub_004F61E4(PPUContext& __restrict c);
bool is_f1tv_mode();

namespace {

struct SoftWheelTextures {
    u32 tred_ca = 0;
    u32 tred_s = 0;
    u32 tred_n = 0;
    std::array<u32, 4> sidewall{0, 0, 0, 0};

    bool any() const {
        return tred_ca || tred_s || tred_n || sidewall[0] || sidewall[1] || sidewall[2] || sidewall[3];
    }
};

std::mutex g_mu;
std::unordered_map<u32, SoftWheelTextures> g_soft_wheels;

struct SavedRegs {
    u64 r[13];
    u64 lr;
    u64 ctr;
    u32 cur_fn;
};

SavedRegs save_regs(const PPUContext& c) {
    SavedRegs s{};
    for (int i = 0; i < 13; ++i) s.r[i] = c.r[i];
    s.lr = c.lr;
    s.ctr = c.ctr;
    s.cur_fn = c.cur_fn;
    return s;
}

void restore_regs(PPUContext& c, const SavedRegs& s) {
    for (int i = 0; i < 13; ++i) c.r[i] = s.r[i];
    c.lr = s.lr;
    c.ctr = s.ctr;
    c.cur_fn = s.cur_fn;
}

std::string read_guest_cstr(u32 ea, size_t max_len = 256) {
    if (!ea || !mem::readable(ea, 1)) return {};
    std::string out;
    out.reserve(64);
    for (size_t i = 0; i < max_len; ++i) {
        if (!mem::readable(ea + (u32)i, 1)) break;
        const char ch = (char)ld8(ea + (u32)i);
        if (!ch) break;
        out.push_back(ch);
    }
    return out;
}

// Mirrors sub_002E639C's texture creation + refcount + upload sequence.
// sub_0041C46C takes a lowercase guest C-string path (const char*) in r3 (matching sub_00024938).
u32 load_wheel_tex(PPUContext& c, const std::string& path, bool is_srgb, bool is_tred_n) {
    if (path.empty() || path.size() >= 240) return 0;
    if (!mods::has_soft_tyre_entry(mods::name_hash(path))) return 0;
    if (!sub_0041C46C) return 0;
    std::string lower_path = path;
    for (char& ch : lower_path) {
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    }
    const SavedRegs saved = save_regs(c);
    // Stage the null-terminated lowercase path on the guest PPU stack below the current frame.
    const u32 new_sp = (u32)((saved.r[1] - 0x200u) & ~0xFull);
    const u32 str_ea = new_sp + 0x80u;
    if (!mem::readable(str_ea, lower_path.size() + 1)) return 0;
    memcpy(gmem(str_ea), lower_path.c_str(), lower_path.size() + 1);
    c.r[1] = new_sp;
    c.r[3] = str_ea;
    sub_0041C46C(c);
    const u32 tex = (u32)c.r[3];
    if (tex && mem::readable(tex, 0x40)) {
        st32(tex + 4, ld32(tex + 4) + 1);  // refcount++
        if (is_srgb && sub_00418394) {
            // Match sub_002E639C: sidewalls and tred CA (0x2E6DD8) enable sRGB via sub_00418394(tex, 1).
            c.r[3] = tex;
            c.r[4] = 1;
            sub_00418394(c);
        } else if (is_tred_n) {
            // Match sub_002E639C (0x2E6CAC..0x2E6CF4): set 0x1000 flag on tred N descriptor.
            const u32 r10 = ld32(tex + 32);
            const u32 r8 = r10 ? ld32(r10 + 20) : (tex + 0x2C);
            if (r8 && mem::readable(r8, 4)) {
                const u32 r9 = ld32(r8);
                if (r9 && mem::readable(r9 + 0x28, 4)) {
                    const u32 v = ld32(r9 + 0x28);
                    st32(r9 + 0x28, (v & ~0xF000u) | 0x1000u);
                }
            }
        }
    }
    restore_regs(c, saved);
    return tex;
}

// Mirrors sub_002E3ED4 (0x2E41D8) refcount decrement + virtual dtor + operator delete.
void release_wheel_tex(PPUContext& c, u32 tex) {
    if (!tex || !mem::readable(tex, 8)) return;
    const u32 rc = ld32(tex + 4);
    if (rc == 0) return;
    const u32 next = rc - 1;
    st32(tex + 4, next);
    if (next == 0) {
        const SavedRegs saved = save_regs(c);
        const u32 vtbl = ld32(tex);
        if (vtbl && mem::readable(vtbl, 4)) {
            const u32 opd = ld32(vtbl);
            if (opd && mem::readable(opd, 8)) {
                const u32 fn = ld32(opd);
                const u32 toc = ld32(opd + 4);
                c.r[3] = tex;
                c.r[2] = toc;
                call_indirect(c, fn);
            }
        }
        if (sub_004F61E4) {
            c.r[2] = saved.r[2];
            c.r[3] = tex;
            sub_004F61E4(c);
        }
        restore_regs(c, saved);
    }
}

void release_all(PPUContext& c, const SoftWheelTextures& s) {
    release_wheel_tex(c, s.tred_ca);
    release_wheel_tex(c, s.tred_s);
    release_wheel_tex(c, s.tred_n);
    for (u32 t : s.sidewall) release_wheel_tex(c, t);
}

}  // namespace

// Post-hook on WheelTexMgr::Load (0x2E639C).
bool wheel_tex_load_hook(PPUContext& c) {
    if (mods::soft_tyre_visuals() == mods::SoftTyreVisuals::off) return false;
    static thread_local bool in_hook = false;
    if (in_hook) return false;
    in_hook = true;
    const u32 mgr = (u32)c.r[3];
    sub_002E639C(c);
    in_hook = false;

    if (!mgr || !mem::readable(mgr + 220, 4)) return true;

    // Release any previous entry if this mgr address was reused.
    SoftWheelTextures prev{};
    {
        std::lock_guard lk(g_mu);
        auto it = g_soft_wheels.find(mgr);
        if (it != g_soft_wheels.end()) {
            prev = it->second;
            g_soft_wheels.erase(it);
        }
    }
    if (prev.any()) release_all(c, prev);

    const u32 car_info = ld32(mgr + 220);
    if (!car_info || !mem::readable(car_info, 300)) return true;
    const u32 pool = ld32(car_info + 0);
    if (!pool) return true;

    const s32 sw_off = (s32)ld32(car_info + 296);
    const s32 tr_off = (s32)ld32(car_info + 292);
    const std::string sw_prefix = sw_off >= 0 ? read_guest_cstr(pool + (u32)sw_off) : std::string{};
    const std::string tr_prefix = tr_off >= 0 ? read_guest_cstr(pool + (u32)tr_off) : std::string{};

    // Classic cars use their own tread/sidewall prefixes (e.g. Lotus49c_TyreTred / Lotus49c_SideWall) and are
    // left untouched unless a custom pack explicitly supplies <prefix>_Soft_Blur*.gtf.
    // Modern cars (including 0.9 custom tyre makers like Pirelli_SideWall) share Default_TyreTred.
    const bool is_modern = sw_prefix.find("Default_SideWall_") != std::string::npos ||
                           tr_prefix.find("Default_TyreTred") != std::string::npos;

    // Swap mgr+28 (tred_N), mgr+64 (tred_S), mgr+100 (tred_CA) — verified from sub_002E3B90 TOC strings!
    SoftWheelTextures soft{};
    if (!tr_prefix.empty() && (is_modern || mods::soft_tyre_visuals() == mods::SoftTyreVisuals::pack)) {
        soft.tred_n  = load_wheel_tex(c, tr_prefix + "_DrySoft_Blur0_N.gtf",  false, true);
        soft.tred_s  = load_wheel_tex(c, tr_prefix + "_DrySoft_Blur0_S.gtf",  false, false);
        soft.tred_ca = load_wheel_tex(c, tr_prefix + "_DrySoft_Blur0_CA.gtf", true,  false);
    }
    if (!sw_prefix.empty()) {
        for (int b = 0; b < 4; ++b) {
            const std::string p = sw_prefix + "_Soft_Blur" + std::to_string(b) + ".gtf";
            soft.sidewall[b] = load_wheel_tex(c, p, true, false);
        }
    }

    if (soft.any()) {
        std::lock_guard lk(g_mu);
        if (g_soft_wheels.empty()) {
            auto tex_vram = [](u32 t) -> u32 {
                if (!t || !mem::readable(t + 0x30, 4)) return 0;
                const u32 r10 = ld32(t + 32);
                const u32 r8 = r10 ? ld32(r10 + 20) : (t + 0x2C);
                if (!r8 || !mem::readable(r8, 4)) return 0;
                const u32 r9 = ld32(r8);
                return (r9 && mem::readable(r9 + 0x34, 4)) ? ld32(r9 + 0x34) : 0;
            };
            const u32 hard_ca = mem::readable(mgr + 100, 4) ? ld32(mgr + 100) : 0;
            const u32 hard_res = (hard_ca && mem::readable(hard_ca + 32, 4)) ? ld32(hard_ca + 32) : 0;
            const u32 soft_res = (soft.tred_ca && mem::readable(soft.tred_ca + 32, 4)) ? ld32(soft.tred_ca + 32) : 0;
            LOG_I("soft tyre visuals: loaded soft textures for mgr=%08x (tred_ca=%08x res=%08x off=%08x vs hard=%08x res=%08x off=%08x, sw0=%08x)",
                  mgr, soft.tred_ca, soft_res, tex_vram(soft.tred_ca), hard_ca, hard_res, tex_vram(hard_ca), soft.sidewall[0]);
        }
        g_soft_wheels[mgr] = soft;
    }
    return true;
}

// Pre-hook on WheelTexMgr::~WheelTexMgr (0x2E3ED4).
bool wheel_tex_destroy_hook(PPUContext& c) {
    if (mods::soft_tyre_visuals() == mods::SoftTyreVisuals::off) return false;
    const u32 mgr = (u32)c.r[3];
    SoftWheelTextures prev{};
    {
        std::lock_guard lk(g_mu);
        auto it = g_soft_wheels.find(mgr);
        if (it != g_soft_wheels.end()) {
            prev = it->second;
            g_soft_wheels.erase(it);
        }
    }
    if (prev.any()) release_all(c, prev);
    return false;  // continue into original sub_002E3ED4
}

// Pre/post-hook on CarVisual::UpdateWheelTextures (0x3082DC).
// Temporarily swaps WheelTexMgr's Dry Hard / SideWall source slots to Soft BEFORE sub_003082DC calls
// sub_002E48F0, so both the active per-wheel slots (+0x8C..+0xCB) AND any internal tread render-target
// pass use the Soft textures natively, then immediately restores the Hard source slots.
bool wheel_tex_update_hook(PPUContext& c) {
    if (mods::soft_tyre_visuals() == mods::SoftTyreVisuals::off) return false;
    static thread_local bool in_hook = false;
    if (in_hook) return false;

    const u32 car_vis = (u32)c.r[3];
    const u32 tyre_type = (u32)c.r[4];
    bool swapped = false;
    u32 mgr = 0;
    u32 orig_ca = 0, orig_s = 0, orig_n = 0;
    std::array<u32, 4> orig_sw{0, 0, 0, 0};

    if (tyre_type == 0 && car_vis && mem::readable(car_vis + 36, 4)) {
        const u32 phys = ld32(car_vis + 36);
        if (phys && mem::readable(phys + 2489, 2)) {
            const u8 ttype = ld8(phys + 2489);
            u8 dry_cmp = ld8(phys + 2490);
            const u32 car = mem::readable(phys + 4444, 4) ? ld32(phys + 4444) : 0;
            const u32 tl = mem::readable(0x100DB3B8, 4) ? ld32(0x100DB3B8) : 0;
            const u64 sflags = (tl && mem::readable(tl + 2056, 8)) ? ld64(tl + 2056) : 0;
            const u32 total_laps = (tl && mem::readable(tl + 0x1A24, 4)) ? ld32(tl + 0x1A24) : 0;
            const bool is_f1tv = ::is_f1tv_mode() ||
                                 (((sflags & 0xF800000000000000ull) == (1ull << 59)) && total_laps >= 2 && total_laps <= 200);
            // In F1 TV (Watch Race), the game sets car+0x64 bit 1 on one AI car as a camera anchor, so treat all
            // 22 cars as AI and split their initial dry compound deterministically when 2007+ tyre rule is enabled.
            if (is_f1tv && ttype == 0 && dry_cmp == 0 && car && !(car & 3u) &&
                mem::readable(car + 0x6C, 4) && mem::readable(car + 0x9F, 1) && mem::readable(car + 0x8D, 1)) {
                static const bool rule_2007 = [] {
                    const char* e = getenv("F1CE_TYRE_RULE");
                    return e && (!strcmp(e, "2007") || !strcmp(e, "1") || !strcmp(e, "on"));
                }();
                const u8 total_stops = ld8(car + 0x9F);
                const u8 stops_done = ld8(car + 0x8D);
                const u32 slot = ld32(car + 0x6C);
                if (rule_2007 && total_stops > 0 && stops_done == 0 && slot < 22) {
                    static u32 s_f1tv_tl = 0;
                    static u32 s_f1tv_assigned = 0;
                    if (tl != s_f1tv_tl) { s_f1tv_tl = tl; s_f1tv_assigned = 0; }
                    if (!(s_f1tv_assigned & (1u << slot))) {
                        s_f1tv_assigned |= (1u << slot);
                        const u32 h = (slot * 2654435761u) ^ (tl * 40503u);
                        const u32 soft_chance = (total_stops >= 2) ? 65u : 35u;
                        if ((h % 100u) < soft_chance) {
                            dry_cmp = 1;
                            st8(phys + 2490, 1);
                        }
                    }
                }
            }
            // For AI cars, phys+2490 (dry_cmp) is authoritative (0=Hard, 1=Soft) because sub_0010D3E8 does not
            // update phys+0x37C (wear_hi) when mounting AI Hard tyres. For the human car at grid start, phys+2490
            // may still be 0 while wear_hi already reflects the garage choice (Hard ~0.070, Soft ~0.085).
            const bool is_human = !is_f1tv && car && !(car & 3u) && mem::readable(car + 0x64, 4) && ((ld32(car + 0x64) & 2u) != 0);
            const float wear_hi = (is_human && mem::readable(phys + 0x37C, 4)) ? std::bit_cast<float>(ld32(phys + 0x37C)) : 0.0f;
            const bool is_dry_soft = (ttype == 0) && (dry_cmp == 1 || (is_human && wear_hi >= 0.080f && wear_hi < 0.20f));
            if (is_dry_soft) {
                mgr = car_vis + 0x32E0u;
                SoftWheelTextures soft{};
                bool found = false;
                {
                    std::lock_guard lk(g_mu);
                    auto it = g_soft_wheels.find(mgr);
                    if (it != g_soft_wheels.end()) {
                        soft = it->second;
                        found = true;
                    }
                }
                if (found && mem::readable(mgr, 104)) {
                    orig_n  = ld32(mgr + 28);
                    orig_s  = ld32(mgr + 64);
                    orig_ca = ld32(mgr + 100);
                    for (u32 b = 0; b < 4; ++b) orig_sw[b] = ld32(mgr + 4u * b);
                    if (soft.tred_n)  st32(mgr + 28, soft.tred_n);
                    if (soft.tred_s)  st32(mgr + 64, soft.tred_s);
                    if (soft.tred_ca) st32(mgr + 100, soft.tred_ca);
                    for (u32 b = 0; b < 4; ++b) {
                        if (soft.sidewall[b]) st32(mgr + 4u * b, soft.sidewall[b]);
                    }
                    swapped = true;
                    static bool logged_once = false;
                    if (!logged_once) {
                        logged_once = true;
                        LOG_I("soft tyre visuals: active swap on mgr=%08x (dry_cmp=%u wear_hi=%.3f tred_ca=%08x sw0=%08x)",
                              mgr, dry_cmp, wear_hi, soft.tred_ca, soft.sidewall[0]);
                    }
                }
            }
        }
    }

    in_hook = true;
    sub_003082DC(c);
    in_hook = false;

    if (swapped) {
        st32(mgr + 28, orig_n);
        st32(mgr + 64, orig_s);
        st32(mgr + 100, orig_ca);
        for (u32 b = 0; b < 4; ++b) st32(mgr + 4u * b, orig_sw[b]);
    }
    return true;
}
