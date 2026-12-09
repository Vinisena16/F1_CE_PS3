// Native command loop of workload w0's job, the render-list builder (W0_JOB.md "The command loop"). The generated code
// calls spu_skip_w0_loop at the loop head 0x524C (tools/spu_native_fn.py W0 native_at); it runs commands until one it
// does not cover and returns false there, so the SPU code runs that one from the loop head (w0fn_04030 keeps no local
// copy of the registers: the commands already run stay done), or runs the last one and returns true at the loop's end
// 0x5468. Also here: the job's two clearing loops (0x4120, 0x5158). F1CE_W0_LOOP=0: the SPU code for all of it.
//
// At the loop head only r0 (not even: the calls' link register), r80, r82 - r102, r104 - r106, r126 and the callee-saved
// registers are live (tools/spu_live.py; it also names r5 - r7, by its rule that the job manager's service called at
// 0x5510 reads r3 - r12: that service reads r3 alone). Those registers, the local store, the MFC commands and the tag
// mask are kept exactly as the SPU code leaves them, every word of each quadword it stores or leaves in a live register
// (frames included: the saved registers and back chains of the functions it would call); the other registers keep
// what they held. No command issues a DMA list, so no event can arrive in the loop: one pending at a command leaves it
// to the SPU code, which takes the interrupt at its first channel sequence. F1CE_W0_CHECK=<n>: every n-th step is
// checked against the interpreter (w0_cmd.cpp).
//
// The pieces (SPU code addresses):
//   loop head 0x524C  record r88 + (r92 - r87) * 32, type = its word 0 - 1 (switch at 0x5298), types above 9 skipped;
//                     the job's command count is word 1 of r1 + 1520
//   refill 0x9E04     the records in the local store: [r87, r86) in the buffer r88; r84 the next one to get (64 at a
//                     time, up to the count r85, from r89 + 32 * index, tag r90) into the other buffer (the two
//                     buffers' addresses at r1 + 1776 + 4 * r91)
//   type 0 0x5940     words from main memory through the cache into the list (0xB280); the two sources named at
//                     r1 + 1576 / 1580 are local copies (0xA35C / 0xA3D4)
//   type 1 0x5BBC     a fragment program: the previous one (patched) put back, the next one fetched, its RSX offset
//                     into the list
//   type 2 0x5DB8     a fragment-program constant: four words through the cache, halfwords swapped, into the program
//   type 3 0x7494     a texture unit's 15 words; the descriptors in a 32-entry cache at r95, fetched on a miss
//   type 4 0x7088     an object's transform records from the record stream, its matrix and bone matrices transposed
//                     into the out2 stream
//   type 5 0x72D4     an object: its record, then 0xCA08 builds it (data patched by four leaf functions that run as
//                     generated code, an element of the geometry jobs' list, data to out2, command words to the list)
//   type 6 0x52C8     a bit of a 128-byte line (a visibility record): when set the draw is disabled
//   type 7 0x64D8     a bounding box against the six planes at 0xE100: outside, the draw is disabled
//   (types 4, 5, 7 are skipped while r83's low byte is 0; type 9, once per job, and type 8, never seen: the SPU code)
#include "spu.h"
#include "kernel.h"
#include <atomic>
#include <cfloat>
#include <cstring>

extern std::atomic<u64> g_w0_native[32], g_w0_declined[32];   // w0_cmd.cpp
bool spu_native_call_w0(SPUThread& s, u32 ret);   // generated/spu_geom/w0_native.cpp: a function of the job, true at ret
bool w0_maybe_check(SPUThread& s, int type, bool (*native)(SPUThread&), u32 stop, u64 dead, u64 dead_hi, bool step);
extern std::atomic<bool> g_w0tl;   // hle_joblist.cpp (F1CE_W0_TIMELINE): job starts (the .bss loop), loop runs
void w0tl(char kind, u32 who, u32 a, u32 b, u32 c, u32 d);
u32 w0tl_ns(u64 ticks);
u64 w0tl_thread_ns();

namespace {
// ------------------------------------------------------------------ quadwords
// The register file's layout: BE word i in host lane 3 - i, the preferred slot in lane 3.
FORCE_INLINE __m128i be_rev() { return _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15); }
struct V {
    __m128i v;
    u32 p() const { return (u32)_mm_extract_epi32(v, 3); }   // the preferred word
};
FORCE_INLINE V splat(u32 x) { return {_mm_set1_epi32((int)x)}; }
FORCE_INLINE V operator+(V a, V b) { return {_mm_add_epi32(a.v, b.v)}; }
FORCE_INLINE V operator-(V a, V b) { return {_mm_sub_epi32(a.v, b.v)}; }
FORCE_INLINE V operator<<(V a, int n) { return {_mm_slli_epi32(a.v, n)}; }
FORCE_INLINE V operator>>(V a, int n) { return {_mm_srli_epi32(a.v, n)}; }   // rotmi -n
FORCE_INLINE V operator&(V a, V b) { return {_mm_and_si128(a.v, b.v)}; }
FORCE_INLINE V operator^(V a, V b) { return {_mm_xor_si128(a.v, b.v)}; }
FORCE_INLINE V clgt(V a, V b) {
    const __m128i f = _mm_set1_epi32(INT32_MIN);
    return {_mm_cmpgt_epi32(_mm_xor_si128(a.v, f), _mm_xor_si128(b.v, f))};
}
FORCE_INLINE V selb(V a, V b, V m) { return {_mm_or_si128(_mm_and_si128(m.v, b.v), _mm_andnot_si128(m.v, a.v))}; }
FORCE_INLINE V umin(V a, V b) { return selb(a, b, clgt(a, b)); }   // `clgt m,a,b; selb a,a,b,m`
FORCE_INLINE V rotqby(V a, u32 n) {   // BE byte i <- BE byte (i + n) & 15
    const __m128i idx = _mm_and_si128(_mm_sub_epi8(_mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15),
                                                   _mm_set1_epi8((char)(n & 15))), _mm_set1_epi8(15));
    return {_mm_shuffle_epi8(a.v, idx)};
}

