// Covered mesh pieces (98% of the geometry jobs) without the SPU's local store: the job's inputs are read where they lie
// in guest memory, and the three things it leaves there are written directly: indices in the ring, one RSX command block
// and the completion record. Same results as the job in the local store (geom_native_job.cpp for the cull, geom_op0.cpp
// for the output), which stays for every other job; F1CE_GEOM_DIRECT=2 compares the two (hle_geom.cpp).
// Layouts: GEOMETRY_JOB.md, "Straight from guest memory".
#include "geom_direct.h"

#include <algorithm>
#include <cfloat>
#include <cstring>

void line_written(u32 ea);   // core.cpp: a write under the line's lock

namespace {
inline u32 be32(const u8* p) { u32 v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
inline void put32(u8* p, u32 v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
}  // namespace

// ------------------------------------------------------------------ the job's inputs

bool geom_direct_parse(u32 e0, u32 e1, GeomPiece& d) {
    if (e0 != 0x00300001) return false;
    // the descriptor: ten constant words, word 6 = list size and a free bit, word 7 = the gather list of buffer set 1
    static const u32 want[12] = {0x00000200, 0x103C0100, 0x00000220, 0x58200100, 0x3B00A400, 0x100A1280,
                                 0x0000C420, 0, 0x00000600, 0x00000003, 0x00000A00, 0};
    static const u32 mask[12] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, 0x1FFFF, 0, ~0u, ~0u, ~0u, ~0u};
    const u8* q = gmem(e1);
    u32 diff = 0;
    for (int i = 0; i < 12; i++) diff |= (be32(q + 4 * i) ^ want[i]) & mask[i];
    if (diff) return false;
    const u32 n = (be32(q + 24) >> 18) * 2;
    if (n < 6 || n > 16) return false;
    const u32 list = be32(q + 28) & ~15u;
    if (list < 0x10000) return false;
    const u8* l = gmem(list);
    u32 at[16], size[16], ea[16], ne = 0, total = 0, bad = 0;
    for (u32 i = 0; i < n; i++) {
        const u32 s = be32(l + 8 * i), a = be32(l + 8 * i + 4);
        if (!s) continue;
        bad |= (s >> 15) | (s & 15) | (a & 15) | (u32)(a < 0x10000);
        at[ne] = total; size[ne] = s; ea[ne] = a; ne++;
        total += s;
    }
    if (bad || ne < 6 || size[0] != 0x100 || size[1] != 0x30 || size[2] != 0x70) return false;
    const auto map = [&](u32 off, u32 len) -> const u8* {   // an offset into set 1, also across elements that touch
        for (u32 i = 0; i < ne; i++) {
            if (off < at[i] || off >= at[i] + size[i]) continue;
            for (u32 j = i; at[j] + size[j] < off + len; j++)
                if (j + 1 >= ne || ea[j] + size[j] != ea[j + 1]) return nullptr;
            return gmem(ea[i] + off - at[i]);
        }
        return nullptr;
    };
    // the command stream (the same reading as geom_nj_kept; at most 16 commands of 4 halfwords: inside its 0x100 bytes)
    const u8* c = gmem(ea[0]);
    u32 nv = 0, pos = 0, tri = 0, nt = 0, p14 = 0, p15 = 0;
    u64 seen = 0;
    bool ok9 = false;
    for (u32 i = 1, guard = 0; guard < 16; guard++) {
        const u32 op = c[2 * i];
        const auto arg = [&](u32 k) { return (u32)(c[2 * (i + k)] << 8 | c[2 * (i + k) + 1]); };
        u32 len;
        switch (op) {
            case 0: case 30: case 35: case 37: len = 1; break;
            case 4: len = 2; break;
            case 6: len = 3; nv = arg(1); break;
            case 8: len = 3; break;
            case 9: len = 4; pos = arg(1); ok9 = arg(2) == 1; break;
            case 12: len = 4; tri = arg(1); nt = arg(2); break;
            case 14: len = 2; p14 = arg(1); break;
            case 15: len = 2; p15 = arg(1); break;
            default: return false;
        }
        seen |= 1ull << op;
        if (op == 0) break;
        i += len;
    }
    constexpr u64 need = 1ull << 0 | 1ull << 4 | 1ull << 6 | 1ull << 8 | 1ull << 9 | 1ull << 12 | 1ull << 14 | 1ull << 30 | 1ull << 35 | 1ull << 37;
    if ((seen & need) != need || !ok9 || !nv || nv > GEOM_DIRECT_MAX_VERT || !nt || nt > GEOM_DIRECT_MAX_TRI) return false;
    const bool matrix = seen >> 15 & 1;
    d.in = {map(p14, 0x68), matrix ? map(p15, 0x40) : nullptr, map(pos, nv * 12), map(tri, nt * 6), nv, nt};
    if (!d.in.P || (matrix && !d.in.M) || !d.in.pos || !d.in.tri) return false;
    d.par = gmem(ea[1]);
    d.kept = 0;
    const u32 bs = be32(d.par + 36), ring = be32(d.par + 16), B = be32(d.par + 24), cmd = be32(d.par + 32);
    return !be32(d.par + 40) && !be32(d.par + 44) && bs && bs <= 0x100 && !(bs & 15) && B >= 0x10000 && !(B & 127) &&
           ring >= 0x10000 && !(ring & 127) && cmd >= 0x10000;
}

// ------------------------------------------------------------------ transform and cull

#if GEOM_DIRECT
namespace {
inline float sat(float x) { return x > FLT_MAX ? FLT_MAX : x < -FLT_MAX ? -FLT_MAX : x != x ? FLT_MAX : x; }
inline float fm(float a, float b) { return sat(a * b); }
inline float fma_(float a, float b, float c) { return sat(fma_f32(a, b, c)); }
inline float fa(float a, float b) { return sat(a + b); }
inline float fs(float a, float b) { return sat(a - b); }
inline float u2f(u32 v) { float f; memcpy(&f, &v, 4); return f; }
inline float bef(const u8* p) { return u2f(be32(p)); }
struct V4 { float x, y, z, w; };
inline V4 ld4(const u8* p) { return {bef(p), bef(p + 4), bef(p + 8), bef(p + 12)}; }
inline s32 cflts(float x) { return x != x ? 0 : x >= 2147483648.0f ? INT32_MAX : x <= -2147483648.0f ? INT32_MIN : (s32)x; }
constexpr u32 BAD_INDEX = ~0u, UNBOUND = ~1u;

// geom_nj_kept with the same operations in the same order (its comments explain the constants), eight wide throughout.
// FAST leaves the SPU's saturation out: it changes nothing while every x and y stays below 1e15 (all the differences,
// products and sums of the cull are then finite, and an infinity or NaN on the way there shows in x or y). When one does
// not: UNBOUND, and the exact pass runs. FAST also skips the near test when no vertex is near.
template <bool FAST> u32 cull(const GeomDirectIn& in, GeomDirectWork& work) {
    const u32 nv = in.nv, ntri = in.ntri;
    const u8* P = in.P;
    const V4 P1 = ld4(P + 16), P2 = ld4(P + 32), P4 = ld4(P + 64), P5 = ld4(P + 80);
    V4 W[4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    if (in.M) for (int r = 0; r < 4; r++) W[r] = ld4(in.M + 16 * r);
    const auto row = [&](const V4& p) {   // x W0, + y W1, + W2 z, + w W3 (per component)
        const float* w0 = &W[0].x; const float* w1 = &W[1].x; const float* w2 = &W[2].x; const float* w3 = &W[3].x;
        float o[4];
        for (int c = 0; c < 4; c++) {
            float r = fm(p.x, w0[c]);
            r = fma_(p.y, w1[c], r);
            r = fma_(w2[c], p.z, r);
            o[c] = fma_(p.w, w3[c], r);
        }
        return V4{o[0], o[1], o[2], o[3]};
    };
    const V4 C1 = row(P1), C2 = row(P2), C4 = row(P4);
    const s8 b0 = (s8)P[0], b1 = (s8)P[1];
    const float k = b0 > 0 ? 0.0625f : 0.5f;
    const float sx = fa(P5.x, 0.0f), sxk = fa(P5.y, k), sy = fa(P5.z, 0.0f), syk = fa(P5.w, k);
    const auto comb = [&](float a, const V4& Ca, float b) {   // b C4 + a Ca
        return V4{fma_(b, C4.x, fm(a, Ca.x)), fma_(b, C4.y, fm(a, Ca.y)), fma_(b, C4.z, fm(a, Ca.z)), fma_(b, C4.w, fm(a, Ca.w))};
    };
    const V4 X = comb(sx, C1, sxk), Y = comb(sy, C2, syk);
    const auto splat = [](float f) { return _mm256_set1_ps(f); };
    const __m256 hi = splat(FLT_MAX), lo = splat(-FLT_MAX);
    const auto st = [&](__m256 x) { return FAST ? x : _mm256_max_ps(_mm256_min_ps(x, hi), lo); };
    const __m256 nearv = splat(bef(P + 96));
    __m128* const vq = work.vert;   // x y w 0 per vertex
    __m256 unbound = _mm256_setzero_ps(), any_near = _mm256_setzero_ps();
    {
        const __m256 c53 = splat(C4.x), c18 = splat(C4.y), c54 = splat(C4.z), c6 = splat(C4.w);
        const __m256 c28 = splat(X.x), c30 = splat(X.y), c31 = splat(X.z), c13 = splat(X.w);
        const __m256 c48 = splat(Y.x), c50 = splat(Y.y), c51 = splat(Y.z), c52v = splat(Y.w);
        const __m256 c34v = splat(u2f(0x34000000)), one = splat(1.0f), zero = _mm256_setzero_ps();
        const __m256 lim = splat(1e15f), abs = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
        const __m256i sw = _mm256_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
        for (u32 v = 0; v < nv; v += 8) {
            const u8* q = in.pos + v * 12;
            alignas(32) u8 tail[96];
            if (v + 8 > nv) {   // (lanes past the end: vertex 0, not used)
                const u32 m = nv - v;
                memcpy(tail, q, m * 12);
                for (u32 i = m; i < 8; i++) memcpy(tail + 12 * i, in.pos, 12);
                q = tail;
            }
            const auto two = [&](u32 a, u32 b) {   // the 16 bytes at a and at b, byte-swapped words
                return _mm256_castsi256_ps(_mm256_shuffle_epi8(
                    _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128((const __m128i*)(q + a))), _mm_loadu_si128((const __m128i*)(q + b)), 1), sw));
            };
            const __m256 m03 = two(0, 48), m14 = two(16, 64), m25 = two(32, 80);   // eight float3 -> x, y, z
            const __m256 xy = _mm256_shuffle_ps(m14, m25, _MM_SHUFFLE(2, 1, 3, 2)), yz = _mm256_shuffle_ps(m03, m14, _MM_SHUFFLE(1, 0, 2, 1));
            const __m256 x = _mm256_shuffle_ps(m03, xy, _MM_SHUFFLE(2, 0, 3, 0)), y = _mm256_shuffle_ps(yz, xy, _MM_SHUFFLE(3, 1, 2, 0)),
                         z = _mm256_shuffle_ps(yz, m25, _MM_SHUFFLE(3, 0, 3, 1));
            const __m256 pp = st(_mm256_fmadd_ps(c18, y, st(_mm256_fmadd_ps(x, c53, c6))));
            const __m256 qq = st(_mm256_fmadd_ps(c30, y, st(_mm256_fmadd_ps(x, c28, c13))));
            const __m256 uu = st(_mm256_fmadd_ps(c50, y, st(_mm256_fmadd_ps(x, c48, c52v))));
            const __m256 w = st(_mm256_fmadd_ps(z, c54, pp)), hy = st(_mm256_fmadd_ps(z, c51, uu)), hx = st(_mm256_fmadd_ps(z, c31, qq));
            const __m256 est = st(_mm256_div_ps(one, w));
            const __m256 inv = st(_mm256_fmadd_ps(st(_mm256_fnmadd_ps(est, w, one)), est, est));
            const __m256 ox = st(_mm256_fmsub_ps(inv, hx, c34v)), oy = st(_mm256_fmsub_ps(inv, hy, c34v));
            if (FAST) {
                unbound = _mm256_or_ps(unbound, _mm256_or_ps(_mm256_cmp_ps(_mm256_and_ps(ox, abs), lim, _CMP_NLT_UQ),
                                                             _mm256_cmp_ps(_mm256_and_ps(oy, abs), lim, _CMP_NLT_UQ)));
                any_near = _mm256_or_ps(any_near, _mm256_cmp_ps(nearv, w, _CMP_GT_OQ));
            }
            const __m256 t0 = _mm256_unpacklo_ps(ox, oy), t1 = _mm256_unpackhi_ps(ox, oy);
            const __m256 t2 = _mm256_unpacklo_ps(w, zero), t3 = _mm256_unpackhi_ps(w, zero);
            const __m256 r[4] = {_mm256_shuffle_ps(t0, t2, 0x44), _mm256_shuffle_ps(t0, t2, 0xEE), _mm256_shuffle_ps(t1, t3, 0x44),
                                 _mm256_shuffle_ps(t1, t3, 0xEE)};
            for (u32 i = 0; i < 4; i++) {
                vq[v + i] = _mm256_castps256_ps128(r[i]);
                vq[v + 4 + i] = _mm256_extractf128_ps(r[i], 1);
            }
        }
    }
    if (FAST && _mm256_movemask_ps(unbound)) return UNBOUND;
    const bool no_near = FAST && !_mm256_movemask_ps(any_near);

