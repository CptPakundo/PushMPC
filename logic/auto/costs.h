// logic/auto/costs.h - the cost model's predict(): a fitted per-stage law per key, answered with a confidence tag.
// Pure code (C++17): no OS, no GPU, no I/O. Built on logic/measure/robust.h. First slice (MEAS1 round M1): one stage law per
// key (source-size slot, quantile level); co-run terms, priors, capacity/slack and fits() arrive in later rounds.
// Key rule (design s9): one slot per source size from the start; no pooling across source sizes here.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "../measure/robust.h"
#include "first_costs.h"

namespace pm::costs {

enum class Confidence { Measured, Interpolated, Extrapolated, None };

inline const char* name(Confidence c) {
    switch (c) {
        case Confidence::Measured: return "measured";
        case Confidence::Interpolated: return "interpolated";
        case Confidence::Extrapolated: return "extrapolated";
        default: return "none";
    }
}

// no picture's work is measured longer: an engine on a card gives a picture up after 10 s (engines/gpu/gpu_engine.cpp WaitValue), and figures are kept for a megapixel, of which the smallest
// picture counted with has a tenth: 10 s / 0.1. A clock that stood still, or a PC that slept longer than that, is beyond it
inline constexpr double kLongestMs = 1e5;

struct Sample { double workMpx; double ms; };  // one per-arm statistic (median or a quantile) of one stage

struct Estimate {
    double ms = std::nan("");        // the law at this work size
    double hi = std::nan("");        // ms + model-error margin; NaN when no margin is defined
    Confidence confidence = Confidence::None;
};

// A stage law for one key at one quantile level: fit from per-arm statistics; the margin is the caller's chosen quantile of
// the scored residuals (model error), never a constant. The policy (quantile level) is an argument, not a default.
struct StageLaw {
    measure::AffineFit fit;
    std::vector<double> sizes;

    static StageLaw from(const std::vector<Sample>& s) {
        StageLaw l;
        std::vector<double> x, y;
        for (const auto& p : s) { x.push_back(p.workMpx); y.push_back(p.ms); }
        l.fit = measure::fitAffine(x, y);
        l.sizes = x;
        return l;
    }

    Estimate predict(double workMpx, const measure::ResidualScorer* scored = nullptr, double marginQuantile = -1) const {
        Estimate e;
        if (!fit.ok) return e;
        e.ms = fit.at(workMpx);
        bool atSample = false;
        for (double s : sizes) atSample = atSample || s == workMpx;
        e.confidence = atSample ? Confidence::Measured
                     : fit.inside(workMpx) ? Confidence::Interpolated : Confidence::Extrapolated;
        if (scored && marginQuantile >= 0 && !scored->law.empty())
            e.hi = e.ms + std::max(0.0, scored->lawQuantile(marginQuantile));
        return e;
    }
};

// ---- the first estimates: what Auto counts for a stage before this PC has measured it: first_costs.json's rows (first_costs.h), read when a run's copy is
// made (pm::Costs), so the user's own file counts without a build; a measurement of this PC replaces the copy's value, never the row
using first::Id; using first::kMaxPoints;
// a row's only value / its N values
template <Id I> double prior() { static_assert(first::kIds[size_t(I)].n == 1, "costs: not a single value"); return first::Current().base.ms[size_t(I)][0]; }
template <Id I, size_t N> std::array<double, N> priors()
{
    static_assert(first::kIds[size_t(I)].n == N, "costs: another number of values");
    std::array<double, N> a{};
    std::copy_n(first::Current().base.ms[size_t(I)].begin(), N, a.begin());
    return a;
}
// a single value under a name of its own, read where it is used
template <Id I> struct Live { operator double() const { return prior<I>(); } };

// ---- the laws every route's Auto shares, ms per source frame for an output of pix 4K pictures. C: the route's Costs
// a stage's cost against its cost at 4K: a fixed share and one that grows with the pixels
template <Id I> double sizeShare(double pix) { const auto s = priors<I, 2>(); return s[0] + s[1] * pix; }
// VFG's batch at multiplier m; quality 0 Low, 1 Medium, 2 High
template <class C> double vfgMs(const C& c, int quality, int m, double pix)
{
    if (m < 2) return 0;
    const size_t i = size_t(std::min(m - 2, int(kMaxPoints) - 1));
    return (quality >= 2 ? c.vfgHigh[i] : quality <= 0 ? c.vfgMedium[i] * c.vfgLowShare : c.vfgMedium[i]) * sizeShare<Id::VfgSize>(pix) * c.card;
}
// RTX VSR's table for a style (settings.h VsrStyle: 1 high bitrate, 2 streaming, else standard) and its cost at level 1 to 4, before the card factor
template <class C> const std::array<double, 4>& vsrTable(const C& c, int style) { return style == 1 ? c.vsrUpHb : style == 2 ? c.vsrUpSt : c.vsrUp; }
// It takes as long as the picture it is given is large, whatever it makes of it (the harness, High from 1080p: 1.59 ms to 4K, 1.56 to 1440p; NVIDIA: 0.43 of
// that from 720p); the tables are from 1080p. c.srcPix: the film's picture / 4K, 0 = not known, the output then says it (1080p to 4K). At the output's own
// size it cleans only, its table is from 4K
template <class C> double vsrWork(const C& c, double pix) { constexpr double kFrom1080 = 4; return c.srcPix > 0 && c.srcPix < pix ? c.srcPix * kFrom1080 : pix; }   // 4K / 1080p
template <class C> double vsrMs(const C& c, const std::array<double, 4>& table, int level, double pix) { return level < 1 ? 0 : table[size_t(std::min(level, 4) - 1)] * vsrWork(c, pix) * c.vsrP95; }

}  // namespace pm::costs