// ------------------------------------------------------------------ local store, MFC
FORCE_INLINE V ldq(const SPUThread& s, u32 a) {
    return {_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(s.ls + (a & 0x3FFF0))), be_rev())};
}
// (as spu_ops.h stores: a line holding decoded code is invalidated only when its bytes change)
FORCE_INLINE void stq(SPUThread& s, u32 a, V x) {
    const __m128i b = _mm_shuffle_epi8(x.v, be_rev());
    __m128i* p = (__m128i*)(s.ls + (a & 0x3FFF0));
    if (__builtin_expect(s.line_code[(a >> 7) & 2047], 0)) {
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128(p), b)) == 0xFFFF) return;
        _mm_storeu_si128(p, b);
        s.code_hit((a >> 7) & 2047);
        return;
    }
    _mm_storeu_si128(p, b);
}
FORCE_INLINE u32 rd(const SPUThread& s, u32 a) { u32 v; memcpy(&v, s.ls + (a & 0x3FFFC), 4); return __builtin_bswap32(v); }
FORCE_INLINE void wr(SPUThread& s, u32 a, u32 v) {   // `lqx; cwx; shufb; stqx`: the word at a & ~3
    a &= 0x3FFFC;
    v = __builtin_bswap32(v);
    u8* p = s.ls + a;
    if (__builtin_expect(s.line_code[a >> 7], 0)) {
        if (!memcmp(p, &v, 4)) return;
        memcpy(p, &v, 4);
        s.code_hit(a >> 7);
        return;
    }
    memcpy(p, &v, 4);
}
// the word at a as `lqx q,a; rotqby w,q,a` reads it (wrapping inside the quadword)
FORCE_INLINE u32 qword(const SPUThread& s, u32 a) {
    if (!(a & 3)) return rd(s, a);
    const u8* p = s.ls + (a & 0x3FFF0);
    const u32 o = a & 15;
    return (u32)p[o] << 24 | (u32)p[(o + 1) & 15] << 16 | (u32)p[(o + 2) & 15] << 8 | p[(o + 3) & 15];
}
// n bytes inside the local store (0xB280's copies: their masked edge stores leave the bytes around alone)
void ls_copy(SPUThread& s, u32 dst, u32 src, u32 n) {
    u8 tmp[256];
    while (n) {
        const u32 k = n < sizeof(tmp) ? n : (u32)sizeof(tmp);
        src &= 0x3FFFF;
        if (src + k <= 0x40000) memcpy(tmp, s.ls + src, k);
        else for (u32 i = 0; i < k; i++) tmp[i] = s.ls[(src + i) & 0x3FFFF];
        s.write_ls(dst, tmp, k);
        src += k; dst += k; n -= k;
    }
}
FORCE_INLINE u32 shl1(u32 t) { return (t & 63) < 32 ? 1u << (t & 31) : 0; }   // `il 1; shl` by a register
// one MFC command: channels 16, 18, 19, 20, 21 as the SPU code writes them (its channel sequences end with interrupts on)
FORCE_INLINE void mfc(SPUThread& s, u32 lsa, u32 ea, u32 size, u32 tag, u32 cmd) {
    s.mfc_lsa = lsa; s.mfc_eal = ea; s.mfc_size = size; s.mfc_tag = tag;
    s.dma(cmd);
    s.interrupts = true;
}
FORCE_INLINE void wait_mask(SPUThread& s, u32 m) { s.tag_mask = m; s.interrupts = true; }   // channels 22, 23, 24
FORCE_INLINE void wait_tag(SPUThread& s, u32 t) { wait_mask(s, shl1(t)); }

// ------------------------------------------------------------------ the job's structures
// The software cache (W0_JOB.md "The software cache"), base r80: the word at ea (0x59DC - 0x5B4C and its copies). The
// tags are probed in way order; a miss takes the next way of the set's round-robin counter and waits for the line.
struct Cache {
    SPUThread& s;
    u32 base;
    u32 word(u32 ea) {
        const u32 line = ea & ~15u, set = (line >> 3) & 511, t = base + 0x8000 + set * 20;
        u32 way = 0;
        while (way < 4 && rd(s, t + 4 * way) != line) way++;
        if (way < 4) {
            wr(s, base + 0xA800, rd(s, (base + 0xA800) & ~15u) + 1);   // (the hits add 1 to word 0 of its quadword)
        } else {
            way = (rd(s, t + 16) + 1) & 3;
            wr(s, t + 16, way);
            wr(s, t + 4 * way, line);
            mfc(s, base + set * 64 + way * 16, line, 0x10, rd(s, base + 0xA808), 0x40);
            wait_tag(s, rd(s, base + 0xA808));
            wr(s, base + 0xA804, rd(s, base + 0xA804) + 1);
        }
        return qword(s, base + set * 64 + way * 16 + (ea & 15));
    }
};

// The command list being patched: a window of it in the local store, fetched ahead and put back behind. Context at
// ctx = r1 + 0x970 (a quadword each, the SPU code reads word 0): +0 first word in the window, +16 the window's end,
// +32 end of the next window (being fetched), +48 words put back up to, +64 end of the list, +80 / +96 the last get /
// put address, +112 window size, +128 window buffer, +144 / +160 get / put base address, +176 / +192 / +208 the three
// buffers (current, next, being put), +224 / +240 put / get tag.
struct CmdList {
    SPUThread& s;
    u32 ctx;
    u32 first() const { return rd(s, ctx); }
    u32 end() const { return rd(s, ctx + 16); }
    u32 buf() const { return rd(s, ctx + 128); }
    // 0xAA18 (inline at 0x9C84, 0xA09C, 0x9288, 0x9404, in 0xB280 at 0xB3C8): the window moves on to the next one, the
    // old one is put back (once all its words are), the one after the next is fetched
    void advance() {
        const V e = ldq(s, ctx + 16), put = ldq(s, ctx + 48), b0 = ldq(s, ctx + 176), b1 = ldq(s, ctx + 192),
                b2 = ldq(s, ctx + 208), next = ldq(s, ctx + 32);
        stq(s, ctx + 208, b0); stq(s, ctx + 128, b1); stq(s, ctx + 192, b2); stq(s, ctx + 176, b1);
        stq(s, ctx, e); stq(s, ctx + 16, next);
        if (clgt(e, put).p()) {
            const V ptag = ldq(s, ctx + 224), ea = ldq(s, ctx + 160) + (put << 2);
            const V n = umin(e - put, ldq(s, ctx + 112));
            stq(s, ctx + 96, ea);
            wait_tag(s, ptag.p());
            mfc(s, b0.p(), ea.p(), (n << 2).p(), ptag.p(), 0x20);
            stq(s, ctx + 48, e);
        }
        const V lim = umin(next + ldq(s, ctx + 112), ldq(s, ctx + 64));
        stq(s, ctx + 32, lim);
        const u32 gtag = rd(s, ctx + 240);
        if (clgt(lim, next).p()) {
            const V ea = ldq(s, ctx + 144) + (next << 2);
            stq(s, ctx + 80, ea);
            wait_tag(s, gtag);
            mfc(s, b2.p(), ea.p(), ((lim - next) << 2).p(), gtag, 0x40);
        } else {
            wait_tag(s, gtag);
        }
    }
    void reach(u32 pos) {   // (the SPU code loops the same way: a position past the list's end would never return)
        for (int n = 0; !(end() > pos); n++) {
            if (n == 1 << 20) { LOG_E("w0 loop: list word %08x out of reach (end %08x)", pos, rd(s, ctx + 64)); return; }
            advance();
        }
    }
    void put(u32 pos, u32 v) { reach(pos); wr(s, buf() + (pos - first()) * 4, v); }
    // 0xB280(ctx, src, pos, n): n words from the local store at src into the list from word pos; its frame stores the
    // back chain (the caller's r1) at r1 - 48 (frame false: the same copy inline in 0xCA08, 0xCEC8)
    void copy(u32 src, u32 pos, u32 n, bool frame = true) {
        const u32 r1 = s.pref(1);
        if (frame) stq(s, r1 - 48, V{s.gpr[1].pi});
        while (n) {
            reach(pos);
            const u32 e = end(), stop = e > pos + n ? pos + n : e, k = stop - pos;
            ls_copy(s, buf() + (pos - first()) * 4, src, k * 4);
            src += k * 4; pos += k; n -= k;
        }
    }
};

