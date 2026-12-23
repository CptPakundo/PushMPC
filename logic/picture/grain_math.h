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
using std::abs; using std::max; using std::clamp;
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
// how much of the grain is gone where a pixel was merged: of three pictures' equal, independent grain (1 + w0^2 + w1^2) / (1 + w0 + w1)^2 of the energy stays. GmShare adds it
// up for every SHARE_STEP-th pixel across and down, SHARE_ONE for all of it: whole numbers, so the order of the adding does not matter, and 8192 x 8192 pixels fit in 32 bits
static const int SHARE_STEP = 8;
static const float SHARE_ONE = 4096.0f;
inline int Taken(float w0, float w1)
{
    precise float sum = (1.0f + w0) + w1; precise float left = (1.0f + w0 * w0) + w1 * w1;
    precise float share = (1.0f - Quotient(left, sum * sum)) * SHARE_ONE;
    return (int)(share + 0.5f);
}
#ifdef __cplusplus
}  // namespace pm::grain::math
PM_EXACT_FLOAT_END
#undef precise
#undef out
#endif
