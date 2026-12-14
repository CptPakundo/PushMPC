// SPDX-License-Identifier: GPL-3.0-or-later
// Auto's one plan for the portable engines (CPU / Vulkan) on every route: facts in, plan out. Pure: the routes measure
// (Calibrate, CalibrateGpu, vrr_probe, the clock) and pass what they found; nothing here reads a setting or a clock.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include "cadence.h"                          // BestOnScreen, EveryRefresh, kFixedRefreshSpareMs
#include "../settings/settings_abi.h"         // PM_SMOOTHER_AUTO / _OFF

namespace pm {

inline constexpr int kPortableMaxK = 16;
inline constexpr double kPortableSeedShare = 0.6;
inline constexpr int kPortableCpuMaxHeight = 1080;
// The limits Auto keeps to. K5 reads them from the per-preset policy data (notes-dr-pk1/read.md section 3); until then:
struct PortableLimits {
    // Per source frame the engine costs one motion estimation (both ways) and k - 1 generated frames; that must fit in this
    // share of the source frame interval (the decoder, the player's own work and the copies need the rest).
    double share = kPortableSeedShare;
    // The player's own work per shown 4K frame on the GPU (its scaling and presentation, a window's desktop composition):
    // PushMpcAuto.h measured 0.33 ms for the composition on an RTX 5090; the GPUs these engines run on are taken as about
    // 3x slower (prior). It counts against the GPU engine's budget only (the CPU engine's budget is CPU time).
    double showMs4k = 1.0;
    int cpuMaxHeight = kPortableCpuMaxHeight;   // the CPU engine stops at x2 above this height
};
struct PortableFacts {
    int smoother = PM_SMOOTHER_AUTO;   // 0 Auto, 1 off, 2..kPortableMaxK fixed (the registry's Smoother words)
    double srcFps = 0, displayHz = 0;  // displayHz <= 0: unknown (Auto then aims at x2)
    int height = 0;
    int vrr = -1;                      // 1 variable refresh runs (vrr_probe.h), 0 / -1 a fixed refresh (known / assumed)
    bool gpu = false;                  // the GPU engine: no height cap (its costs are measured the same way)
    double showMs = -1;                // the player's GPU work per shown frame; < 0: the prior; 0: full screen (no composition)
    bool anyPhasePerRefresh = false;   // the route renders any timestep for each refresh (capture)
    double pairMs = 0, genMs = 0;      // costs: one pair (portable::PairMs: HUD cost only when the lock runs), one generated frame
    PortableLimits limits;
    bool enable = true;                // false: PushMPC is off (the Enable setting): no plan at all
};
// The display probe (vrr_probe.h VrrActive(fullscreen)) runs only when PushMPC is on: nothing runs while it is off (-1: unknown).
template <class Probe> int VrrWhenOn(bool enable, int fullscreen, Probe&& probe) { return enable ? probe(fullscreen) : -1; }
// A route's costs: a value it already holds, or its calibration as a callable returning one
struct PortableCosts { double pairMs = 0, genMs = 0; PortableCosts operator()() const { return *this; } };
// A route's facts: the costs measured only when the plan reads them (on, Smoother not Off), then the display probe through VrrWhenOn
template <class Costs, class Probe> PortableFacts PortableFactsFor(bool enable, int smoother, double srcFps, double displayHz, int h, int fullscreen, bool gpu, double showMs, Costs&& costs, Probe&& probe)
{
    const PortableCosts c = enable && smoother != PM_SMOOTHER_OFF ? PortableCosts(costs()) : PortableCosts{};
    PortableFacts f{ smoother, srcFps, displayHz, h, VrrWhenOn(enable, fullscreen, probe), gpu, showMs, false, c.pairMs, c.genMs };
    f.enable = enable;
    return f;
}
struct PortablePlan {
    enum Mode { Off, K, EveryRefresh };
    Mode mode = Off;
    int k = 1;
    double costMs = 0, budgetMs = 0;
    std::string why;                   // the Describe line
};

// Auto: the multiplier up to the display's (best on screen at a fixed refresh, cadence.h: 240 Hz: 5x rather than an uneven
// 6x-9x; one new frame per refresh needs kFixedRefreshSpareMs more), or, on a route that renders any timestep per refresh, every
// refresh its own frame when that fits. A fixed setting stays as it is.
inline PortablePlan DecidePortable(const PortableFacts& f)
{
    PortablePlan r;
    if (!f.enable) { r.why = "PushMPC is off (Enable = 0)"; return r; }
    const double fps = f.srcFps > 0 ? f.srcFps : 23.976, hz = f.displayHz;
    r.budgetMs = 1000.0 / fps * f.limits.share;
    const double showMs = f.showMs >= 0 ? f.showMs : f.limits.showMs4k * (double(f.height) * double(f.height) * 16.0 / 9.0) / (3840.0 * 2160.0);
    auto cost = [&](int k) { return k <= 1 ? 0.0 : f.pairMs + (k - 1) * f.genMs + (f.gpu ? k * showMs : 0.0); };
    const bool anyRate = f.vrr == 1 || hz <= 0;   // no fixed refresh to keep to
    auto spare = [&](int k) { return EveryRefresh(hz, anyRate, fps * k) ? kFixedRefreshSpareMs : 0.0; };
    char b[256];
    if (f.smoother == PM_SMOOTHER_OFF) { r.why = "Smoother off: no frame generation"; return r; }
    if (f.smoother >= 2) {
        r.mode = PortablePlan::K; r.k = std::min(f.smoother, kPortableMaxK); r.costMs = cost(r.k);
        snprintf(b, sizeof(b), "x%d (your setting); measured %.1f ms per source frame of %.1f ms%s", r.k, r.costMs, r.budgetMs,
                 r.costMs > r.budgetMs ? (f.gpu ? ": over the budget, expect dropped frames" : ": over the CPU budget, expect dropped frames") : "");
        r.why = b;
        return r;
    }
    if (f.anyPhasePerRefresh && hz > 0) {
        const double every = f.pairMs + std::max(0.0, std::ceil(hz / fps) - 1) * f.genMs;
        if (every <= r.budgetMs) {
            r.mode = PortablePlan::EveryRefresh; r.costMs = every;
            snprintf(b, sizeof(b), "every screen refresh its own frame (%.1f of %.1f ms per source frame)", every, r.budgetMs);
            r.why = b;
            return r;
        }
    }
    const int displayK = hz > 0 ? std::clamp(int(std::floor(hz / fps + 0.02)), 1, kPortableMaxK) : 2;
    const int cap = !f.gpu && f.height > f.limits.cpuMaxHeight ? 2 : kPortableMaxK;
    const int want = std::min(displayK, cap);
    int lastFit = 1;
    BestOnScreen best;
    for (int c = 2; c <= want; ++c) {
        if (cost(c) + spare(c) > r.budgetMs) break;
        lastFit = c;
        best.Offer(c, hz, anyRate, fps);
    }
    r.k = std::max(1, best.k); r.costMs = cost(r.k);
    r.mode = r.k > 1 ? PortablePlan::K : PortablePlan::Off;
    if (want <= 1) snprintf(b, sizeof(b), "Auto: the display (%.2f Hz) is not faster than the source (%.3f fps): x1", hz, fps);
    else if (r.k == 1) snprintf(b, sizeof(b), f.gpu ? "Auto: the GPU path is too slow here (x2 needs %.1f ms per source frame, budget %.1f ms): x1" : "Auto: the CPU is too slow here (x2 needs %.1f ms per source frame, budget %.1f ms): x1", cost(2), r.budgetMs);
    else snprintf(b, sizeof(b), "Auto: x%d (display x%d%s%s; %.1f ms per source frame of %.1f ms; motion %.1f ms, each generated frame %.1f ms%s)", r.k, displayK,
                  cap < displayK ? ", capped at x2 above 1080p" : "", lastFit > r.k ? (f.vrr == 0 ? ", the even cadence at a fixed refresh" : ", the even cadence at a fixed refresh (assumed)") : f.vrr == 1 ? ", VRR" : "", r.costMs, r.budgetMs, f.pairMs, f.genMs,
                  f.gpu ? ", the player's share per shown frame included" : "");
    r.why = b;
    return r;
}

}  // namespace pm