// The streams of object records (types 4 / 5 and 0xCA08): byte positions, two buffers in turn, fetched ahead.
// Context at c = r1 + 0x710: +0 first position in the buffer, +16 its end, +32 end of what is fetched, +48 end of the
// stream, +64 window size, +80 buffer, +96 base (main-memory address of position 0), +128 toggle, +144 tag, +160 the
// two buffers. (The cursor some commands keep is word 0 of c - 16.)
struct InStream {
    SPUThread& s;
    u32 c;
    u32 first() const { return rd(s, c); }
    u32 end() const { return rd(s, c + 16); }
    u32 buf() const { return rd(s, c + 80); }
    // 0xD020 (and its copies 0xD178, 0x7788, 0x7D60, 0x8698): the buffer fetched becomes current, the next one is fetched
    void advance() {
        const V oe = ldq(s, c + 16), ne = ldq(s, c + 32), t = ldq(s, c + 128), tn = t ^ splat(1);
        stq(s, c, oe);
        stq(s, c + 16, ne);
        stq(s, c + 128, tn);
        const u32 a = c + 160 + 4 * t.p();
        stq(s, c + 80, rotqby(ldq(s, a), a));
        const V nn = umin(ne + ldq(s, c + 64), ldq(s, c + 48));
        stq(s, c + 32, nn);
        const u32 tag = rd(s, c + 144);
        wait_tag(s, tag);
        if (clgt(nn, ne).p()) {
            const u32 b = c + 160 + 4 * tn.p();
            mfc(s, rotqby(ldq(s, b), b).p(), (ne + ldq(s, c + 96)).p(), (nn - ne).p(), tag, 0x40);
        }
    }
    // n bytes from position p to the local store at dst
    void read(u32 p, u32 dst, u32 n) {
        while (n) {
            for (int k = 0; !(end() > p); k++) {
                if (k == 1 << 20) { LOG_E("w0 loop: stream position %08x out of reach", p); return; }
                advance();
            }
            const u32 e = end(), stop = e > p + n ? p + n : e, k = stop - p;
            ls_copy(s, dst, buf() + (p - first()), k);
            dst += k; p += k; n -= k;
        }
    }
};
// The output stream of object data (out2): context at c = r1 + 0x8A0: +0 first position in the buffer, +16 its end, +32
// put back up to, +48 end of the stream, +64 the last put's address, +80 window size, +96 buffer, +112 mode (0 here),
// +128 base address, +160 toggle, +176 tag, +192 the two buffers. The cursor: word 0 of r1 + 0x890.
struct OutStream {
    SPUThread& s;
    u32 c;
    u32 first() const { return rd(s, c); }
    u32 end() const { return rd(s, c + 16); }
    u32 buf() const { return rd(s, c + 96); }
    // 0xD2D0 (0x9848, 0x8E48): the buffer is put back, the other one takes the next window
    void advance() {
        const V oe = ldq(s, c + 16), put = ldq(s, c + 32);
        stq(s, c, oe);
        stq(s, c + 16, umin(oe + ldq(s, c + 80), ldq(s, c + 48)));
        if (clgt(oe, put).p()) {
            const V ea = put + ldq(s, c + 128);
            stq(s, c + 64, ea);
            const u32 tag = rd(s, c + 176), a = c + 192 + 4 * rd(s, c + 160);
            wait_tag(s, tag);
            mfc(s, rotqby(ldq(s, a), a).p(), ea.p(), (oe - put).p(), tag, 0x20);
            stq(s, c + 32, ldq(s, c));
        }
        const V tn = ldq(s, c + 160) ^ splat(1);
        stq(s, c + 160, tn);
        const u32 b = c + 192 + 4 * tn.p();
        stq(s, c + 96, rotqby(ldq(s, b), b));
    }
    // n bytes from the local store at src to position p
    void write(u32 p, u32 src, u32 n) {
        while (n) {
            for (int k = 0; !(end() > p); k++) {
                if (k == 1 << 20) { LOG_E("w0 loop: output position %08x out of reach", p); return; }
                advance();
            }
            const u32 e = end(), stop = e > p + n ? p + n : e, k = stop - p;
            ls_copy(s, buf() + (p - first()), src, k);
            src += k; p += k; n -= k;
        }
    }
};

// 8 bytes (BE words 0 and 1 of v) at a & ~7: `lqx; cdx; shufb; stqx`
FORCE_INLINE void wr64(SPUThread& s, u32 a, const V& v) {
    a &= ~7u;
    wr(s, a, v.p());
    wr(s, a + 4, (u32)_mm_extract_epi32(v.v, 2));
}
// The geometry jobs' list (8-byte elements, by index) at c = r1 + 0x7C0: +0 first index in the buffer, +16 its end, +32
// put back up to, +48 end of the list, +64 the last put's address, +80 window size, +96 buffer, +112 address of the 8
// bytes a new buffer is filled with (0: left as it is), +128 base address, +160 toggle, +176 tag, +192 the two buffers
struct ElemStream {
    SPUThread& s;
    u32 c;
    // 0xDB80: the buffer is put back, the other one (filled) takes the next window
    void advance() {
        const V oe = ldq(s, c + 16), put = ldq(s, c + 32);
        stq(s, c, oe);
        stq(s, c + 16, umin(oe + ldq(s, c + 80), ldq(s, c + 48)));
        if (clgt(oe, put).p()) {
            const V ea = ldq(s, c + 128) + (put << 3);
            stq(s, c + 64, ea);
            const u32 tag = rd(s, c + 176), a = c + 192 + 4 * rd(s, c + 160);
            wait_tag(s, tag);
            mfc(s, rotqby(ldq(s, a), a).p(), ea.p(), ((oe - put) << 3).p(), tag, 0x20);
            stq(s, c + 32, ldq(s, c));
        }
        const V tn = ldq(s, c + 160) ^ splat(1);
        stq(s, c + 160, tn);
        const u32 b = c + 192 + 4 * tn.p();
        const V buf = rotqby(ldq(s, b), b);
        stq(s, c + 96, buf);
        if (!rd(s, c + 112)) return;
        u32 d = buf.p();
        for (u32 i = 0, n = rd(s, c + 80); i < n; i++, d += 8) {
            const u32 fp = rd(s, c + 112);
            wr64(s, d, rotqby(ldq(s, fp), fp));
        }
        s.instructions += 10 * rd(s, c + 80);
    }
    void put(u32 idx, const V& e) {
        for (int k = 0; !(rd(s, c + 16) > idx); k++) {
            if (k == 1 << 20) { LOG_E("w0 loop: element %08x out of reach", idx); return; }
            advance();
        }
        wr64(s, rd(s, c + 96) + (idx - rd(s, c)) * 8, e);
    }
};
// `cwd` / `chd` .. controls: the size-byte element at a & (16 - size) gets the source's preferred element
FORCE_INLINE V ins_ctrl(u32 a, int size) {
    const u32 pos = a & (16 - size) & 15;
    u8 b[16];
    for (u32 i = 0; i < 16; i++)
        b[15 - i] = (u8)(i >= pos && i < pos + size ? i - pos + (size == 1 ? 3 : size == 2 ? 2 : 0) : 0x10 + i);
    V r;
    memcpy(&r.v, b, 16);
    return r;
}

