// logic/picture/grain.h: the pure rules of grain removal (no GPU, no thread, no getenv). Contract: tests/contract/grain.cpp.
// Strength (ONE rule): the merge's per-band sD = the user's GrainStrength x the meter's measured level.
//   GrainStrength is a factor on the measured level (1.0 = the full measured level); its default is the user's
//   "half strength" choice (12-06 05:41 card), measured in round P547 (12-06): 0.5 best on 10 of 12 synthetic cases and never below no
//   removal; 1.0 fell below no removal on light grain over detail.
#pragma once
#include <algorithm>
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
// What removal took, to put as much back: per band what GmShare counted over a picture (grain_math.h Missing: how many pixels, and what is missing at them, seen in two ways) ...
struct ShareWords { struct Band { uint32_t seen; int32_t apart, alike; } band[kBands]; };
// Pixels a band needs to speak for itself: on drawn grain a pixel's missing energy scatters by up to 3 times its mean, so of 256 the deviation is right to 9 percent
inline constexpr double kSpeaks = 256;
// A neighbour laid on from half a pixel away both ways keeps 0.41 of the energy of grain that is as fine as can be (Keys): what the pictures show `apart` is then twice what they show `alike`.
// More than that is no grain of their own but a centre unlike two pictures that are each other's
inline constexpr double kSoftest = 2;
// ... and the deviation of the grain that is missing: the energy counted, the larger of what the two ways say since as a rule each errs by falling short, less what storing the merged picture in
// whole steps (`step` 10-bit codes: 4 in 8 bit) put in anew, a twelfth of the step's square. sD: the merge's, whose square the count is in. A band with too few pixels has them together with
// its nearest ones; none counted: 0
inline void Amounts(const double sD[kBands], const ShareWords& s, double step, double amount[kBands])
{
    const double kRounding = step * step / 12;
    for (int b = 0; b < kBands; ++b) { double seen = 0, missing = 0;
        const auto add = [&](int at) { if (at < 0 || at >= kBands) return; const ShareWords::Band& n = s.band[at]; seen += n.seen; missing += sD[at] * sD[at] / math::SHARE_ONE * std::max<double>(n.alike, std::min(double(n.apart), kSoftest * n.alike)); };
        for (int away = 0; away < kBands && seen < kSpeaks; ++away) { add(b - away); if (away) add(b + away); }
        amount[b] = seen > 0 ? std::sqrt(std::max(0.0, missing / seen - kRounding)) : 0; }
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
