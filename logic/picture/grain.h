// logic/picture/grain.h: the pure rules of grain removal (no GPU, no thread, no getenv). Contract: tests/contract/grain.cpp.
// Strength (ONE rule): the merge's per-band sD = the user's GrainStrength x the meter's measured level.
//   GrainStrength is a factor on the measured level (1.0 = the full measured level); its default is the user's
//   "half strength" choice (12-06 05:41 card), measured in round P547 (12-06): 0.5 best on 10 of 12 synthetic cases and never below no
//   removal; 1.0 fell below no removal on light grain over detail.
#pragma once
#include <cmath>
#include <cstdint>
#include "grain_math.h"   // SHARE_ONE

namespace pm::grain {
// unit: factor on the measured per-band grain level (dimensionless); source: user card 12-06 05:41 + round P547 (12-06)
inline constexpr double kStrengthDefault = 0.5;
inline constexpr int kBands = 6;   // the meter's per-band levels (grain_meter.h), the merge's sD bands
inline constexpr double kStrengthMin = 0.05, kStrengthMax = 2.0;   // the setting's range (PushMpcSettings GrainStrength, pushcore_abi grainStrength)
// The setting as the core uses it: out of range or not a number -> the default.
inline double StrengthOf(double setting) { return (setting >= kStrengthMin && setting <= kStrengthMax) ? setting : kStrengthDefault; }
// sD[b] = strength x level[b]; asIs (a TEST-pinned sD) passes the levels through unchanged.
inline void MergeStrength(const double level[kBands], double strength, bool asIs, double sD[kBands]) {
    const double k = asIs ? 1.0 : StrengthOf(strength);
    for (int b = 0; b < kBands; ++b) sD[b] = k * level[b];
}
// What removal took, to put as much back: per band what GmShare counted over a picture (taken: SHARE_ONE a pixel whose grain is all gone) ...
struct ShareWords { struct Band { uint32_t taken, seen; } band[kBands]; };
// ... and the deviation of the grain that is missing: of the level's energy that share, less what storing the merged picture in whole steps (`step` 10-bit codes: 4 in 8 bit)
// put in anew, a twelfth of the step's square. A band no pixel was counted in has its nearest counted one's, since who lays grain is smooth between bands; none counted: 0
inline void Amounts(const double level[kBands], const ShareWords& s, double step, double amount[kBands])
{
    const double kRounding = step * step / 12;
    for (int b = 0; b < kBands; ++b) { amount[b] = 0;
        for (int away = 0; away < kBands; ++away) { const int at = b >= away && s.band[b - away].seen ? b - away : b + away < kBands && s.band[b + away].seen ? b + away : -1; if (at < 0) continue;
            amount[b] = std::sqrt(std::max(0.0, level[at] * level[at] * s.band[at].taken / math::SHARE_ONE / s.band[at].seen - kRounding)); break; } }
}
// numpy's pairwise sum for n <= 128, so the float taps match the reference bit for bit
inline constexpr int kLanes = 8;
inline double NpSum(const double* a, int n)
{
    if (n < kLanes) { double r = 0; for (int i = 0; i < n; ++i) r += a[i]; return r; }
    double r[kLanes]; for (int k = 0; k < kLanes; ++k) r[k] = a[k]; int i = kLanes;
    for (; i < n - (n % kLanes); i += kLanes) for (int k = 0; k < kLanes; ++k) r[k] += a[i + k];
    double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7])); for (; i < n; ++i) res += a[i]; return res;
}
}  // namespace pm::grain