// shufb as spu_ops.h has it (register file layout)
FORCE_INLINE V shufb(V va, V vb, V vc) {
    const __m128i a = va.v, b = vb.v, c = vc.v;
    const __m128i x = _mm_xor_si128(_mm_and_si128(c, _mm_set1_epi8(0x1F)), _mm_set1_epi8(15));
    const __m128i top = _mm_and_si128(c, _mm_set1_epi8((char)0x80));
    const __m128i ia = _mm_or_si128(_mm_add_epi8(x, _mm_set1_epi8(0x70)), top);
    const __m128i ib = _mm_or_si128(_mm_add_epi8(_mm_xor_si128(x, _mm_set1_epi8(0x10)), _mm_set1_epi8(0x70)), top);
    __m128i r = _mm_or_si128(_mm_shuffle_epi8(a, ia), _mm_shuffle_epi8(b, ib));
    const __m128i hi = _mm_cmpgt_epi8(_mm_set1_epi8((char)0xC0), c);
    const __m128i sp = _mm_andnot_si128(hi, _mm_cmpgt_epi8(_mm_setzero_si128(), c));
    if (__builtin_expect(!_mm_testz_si128(sp, sp), 0)) {
        const __m128i e = _mm_and_si128(c, _mm_set1_epi8((char)0xE0));
        const __m128i v = _mm_or_si128(_mm_cmpeq_epi8(e, _mm_set1_epi8((char)0xC0)),
                                       _mm_and_si128(_mm_cmpeq_epi8(e, _mm_set1_epi8((char)0xE0)), _mm_set1_epi8((char)0x80)));
        r = _mm_blendv_epi8(r, v, sp);
    }
    return {r};
}

// 0x6570 - 0x6730: the sphere around the box (centre at r1 + 1008, half extents at r1 + 1024) entirely behind one of the
// six planes (0xE100, 16 bytes each, w = distance). SPU float arithmetic as spu_ops.h does it: each result saturated.
FORCE_INLINE __m128 sat(__m128 x) { return _mm_max_ss(_mm_min_ss(x, _mm_set_ss(FLT_MAX)), _mm_set_ss(-FLT_MAX)); }
FORCE_INLINE __m128 fw(const V& x, int k) {   // BE word k as a float in lane 0
    u32 w;
    switch (k) { case 0: w = (u32)_mm_extract_epi32(x.v, 3); break; case 1: w = (u32)_mm_extract_epi32(x.v, 2); break;
                 case 2: w = (u32)_mm_extract_epi32(x.v, 1); break; default: w = (u32)_mm_extract_epi32(x.v, 0); }
    return _mm_castsi128_ps(_mm_cvtsi32_si128((int)w));
}
FORCE_INLINE __m128 fm(__m128 a, __m128 b) { return sat(_mm_mul_ss(a, b)); }
FORCE_INLINE __m128 fa(__m128 a, __m128 b) { return sat(_mm_add_ss(a, b)); }
bool box_outside(const SPUThread& s, u32 r1) {
    const V c = ldq(s, r1 + 1008), e = ldq(s, r1 + 1024);
    const __m128 len2 = fa(fa(fm(fw(e, 0), fw(e, 0)), fm(fw(e, 1), fw(e, 1))), fm(fw(e, 2), fw(e, 2)));
    // frsqest (exact here), fi (the identity), one Newton step, times len2: the radius (0 unless len2 > 0)
    const __m128 abs = _mm_and_ps(len2, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)));
    const __m128 y = sat(_mm_div_ss(_mm_set_ss(1.0f), _mm_sqrt_ss(abs)));
    __m128 t = sat(fnma_ss(len2, fm(y, y), _mm_set_ss(1.0f)));
    t = sat(fma_ss(t, fm(y, _mm_set_ss(0.5f)), y));
    const float r = _mm_cvtss_f32(len2) > 0.0f ? _mm_cvtss_f32(fm(t, len2)) : 0.0f;
    for (u32 k = 0; k < 6; k++) {
        const V p = ldq(s, 0xE100 + 16 * k);
        const __m128 d = fa(fa(fa(fm(fw(p, 0), fw(c, 0)), fm(fw(p, 1), fw(c, 1))), fm(fw(p, 2), fw(c, 2))), fw(p, 3));
        if (0.0f > _mm_cvtss_f32(fa(_mm_set_ss(r), d))) return true;
    }
    return false;
}

