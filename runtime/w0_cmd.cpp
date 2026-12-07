// Native pieces of workload w0's job, the render-list builder (W0_JOB.md), entered by the generated code
// (tools/spu_native_fn.py W0 native_at) at the head of a block and leaving at a block of the SPU code with every
// register the rest of the code reads as the SPU code would leave it.
//
// The job's software cache (W0_JOB.md "The software cache"): 4-way set-associative, 16-byte lines of main memory;
// set = (line >> 3) & 511; tags at r80 + 0x8000 + set * 20 (four words, then the round-robin way counter); data at
// r80 + set * 64 + way * 16; hits counted at r80 + 0xA800, misses at r80 + 0xA804; the DMA tag of a miss at r80 + 0xA808.
#include "spu.h"
#include "kernel.h"
#include <atomic>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <algorithm>

extern thread_local bool t_geom_exact;
bool spu_interpret_until(SPUThread& t, u32 to);   // spu.cpp
bool spu_interpret_after(SPUThread& t, u32 to);

namespace {
inline u32 ls_rd32(const SPUThread& s, u32 a) { u32 v; memcpy(&v, s.ls + (a & 0x3FFFC), 4); return __builtin_bswap32(v); }
inline void ls_wr32(SPUThread& s, u32 a, u32 v) {
    a &= 0x3FFFC;
    v = __builtin_bswap32(v);
    if (__builtin_expect(s.line_code[(a >> 7) & 2047], 0)) s.write_ls(a, &v, 4);
    else memcpy(s.ls + a, &v, 4);
}
// the word at byte offset o of the quadword at q, as `lqd; rotqby` reads it (wrapping inside the quadword)
// rt = the quadword at q rotated left by o bytes (`lqd; rotqby rt,q,o`)
inline void set_rot(SPUThread& s, int rt, u32 q, u32 o) {
    const u8* p = s.ls + (q & 0x3FFF0);
    for (int k = 0; k < 4; k++)
        s.gpr[rt].w[3 - k] = (u32)p[(o + 4 * k) & 15] << 24 | (u32)p[(o + 4 * k + 1) & 15] << 16 | (u32)p[(o + 4 * k + 2) & 15] << 8 | p[(o + 4 * k + 3) & 15];
}
// `cwd rt,ra,0` with ra = a: the shufb control that inserts a word at a & 0xC
inline void set_cwd(SPUThread& s, int rt, u32 a) {
    u8 b[16];
    for (int i = 0; i < 16; i++) b[i] = 0x10 + i;
    for (int i = 0; i < 4; i++) b[(a & 0xC) + i] = i;
    for (int k = 0; k < 4; k++) s.gpr[rt].w[3 - k] = (u32)b[4 * k] << 24 | (u32)b[4 * k + 1] << 16 | (u32)b[4 * k + 2] << 8 | b[4 * k + 3];
}
inline void set_all(SPUThread& s, int rt, u32 v) { for (int k = 0; k < 4; k++) s.gpr[rt].w[k] = v; }
inline u32 quad_word(const SPUThread& s, u32 q, u32 o) {
    const u8* p = s.ls + (q & 0x3FFF0);
    return (u32)p[o & 15] << 24 | (u32)p[(o + 1) & 15] << 16 | (u32)p[(o + 2) & 15] << 8 | p[(o + 3) & 15];
}

struct W0Cache {
    SPUThread& s;
    u32 base;   // r80
    u32 set_of(u32 line) const { return (line >> 3) & 511; }
    int find(u32 line) const {   // way holding the line, or -1
        const u32 t = base + 0x8000 + set_of(line) * 20;
        for (int w = 0; w < 4; w++) if (ls_rd32(s, t + w * 4) == line) return w;
        return -1;
    }
    // the word at ea: a hit counts at +0xA800; a miss takes the next way, GETs the line with the tag at +0xA808 and
    // waits for it (the SPU code turns interrupts off around the command and back on), counts at +0xA804
    u32 word(u32 ea) {
        const u32 line = ea & ~15u, set = set_of(line);
        int w = find(line);
        if (w >= 0) {
            ls_wr32(s, base + 0xA800, ls_rd32(s, base + 0xA800) + 1);
        } else {
            const u32 t = base + 0x8000 + set * 20;
            w = (ls_rd32(s, t + 16) + 1) & 3;
            ls_wr32(s, t + 16, (u32)w);
            ls_wr32(s, t + w * 4, line);
            const u32 tag = ls_rd32(s, base + 0xA808);
            s.mfc_lsa = (base + set * 64 + w * 16) & 0x3FFFF; s.mfc_eal = line; s.mfc_size = 0x10; s.mfc_tag = tag & 31;
            s.dma(0x40);
            s.tag_mask = 1u << (tag & 31);
            s.interrupts = true;
            ls_wr32(s, base + 0xA804, ls_rd32(s, base + 0xA804) + 1);
        }
        return quad_word(s, base + set * 64 + w * 16, ea & 15);
    }
};
}  // namespace

