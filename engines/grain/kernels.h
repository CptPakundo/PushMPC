// engines/grain/kernels.h: the long rows of the processor's grain removal (reference.h), four pixels or blocks at once (four.h): the search's sums, its picks and
// the warps. Each does the shaders' steps in the shaders' order, so the bits are those of one pixel after the other, whatever the width of the machine's vectors.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "../../base/exact_float.h"
#include "../../logic/picture/grain_math.h"
#include "../../logic/picture/grain_meter.h"   // Lanes: what this processor can
#include "../../logic/picture/grain_plan.h"
#include "four.h"

PM_EXACT_FLOAT_BEGIN
namespace pm::grain::kernels {

namespace meter = pushmpc::grainmeter::ref::fe;

struct F2 { float x, y; };   // as in the shaders: a motion's x is how far down, its y how far right
struct F4 { float x, y, z, w; };
using Line = std::vector<float>;
inline int Floor(float v) { const int i = int(v); return i - (float(i) > v); }

// ---- a field of blocks read between its points, the edges kept ----
inline F2 Between(const F2* f, int nx, int ny, float cy, float cx)
{
    const int y0 = std::clamp(Floor(cy), 0, ny - 1), y1 = std::min(y0 + 1, ny - 1), x0 = std::clamp(Floor(cx), 0, nx - 1), x1 = std::min(x0 + 1, nx - 1);
    const float a = std::clamp(cy - float(y0), 0.0f, 1.0f), b = std::clamp(cx - float(x0), 0.0f, 1.0f), ma = 1.0f - a, mb = 1.0f - b;
    const F2 &p = f[y0 * nx + x0], &q = f[y1 * nx + x0], &r = f[y0 * nx + x1], &t = f[y1 * nx + x1];
    return {((p.x * (ma * mb) + q.x * (a * mb)) + r.x * (ma * b)) + t.x * (a * b), ((p.y * (ma * mb) + q.y * (a * mb)) + r.y * (ma * b)) + t.y * (a * b)};
}
inline constexpr float kCell = 8.0f;   // the pixels between two points
// the motion of each pixel of a row: Between at ((y, x) - TILEC) / 8. What depends on the column alone is made once
class Field {
public:
    Field(const F2* field, int nx, int ny, int w) : f(field), nx_(nx), ny_(ny), w_(w), b_(size_t(w)), mb_(size_t(w))
    {
        for (int x = 0, last = -1; x < w; ++x) { const float cx = (float(x) - math::TILEC) / kCell; const int x0 = std::clamp(Floor(cx), 0, nx - 1);
            b_[size_t(x)] = std::clamp(cx - float(x0), 0.0f, 1.0f); mb_[size_t(x)] = 1.0f - b_[size_t(x)];
            if (x0 != last) { runs_.push_back({x, x0}); last = x0; } }
    }
    void row(int y, float* down, float* right) const
    {
        const float cy = (float(y) - math::TILEC) / kCell; const int y0 = std::clamp(Floor(cy), 0, ny_ - 1), y1 = std::min(y0 + 1, ny_ - 1);
        const float a = std::clamp(cy - float(y0), 0.0f, 1.0f), ma = 1.0f - a;
        for (size_t i = 0; i < runs_.size(); ++i) { const int x0 = runs_[i].x0, x1 = std::min(x0 + 1, nx_ - 1), end = i + 1 < runs_.size() ? runs_[i + 1].from : w_;
            const F2 &p = f[y0 * nx_ + x0], &q = f[y1 * nx_ + x0], &r = f[y0 * nx_ + x1], &t = f[y1 * nx_ + x1]; int x = runs_[i].from;
            for (; x + kFour <= end; x += kFour) { const Four b = Load(&b_[size_t(x)]), mb = Load(&mb_[size_t(x)]), wp = Same(ma) * mb, wq = Same(a) * mb, wr = Same(ma) * b, wt = Same(a) * b;
                Store(down + x, ((Same(p.x) * wp + Same(q.x) * wq) + Same(r.x) * wr) + Same(t.x) * wt); Store(right + x, ((Same(p.y) * wp + Same(q.y) * wq) + Same(r.y) * wr) + Same(t.y) * wt); }
            for (; x < end; ++x) { const float b = b_[size_t(x)], mb = mb_[size_t(x)];
                down[x] = ((p.x * (ma * mb) + q.x * (a * mb)) + r.x * (ma * b)) + t.x * (a * b); right[x] = ((p.y * (ma * mb) + q.y * (a * mb)) + r.y * (ma * b)) + t.y * (a * b); } }
    }
private:
    struct Run { int from, x0; };
    const F2* f; int nx_, ny_, w_; Line b_, mb_; std::vector<Run> runs_;
};

// ---- a row of a picture moved by its pixels' motions ----
struct Place { Four sy, sx; };
inline Place PlaceOf(int y, int x, const float* down, const float* right, int w, int h)   // where four pixels come from, inside the picture
{
    constexpr float kAcross[kFour] = {0, 1, 2, 3};   // whole numbers, so the sum is each pixel's own
    const Four none = Same(0.0f); return {Least(Same(float(h - 1)), Most(none, Same(float(y)) + Load(down + x))), Least(Same(float(w - 1)), Most(none, (Same(float(x)) + Load(kAcross)) + Load(right + x)))};
}
inline void BilinearRow(const float* in, int w, int h, int y, const float* down, const float* right, float* out)
{
    int x = 0;
    for (; x + kFour <= w; x += kFour) { const Place at = PlaceOf(y, x, down, right, w, h); int32_t y0[kFour], x0[kFour];
        const Four ay = at.sy - Whole(Least(Same(float(h - 2)), at.sy), y0), ax = at.sx - Whole(Least(Same(float(w - 2)), at.sx), x0), one = Same(1.0f), my = one - ay, mx = one - ax; Four p[kFour];   // the samples p0, p1 of the row and q0, q1 of the one below
        for (int k = 0; k < kFour; ++k) { const float* at_ = in + size_t(y0[k]) * size_t(w) + x0[k]; p[k] = Pairs(at_, at_ + w); }
        Turn(p); const auto& [p0, p1, q0, q1] = p;
        Store(out + x, ((p0 * my * mx + q0 * ay * mx) + p1 * my * ax) + q1 * ay * ax); }
    for (; x < w; ++x) { const float sy = std::clamp(float(y) + down[x], 0.0f, float(h - 1)), sx = std::clamp(float(x) + right[x], 0.0f, float(w - 1)); const int y0 = std::min(int(sy), h - 2), x0 = std::min(int(sx), w - 2);
        const float ay = sy - float(y0), ax = sx - float(x0), *p = in + size_t(y0) * size_t(w) + x0, *q = p + w;
        out[x] = ((p[0] * (1.0f - ay) * (1.0f - ax) + q[0] * ay * (1.0f - ax)) + p[1] * (1.0f - ay) * ax) + q[1] * ay * ax; }
}
inline constexpr int kTaps = 4;   // the samples along each way that a bicubic takes
inline float BicubicAt(const float* in, int w, int h, float sy, float sx)
{
    const int y0 = int(sy), x0 = int(sx); const float ty = sy - float(y0), tx = sx - float(x0); float wy[kTaps], wx[kTaps], o = 0.0f; math::Cubic(ty, tx, wy, wx);
    for (int i = 0; i < kTaps; ++i) { const float* row = in + size_t(std::clamp(y0 + i - 1, 0, h - 1)) * size_t(w); float a = 0.0f;
        for (int j = 0; j < kTaps; ++j) a = a + wx[j] * row[std::clamp(x0 + j - 1, 0, w - 1)];
        o = o + wy[i] * a; }
    return o;
}
// math::Cubic for four pixels, t from 0 to 1: the first and the last sample lie 1 to 2 away, where Keys' second line gives its ends (0 at 1 and at 2) as the first and the third do
inline void CubicFour(Four t, Four (&w)[kTaps])
{
    for (int k = 0; k < kTaps; ++k) { const Four d = Magnitude(t - Same(float(k - 1))), d2 = d * d, d3 = d2 * d;
        w[k] = k == 1 || k == 2 ? (Same(math::KEYS2) * d3 - Same(math::KEYS3) * d2) + Same(1.0f) : ((Same(-0.5f) * d3 + Same(math::KEYS3) * d2) - Same(4.0f) * d) + Same(2.0f); }
}
inline void BicubicRow(const float* in, int w, int h, int y, const float* down, const float* right, float* out)
{
    int x = 0;
    for (; x + kFour <= w; x += kFour) { const Place at = PlaceOf(y, x, down, right, w, h); int32_t y0[kFour], x0[kFour]; const Four ty = at.sy - Whole(at.sy, y0), tx = at.sx - Whole(at.sx, x0);
        if (*std::min_element(x0, x0 + kFour) < 1 || *std::max_element(x0, x0 + kFour) > w - (kTaps - 1)) {   // the picture's edge repeats: one after the other
            float sy[kFour], sx[kFour]; Store(sy, at.sy); Store(sx, at.sx); for (int k = 0; k < kFour; ++k) out[x + k] = BicubicAt(in, w, h, sy[k], sx[k]);
            continue; }
        Four wy[kTaps], wx[kTaps], o = Same(0.0f); CubicFour(ty, wy); CubicFour(tx, wx);
        for (int i = 0; i < kTaps; ++i) { auto row = [&](int k) { return Load(in + size_t(std::clamp(y0[k] + i - 1, 0, h - 1)) * size_t(w) + x0[k] - 1); };
            Four c[kFour], a = Same(0.0f); for (int k = 0; k < kFour; ++k) c[k] = row(k);
            Turn(c);
            for (int j = 0; j < kTaps; ++j) a = a + wx[j] * c[j];
            o = o + wy[i] * a; }
        Store(out + x, o); }
    for (; x < w; ++x) out[x] = BicubicAt(in, w, h, std::clamp(float(y) + down[x], 0.0f, float(h - 1)), std::clamp(float(x) + right[x], 0.0f, float(w - 1)));
}

// ---- the search ----
// The squared differences of a row of blocks, each at every offset up to R away: out[(offset * BY + by) * BX + block]. Both pictures are laid out by the place inside a block first,
// so the same sample of neighbouring blocks lies side by side and four or eight blocks are added up at once, each in the shader's order
class Sums {
    static constexpr int B = int(kBlock), kMost = 8;   // kMost: blocks at once
    using Rows = const float* const (&)[B];
public:
    Sums(const float* a, const float* b, int w, int h, int R) : a_(a), b_(b), w_(w), h_(h), R_(R), bx_(w / B), by_(h / B), wide_(bx_ + (B - 1 + 2 * R) / B), stride_(size_t(wide_ + kMost - 1) / kMost * kMost), way_(meter::BestLanes()) {}
    int rows() const { return by_; }
    void row(int by, std::vector<float>& own, float* out) const   // own: room the caller keeps from row to row
    {
        const int n = 2 * R_ + 1, high = B + 2 * R_; const size_t line = stride_ * B; own.resize(line * size_t(B + high) + stride_ + size_t(wide_) * B);
        float *const here = own.data(), *const there = here + line * B, *const sum = there + line * size_t(high), *const edged = sum + stride_;
        auto lay = [&](const float* row, float* to, int blocks) { for (int p = 0; p < B; ++p, to += stride_) for (int c = 0; c < blocks; ++c) to[c] = row[c * B + p]; };
        for (int y = 0; y < B; ++y) lay(a_ + size_t(by * B + y) * size_t(w_), here + line * size_t(y), bx_);
        for (int y = 0; y < high; ++y) { const float* row = b_ + size_t(std::clamp(by * B - R_ + y, 0, h_ - 1)) * size_t(w_); const int all = wide_ * B, in = std::min(w_, all - R_);   // the picture's edge repeats
            std::fill_n(edged, R_, row[0]); std::copy_n(row, in, edged + R_); std::fill(edged + R_ + in, edged + all, row[w_ - 1]); lay(edged, there + line * size_t(y), wide_); }
        for (int iy = 0; iy < n; ++iy) for (int k = 0; k < n; ++k) { std::fill_n(sum, stride_, 0.0f);
            for (int y = 0; y < B; ++y) { const float *l = here + line * size_t(y), *r[B]; for (int x = 0; x < B; ++x) r[x] = there + line * size_t(iy + y) + stride_ * size_t((x + k) % B) + (x + k) / B;
                add(sum, l, r); }
            std::copy_n(sum, bx_, out + size_t((iy * n + k) * by_ + by) * size_t(bx_)); }
    }
private:
    void add(float* sum, const float* l, Rows r) const
    {
#if defined(PUSHMPC_GM_X86)
        if (way_ == meter::Lanes::Avx2) { addAvx2(sum, l, r); return; }
#endif
        for (int c = 0; c < bx_; c += kFour) { Four s = Load(sum + c); for (int x = 0; x < B; ++x) { const Four d = Load(l + stride_ * size_t(x) + c) - Load(r[x] + c); s = s + d * d; } Store(sum + c, s); }
    }
#if defined(PUSHMPC_GM_X86)
    PUSHMPC_GM_AVX2_FN void addAvx2(float* sum, const float* l, Rows r) const
    {
        for (int c = 0; c < bx_; c += kMost) { __m256 s = _mm256_loadu_ps(sum + c); for (int x = 0; x < B; ++x) { const __m256 d = _mm256_sub_ps(_mm256_loadu_ps(l + stride_ * size_t(x) + c), _mm256_loadu_ps(r[x] + c)); s = _mm256_add_ps(s, _mm256_mul_ps(d, d)); } _mm256_storeu_ps(sum + c, s); }
    }
#endif
    const float *a_, *b_; int w_, h_, R_, bx_, by_, wide_; size_t stride_; meter::Lanes way_;
};
// the cost of offset q for the tile of 2 x 2 blocks whose first block's sums p points at
struct Costs { int R, BX; float PEN, BIAS;
    float step(int q) const { const int n = 2 * R + 1, dy = q / n - R, dx = q % n - R; return PEN * float(dy * dy + dx * dx); }
    bool stays(int q) const { return q == R * (2 * R + 1) + R; }
    float operator()(const float* p, int q) const { const float v = (((p[0] + p[BX]) + p[1]) + p[BX + 1]) + step(q); return stays(q) ? v * BIAS : v; } };
// the least cost of each tile of a row and its offset, the first of equal ones; row(q): the sums of the row's first block at offset q
template <class Row> void PickRow(const Costs& cost, int NX, Row row, float* least, float* at)
{
    const int n = 2 * cost.R + 1; const float* p = row(0); for (int x = 0; x < NX; ++x) { least[x] = cost(p + x, 0); at[x] = 0.0f; }
    for (int q = 1; q < n * n; ++q) { p = row(q); int x = 0; const Four step = Same(cost.step(q)), bias = Same(cost.BIAS), here = Same(float(q));
        for (; x + kFour <= NX; x += kFour) { Four v = (((Load(p + x) + Load(p + x + cost.BX)) + Load(p + x + 1)) + Load(p + x + cost.BX + 1)) + step; if (cost.stays(q)) v = v * bias;
            const Four was = Load(least + x); Store(at + x, Under(v, was, here, Load(at + x))); Store(least + x, Under(v, was, v, was)); }
        for (; x < NX; ++x) if (const float v = cost(p + x, q); v < least[x]) { least[x] = v; at[x] = float(q); } }
}

}  // namespace pm::grain::kernels
PM_EXACT_FLOAT_END