// ------------------------------------------------------------------ the loop
const bool g_w0_tex = !(getenv("F1CE_W0_TEX") && atoi(getenv("F1CE_W0_TEX")) == 0);   // (debug: type 3 to the SPU code)
const bool g_w0_obj = !(getenv("F1CE_W0_OBJ") && atoi(getenv("F1CE_W0_OBJ")) == 0);   // (debug: types 4 / 5 to it)
const bool g_w0_build = !(getenv("F1CE_W0_BUILD") && atoi(getenv("F1CE_W0_BUILD")) == 0);   // (debug: its 0xCA08)
struct Loop {
    SPUThread& s;
    u32 r1;
    V reg(int r) const { return {s.gpr[r].pi}; }
    void set(int r, V x) { s.gpr[r].pi = x.v; }
    // 0x5454 (0x6734 sets r83 to 1 first): the next command, or the loop's end
    void next() {
        set(92, reg(92) + splat(1));
        s.pc = rd(s, r1 + 1524) > reg(92).p() ? 0x524C : 0x5468;
    }
    // 0x9E04: the records of the next window (waits for them; fetches the ones after into the other buffer)
    void refill() {
        const V r91 = reg(91), r84 = reg(84), r90 = reg(90);
        const V r5 = umin(r84 + splat(64), reg(85));
        const u32 a = (r91 << 2).p() + r1 + 32;
        const V r88 = rotqby(ldq(s, a + 1744), a), r91n = r91 ^ splat(1);
        wait_tag(s, r90.p());
        if (clgt(r5, r84).p()) {
            const u32 b = (r91n << 2).p() + r1 + 32;
            mfc(s, rotqby(ldq(s, b + 1744), b).p(), (reg(89) + (r84 << 5)).p(), ((r5 - r84) << 5).p(), r90.p(), 0x40);
        }
        set(91, r91n);
        set(88, r88);
        set(87, reg(86));
        set(86, r84);
        set(84, r5);
        s.pc = 0x524C;
    }
    // 0x537C / 0x91D8: words (rec[+4] >> 2) + 2 and + 3 of the list become 0x00041E98, 0 (the draw there disabled)
    void disable(u32 rec) {
        CmdList l{s, r1 + 0x970};
        l.put((qword(s, rec + 4) >> 2) + 2, 0x00041E98);
        l.put((qword(s, rec + 4) >> 2) + 3, 0);
        set(83, splat(0));
        next();
    }
    // type 0 (0x5940): rec[+12] quadwords from rec[+8] through the cache (into 0xC1E0 + r126) to word rec[+4] >> 2
    bool cmd0(u32 rec) {
        const u32 src = qword(s, rec + 8), n = qword(s, rec + 12), pos = qword(s, rec + 4) >> 2;
        CmdList l{s, r1 + 0x970};
        if (src == rd(s, r1 + 1576)) { l.copy(r1 + 0x5A0, pos, 0x10); next(); return true; }
        if (src == rd(s, r1 + 1580)) { l.copy(r1 + 0x5E0, pos, 4); next(); return true; }
        if (n > 0x400) return false;
        const u32 words = (n << 4) >> 2, buf = 0xC1E0 + reg(126).p();
        Cache c{s, reg(80).p()};
        for (u32 i = 0; i < words; i++) wr(s, buf + 4 * i, c.word(src + 4 * i));
        l.copy(buf, pos, n << 2);
        next();
        s.instructions += 60 + 32 * words;
        return true;
    }
    // type 1 (0x5BBC): the fragment program fetched last (patched by type 2 commands since) goes to its place in the
    // output (word 0 of 0x10190: one was fetched; it waits for that get unless a constant did: 0x101A0); the toggle at
    // 0x10180 flips, the next program (rec[+8], rec[+12] bytes) is fetched to the buffer 0xA180 + r126 + 4 KB * toggle,
    // its place in the output is r97 aligned to 64 (tables 0xA160 / 0xA170 + r126: sizes / addresses), and its RSX
    // offset (from r1 + 1536 words 1, 2: offset and address of the output) | 1 goes to list word r82 = rec[+4] / 4 + 1
    bool cmd1(u32 rec) {
        const u32 img = reg(126).p(), sizes = 0xA160 + img, eas = 0xA170 + img, bufs = 0xA180 + img, tag = reg(93).p();
        if (s.ls[0x10190]) {
            if (!s.ls[0x101A0]) wait_tag(s, tag);
            const u32 t = rd(s, 0x10180);
            mfc(s, (t << 12) + bufs, qword(s, eas + 4 * t), qword(s, sizes + 4 * t), tag, 0x20);
        }
        const V at = (reg(97) + splat(63)) & splat(0xFFFFFFC0u), tq = ldq(s, 0x10180) ^ splat(1);
        stq(s, 0x10180, tq);
        const u32 t = tq.p();
        const V size = rotqby(ldq(s, rec + 12), rec + 12);
        wr(s, eas + 4 * t, at.p());
        set(97, size + at);
        wr(s, sizes + 4 * t, size.p());
        mfc(s, (t << 12) + bufs, qword(s, rec + 8), size.p(), tag, 0x40);
        const V r82 = (rotqby(ldq(s, rec + 4), rec + 4) >> 2) + splat(1);
        set(82, r82);
        const u32 val = (rd(s, r1 + 1540) + (at.p() - rd(s, r1 + 1544))) | 1;
        CmdList l{s, r1 + 0x970};
        for (int n = 0; !(l.end() > r82.p()) && n < (1 << 20); n++) {   // (0x7E94: 0xAA18 called, its frame's back chain)
            stq(s, r1 - 48, V{s.gpr[1].pi});
            l.advance();
        }
        wr(s, l.buf() + (r82.p() - l.first()) * 4, val);
        stq(s, 0x10190, splat(0x01000000));
        stq(s, 0x101A0, splat(0));
        next();
        s.instructions += 110;
        return true;
    }
    // type 2 (0x5DB8): the four words at rec[+12] (through the cache; the source named at r1 + 1580 is the copy at
    // r1 + 1504) via r1 + 928, halfwords swapped, to byte rec[+8] of the program fetched last (after its get, tag r93);
    // 0x101A0 notes that a constant was patched
    bool cmd2(u32 rec) {
        const u32 off = qword(s, rec + 8), src = qword(s, rec + 12), tmp = r1 + 928;
        if (src == rd(s, r1 + 1580)) {
            stq(s, tmp, ldq(s, r1 + 1504));
        } else {
            Cache c{s, reg(80).p()};
            for (u32 k = 0; k < 4; k++) wr(s, tmp + 4 * k, c.word(src + 4 * k));
        }
        wait_tag(s, reg(93).p());
        const u32 dst = (rd(s, 0x10180) << 12) + off + 0xA180 + reg(126).p();
        for (u32 k = 0; k < 4; k++) { const u32 v = rd(s, tmp + 4 * k); wr(s, dst + 4 * k, v << 16 | v >> 16); }
        stq(s, 0x101A0, splat(0x01000000));
        next();
        s.instructions += 160;
        return true;
    }
    // type 3 (0x7494): texture unit rec[+8] gets the texture rec[+12]: 15 words (0x754C: SET_TEXTURE_OFFSET.. with the
    // first 8 words of its descriptor, CONTROL3, TEX_COORD_CONTROL and 0x1D00 of the unit with the last 3) via r1 + 0x440
    // to list word rec[+4] >> 2. The descriptors are cached in 32 entries of 64 bytes at r95 (+0 the 11 words, +0x2C
    // the texture's record, +0x30 the key, +0x34 uses; counters r95 + 0x804 / 0x808 / 0x80C / 0x810, tag r95 + 0x800,
    // offsets into the record r95 + 0x814 / 0x818 / 0x81C / 0x820). A key not cached (0x7FF0): the word at the key (its
    // line to 0xC800 + r126) is the texture's record; an entry for that record takes the key, else the least used entry
    // gets a new descriptor: the record's lines (0xC780 / 0xC700 + r126) give its address (another one when the first
    // word is 0), 256 bytes of it to r101.
    bool cmd3(u32 rec) {
        const u32 tab = reg(95).p();
        if ((tab | r1) & 15) return false;   // (the counters' word slots come from r1, their quadwords from r95)
        const u32 unit = qword(s, rec + 8), key = qword(s, rec + 12), img = reg(126).p();
        u32 e = ~0u;
        for (u32 i = 0; i < 32 && e == ~0u; i++) if (qword(s, tab + 64 * i + 48) == key) e = tab + 64 * i;
        if (e != ~0u) {
            wr(s, tab + 0x80C, rd(s, tab + 0x80C) + 1);
            wr(s, e + 52, rd(s, e + 52) + 1);
            s.instructions += 100;
        } else {
            wr(s, tab + 0x810, rd(s, tab + 0x810) + 1);
            mfc(s, 0xC800 + img, key & ~127u, 0x80, rd(s, tab + 0x800), 0x40);
            wait_tag(s, rd(s, tab + 0x800));
            const u32 tex = qword(s, 0xC800 + img + (key & 127));
            u32 victim = 0, least = ~0u, i = 0;
            for (; i < 32; i++) {
                if (qword(s, tab + 64 * i + 0x2C) == tex) break;
                const u32 n = qword(s, tab + 64 * i + 0x34);
                if (least > n) { least = n; victim = i; }
            }
            if (i < 32) {
                e = tab + 64 * i;
                wr(s, tab + 0x804, rd(s, tab + 0x804) + 1);
                wr(s, e + 52, rd(s, e + 52) + 1);
            } else {
                wr(s, tab + 0x808, rd(s, tab + 0x808) + 1);
                const u32 a = tex + rd(s, tab + 0x814), b = tex + rd(s, tab + 0x818), l1 = 0xC780 + img, l2 = 0xC700 + img;
                mfc(s, l1, a & ~127u, 0x80, rd(s, tab + 0x800), 0x40);
                mfc(s, l2, b & ~127u, 0x80, rd(s, tab + 0x800), 0x40);
                wait_tag(s, rd(s, tab + 0x800));
                u32 w = qword(s, l1 + (a & 127));
                if (!w) {
                    const u32 c = qword(s, l2 + (b & 127)) + rd(s, tab + 0x81C);
                    mfc(s, l1, c & ~127u, 0x80, rd(s, tab + 0x800), 0x40);
                    wait_tag(s, rd(s, tab + 0x800));
                    w = qword(s, l1 + (c & 127));
                }
                const u32 d = w + rd(s, tab + 0x820), desc = reg(101).p();
                mfc(s, desc, d & ~127u, 0x100, rd(s, tab + 0x800), 0x40);
                wait_tag(s, rd(s, tab + 0x800));
                e = tab + 64 * victim;
                for (u32 k = 0; k <= 0x28; k += 4) wr(s, e + k, qword(s, desc + (d & 127) + k));
                wr(s, e + 0x2C, tex);
                wr(s, e + 0x30, 0);
                wr(s, e + 0x34, 1);
            }
            wr(s, e + 0x30, key);
            s.instructions += 400;
        }
        const u32 blk = r1 + 0x440;
        u32 w[15];
        w[0] = ((unit << 5) + 0x1A00) | 0x00200000;
        for (u32 k = 0; k < 8; k++) w[1 + k] = qword(s, e + 4 * k);
        w[9] = ((unit << 2) + 0x1840) | 0x00040000;
        w[10] = qword(s, e + 32);
        w[11] = ((unit << 2) + 0xB00) | 0x00040000;
        w[12] = qword(s, e + 36);
        w[13] = ((unit << 2) + 0x1D00) | 0x00040000;
        w[14] = qword(s, e + 40);
        for (u32 k = 0; k < 15; k++) wr(s, blk + 4 * k, w[k]);
        CmdList{s, r1 + 0x970}.copy(blk, qword(s, rec + 4) >> 2, 15);
        next();
        return true;
    }
    // types 4 / 5 need the out2 stream in mode 0 (its other mode, never seen, is left to the SPU code)
    bool out2_plain() const { return rd(s, r1 + 0x8A0 + 112) == 0; }
    // the out2 cursor moved on until its address is a multiple of `align` (word 0 of r1 + 0x890); returns it
    u32 out2_align(u32 align) {
        const u32 cur = rd(s, r1 + 0x890), ea = rd(s, r1 + 0x8A0 + 128) + cur;
        const u32 at = cur + (((ea + align - 1) & (0u - align)) - ea);
        wr(s, r1 + 0x890, at);
        return at;
    }
    // type 4 (0x7088): an object's transform: 80 bytes at stream position rec[+8] to r1 + 0x550 (the stream starts over
    // at rec[+8] when that is outside what it holds or fetches: 0x7110), 32 bytes at rec[+20] to r1 + 0x3D0; the matrix
    // named by word 3 of r1 + 1376 (when not 0) to r1 + 0x480, transposed (row 3 = 0 0 0 1) to r1 + 0x4C0 and out to out2
    // at its cursor aligned to 16 (word 3 of r1 + 1376 becomes its address); rec[+12] bone matrices (3x4, from rec[+16])
    // to r99, each transposed with the row at 0xDDA0 into r98, and out to out2 aligned to 128 (their address to word 1)
    bool cmd4(u32 rec) {
        if (!out2_plain()) return false;
        InStream in{s, r1 + 0x710};
        const V pos = rotqby(ldq(s, rec + 8), rec + 8);
        const u32 bones = qword(s, rec + 12), bone_src = qword(s, rec + 16), pos2 = qword(s, rec + 20);
        u32 rel = pos.p() - rd(s, r1 + 1904);
        if (!(rel >= in.first() && rd(s, r1 + 1840) > rel)) {
            if (pos.p() != rd(s, r1 + 1904)) {
                const u32 tag = rd(s, r1 + 1952);
                wait_tag(s, tag);
                stq(s, r1 + 1824, splat(0));
                stq(s, r1 + 1808, splat(0));
                stq(s, r1 + 1904, pos);
                const V ne = umin(ldq(s, r1 + 1872), ldq(s, r1 + 1856));
                stq(s, r1 + 1840, ne);
                wait_tag(s, tag);
                if (ne.p()) mfc(s, qword(s, r1 + 1968 + 4 * rd(s, r1 + 1936)), pos.p(), ne.p(), tag, 0x40);
            }
            rel = pos.p() - rd(s, r1 + 1904);
        }
        wr(s, r1 + 1792, rel);
        in.read(rel, r1 + 0x550, 0x50);
        const u32 rel2 = pos2 - rd(s, r1 + 1904);
        wr(s, r1 + 1792, rel2);
        in.read(rel2, r1 + 0x3D0, 0x20);
        wr(s, r1 + 1792, rd(s, r1 + 1792) + 32);
        s.instructions += 200;
        OutStream out{s, r1 + 0x8A0};
        const V p0 = ldq(s, 0xDD80), p1 = ldq(s, 0xDD90);
        if (const u32 mtx = rd(s, r1 + 1376 + 12)) {
            mfc(s, r1 + 0x480, mtx, 0x40, reg(106).p(), 0x40);
            wait_mask(s, reg(104).p());
            const u32 at = out2_align(16);
            wr(s, r1 + 1376 + 12, at + rd(s, r1 + 0x8A0 + 128));
            const V m3 = {_mm_setr_epi32(0, -1, -1, -1)}, w3 = {_mm_setr_epi32(-1, 0, 0, 0)};
            V a = ldq(s, r1 + 1152) & m3, b = ldq(s, r1 + 1168) & m3, c = ldq(s, r1 + 1184) & m3;
            V d = selb(ldq(s, r1 + 1200), splat(0x3F800000), w3);
            const V t7 = shufb(a, c, p0), t5 = shufb(b, d, p1);
            a = shufb(a, c, p1);
            d = shufb(b, d, p0);
            stq(s, r1 + 1216, shufb(t7, d, p0));
            stq(s, r1 + 1232, shufb(t7, d, p1));
            stq(s, r1 + 1248, shufb(a, t5, p0));
            stq(s, r1 + 1264, shufb(a, t5, p1));
            out.write(at, r1 + 0x4C0, 0x40);
            wr(s, r1 + 0x890, rd(s, r1 + 0x890) + 64);
            s.instructions += 150;
        }
        if (bones) {
            const u32 at = out2_align(128);
            wr(s, r1 + 1376 + 4, at + rd(s, r1 + 0x8A0 + 128));
            const u32 src = reg(99).p(), dst = reg(98).p();
            mfc(s, src, bone_src, bones * 48, reg(106).p(), 0x40);
            wait_mask(s, reg(104).p());
            const V p2 = ldq(s, 0xDDA0);
            for (u32 k = 0; k < bones; k++) {
                for (u32 j = 0; j < 3; j++) stq(s, r1 + 0x410 + 16 * j, ldq(s, src + 48 * k + 16 * j));
                const V r9 = ldq(s, r1 + 1040), r5 = ldq(s, r1 + 1056), r4 = ldq(s, r1 + 1072);
                const V t2 = shufb(r9, r4, p1), t3 = shufb(r5, p2, p1), t4 = shufb(r9, r4, p0), t5 = shufb(r5, p2, p0);
                stq(s, dst + 64 * k, shufb(t4, t5, p0));
                stq(s, dst + 64 * k + 16, shufb(t4, t5, p1));
                stq(s, dst + 64 * k + 32, shufb(t2, t3, p0));
                stq(s, dst + 64 * k + 48, shufb(t2, t3, p1));
            }
            out.write(at, dst, bones * 64);
            wr(s, r1 + 0x890, rd(s, r1 + 0x890) + bones * 64);
            s.instructions += 60 + 50 * bones;
        }
        set(83, splat(1));
        next();
        return true;
    }
    // type 5 (0x72D4): the object record (0x44 bytes at stream position rec[+8]) to r1 + 0x500; then the object is
    // built by 0xCA08 (the generated code, entered with the registers the SPU code sets at 0x73AC - 0x7478: the record
    // pointer r81 as the loop head left it, the arguments r3 - r12, the return address 0x747C in r0)
    bool cmd5(u32 rec) {
        if (!out2_plain()) return false;
        InStream in{s, r1 + 0x710};
        const u32 rel = qword(s, rec + 8) - rd(s, r1 + 1904);
        wr(s, r1 + 1792, rel);
        in.read(rel, r1 + 0x500, 0x44);
        wr(s, r1 + 1792, rd(s, r1 + 1792) + 68);
        const V r1q = reg(1), r96 = reg(96), r81 = ((reg(92) - reg(87)) << 5) + reg(88);
        set(92, reg(92) + splat(1));
        set(96, r96 + splat(1));
        set(83, splat(1));
        out2_align(16);
        wr(s, r1 + 1376 + 8, rd(s, r1 + 1552 + 8));
        set(81, r81);
        const V pos = rotqby(ldq(s, r81.p() + 4), r81.p() + 4) >> 2;
        s.instructions += 80;
        if (!g_w0_build) {   // (debug: the SPU code's 0xCA08, entered with its arguments)
            set(3, r1q + splat(32 + 0x530));
            set(4, reg(100));
            set(5, r1q + splat(32 + 0x4E0));
            set(6, r1q + splat(32 + 0x3B0));
            set(7, r1q + splat(32 + 0x6E0));
            set(8, r1q + splat(32 + 0x950));
            set(9, r1q + splat(32 + 0x7A0));
            set(10, pos);
            set(11, r1q + splat(32 + 0x870));
            set(12, r96);
            set(0, V{_mm_setr_epi32(0, 0, 0, 0x747C)});
            s.pc = 0xCA08;
            if (!spu_native_call_w0(s, 0x747C)) return true;   // (stopped inside: the dispatcher goes on from s.pc)
        } else {
            build(r1q, r81, r96, pos);
        }
        s.pc = rd(s, r1 + 1524) > reg(92).p() ? 0x524C : 0x5468;
        return true;
    }
    // 0xCA08 for type 5: the object's data (stream position obj[+12], obj[+16] bytes) to 0x13B00 and its command words
    // (obj[+0], obj[+4] bytes) to 0x12B00; the data patched by 0xC838, 0xC598, 0xC790, 0xC8F0 (leaf functions run as
    // generated code, entered with the registers they read: their arguments, the frame r1, the return address r0); an
    // element (size, address of the data in out2) into the geometry jobs' list at the object's index; the data (with
    // 0x30 or 0x40 bytes more) out to out2 at its cursor, the command words into the list at word pos. Its frame (r1 -
    // 320) holds the registers it saves, as the caller had them.
    void build(const V& r1q, const V& r81, const V& index, const V& pos) {
        const u32 obj = r1 + 0x500, data = 0x13B00, words = 0x12B00;
        const V base = {_mm_setr_epi32((int)0xFFFF75E8, (int)0xFFFF75E8, (int)0xFFFF75E8, 0x4000)};   // its r126
        const V dq = splat(0xFB00) + base, r92 = r1q + splat(0x550), r83 = r1q + splat(0x500);
        stq(s, r1 - 288, reg(126)); stq(s, r1 - 208, reg(92)); stq(s, r1 - 16, reg(80)); stq(s, r1 - 48, reg(82));
        stq(s, r1 - 64, reg(83)); stq(s, r1 - 96, reg(85)); stq(s, r1 - 224, reg(93)); stq(s, r1 - 240, reg(94));
        stq(s, r1 - 256, reg(95)); stq(s, r1 - 272, reg(96)); stq(s, r1 + 16, V{_mm_setr_epi32(0, 0, 0, 0x747C)});
        stq(s, r1 - 32, r81); stq(s, r1 - 80, reg(84)); stq(s, r1 - 112, reg(86)); stq(s, r1 - 128, reg(87));
        stq(s, r1 - 144, reg(88)); stq(s, r1 - 160, reg(89)); stq(s, r1 - 176, reg(90)); stq(s, r1 - 192, reg(91));
        stq(s, r1 - 320, r1q);
        InStream in{s, r1 + 0x710};
        const u32 p1 = qword(s, obj + 12) - rd(s, r1 + 1904), n1 = qword(s, obj + 16);
        wr(s, r1 + 1792, p1);
        in.read(p1, data, n1);
        wr(s, r1 + 1792, rd(s, r1 + 1792) + n1);
        const V size = rotqby(ldq(s, obj + 16), obj), nw = rotqby(ldq(s, obj + 4), obj + 4);
        const V r90 = rotqby(ldq(s, obj + 8), obj + 8);
        const __m128i zero = _mm_setzero_si128();
        const V flag = {_mm_sub_epi32(zero, _mm_xor_si128(_mm_cmpeq_epi32(rotqby(ldq(s, obj + 0x18), obj + 0x18).v, zero),
                                                          _mm_set1_epi32(-1)))};
        const V out_n = selb(splat(0x40), splat(0x30), V{_mm_cmpeq_epi32(rotqby(ldq(s, obj + 0x1C), obj + 0x1C).v, zero)}) + size;
        const V list_ea = ldq(s, r1 + 0x970 + 160) + (pos << 2), out_ea = ldq(s, r1 + 0x8A0 + 128) + ldq(s, r1 + 0x890);
        const u32 p2 = qword(s, obj) - rd(s, r1 + 1904);
        wr(s, r1 + 1792, p2);
        in.read(p2, words, nw.p());
        wr(s, r1 + 1792, rd(s, r1 + 1792) + nw.p());
        s.instructions += 300;
        set(1, r1q - splat(320));
        auto call = [&](u32 fn, u32 ret) {
            set(0, V{_mm_setr_epi32(0, 0, 0, (int)ret)});
            s.pc = fn;
            if (!spu_native_call_w0(s, ret)) {
                static std::atomic<int> n{0};
                if (n++ < 10) LOG_E("w0 loop: 0x%05x stopped at %05x", fn, s.pc);
            }
        };
        set(3, dq); set(4, r92); set(5, r83);
        call(0xC838, 0xCCF8);
        set(3, dq); set(4, size); set(5, reg(100)); set(6, r1q + splat(0x3D0)); set(7, flag); set(8, list_ea); set(9, nw);
        set(10, r90);
        call(0xC598, 0xCD28);
        set(3, r92); set(4, r83); set(5, dq); set(6, size); set(7, out_ea);
        call(0xC790, 0xCD58);
        set(3, dq); set(4, size); set(5, out_ea); set(6, r83);
        call(0xC8F0, 0xCD70);
        set(1, r1q);
        // 0xCD70: the element: size and flags with the 0xDD60 / 0xDD70 masks, halfword 1 = 1, word 1 = data address - 48
        V e = {_mm_andnot_si128(ldq(s, 0xDD60).v, size.v)};
        e = selb(e, V{_mm_setr_epi32(0, 0, 0, 0x00300000)}, ldq(s, 0xDD70));
        e = shufb(splat(1), e, ins_ctrl(r1 - 320 + 2, 2));
        e = shufb(size + out_ea - splat(48), e, ins_ctrl(r1 - 320 + 4, 4));
        ElemStream{s, r1 + 0x7C0}.put(index.p(), e);
        OutStream out{s, r1 + 0x8A0};
        out.write(rd(s, r1 + 0x890), data, out_n.p());
        wr(s, r1 + 0x890, rd(s, r1 + 0x890) + out_n.p());
        if (const u32 n = nw.p() >> 2) CmdList{s, r1 + 0x970}.copy(words, pos.p(), n, false);
        s.instructions += 120;
    }
    // type 6 (0x52C8): the 128-byte line of rec[+8] to r102 (tag r106; waits for the mask r104); its word at rec[+8]
    // tested against rec[+12]
    bool cmd6(u32 rec) {
        const u32 ea = qword(s, rec + 8), mask = qword(s, rec + 12), line = reg(102).p();
        mfc(s, line, ea & ~127u, 0x80, reg(106).p(), 0x40);
        wait_mask(s, reg(104).p());
        s.instructions += 60;
        if (mask & qword(s, line + (ea & 127))) { disable(rec); return true; }
        set(83, splat(1));
        next();
        return true;
    }
    // type 7 (0x64D8): the box record (32 bytes at rec[+8]) to r1 + 0x3F0
    bool cmd7(u32 rec) {
        if (!(reg(83).p() & 0xFF)) { next(); return true; }
        mfc(s, r1 + 0x3F0, qword(s, rec + 8), 0x20, reg(106).p(), 0x40);
        wait_mask(s, reg(104).p());
        s.instructions += 150;
        if (box_outside(s, r1)) { disable(rec); return true; }
        set(83, splat(1));
        next();
        return true;
    }
};


