// logic/picture/grain_math.h: the numbers and small rules of grain removal that its shaders (engine/shaders/grain_*.hlsl) and the processor's reference
// (engines/grain/reference.h) share. ONE text, read by both compilers; what changes with the picture or the levels is a constant of the plan (grain_plan.h).
#ifdef __cplusplus
#pragma once
#include <algorithm>
#include <cmath>
#include "../../base/exact_float.h"
#define precise   // HLSL's word for "in this order, nothing fused"; C++ keeps the order by itself, and PM_EXACT_FLOAT keeps ARM's compilers from fusing
#define out       // and for what a function gives back
PM_EXACT_FLOAT_BEGIN
namespace pm::grain::math {
using std::abs; using std::max; using std::min; using std::clamp; using std::floor;
#endif
static const int TAPS1 = 7, REACH1 = 3, TAPS2 = 13, REACH2 = 6;   // the gauss of sigma 1 and of sigma 2: taps, reach
static const float TILEC = 7.5f, CELLC = 3.5f;   // centres: a tile of the search (16 pixels), an 8 pixel cell on the next level's grid
static const float NONE = -3e38f;    // the seed: below every correlation value
static const float FLOOR = 1e-9f;    // the seed: a bin without signal counts as nothing. (A square under the float range is far below it.)
static const float EDGE1 = 192.0f, EDGE2 = 320.0f, EDGE3 = 448.0f, EDGE4 = 576.0f, EDGE5 = 704.0f;   // lower edges of the luma bands 1..5 (10-bit codes)
static const float KEYS2 = 1.5f, KEYS3 = 2.5f;   // Keys cubic, a = -0.5: a + 2 and a + 3
// the band of a brightness
inline int BandOf(float g)
{
    static const int BAND3 = 3, BAND5 = 5; int b = 0;
    if (g >= EDGE1) b = 1;
    if (g >= EDGE2) b = 2;
    if (g >= EDGE3) b = BAND3;
    if (g >= EDGE4) b = 4;
    if (g >= EDGE5) b = BAND5;
    return b;
}
// the weight of a sample t away (bicubic)
inline float Keys(float t)
{
    t = abs(t); precise float t2 = t * t; precise float t3 = t2 * t;
    if (t <= 1.0f) { precise float v = (KEYS2 * t3 - KEYS3 * t2) + 1.0f; return v; }
    if (t < 2.0f) { precise float v = ((-0.5f * t3 + KEYS3 * t2) - 4.0f * t) + 2.0f; return v; }
    return 0.0f;
}
// the weights of the four samples around a place, ty and tx behind the second of them
inline void Cubic(float ty, float tx, out float wy[4], out float wx[4])
{
    for (int k = 0; k < 4; ++k) { wy[k] = Keys(ty - (float)(k - 1)); wx[k] = Keys(tx - (float)(k - 1)); }
}
// a / b rounded as a processor does it. A card's divide may be a few steps off in the last bits (Vulkan allows 2.5), enough to settle a near tie of two motions the
// other way for a whole block: what its quotient leaves over, found without loss in halves of 12 bits, is divided once more
inline float Quotient(float a, float b)
{
#ifdef __cplusplus
    return a / b;
#else
    static const float HALVES = 4097.0f;   // 2^12 + 1
    precise float q = a / b, qs = HALVES * q, bs = HALVES * b;
    precise float qh = qs - (qs - q), bh = bs - (bs - b);
    precise float ql = q - qh, bl = b - bh, p = q * b;
    precise float lost = ((qh * bh - p) + qh * bl + ql * bh) + ql * bl;   // q * b = p + lost
    precise float r = q + ((a - p) - lost) / b;
    return r;
#endif
}
// where between two steps of the search the least cost lies: a parabola through the costs before, behind and at the best step
inline float ParaF(float mm, float pp, float c)
{
    precise float den = (mm - 2.0f * c) + pp;
    if (!(den > 1.0f && c > 0.0f)) return 0.0f;
    precise float r = Quotient(0.5f * (mm - pp), max(den, 1e-9f));
    return clamp(r, -0.5f, 0.5f);
}
// how much of a neighbour a pixel takes: e = the blurred square of the blurred difference r; a band's sD^2, half of it, and the difference that is no grain
inline float Weight(float e, float r, float var, float share, float clip)
{
    precise float w = share / (share + max(0.0f, e - var));
    if (!(abs(r) <= clip)) w = 0.0f;
    return w;
}
// how much of the picture's own grain went where a pixel was merged, seen in the three pictures alone. The merge takes e off the centre's grain g: g^2 - (g - e)^2 = 2 g e - e^2 is
// missing then, more than e^2 where it was merged in part. g itself nobody knows; with d0 and d1, the neighbours less the centre, the mean of g e can be had in two ways:
//  apart   (w0 + w1) d0 d1 / (1 + w0 + w1): right where each picture has grain of its own, also where laying a neighbour on made its grain softer; too little where pictures share it.
//          As far as both neighbours were taken; for the rest alike stands
//  alike   (w0 d0^2 + w1 d1^2) / 2 (1 + w0 + w1): right where pictures repeat each other, or have some of their grain in common; too little where a neighbour got softer
// GmShare adds both up for every SHARE_STEP-th pixel across and down, in steps of the band's variance / SHARE_ONE: whole numbers, so the order of the adding does not matter, and none over
// SHARE_MOST, so 8192 x 8192 pixels fit in 32 bits
static const int SHARE_STEP = 8;
static const float SHARE_ONE = 8.0f, SHARE_MOST = 2047.0f;
inline int Units(float energy, float var) { precise float v = Quotient(energy * SHARE_ONE, var) + 0.5f; return (int)floor(clamp(v, -SHARE_MOST, SHARE_MOST)); }
inline void Missing(float d0, float d1, float w0, float w1, float var, out int missing[2])   // apart, alike
{
    precise float sum = (1.0f + w0) + w1; precise float m0 = w0 * d0; precise float m1 = w1 * d1; precise float both = m0 + m1;
    precise float e = Quotient(both, sum); precise float gone = e * e;
    precise float apart = (2.0f * (w0 + w1)) * (d0 * d1); precise float alike = m0 * d0 + m1 * d1;
    precise float x = Quotient(apart, sum) - gone; precise float y = Quotient(alike, sum) - gone;
    precise float taken = min(w0, w1); precise float more = taken * (x - y); x = y + more;   // a neighbour that was hardly taken may be another picture there: it says nothing of the centre
    missing[0] = Units(x, var); missing[1] = Units(y, var);
}
#ifdef __cplusplus
}  // namespace pm::grain::math
PM_EXACT_FLOAT_END
#undef precise
#undef out
#endif