    const u32 pw = be32(P + 8), ph = be32(P + 12);
    const __m256 c71 = splat(fs((float)(pw & 0xFFFF), (float)(pw >> 16))), c69 = splat(fs((float)(ph & 0xFFFF), (float)(ph >> 16)));
    const __m256 k34 = splat(u2f(0x34000000)), c55 = splat(u2f(0x28800000)), c45 = splat(u2f(0x34800000));
    const __m256 sign = _mm256_castsi256_ps(_mm256_set1_epi32(INT32_MIN)), c57 = b1 > 0 ? sign : _mm256_setzero_ps();
    const auto cvt = [](__m256 x) {   // cflts, scale 1
        __m256i v = _mm256_cvttps_epi32(x);
        if (__builtin_expect(_mm256_movemask_epi8(_mm256_cmpeq_epi32(v, _mm256_set1_epi32(INT32_MIN))) != 0, 0)) {
            alignas(32) float f[8]; alignas(32) s32 r[8];
            _mm256_store_ps(f, x);
            for (int i = 0; i < 8; i++) r[i] = cflts(f[i]);
            v = _mm256_load_si256((const __m256i*)r);
        }
        return v;
    };
    u8* o = work.tris;
    u32 oob = 0;
    alignas(16) u8 last[64];
    for (u32 t = 0; t < ntri; t += 8) {
        const u32 m = std::min(ntri - t, 8u);
        const u8* q = in.tri + t * 6;
        if (t + 8 >= ntri) {   // the last group: 8-byte loads would read past the list; spare lanes = its first triangle
            memcpy(last, q, m * 6);
            for (u32 i = m; i < 8; i++) memcpy(last + 6 * i, q, 6);
            q = last;
        }
        u32 ia[8], ib[8], ic[8];
        for (u32 i = 0; i < 8; i++) {
            u64 e; memcpy(&e, q + 6 * i, 8);
            e = __builtin_bswap64(e);
            const u32 a = (u32)(e >> 48), b = (u32)(e >> 32) & 0xFFFF, c = (u32)(e >> 16) & 0xFFFF;
            oob |= (u32)(a >= nv) | (u32)(b >= nv) | (u32)(c >= nv);
            ia[i] = a < nv ? a : 0; ib[i] = b < nv ? b : 0; ic[i] = c < nv ? c : 0;
        }
        const auto load = [&](const u32* i, __m256& x, __m256& y, __m256& w) {
            const auto pair = [&](u32 a, u32 b) { return _mm256_insertf128_ps(_mm256_castps128_ps256(vq[a]), vq[b], 1); };
            const __m256 r0 = pair(i[0], i[4]), r1 = pair(i[1], i[5]), r2 = pair(i[2], i[6]), r3 = pair(i[3], i[7]);
            const __m256 a = _mm256_unpacklo_ps(r0, r1), b = _mm256_unpacklo_ps(r2, r3);
            x = _mm256_shuffle_ps(a, b, 0x44); y = _mm256_shuffle_ps(a, b, 0xEE);
            w = _mm256_shuffle_ps(_mm256_unpackhi_ps(r0, r1), _mm256_unpackhi_ps(r2, r3), 0x44);
        };
        __m256 ax, ay, aw, bx, by, bw, cx, cy, cw;
        load(ia, ax, ay, aw); load(ib, bx, by, bw); load(ic, cx, cy, cw);
        const __m256 dcy = st(_mm256_sub_ps(cy, ay)), dbx = st(_mm256_sub_ps(bx, ax)), dby = st(_mm256_sub_ps(by, ay)), dcx = st(_mm256_sub_ps(cx, ax));
        const __m256 maxx = _mm256_max_ps(_mm256_max_ps(ax, bx), cx), minx = _mm256_min_ps(_mm256_min_ps(ax, bx), cx);
        const __m256 maxy = _mm256_max_ps(_mm256_max_ps(ay, by), cy), miny = _mm256_min_ps(_mm256_min_ps(ay, by), cy);
        const __m256 sum_y = st(_mm256_add_ps(_mm256_andnot_ps(sign, dcy), _mm256_andnot_ps(sign, dby)));
        const __m256 sum_x = st(_mm256_add_ps(_mm256_andnot_ps(sign, dbx), _mm256_andnot_ps(sign, dcx)));
        const __m256 margin = st(_mm256_fmadd_ps(k34, st(_mm256_add_ps(sum_x, sum_y)), c55));
        const __m256 area = st(_mm256_fmadd_ps(dcx, dby, st(_mm256_fnmadd_ps(dcy, dbx, margin))));
        const __m256 hx = st(_mm256_add_ps(c45, maxx)), hy = st(_mm256_add_ps(c45, maxy));
        const __m256 same_col = _mm256_castsi256_ps(_mm256_cmpeq_epi32(cvt(minx), cvt(hx)));
        const __m256 same_row = _mm256_castsi256_ps(_mm256_cmpeq_epi32(cvt(miny), cvt(hy)));
        const __m256 right = _mm256_cmp_ps(minx, c71, _CMP_GT_OQ), below = _mm256_cmp_ps(miny, c69, _CMP_GT_OQ);
        const __m256 drop = _mm256_or_ps(_mm256_or_ps(_mm256_or_ps(same_col, same_row), _mm256_or_ps(hx, hy)),
                                         _mm256_or_ps(_mm256_xor_ps(c57, area), _mm256_or_ps(right, below)));
        u32 keep = ~(u32)_mm256_movemask_ps(drop);
        if (!no_near)
            keep |= (u32)_mm256_movemask_ps(_mm256_or_ps(_mm256_cmp_ps(nearv, aw, _CMP_GT_OQ),
                                                         _mm256_or_ps(_mm256_cmp_ps(nearv, bw, _CMP_GT_OQ), _mm256_cmp_ps(nearv, cw, _CMP_GT_OQ))));
        for (u32 i = 0; i < m; i++) {   // every triangle stored, the kept ones move the pointer on (8 bytes for 6)
            memcpy(o, q + 6 * i, 8);
            o += ((keep >> i) & 1) * 6;
        }
    }
    return oob ? BAD_INDEX : (u32)(o - work.tris) / 6;   // (bad: a vertex the job did not transform, its LS holds old data)
}
}  // namespace

