// logic/measure/robust.h - the one quantile rule, median/MAD, robust affine fit and residual scorer.
// Pure code: no OS, no GPU, no I/O (C++17). Every Auto cost/margin statistic goes through these (design: notes MEAS1 s8-9).
// No policy numbers live here: the quantile level and any k are arguments supplied by the caller's policy input.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <map>
#include <utility>
#include <vector>

namespace pm::measure {

// The one quantile rule: linear interpolation between order statistics (Hyndman-Fan type 7). q in [0,1].
// Returns NaN for an empty sample.
// The first form sorts the caller's values where they are: nothing is allocated.
inline double quantile(double* v, size_t n, double q) {
    if (!n) return std::nan("");
    std::sort(v, v + n);
    q = std::clamp(q, 0.0, 1.0);
    const double h = q * double(n - 1);
    const size_t lo = size_t(std::floor(h));
    const size_t hi = std::min(lo + 1, n - 1);
    return v[lo] + (h - double(lo)) * (v[hi] - v[lo]);
}
inline double quantile(std::vector<double> v, double q) { return quantile(v.data(), v.size(), q); }
inline double median(const std::vector<double>& v) { return quantile(v, 0.5); }

// The two rank rules of the Windows core's decisions, kept as they decide: always a value that was measured, in place, -1 without one.
// nearestRank: the smallest value with at least q of them at or below it; upperMedian: v[n / 2] of the sorted values
inline double nearestRank(double* v, size_t n, double q) {
    if (!n) return -1.0;
    const size_t k = std::min(n - 1, size_t(std::max(1.0, std::ceil(q * double(n)))) - 1);
    std::nth_element(v, v + k, v + n);
    return v[k];
}
inline double upperMedian(double* v, size_t n) {
    if (!n) return -1.0;
    std::nth_element(v, v + n / 2, v + n);
    return v[n / 2];
}

// A seed measurement (CPU and GPU calibration): one untimed warm-up, then per column the median of n timed samples.
// sample(s) fills one sample's columns; false = the run failed (no seed). cold: the warm-up's columns (logged only).
template <size_t M, class Sample> bool WarmMedian(int n, Sample&& sample, std::array<double, M>& out, std::array<double, M>* cold = nullptr) {
    std::array<std::vector<double>, M> v;
    for (int r = 0; r <= n; ++r) {
        std::array<double, M> s{};
        if (!sample(s)) return false;
        if (r == 0 && cold) *cold = s;
        if (r > 0) for (size_t i = 0; i < M; ++i) v[i].push_back(s[i]);
    }
    for (size_t i = 0; i < M; ++i) out[i] = median(v[i]);
    return true;
}

// Median absolute deviation, scaled to the normal sigma (1.4826 = 1 / Phi^-1(3/4), a definition, not a tuning value).
inline double mad(const std::vector<double>& v) {
    const double m = median(v);
    std::vector<double> d;
    d.reserve(v.size());
    for (double x : v) d.push_back(std::fabs(x - m));
    return 1.4826 * median(d);
}

// Affine law y = a + b x over the observed x range (the validity hull). Robust: Theil-Sen (median of pairwise slopes over
// pairs with distinct x, intercept = median of y - b x). With 2 sizes the line is exact by
// construction (and with 3 the median line passes through two points), so the residual scale is UNDEFINED below 4 sizes.
struct AffineFit {
    bool ok = false;
    double a = 0, b = 0;
    double xMin = 0, xMax = 0;  // validity hull
    int distinctX = 0, n = 0;
    bool scaleDefined = false;
    double residualScale = 0;  // MAD of residuals, only when scaleDefined
    double at(double x) const { return a + b * x; }
    bool inside(double x) const { return x >= xMin && x <= xMax; }
};

inline AffineFit fitAffine(const std::vector<double>& x, const std::vector<double>& y) {
    AffineFit f;
    if (x.size() != y.size() || x.empty()) return f;
    f.n = int(x.size());
    std::vector<double> xs = x;
    std::sort(xs.begin(), xs.end());
    f.distinctX = int(std::unique(xs.begin(), xs.end()) - xs.begin());
    f.xMin = xs.front();
    f.xMax = *std::max_element(x.begin(), x.end());
    if (f.distinctX < 2) return f;  // no slope from one size
    std::vector<double> slopes;
    for (size_t i = 0; i < x.size(); ++i)
        for (size_t j = i + 1; j < x.size(); ++j)
            if (x[j] != x[i]) slopes.push_back((y[j] - y[i]) / (x[j] - x[i]));
    f.b = median(slopes);
    std::vector<double> icp;
    for (size_t i = 0; i < x.size(); ++i) icp.push_back(y[i] - f.b * x[i]);
    f.a = median(icp);
    f.ok = true;
    if (f.distinctX > 3) {  // Theil-Sen through 3 sizes passes through two of them: MAD 0 by construction, not a scale
        std::vector<double> r;
        for (size_t i = 0; i < x.size(); ++i) r.push_back(y[i] - f.at(x[i]));
        f.residualScale = mad(r);
        f.scaleDefined = true;
    }
    return f;
}

// Residual scorer: every scored prediction adds (measured - predicted). Margins come from this distribution (model error),
// read at the caller's quantile. Kinds are kept apart: a law residual (held-out size) is not a replicate residual (same size).
struct ResidualScorer {
    std::vector<double> law, replicate;
    void add(double measured, double predicted, bool sameSizeReplicate) {
        (sameSizeReplicate ? replicate : law).push_back(measured - predicted);
    }
    double lawQuantile(double q) const { return quantile(law, q); }
    double replicateQuantile(double q) const { return quantile(replicate, q); }
};

// What the sizes measured on this PC say of one that was not, for work whose cost goes with the picture's pixels: ms by pixels, one kind of work. The dearest of
// its nearest size below and above, each by the pixels, and of the straight line through its two nearest ones: small pictures have a part that does not shrink,
// large ones may outgrow a cache, and a line shows both where two sizes do. Above every measured size no further than twice its width and height. 0: nothing to say
inline constexpr double kFarthest = 4;   // in pixels: from one common film size to the next (1080p to 4K)
inline double BySize(const std::map<double, double>& ms, double pixels)
{
    const auto above = ms.lower_bound(pixels);
    if (ms.empty() || !(pixels > 0) || (above == ms.end() && pixels > kFarthest * std::prev(above)->first)) return 0;
    double most = 0; std::vector<std::pair<double, double>> two;
    if (above != ms.end()) two.push_back(*above);
    if (above != ms.begin()) two.push_back(*std::prev(above));
    for (const auto& [at, is] : two) most = (std::max)(most, is * pixels / at);
    if (two.size() == 1) { if (above != ms.end()) { if (std::next(above) != ms.end()) two.push_back(*std::next(above)); } else if (ms.size() > 1) two.push_back(*std::prev(std::prev(above))); }
    if (two.size() == 2) most = (std::max)(most, two[0].second + (two[1].second - two[0].second) * (pixels - two[0].first) / (two[1].first - two[0].first));
    return most;
}

}  // namespace pm::measure
