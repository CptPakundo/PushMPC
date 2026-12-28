// logic/auto/sizes.h - picture sizes: the share of a 4K picture, even extents, what an upscale goes to. Every route's Auto reads it
// (the Linux NVIDIA route's facts, nvl_auto.h, too). Pure, plain C++17, the standard library only.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace pm {

enum class UpscaleTarget;   // logic/settings/settings.h: Screen 0, else kTargets' row + 1 (checked in plan_costs.h)
struct Extent { uint32_t w, h; };
inline constexpr Extent kTargets[] = { { 2560, 1440 }, { 3840, 2160 }, { 5120, 2880 } };   // 1440p, 4K, 5K: the smallest first
inline constexpr size_t kTargetRows = sizeof(kTargets) / sizeof(kTargets[0]), kTarget4k = 1;

inline double Pix(double w, double h) { return w * h / (double(kTargets[kTarget4k].w) * double(kTargets[kTarget4k].h)); }
inline uint32_t Even(double v) { return uint32_t(v + 0.5) & ~1u; }
// Screen: the smallest target at least as high as the display, else the largest
inline size_t ScreenTarget(uint32_t displayH) { size_t i = 0; while (i + 1 < kTargetRows && displayH > kTargets[i].h) ++i; return i; }
inline UpscaleTarget ResolvedTarget(UpscaleTarget t, uint32_t displayH) { return int(t) ? t : UpscaleTarget(ScreenTarget(displayH) + 1); }
inline Extent TargetExtent(UpscaleTarget t, uint32_t displayH)
{
    const int i = int(ResolvedTarget(t, displayH)) - 1;
    return kTargets[i >= 0 && size_t(i) < kTargetRows ? size_t(i) : kTarget4k];
}

inline constexpr double kEnlargeFrom = 1.05;   // a picture within 5 % of the output size is not enlarged

// The optional ways from a source to the same output. Two steps, each enlarging alike, where the picture is enlarged more than kTwoStepsFrom
// times; above = enlarged past the output, then shrunk. Both on: two steps where they apply, else above
inline constexpr double kTwoStepsFrom = 2.0;   // a prior, the models' usual single step; not measured (notes of the test pass)
inline constexpr Extent kLargest = { 7680, 4320 };
// a picture made as large as fits the target, where that is worth enlarging for; else as it is
inline Extent Enlarged(Extent src, Extent target)
{
    const double scale = std::min(double(target.w) / src.w, double(target.h) / src.h);
    return scale > kEnlargeFrom ? Extent{ Even(src.w * scale), Even(src.h * scale) } : src;
}
inline Extent Between(Extent src, Extent out) { return { Even(std::sqrt(double(src.w) * out.w)), Even(std::sqrt(double(src.h) * out.h)) }; }
inline Extent Above(Extent out)
{
    const double f = std::min({ 2.0, double(kLargest.w) / out.w, double(kLargest.h) / out.h });
    return { Even(out.w * f), Even(out.h * f) };
}
enum class SrWay { Once, TwoSteps, Above };
inline SrWay SrWayOf(bool twoSteps, bool above, Extent src, Extent out)
{
    const double scale = std::min(double(out.w) / src.w, double(out.h) / src.h);
    if (twoSteps && scale > kTwoStepsFrom) return SrWay::TwoSteps;
    return above && scale > kEnlargeFrom && Above(out).w > out.w ? SrWay::Above : SrWay::Once;
}

} // namespace pm