bool geom_direct_cull(GeomPiece& d, GeomDirectWork& w) {
    u32 n = cull<true>(d.in, w);
    if (n == UNBOUND) n = cull<false>(d.in, w);
    if (n == BAD_INDEX) return false;
    d.kept = n;
    return true;
}
#else
bool geom_direct_cull(GeomPiece&, GeomDirectWork&) { return false; }
#endif

// ------------------------------------------------------------------ output

// geom_op0.cpp draws(): SET_INDEX_ARRAY, begin, DRAW_INDEX_ARRAY chunks of up to 256 (the first one aligned), end
bool geom_direct_block(u8* c, u32 bs, u32 off, u32 count) {
    u8* const end = c + bs;
    if (count) {
        const u32 first = std::min((0x200 - (off & 511)) >> 1, count), rest = count - first, full = rest >> 8, part = rest & 255;
        const u32 chunks = (first != 0) + full + (part != 0);
        if (32 + 4 * chunks > bs) return false;
        put32(c, 0x0008181C); put32(c + 4, off & 0x7FFFFFFF); put32(c + 8, (off >> 31) | 16);
        put32(c + 12, 0x00041808); put32(c + 16, 5);
        put32(c + 20, (chunks << 18) | 0x40001824);
        c += 24;
        u32 ix = first;
        if (first) { put32(c, (first - 1) << 24); c += 4; }
        for (u32 i = 0; i < full; i++, ix += 256, c += 4) put32(c, ix | 0xFF000000);
        if (part) { put32(c, ((part - 1) << 24) | ix); c += 4; }
        put32(c, 0x00041808); put32(c + 4, 0);
        c += 8;
    }
    memset(c, 0, end - c);
    return true;
}

