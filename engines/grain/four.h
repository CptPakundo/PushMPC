// engines/grain/four.h: four floats side by side (SSE2, NEON, else plain C++): each lane gives the bits the same step gives alone, so a loop over pixels may take four at
// once. Nothing here is fused or approximate: no reciprocal, no multiply-add. Pure
#pragma once
#include <cstddef>
#include <cstdint>
#include "../../base/exact_float.h"
#if defined(_M_X64) || defined(__SSE2__)
#define PM_FOUR_SSE2 1
#include <immintrin.h>
#elif defined(_M_ARM64) || defined(__aarch64__)
#define PM_FOUR_NEON 1
#include <arm_neon.h>
#endif

PM_EXACT_FLOAT_BEGIN
namespace pm {

inline constexpr int kFour = 4;
#if defined(PM_FOUR_SSE2)
struct Four { __m128 v; };
inline Four Same(float a) { return {_mm_set1_ps(a)}; }
inline Four Load(const float* p) { return {_mm_loadu_ps(p)}; }
inline void Store(float* p, Four a) { _mm_storeu_ps(p, a.v); }
inline Four operator+(Four a, Four b) { return {_mm_add_ps(a.v, b.v)}; }
inline Four operator-(Four a, Four b) { return {_mm_sub_ps(a.v, b.v)}; }
inline Four operator*(Four a, Four b) { return {_mm_mul_ps(a.v, b.v)}; }
inline Four Least(Four a, Four b) { return {_mm_min_ps(a.v, b.v)}; }   // a < b ? a : b
inline Four Most(Four a, Four b) { return {_mm_max_ps(a.v, b.v)}; }    // a > b ? a : b
inline Four Under(Four a, Four b, Four yes, Four no) { const __m128 m = _mm_cmplt_ps(a.v, b.v); return {_mm_or_ps(_mm_and_ps(m, yes.v), _mm_andnot_ps(m, no.v))}; }   // a < b ? yes : no
inline Four Magnitude(Four a) { return {_mm_andnot_ps(_mm_set1_ps(-0.0f), a.v)}; }
inline Four Whole(Four a, int32_t (&at)[kFour]) { const __m128i i = _mm_cvttps_epi32(a.v); _mm_storeu_si128(reinterpret_cast<__m128i*>(at), i); return {_mm_cvtepi32_ps(i)}; }   // towards 0, as int()
inline Four Pairs(const float* a, const float* b) { return {_mm_loadh_pi(_mm_loadl_pi(_mm_setzero_ps(), reinterpret_cast<const __m64*>(a)), reinterpret_cast<const __m64*>(b))}; }   // a[0], a[1], b[0], b[1]
inline void Turn(Four (&r)[kFour]) { auto& [a, b, c, d] = r; _MM_TRANSPOSE4_PS(a.v, b.v, c.v, d.v); }   // rows to columns
#elif defined(PM_FOUR_NEON)
struct Four { float32x4_t v; };
inline Four Same(float a) { return {vdupq_n_f32(a)}; }
inline Four Load(const float* p) { return {vld1q_f32(p)}; }
inline void Store(float* p, Four a) { vst1q_f32(p, a.v); }
inline Four operator+(Four a, Four b) { return {vaddq_f32(a.v, b.v)}; }
inline Four operator-(Four a, Four b) { return {vsubq_f32(a.v, b.v)}; }
inline Four operator*(Four a, Four b) { return {vmulq_f32(a.v, b.v)}; }
inline Four Least(Four a, Four b) { return {vbslq_f32(vcltq_f32(a.v, b.v), a.v, b.v)}; }
inline Four Most(Four a, Four b) { return {vbslq_f32(vcgtq_f32(a.v, b.v), a.v, b.v)}; }
inline Four Under(Four a, Four b, Four yes, Four no) { return {vbslq_f32(vcltq_f32(a.v, b.v), yes.v, no.v)}; }
inline Four Magnitude(Four a) { return {vabsq_f32(a.v)}; }
inline Four Whole(Four a, int32_t (&at)[kFour]) { const int32x4_t i = vcvtq_s32_f32(a.v); vst1q_s32(at, i); return {vcvtq_f32_s32(i)}; }
inline Four Pairs(const float* a, const float* b) { return {vcombine_f32(vld1_f32(a), vld1_f32(b))}; }
inline void Turn(Four (&r)[kFour])
{
    auto& [a, b, c, d] = r;
    const float32x4x2_t x = vtrnq_f32(a.v, b.v), y = vtrnq_f32(c.v, d.v);
    a.v = vcombine_f32(vget_low_f32(x.val[0]), vget_low_f32(y.val[0])); b.v = vcombine_f32(vget_low_f32(x.val[1]), vget_low_f32(y.val[1]));
    c.v = vcombine_f32(vget_high_f32(x.val[0]), vget_high_f32(y.val[0])); d.v = vcombine_f32(vget_high_f32(x.val[1]), vget_high_f32(y.val[1]));
}
#else
struct Four { float v[kFour]; };
template <class F> inline Four EachOf(F f) { Four r; for (int k = 0; k < kFour; ++k) r.v[k] = f(k); return r; }
inline Four Same(float a) { return EachOf([&](int) { return a; }); }
inline Four Load(const float* p) { return EachOf([&](int k) { return p[k]; }); }
inline void Store(float* p, Four a) { for (int k = 0; k < kFour; ++k) p[k] = a.v[k]; }
inline Four operator+(Four a, Four b) { return EachOf([&](int k) { return a.v[k] + b.v[k]; }); }
inline Four operator-(Four a, Four b) { return EachOf([&](int k) { return a.v[k] - b.v[k]; }); }
inline Four operator*(Four a, Four b) { return EachOf([&](int k) { return a.v[k] * b.v[k]; }); }
inline Four Least(Four a, Four b) { return EachOf([&](int k) { return a.v[k] < b.v[k] ? a.v[k] : b.v[k]; }); }
inline Four Most(Four a, Four b) { return EachOf([&](int k) { return a.v[k] > b.v[k] ? a.v[k] : b.v[k]; }); }
inline Four Under(Four a, Four b, Four yes, Four no) { return EachOf([&](int k) { return a.v[k] < b.v[k] ? yes.v[k] : no.v[k]; }); }
inline Four Magnitude(Four a) { return EachOf([&](int k) { return a.v[k] < 0 ? -a.v[k] : a.v[k] + 0.0f; }); }
inline Four Whole(Four a, int32_t (&at)[kFour]) { return EachOf([&](int k) { at[k] = int32_t(a.v[k]); return float(at[k]); }); }
inline Four Pairs(const float* a, const float* b) { return EachOf([&](int k) { return k < 2 ? a[k] : b[k - 2]; }); }
inline void Turn(Four (&r)[kFour]) { for (int i = 0; i < kFour; ++i) for (int j = 0; j < i; ++j) { const float t = r[i].v[j]; r[i].v[j] = r[j].v[i]; r[j].v[i] = t; } }
#endif

}  // namespace pm
PM_EXACT_FLOAT_END