// one pass of the loop from its head: false (nothing done) when the SPU code must run it
bool w0_step(SPUThread& s) {
    if (s.interrupts && (s.event_stat & s.event_mask)) return false;
    Loop L{s, s.pref(1)};
    if (!clgt(L.reg(86), L.reg(92)).p()) { L.refill(); s.instructions += 40; return true; }
    const u32 rec = ((L.reg(92) - L.reg(87)) << 5).p() + L.reg(88).p(), t = qword(s, rec) - 1;
    s.instructions += 16;
    bool done;
    switch (t) {
        case 0: done = L.cmd0(rec); break;
        case 1: done = L.cmd1(rec); break;
        case 2: done = L.cmd2(rec); break;
        case 3: done = g_w0_tex && L.cmd3(rec); break;
        case 4: case 5:
            if (!(L.reg(83).p() & 0xFF)) { L.next(); done = true; break; }
            done = g_w0_obj && (t == 4 ? L.cmd4(rec) : L.cmd5(rec));
            break;
        case 6: done = L.cmd6(rec); break;
        case 7: done = L.cmd7(rec); break;
        default:
            done = t > 9;
            if (done) L.next();
    }
    if (t < 16) (done ? g_w0_native : g_w0_declined)[16 + t].fetch_add(1, std::memory_order_relaxed);
    return done;
}