namespace {
// The job's completion (geom_op0.cpp complete(), the same decisions). Six records at B + 128, one per SPU, say which jobs
// are done: word 0 = a base index, bytes 4-15 = a bit for each of the 96 jobs from there. Merged, plus this job, they
// become this SPU's record. A job that is next in order while the line is free takes the line (word 0 = -1), writes the
// kick (the list's last job: its final value) and gives the line back with +16 = its index.
// False: the job has to wait (more than 64 past the last kick, or the list's last job with earlier ones open). Nothing
// has been written then. The line's updates are made under its reservation lock, against PPU and SPU atomics.
bool try_complete(u32 k, const GeomDone& d) {
    const u32 B = d.B, idx = d.idx;
    const __m128i* rec = (const __m128i*)gmem(B + 128);
    const __m128i bits = _mm_setr_epi32(0, -1, -1, -1);   // (bytes 4-15)
    for (u32 again = 0;; again++) {
        __m128i r[6];
        u32 bi[6], b = 0;
        for (int i = 0; i < 6; i++) {
            r[i] = _mm_load_si128(rec + i);
            bi[i] = __builtin_bswap32((u32)_mm_cvtsi128_si32(r[i]));
            b = std::max(b, bi[i]);
        }
        alignas(16) u8 two[32] = {};   // a record and zeros: shifted left by whole bytes
        __m128i m = _mm_setzero_si128();
        for (int i = 0; i < 6; i++) {
            const u32 sh = std::min((b - bi[i]) >> 3, 16u);
            _mm_store_si128((__m128i*)two, r[i]);
            m = _mm_or_si128(m, _mm_loadu_si128((const __m128i*)(two + sh)));
        }
        m = _mm_and_si128(m, bits);
        const u32 whole = (u32)__builtin_ctz(~((u32)_mm_movemask_epi8(_mm_cmpeq_epi8(m, _mm_set1_epi8(-1))) >> 4));
        if (whole) {   // whole bytes of done jobs move the base on
            b += 8 * whole;
            _mm_store_si128((__m128i*)two, m);
            m = _mm_and_si128(_mm_loadu_si128((const __m128i*)(two + whole)), bits);
        }
        const u32 at = idx - b;
        if (at > 95) return false;
        alignas(16) u8 mine[16];
        _mm_store_si128((__m128i*)mine, m);
        const u32 before = at <= 7 ? 0xFF00u >> at & 0xFF : 0;   // the jobs before this one in the first byte
        const bool in_order = at <= 7 && (mine[4] & before) == before;
        put32(mine, b);
        mine[4 + (at >> 3)] |= (u8)(0x80u >> (at & 7));
        const auto record = [&] {   // after the piece's indices and commands, before the kick (x86 keeps the stores' order)
            std::atomic_signal_fence(std::memory_order_seq_cst);
            _mm_store_si128((__m128i*)gmem(B + 128 + 16 * k), _mm_load_si128((const __m128i*)mine));
            std::atomic_signal_fence(std::memory_order_seq_cst);
        };
        const bool busy = __atomic_load_n((const u32*)gmem(B), __ATOMIC_ACQUIRE) != 0;
        if (busy || !in_order) {
            // a later job kicks for this one
            if (idx == ld32(B + 48) - 1 || !(busy || ld32(B + 16) + 64 > idx)) return false;
            record();
            return true;
        }
        u32 kick_ea = 0, kick = 0;
        bool own = false;
        {
            std::lock_guard lk(atomic_lock(B));
            if (!ld32(B)) {
                st32(B, ~0u);
                kick_ea = ld32(B + 32);
                kick = idx == ld32(B + 48) - 1 ? ld32(B + 52) : d.kick;
                line_written(B);
                own = true;
            }
        }
        if (!own) {
            if (again < 8) continue;
            return false;
        }
        record();
        st32(kick_ea, kick);
        guest_written(kick_ea, 4);
        std::lock_guard lk(atomic_lock(B));
        st32(B + 16, idx);
        std::atomic_signal_fence(std::memory_order_seq_cst);
        st32(B, 0);
        line_written(B);
        return true;
    }
}
}  // namespace

