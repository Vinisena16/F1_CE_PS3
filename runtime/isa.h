// The x86-64 level the game is built for (CMake F1CE_ARCH): v3 (AVX2, FMA3, BMI2, MOVBE; the default) or v2
// (SSE4.2: f1ce_compat for processors without AVX2). The guest's fused multiply-adds (PPU fmadd/vmaddfp, SPU fma/dfma)
// round once; without FMA3 the helpers here give the same bits from SSE arithmetic.
#pragma once
#include <immintrin.h>
#include <cmath>
#include <cstdint>
#include <cstring>

#ifndef FORCE_INLINE
#define FORCE_INLINE inline __attribute__((always_inline))
#endif

#ifdef __FMA__
FORCE_INLINE __m128 fma_ps(__m128 a, __m128 b, __m128 c) { return _mm_fmadd_ps(a, b, c); }     // a b + c
FORCE_INLINE __m128 fms_ps(__m128 a, __m128 b, __m128 c) { return _mm_fmsub_ps(a, b, c); }     // a b - c
FORCE_INLINE __m128 fnma_ps(__m128 a, __m128 b, __m128 c) { return _mm_fnmadd_ps(a, b, c); }   // c - a b
FORCE_INLINE __m128 fma_ss(__m128 a, __m128 b, __m128 c) { return _mm_fmadd_ss(a, b, c); }
FORCE_INLINE __m128 fnma_ss(__m128 a, __m128 b, __m128 c) { return _mm_fnmadd_ss(a, b, c); }
// the same for threads that flush denormals (FTZ | DAZ: the SPU threads)
FORCE_INLINE __m128 fma_ps_ftz(__m128 a, __m128 b, __m128 c) { return _mm_fmadd_ps(a, b, c); }
FORCE_INLINE __m128 fms_ps_ftz(__m128 a, __m128 b, __m128 c) { return _mm_fmsub_ps(a, b, c); }
FORCE_INLINE __m128 fnma_ps_ftz(__m128 a, __m128 b, __m128 c) { return _mm_fnmadd_ps(a, b, c); }
FORCE_INLINE float fma_f32(float a, float b, float c) { return std::fmaf(a, b, c); }
FORCE_INLINE double fma_f64(double a, double b, double c) { return std::fma(a, b, c); }
#else
namespace isa {
// x + y rounded to odd (an inexact sum gets the neighbour with the odd last bit): rounding that to fewer bits gives the
// correctly rounded x + y (Boldo, Melquiond 2008). Finite lanes only.
FORCE_INLINE __m128d add_odd_pd(__m128d x, __m128d y) {
    const __m128d s = _mm_add_pd(x, y), bb = _mm_sub_pd(s, x);
    const __m128d err = _mm_add_pd(_mm_sub_pd(x, _mm_sub_pd(s, bb)), _mm_sub_pd(y, bb));   // x + y = s + err exactly
    const __m128i si = _mm_castpd_si128(s), one = _mm_set1_epi64x(1);
    const __m128i fix = _mm_andnot_si128(_mm_cmpeq_epi64(_mm_and_si128(si, one), one),
                                         _mm_castpd_si128(_mm_cmpneq_pd(err, _mm_setzero_pd())));
    // one unit toward err: up in magnitude when err has the sign of s (+1), else down (-1)
    const __m128i away = _mm_shuffle_epi32(_mm_srai_epi32(_mm_castpd_si128(_mm_xor_pd(err, s)), 31), 0xF5);
    return _mm_castsi128_pd(_mm_add_epi64(si, _mm_and_si128(fix, _mm_or_si128(away, one))));
}
FORCE_INLINE double add_odd(double x, double y) { return _mm_cvtsd_f64(add_odd_pd(_mm_set_sd(x), _mm_set_sd(y))); }

// Lanes where rounding the double sum to float can differ from rounding the exact sum: the sum lies exactly halfway
// between two floats (low 29 significand bits 0x10000000), or in the float denormal range, where floats have fewer
// bits. NaN, infinity and zero lanes never match.
FORCE_INLINE __m128d float_hazard(__m128d s) {
    const __m128i half = _mm_cmpeq_epi64(_mm_and_si128(_mm_castpd_si128(s), _mm_set1_epi64x(0x1FFFFFFF)),
                                         _mm_set1_epi64x(0x10000000));
    const __m128d mag = _mm_andnot_pd(_mm_set1_pd(-0.0), s);
    const __m128d tiny = _mm_and_pd(_mm_cmplt_pd(mag, _mm_set1_pd(0x1p-126)), _mm_cmpgt_pd(mag, _mm_setzero_pd()));
    return _mm_or_pd(_mm_castsi128_pd(half), tiny);
}

// The float product is exact in double, so p + c rounds once to double and once more to float; the lanes where that
// can differ from one rounding take the round-to-odd sum.
FORCE_INLINE __m128d fma_pd_of_ps(__m128d a, __m128d b, __m128d c) {
    const __m128d p = _mm_mul_pd(a, b);
    const __m128d s = _mm_add_pd(p, c), h = float_hazard(s);
    if (__builtin_expect(_mm_movemask_pd(h), 0)) return _mm_blendv_pd(s, add_odd_pd(p, c), h);
    return s;
}
}  // namespace isa