const bool g_w0_loop = !(getenv("F1CE_W0_LOOP") && atoi(getenv("F1CE_W0_LOOP")) == 0);
// dead at the loop head and at its end (tools/spu_live.py): r0 (the link register of the calls), r2 - r79, r81, r103
constexpr u64 k_dead_lo = ~2ull, k_dead_hi = 0xFFFFull | 1ull << (81 - 64) | 1ull << (103 - 64);
}  // namespace

bool spu_skip_w0_loop(SPUThread& s) {
    if (!g_w0_loop) return false;
    const u64 tl0 = g_w0tl.load(std::memory_order_relaxed) ? __rdtsc() : 0;   // (timeline: steps, CPU / wall time)
    const u64 cpu0 = tl0 ? w0tl_thread_ns() : 0;
    u32 steps = 0;
    for (;; steps++) {
        w0_maybe_check(s, 16, w0_step, 0, k_dead_lo, k_dead_hi, true);
        if (!w0_step(s)) {
            if (tl0) w0tl('L', s.id, steps, 0, (u32)(w0tl_thread_ns() - cpu0), w0tl_ns(__rdtsc() - tl0));
            return false;
        }
        if (s.pc != 0x524C) {
            if (tl0) w0tl('L', s.id, steps + 1, 1, (u32)(w0tl_thread_ns() - cpu0), w0tl_ns(__rdtsc() - tl0));
            return true;
        }
    }
}