// per command type: [type] the pieces at the handlers' heads (this file), [16 + type] the native loop (w0_loop.cpp)
std::atomic<u64> g_w0_native[32], g_w0_declined[32], g_w0_same, g_w0_differ;

// F1CE_W0_CHECK=<n>: every n-th call of a native piece runs twice from the same state, both with dry DMA: the native
// piece, then the SPU code from where it left up to `stop`; and the SPU code alone up to `stop`. Registers, local store
// and MFC commands (with the bytes put) must match; then the native piece runs for real.
namespace {
struct MfcRec {
    u32 cmd, lsa, ea, size, tag;
    std::vector<u8> data;
    bool operator==(const MfcRec& o) const { return cmd == o.cmd && lsa == o.lsa && ea == o.ea && size == o.size && tag == o.tag && data == o.data; }
};
const u32 g_check_every = getenv("F1CE_W0_CHECK") ? (u32)std::max(1, atoi(getenv("F1CE_W0_CHECK"))) : 0;
thread_local u32 t_check_n = 0;
thread_local bool t_checking = false;
}  // namespace

// stop 0: where the native piece stopped; step: the SPU code alone runs one instruction before it looks for stop (a
// check from the loop head back to it); dead / dead_hi: registers 0-63 / 64-127 left out of the comparison
void w0_check(SPUThread& s, int type, bool (*native)(SPUThread&), u32 stop, u64 dead, u64 dead_hi = 0, bool step = false) {
    struct Saved {
        v128 gpr[128];
        u32 lsa, eah, eal, size, tag, tag_mask, atomic_stat, res_addr, res_gen, polls, dry_ea, pc;
        bool intr, res;
        u64 instructions;
        u8 res_data[128], dry[128];
    };
    thread_local std::vector<u8> ls0, lsr[2];
    auto sv = std::make_unique<Saved>();
    memcpy(sv->gpr, s.gpr, sizeof(sv->gpr));
    sv->lsa = s.mfc_lsa; sv->eah = s.mfc_eah; sv->eal = s.mfc_eal; sv->size = s.mfc_size; sv->tag = s.mfc_tag; sv->tag_mask = s.tag_mask;
    sv->atomic_stat = s.atomic_stat; sv->res_addr = s.res_addr; sv->res_gen = s.res_gen; sv->polls = s.llar_polls; sv->dry_ea = s.dry_line_ea;
    sv->intr = s.interrupts; sv->res = s.has_reservation; sv->pc = s.pc; sv->instructions = s.instructions;
    memcpy(sv->res_data, s.res_data, 128); memcpy(sv->dry, s.dry_line, 128);
    ls0.assign(s.ls, s.ls + 0x40000);
    auto restore = [&] {
        s.write_ls(0, ls0.data(), 0x40000);
        memcpy(s.gpr, sv->gpr, sizeof(sv->gpr));
        s.mfc_lsa = sv->lsa; s.mfc_eah = sv->eah; s.mfc_eal = sv->eal; s.mfc_size = sv->size; s.mfc_tag = sv->tag; s.tag_mask = sv->tag_mask;
        s.atomic_stat = sv->atomic_stat; s.res_addr = sv->res_addr; s.res_gen = sv->res_gen; s.llar_polls = sv->polls; s.dry_line_ea = sv->dry_ea;
        s.interrupts = sv->intr; s.has_reservation = sv->res; s.pc = sv->pc; s.instructions = sv->instructions;
        memcpy(s.res_data, sv->res_data, 128); memcpy(s.dry_line, sv->dry, 128);
        s.halted = false;
    };
    std::vector<MfcRec> rec[2];
    v128 regs[2][128];
    bool ok[2] = {}, ints[2] = {};
    u32 tags[2] = {};
    std::vector<SpuDmaRec> log;
    t_checking = true;
    for (int r = 0; r < 2; r++) {
        std::vector<MfcRec>* out = &rec[r];
        s.on_dma = [out](SPUThread& t, u32 cmd, u32 lsa, u32 ea, u32 size) {
            MfcRec m{cmd & 0xFF, lsa, ea, size, t.mfc_tag, {}};
            if ((cmd & 0xF4) == 0x20) m.data.assign(t.ls + (lsa & 0x3FFFF), t.ls + std::min((lsa & 0x3FFFF) + std::min(size, 0x4000u), 0x40000u));
            out->push_back(std::move(m));
        };
        log.clear();
        s.dma_log = &log;
        s.dry_line_ea = ~0u;
        if (r == 0) {
            ok[0] = native(s);
            if (ok[0] && !stop) stop = s.pc;
            ok[0] = ok[0] && spu_interpret_until(s, stop);
        } else if (ok[0]) {   // (a declined call may never reach stop: the SPU code is not run alone then)
            ok[1] = step ? spu_interpret_after(s, stop) : spu_interpret_until(s, stop);
        }
        ok[r] = ok[r] && !s.halted && s.pc == stop;
        s.on_dma = nullptr;
        s.dma_log = nullptr;
        memcpy(regs[r], s.gpr, sizeof(s.gpr));
        lsr[r].assign(s.ls, s.ls + 0x40000);
        tags[r] = s.tag_mask;
        ints[r] = s.interrupts;
        restore();
    }
    t_checking = false;
    if (!ok[0]) return;   // declined (or stopped early): nothing to compare
    std::string why;
    if (!ok[1]) why += " spu-stopped";
    for (int i = 0; i < 128; i++)
        if (!((i < 64 ? dead >> i : dead_hi >> (i - 64)) & 1) && memcmp(&regs[0][i], &regs[1][i], 16)) {
            char b[96];
            snprintf(b, sizeof(b), " r%d %08x %08x %08x %08x/%08x %08x %08x %08x", i, regs[0][i].w[3], regs[0][i].w[2], regs[0][i].w[1],
                     regs[0][i].w[0], regs[1][i].w[3], regs[1][i].w[2], regs[1][i].w[1], regs[1][i].w[0]);
            why += b;
        }
    if (tags[0] != tags[1]) { char b[48]; snprintf(b, sizeof(b), " tag-mask %08x/%08x", tags[0], tags[1]); why += b; }
    if (ints[0] != ints[1]) why += " interrupts";
    if (rec[0].size() != rec[1].size()) why += " mfc-count " + std::to_string(rec[0].size()) + "/" + std::to_string(rec[1].size());
    else for (size_t i = 0; i < rec[0].size(); i++) if (!(rec[0][i] == rec[1][i])) { why += " mfc"; break; }
    for (u32 a = 0; a < 0x40000; a += 16)
        if (memcmp(lsr[0].data() + a, lsr[1].data() + a, 16)) {
            char b[96];
            snprintf(b, sizeof(b), " ls[%05x] %08x/%08x", a, __builtin_bswap32(*(u32*)(lsr[0].data() + a)), __builtin_bswap32(*(u32*)(lsr[1].data() + a)));
            why += b;
            if (why.size() > 600) break;
        }
    if (why.empty()) { g_w0_same.fetch_add(1, std::memory_order_relaxed); return; }
    g_w0_differ.fetch_add(1, std::memory_order_relaxed);
    static std::atomic<int> n{0};
    if (n++ < 20) LOG_W("w0 check type %d (pc %05x, stop %05x, %zu mfc):%s", type, sv->pc, stop, rec[1].size(), why.c_str());
}

