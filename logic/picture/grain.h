// logic/picture/grain.h: the pure rules of grain removal (no GPU, no thread, no getenv). Contract: tests/contract/grain.cpp.
// Strength (ONE rule): the merge's per-band sD = the user's GrainStrength x the meter's measured level.
//   GrainStrength is a factor on the measured level (1.0 = the full measured level); its default is the user's
//   "half strength" choice (12-06 05:41 card), measured in round P547 (12-06): 0.5 best on 10 of 12 synthetic cases and never below no
//   removal; 1.0 fell below no removal on light grain over detail.
#pragma once
#include <cmath>

namespace pm::grain {
// unit: factor on the measured per-band grain level (dimensionless); source: user card 12-06 05:41 + round P547 (12-06)
inline constexpr double kStrengthDefault = 0.5;
inline constexpr int kBands = 6;   // the meter's per-band levels (grain_meter.h sd[6], the merge's sD bands)
inline constexpr double kStrengthMin = 0.05, kStrengthMax = 2.0;   // the setting's range (PushMpcSettings GrainStrength, pushcore_abi grainStrength)
// The setting as the core uses it: out of range or not a number -> the default.
inline double StrengthOf(double setting) { return (setting >= kStrengthMin && setting <= kStrengthMax) ? setting : kStrengthDefault; }
// sD[b] = strength x level[b]; asIs (a TEST-pinned sD) passes the levels through unchanged.
inline void MergeStrength(const double level[kBands], double strength, bool asIs, double sD[kBands]) {
    const double k = asIs ? 1.0 : StrengthOf(strength);
    for (int b = 0; b < kBands; ++b) sD[b] = k * level[b];
}
}  // namespace pm::grain