// Parked completions leave oldest first: the lowest open job of a list is always either running or at the head of a
// queue, so the queues cannot wait for each other.
void GeomDoneQueue::add(u32 k, const GeomDone& d) {
    if (!n && try_complete(k, d)) return;
    if (n == 64) flush(k, true);
    e[n++] = d;
    parked++;
    flush(k, false);
}
void GeomDoneQueue::flush(u32 k, bool all) {
    u32 at = 0;
    for (u32 spins = 0; at < n;) {
        if (try_complete(k, e[at])) { at++; spins = 0; continue; }
        if (!all) break;
        _mm_pause();
        if ((++spins & 15) == 0) std::this_thread::yield();
    }
    if (at) { memmove(e, e + at, (n - at) * sizeof(e[0])); n -= at; }
}

bool geom_direct_finish(GeomDoneQueue& q, const GeomPiece& d, const GeomDirectWork& w, u32 k, u32 idx) {
    const u8* p = d.par;
    const u32 bs = be32(p + 36);
    alignas(16) u8 block[0x100];
    if (32 + 4 * (2 + 3 * d.kept / 256) > bs && d.kept) return false;   // (never seen; geom_direct_block cannot fail below)
    u32 off = 0;
    if (d.kept) {
        const u32 size = (6 * ((d.kept + 7) & ~7u) + 127) & ~127u, line = be32(p + 16);
        u32 ea;
        {
            std::lock_guard lk(atomic_lock(line));
            ea = ld32(line);
            if (ea + size > ld32(line + 16)) return false;   // (the job in the local store counts what is missing)
            st32(line, ea + size);
            line_written(line);
        }
        memcpy(gmem(ea), w.tris, 6 * d.kept);
        off = ea - be32(p + 20);
    }
    geom_direct_block(block, bs, off, 3 * d.kept);
    memcpy(gmem(be32(p + 32)), block, bs);
    q.add(k, {be32(p + 24), idx, be32(p + 28)});
    return true;
}