// called at the head of each native piece: true when this call is the check's own run (or no check is due)
// dead: registers (< 64) the SPU code leaves different at stop that no path reads before writing (tools/spu_live.py)
bool w0_maybe_check(SPUThread& s, int type, bool (*native)(SPUThread&), u32 stop, u64 dead = 0, u64 dead_hi = 0, bool step = false) {
    if (!g_check_every || t_checking || ++t_check_n % g_check_every) return false;
    w0_check(s, type, native, stop, dead, dead_hi, step);
    return false;
}

void w0_report() {
    std::string t;
    for (int i = 0; i < 32; i++)
        if (const u64 n = g_w0_native[i].load(), d = g_w0_declined[i].load(); n || d)
            t += (i < 16 ? " type" : " loop") + std::to_string(i & 15) + " " + std::to_string(n) + " (declined " + std::to_string(d) + ")";
    if (t.empty()) return;
    LOG_I("w0 native:%s%s", t.c_str(),
          g_check_every ? (" | check: same " + std::to_string(g_w0_same.load()) + " differ " + std::to_string(g_w0_differ.load())).c_str() : "");
}

// Command type 2 (0x5DB8 -> 0x63E8): a fragment-program constant. The command (r81) holds the destination offset at +8
// (r16) and the source address at +12 (r15); the four words at the source, read through the cache, go to the quadword
// at 928(r1). A source equal to word 3 of the quadword at 1568(r1) takes the quadword at 1504(r1) instead.
static bool w0_cmd2(SPUThread& s) {
    const u32 rec = s.pref(81), sp = s.pref(1);
    const u32 src = quad_word(s, rec + 12, rec + 12);
    W0Cache c{s, s.pref(80)};
    if (src != ls_rd32(s, sp + 1568 + 12)) {
        bool miss = false;
        for (u32 k = 0; k < 4; k++) miss = miss || c.find((src + 4 * k) & ~15u) < 0;
        // a miss turns interrupts back on: with an event pending the SPU code takes it there
        if (miss && (s.event_stat & s.event_mask)) { g_w0_declined[2].fetch_add(1, std::memory_order_relaxed); return false; }
        u32 v[4];
        for (u32 k = 0; k < 4; k++) v[k] = c.word(src + 4 * k);
        for (u32 k = 0; k < 4; k++) ls_wr32(s, sp + 928 + 4 * k, v[k]);
        s.instructions += 120;
    } else {
        const u32 q = (sp + 1504) & 0x3FFF0;
        u8 b[16];
        memcpy(b, s.ls + q, 16);
        for (u32 k = 0; k < 4; k++) { u32 w; memcpy(&w, b + 4 * k, 4); ls_wr32(s, sp + 928 + 4 * k, __builtin_bswap32(w)); }
        s.instructions += 20;
    }
    set_rot(s, 16, rec + 8, rec + 8);
    set_rot(s, 15, rec + 12, rec + 12);
    s.pc = 0x63E8;
    g_w0_native[2].fetch_add(1, std::memory_order_relaxed);
    return true;
}