// The job's two clearing loops, all iterations but the last in bulk (the SPU code runs that one and leaves every register
// as it would; both helpers sit at their loop's head, so they are called again there and decline):
// 0x4120 (start-up: the image's .bss, r3 + r126 up to r4 + r126, one quadword of r5 per pass, while r4 > r3)
namespace {
bool w0_bss(SPUThread& s) {
    const u32 from = s.pref(3), to = s.pref(4), n = to > from + 16 ? (to - from + 15) / 16 : 1;
    if (n < 2 || n > 0x4000) return false;
    const V v = V{s.gpr[5].pi};
    for (u32 i = 0; i + 1 < n; i++) stq(s, from + s.pref(126) + 16 * i, v);
    s.gpr[3].pi = _mm_add_epi32(s.gpr[3].pi, _mm_set1_epi32((int)(16 * (n - 1))));
    s.instructions += 4 * (n - 1);
    s.pc = 0x4120;
    return true;
}
// 0x5158 (before the loop: the cache's tags, r80 + r7 on, 20 bytes per set, r8 counting up to r10; each of the four tag
// words gets r9's word)
bool w0_tags(SPUThread& s) {
    const u32 n = s.pref(10) - s.pref(8);
    if (n < 2 || n > 512) return false;
    const u32 base = s.pref(80) + s.pref(7), v = s.pref(9);
    for (u32 k = 0; k + 1 < n; k++)
        for (u32 w = 0; w < 4; w++) wr(s, base + 20 * k + 4 * w, v);
    s.gpr[7].pi = _mm_add_epi32(s.gpr[7].pi, _mm_set1_epi32((int)(20 * (n - 1))));
    s.gpr[8].pi = _mm_add_epi32(s.gpr[8].pi, _mm_set1_epi32((int)(n - 1)));
    s.instructions += 34 * (n - 1);
    s.pc = 0x5158;
    return true;
}
}  // namespace
// (checked against the SPU code to the loop's exit)
bool spu_skip_w0_bss(SPUThread& s) {
    if (!g_w0_loop) return false;
    w0_maybe_check(s, 17, w0_bss, 0x4130, 0, 0, false);
    const bool done = w0_bss(s);
    if (done && g_w0tl.load(std::memory_order_relaxed)) {   // (the job's PM slot: queue, index)
        const u32 info = 0x1430 + (s.ls32(0x12E0) & 3) * 32;
        w0tl('S', s.id, s.ls32(info), s.ls32(info + 8) & 0xFFFF, 0, 0);
    }
    return done;
}
bool spu_skip_w0_tags(SPUThread& s) {
    if (!g_w0_loop) return false;
    w0_maybe_check(s, 18, w0_tags, 0x5198, 0, 0, false);
    return w0_tags(s);
}