FORCE_INLINE __m128 fma_ps(__m128 a, __m128 b, __m128 c) {
    const __m128d lo = isa::fma_pd_of_ps(_mm_cvtps_pd(a), _mm_cvtps_pd(b), _mm_cvtps_pd(c));
    const __m128d hi = isa::fma_pd_of_ps(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(b, b)),
                                         _mm_cvtps_pd(_mm_movehl_ps(c, c)));
    return _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi));
}
FORCE_INLINE __m128 neg_ps(__m128 x) { return _mm_xor_ps(x, _mm_set1_ps(-0.0f)); }
FORCE_INLINE __m128 fms_ps(__m128 a, __m128 b, __m128 c) { return fma_ps(a, b, neg_ps(c)); }
FORCE_INLINE __m128 fnma_ps(__m128 a, __m128 b, __m128 c) { return fma_ps(neg_ps(a), b, c); }
// For threads that flush denormals (FTZ | DAZ: the SPU threads): a sum below the float normal range is flushed as the
// fused result is (both decide tininess on the value rounded to 24 bits), so only the halfway lanes need the fix.
FORCE_INLINE __m128 fma_ps_ftz(__m128 a, __m128 b, __m128 c) {
    const __m128d p0 = _mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b)), c0 = _mm_cvtps_pd(c);
    const __m128d p1 = _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(b, b))), c1 = _mm_cvtps_pd(_mm_movehl_ps(c, c));
    __m128d s0 = _mm_add_pd(p0, c0), s1 = _mm_add_pd(p1, c1);
    const __m128i low = _mm_set1_epi64x(0x1FFFFFFF), half = _mm_set1_epi64x(0x10000000);
    const __m128i h0 = _mm_cmpeq_epi64(_mm_and_si128(_mm_castpd_si128(s0), low), half);
    const __m128i h1 = _mm_cmpeq_epi64(_mm_and_si128(_mm_castpd_si128(s1), low), half);
    const __m128i h = _mm_or_si128(h0, h1);
    if (__builtin_expect(!_mm_testz_si128(h, h), 0)) {
        s0 = _mm_blendv_pd(s0, isa::add_odd_pd(p0, c0), _mm_castsi128_pd(h0));
        s1 = _mm_blendv_pd(s1, isa::add_odd_pd(p1, c1), _mm_castsi128_pd(h1));
    }
    return _mm_movelh_ps(_mm_cvtpd_ps(s0), _mm_cvtpd_ps(s1));
}
FORCE_INLINE __m128 fms_ps_ftz(__m128 a, __m128 b, __m128 c) { return fma_ps_ftz(a, b, neg_ps(c)); }
FORCE_INLINE __m128 fnma_ps_ftz(__m128 a, __m128 b, __m128 c) { return fma_ps_ftz(neg_ps(a), b, c); }
FORCE_INLINE __m128 fma_ss(__m128 a, __m128 b, __m128 c) {
    const __m128d s = isa::fma_pd_of_ps(_mm_cvtps_pd(a), _mm_cvtps_pd(b), _mm_cvtps_pd(c));
    return _mm_move_ss(a, _mm_cvtpd_ps(s));
}
FORCE_INLINE __m128 fnma_ss(__m128 a, __m128 b, __m128 c) {
    const __m128d s = isa::fma_pd_of_ps(_mm_cvtps_pd(neg_ps(a)), _mm_cvtps_pd(b), _mm_cvtps_pd(c));
    return _mm_move_ss(a, _mm_cvtpd_ps(s));
}
FORCE_INLINE float fma_f32(float a, float b, float c) {
    return _mm_cvtss_f32(fma_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
}

namespace isa {
// a b + c for doubles, rounded once. A product of two significands of up to 26 bits each (float values among them) is
// exact, and then one double addition is the fused result. Otherwise Dekker's exact product and a round-to-odd sum
// (Boldo, Melquiond 2008); the C library takes infinities, NaNs and values near the ends of the exponent range.
inline __attribute__((noinline)) double fma_f64_slow(double a, double b, double c) {
    // (the split halves stay normal numbers: SPU threads flush denormals)
    const double ma = std::fabs(a), mb = std::fabs(b), p = a * b, mp = std::fabs(p);
    if (!(ma > 0x1p-900 && ma < 0x1p500 && mb > 0x1p-900 && mb < 0x1p500 && mp > 0x1p-900 && std::fabs(c) < 0x1p1000))
        return std::fma(a, b, c);
    constexpr double split = 134217729.0;   // 2^27 + 1
    double t = split * a;
    const double ah = t - (t - a), al = a - ah;
    t = split * b;
    const double bh = t - (t - b), bl = b - bh;
    const double pl = ((ah * bh - p) + ah * bl + al * bh) + al * bl;   // a b = p + pl exactly
    const double th = p + c, bb = th - p;
    const double tl = (p - (th - bb)) + (c - bb);                       // p + c = th + tl exactly
    if (!(std::fabs(th) > 0x1p-900)) return std::fma(a, b, c);
    const double v = add_odd(tl, pl);
    return v == 0 ? th : th + v;
}
}  // namespace isa

FORCE_INLINE double fma_f64(double a, double b, double c) {
    uint64_t ua, ub;
    memcpy(&ua, &a, 8);
    memcpy(&ub, &b, 8);
    const double p = a * b;
    // (an exact product: short significands, finite, not below the normal range; or a zero factor)
    if (__builtin_expect(((ua | ub) & 0x7FFFFFF) == 0 && std::fabs(p) < INFINITY && (std::fabs(p) >= 0x1p-1022 || a == 0 || b == 0), 1))
        return p + c;
    if (a == 0 || b == 0) return p + c;
    return isa::fma_f64_slow(a, b, c);
}
#endif