// Command type 0 (0x5940 -> 0x5B64): a block of n quadwords (n at +12, r6) from the address at +8 (r4), read word by word
// through the cache into the buffer at 0xC1E0 + r126; the SPU code then hands it to 0xB280 with the method word at +4.
// Declined: the two special addresses (words 2 / 3 of the quadword at 1568(r1)), a miss with an event pending.
static bool w0_cmd0(SPUThread& s) {
    const u32 rec = s.pref(81), sp = s.pref(1);
    const u32 src = quad_word(s, rec + 8, rec + 8), n = quad_word(s, rec + 12, rec + 12);
    if (src == ls_rd32(s, sp + 1568 + 8) || src == ls_rd32(s, sp + 1568 + 12)) { g_w0_declined[0].fetch_add(1, std::memory_order_relaxed); return false; }
    const u32 words = (n << 4) >> 2;   // shli 4; rotmi -2
    W0Cache c{s, s.pref(80)};
    if (words && (s.event_stat & s.event_mask))
        for (u32 i = 0; i < words; i += 4)
            if (c.find((src + 4 * i) & ~15u) < 0 || c.find((src + 4 * i + 12) & ~15u) < 0) { g_w0_declined[0].fetch_add(1, std::memory_order_relaxed); return false; }
    set_rot(s, 4, rec + 8, rec + 8);
    set_rot(s, 6, rec + 12, rec + 12);
    for (int k = 0; k < 4; k++) s.gpr[16].w[k] = (s.gpr[6].w[k] << 4) >> 2;
    if (words) {
        const u32 buf = 0xC1E0 + s.pref(126);
        for (u32 i = 0; i < words; i++) ls_wr32(s, buf + 4 * i, c.word(src + 4 * i));
        for (int k = 0; k < 4; k++) {
            s.gpr[9].w[k] = s.gpr[4].w[k] + 4 * words;
            s.gpr[24].w[k] = 0xC1E0 + s.gpr[126].w[k] + 4 * words;
        }
        set_cwd(s, 7, buf + 4 * (words - 1));
        set_all(s, 15, words); set_all(s, 14, 0x10); set_all(s, 13, 0x40); set_all(s, 12, 2); set_all(s, 17, 0x8000);
        set_all(s, 18, 0xA800); set_all(s, 19, 0x8010); set_all(s, 20, 0xA808); set_all(s, 22, 1); set_all(s, 23, 0xA804);
        s.instructions += 30 * words;
    }
    s.pc = 0x5B64;
    g_w0_native[0].fetch_add(1, std::memory_order_relaxed);
    return true;
}

// F1CE_W0_CMD=0: the SPU code for every command
static const bool g_w0_cmd = !(getenv("F1CE_W0_CMD") && atoi(getenv("F1CE_W0_CMD")) == 0);

bool spu_skip_w0_cmd2(SPUThread& s) {
    if (t_geom_exact || !g_w0_cmd) return false;
    w0_maybe_check(s, 2, w0_cmd2, 0x64C0);
    return w0_cmd2(s);
}

bool spu_skip_w0_cmd0(SPUThread& s) {
    if (t_geom_exact || !g_w0_cmd) return false;
    // (dead at 0x5B64: r2 r3 r4 r5 r8 r10 r11 r21, the last word's lookup)
    w0_maybe_check(s, 0, w0_cmd0, 0x5B64, 1ull << 2 | 1ull << 3 | 1ull << 4 | 1ull << 5 | 1ull << 8 | 1ull << 10 | 1ull << 11 | 1ull << 21);
    return w0_cmd0(s);
}
