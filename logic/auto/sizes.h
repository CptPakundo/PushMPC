// logic/auto/sizes.h - picture sizes: the share of a 4K picture, even extents, what an upscale goes to. Every route's Auto reads it
// (the Linux NVIDIA route's facts, nvl_auto.h, too). Pure, plain C++17, the standard library only.
#pragma once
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

} // namespace pm
