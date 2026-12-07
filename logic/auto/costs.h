// logic/auto/costs.h - the cost model's predict(): a fitted per-stage law per key, answered with a confidence tag.
// Pure code (C++17): no OS, no GPU, no I/O. Built on logic/measure/robust.h. First slice (MEAS1 round M1): one stage law per
// key (source-size slot, quantile level); co-run terms, priors, capacity/slack and fits() arrive in later rounds.
// Key rule (design s9): one slot per source size from the start; no pooling across source sizes here.
#pragma once
#include <cmath>
#include <vector>
#include "../measure/robust.h"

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

}  // namespace pm::costs
