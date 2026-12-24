// logic/picture/grain_back.h: grain put back over a finished picture, as strong and as fine as what removal took out (pure: no device, no thread). What was taken is the count of that very
// picture (grain.h Amounts), how coarse it was the meter's (grain_meter.h Likes); the grain is new, made here as a tile and laid by grain_lay.h. Luma only, as the removal is.
// A picture's pattern comes from its film time alone, so it looks the same every time; a made picture has the grain of its nearer film picture. Contract: tests/contract/grain_back.cpp
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <numbers>
#include <vector>
#include "grain.h"
#include "grain_lay.h"

namespace pm::grain {

enum class Light : uint32_t { Sdr, Pq, Hlg, Linear };   // how a picture holds light: a power, PQ, HLG; Linear: scRGB (shown only)
// what one film picture gets back: the deviation that is missing per band, in 10-bit codes; how alike neighbours are, across and down; the size and the kind of picture it was measured on
struct Back { double amount[kBands] = {}; double across = 0, down = 0; uint32_t w = 0, h = 0; Light light = Light::Sdr;
              bool any() const { return w && h && std::any_of(std::begin(amount), std::end(amount), [](double a) { return a > 0; }); } };
// the film picture whose grain a shown one has: the nearer of the two around it (unsigned: no picture before is INT64_MIN, as far away as can be)
inline int64_t FilmOf(int64_t before, int64_t at, int64_t shown) { return before < at && uint64_t(at) - uint64_t(shown) > uint64_t(shown) - uint64_t(before) ? before : at; }
inline uint32_t SeedOf(int64_t time) { return lay::Mix(uint32_t(time) ^ lay::Mix(uint32_t(uint64_t(time) >> 32))); }

// ---- the tile ----
inline constexpr double kLikeStep = 1.0 / 64;    // a likeness in steps finer than the meter knows it (0.03 to 0.08 from the truth, G9 12-17): a tile is made again only for another grain
inline constexpr double kLikeMost = 0.95, kGaussMost = 8, kScaleMost = 8;   // bounds of what is made: the coarsest grain, its gauss in film pixels, the enlargement
inline constexpr int kHalvings = 40;   // a searched number is right to its last digits
// a film pixel seen through a gauss of k film pixels, cut into pixels of 1 / s of it: how much of it falls into each. Of energy 1
inline std::vector<double> GrainTaps(double k, double s)
{
    const auto run = [&](double x) { if (k <= 0) return std::max(x, 0.0); const double u = x / k;   // the integral of the gauss's integral
        return x * 0.5 * std::erfc(-u / std::numbers::sqrt2) + k * std::exp(-0.5 * u * u) / std::sqrt(2 * std::numbers::pi); };
    const int reach = int(std::ceil(4 * k * s)); std::vector<double> t;
    for (int i = -reach; i < int(std::ceil(s)) + reach; ++i) { const double a = i / s, b = (i + 1) / s; t.push_back(run(b) - run(a) - run(b - 1) + run(a - 1)); }
    double all = 0; for (double v : t) all += v * v;
    for (double& v : t) v /= std::sqrt(all);
    return t;
}
inline double Alike(const std::vector<double>& taps, size_t apart) { double s = 0; for (size_t i = apart; i < taps.size(); ++i) s += taps[i] * taps[i - apart]; return s; }
// the gauss that makes neighbours in the film as alike as they were measured (0 and less: every one for itself)
inline double GaussOf(double like)
{
    double lo = 0, hi = kGaussMost; like = std::min(like, kLikeMost); if (like <= 0) return 0;
    for (int i = 0; i < kHalvings; ++i) { const double k = (lo + hi) / 2; (Alike(GrainTaps(k, 1), 1) < like ? lo : hi) = k; }
    return lo;
}
struct Grid {   // what a tile is made for; equal ones share it
    double sx = 1, sy = 1; int across = 0, down = 0;   // the enlargement; the likeness in kLikeStep
    int cell() const { return std::max(int(std::lround(lay::CELL * std::max(sx, sy))), lay::OVER * 2); }
    int over() const { return std::clamp(int(std::lround(lay::OVER * std::max(sx, sy))), 1, cell() / 2); }
    int side() const { return 2 * cell(); }
    bool operator==(const Grid&) const = default;
};
inline Grid GridOf(const Back& b, uint32_t w, uint32_t h)
{
    const auto scale = [](uint32_t to, uint32_t from) { return std::clamp(double(to) / from, 1.0, kScaleMost); }; const auto like = [](double v) { return int(std::lround(std::clamp(v, 0.0, kLikeMost) / kLikeStep)); };
    return {scale(w, b.w), scale(h, b.h), like(b.across), like(b.down)};
}
// drawn noise through the taps across and down; its edges meet. Of mean 0 and deviation 1 as it comes out: a sample counts as often as there are starts whose piece has it (the tile's middle lies in all)
inline std::vector<float> GrainTile(const Grid& g)
{
    const int n = g.side(); std::vector<double> v(size_t(n) * n), o;
    for (size_t i = 0; i < v.size(); ++i) { const double a = (lay::Mix(uint32_t(2 * i + 1)) + 1.0) / 4294967297.0, b = lay::Mix(uint32_t(2 * i + 2)) / 4294967296.0; v[i] = std::sqrt(-2 * std::log(a)) * std::cos(2 * std::numbers::pi * b); }
    const auto through = [&](const std::vector<double>& t, size_t step, size_t line) { o = v;
        for (size_t y = 0; y < size_t(n); ++y) for (size_t x = 0; x < size_t(n); ++x) { double s = 0; for (size_t k = 0; k < t.size(); ++k) s += t[k] * o[y * line + (x + k) % size_t(n) * step]; v[y * line + x * step] = s; } };
    through(GrainTaps(GaussOf(g.across * kLikeStep), g.sx), 1, size_t(n)); through(GrainTaps(GaussOf(g.down * kLikeStep), g.sy), size_t(n), 1);
    const auto has = [&](int at) { const int last = g.cell() - g.over(), piece = g.cell() + g.over(); return double(std::min(at, last) - std::max(0, at - piece + 1) + 1); };
    double n_ = 0, mean = 0, all = 0; const auto each = [&](auto what) { for (size_t i = 0; i < v.size(); ++i) what(v[i], has(int(i % size_t(n))) * has(int(i / size_t(n)))); };
    each([&](double x, double c) { n_ += c; mean += c * x; }); mean /= n_; each([&](double x, double c) { all += c * (x - mean) * (x - mean); });
    std::vector<float> tile(v.size()); for (size_t i = 0; i < v.size(); ++i) tile[i] = float((v[i] - mean) / std::sqrt(all / n_));
    return tile;
}

// ---- the constants ----
// The shown picture holds whole steps, and what is laid over a whole step is rounded again: the deviation to lay so that `amount` is what comes out (step 0: no steps)
inline double ToLay(double amount, double step)
{
    if (!(amount > 0) || !(step > 0)) return std::max(amount, 0.0);
    const auto out = [&](double d) { double e = 0; for (int k = 0; k < 64; ++k) { const double p = std::erfc((k + 0.5) * step / (d * std::numbers::sqrt2)); e += (2 * k + 1) * p; if (p < 1e-9) break; } return e * step * step; };
    double lo = 0, hi = amount + step; for (int i = 0; i < kHalvings; ++i) { const double d = (lo + hi) / 2; (out(d) < amount * amount ? lo : hi) = d; }
    return hi;
}
struct LayConsts {   // cbuffer GB (grain_back.hlsl)
    uint32_t w, h, cell, over, seed, film, shown, pad;   // film, shown: Light of the picture the grain was measured on, and of the one it is laid on
    float amount[8];                                     // per band, the last two unused
};
// most: the largest code a channel of the shown picture has (0: no whole steps)
inline LayConsts MakeLayConsts(const Back& b, const Grid& g, int64_t film, Light shown, uint32_t most, uint32_t w, uint32_t h)
{
    LayConsts c{w, h, uint32_t(g.cell()), uint32_t(g.over()), SeedOf(film), uint32_t(b.light), uint32_t(shown), 0, {}}; const double step = most && b.light == shown ? double(lay::RANGE) / most : 0;
    for (int i = 0; i < kBands; ++i) c.amount[i] = float(ToLay(b.amount[i], step));
    return c;
}
// the grain of a pixel of brightness `code`, in 10-bit codes
inline float GrainAt(const LayConsts& c, const float* tile, int x, int y, float code)
{
    const float a = lay::Deviation(c.amount, code); return a > 0 ? a * lay::Pattern(tile, int(c.cell), int(c.over), c.seed, x, y) : 0;
}

}  // namespace pm::grain
