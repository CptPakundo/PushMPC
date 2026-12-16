// SPDX-License-Identifier: GPL-3.0-or-later
// Auto's one plan for the portable engines (CPU / Vulkan) on every route: facts in, plan out. Pure: the routes measure
// (Calibrate, CalibrateGpu, vrr_probe, the clock) and pass what they found; nothing here reads a setting or a clock.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include "decide.h"                           // the one plan (Decide, NoText): the portable engine is a row of it (f03, design C)
#include "../settings/settings_abi.h"         // PM_SMOOTHER_AUTO / _OFF
#include "policy_set.h"                       // the user's preset: its order and its numbers (share, showMs4k, cpuMaxHeight): data
#include "portable_costs.h"                   // PortableCosts

namespace pm {

inline constexpr int kPortableMaxK = 16;
struct PortableFacts {
    int smoother = PM_SMOOTHER_AUTO;   // 0 Auto, 1 off, 2..kPortableMaxK fixed (the registry's Smoother words)
    double srcFps = 0, displayHz = 0;  // displayHz <= 0: unknown (planned as the one plan's unread display, kDesktopHz fixed)
    int height = 0;
    int vrr = -1;                      // 1 variable refresh runs (vrr_probe.h), 0 / -1 a fixed refresh (known / assumed)
    bool gpu = false;                  // the GPU engine: no height cap (its costs are measured the same way)
    double showMs = -1;                // the player's GPU work per shown frame; < 0: the prior; 0: full screen (no composition)
    bool anyPhasePerRefresh = false;   // the route renders any timestep for each refresh (capture)
    double pairMs = 0, genMs = 0;      // costs: one pair (portable::PairMs: HUD cost only when the lock runs), one generated frame
    bool enable = true;                // false: PushMPC is off (the Enable setting): no plan at all
};
// The display probe (vrr_probe.h VrrActive(fullscreen)) runs only when PushMPC is on: nothing runs while it is off (-1: unknown).
template <class Probe> int VrrWhenOn(bool enable, int fullscreen, Probe&& probe) { return enable ? probe(fullscreen) : -1; }
// A route's facts: the costs measured only when the plan reads them (on, Smoother not Off), then the display probe through VrrWhenOn
template <class Costs, class Probe> PortableFacts PortableFactsFor(bool enable, int smoother, double srcFps, double displayHz, int h, int fullscreen, bool gpu, double showMs, Costs&& costs, Probe&& probe)
{
    const PortableCosts c = enable && smoother != PM_SMOOTHER_OFF ? PortableCosts(costs()) : PortableCosts{};
    PortableFacts f{ smoother, srcFps, displayHz, h, VrrWhenOn(enable, fullscreen, probe), gpu, showMs, false, c.pairMs, c.genMs };
    f.enable = enable;
    return f;
}
// K6 (ruling K5-1): what a route asks the plan with: its facts, the user's stored Auto preset id (no default: every route names
// the one it read; DecidePortable below resolves it) and its route (the route table's fixed words and stages)
struct PortableAsk { PortableFacts facts; std::string preset; RouteId route; PortableAsk(const PortableFacts& f, std::string p, RouteId r) : facts(f), preset(std::move(p)), route(r) {} };
struct PortablePlan {
    enum Mode { Off, K, EveryRefresh };
    Mode mode = Off;
    int k = 1;
    double costMs = 0, budgetMs = 0;
    std::string why;                   // the Describe line
};

// Auto through the one plan (decide.h; f03 design C): the portable engine is one engine row (its provider in the types data, ordered
// by the core fact) with the route's measured costs on its resource (the CPU engine: CPU time; the GPU engine: GPU time with the
// player's work per shown frame, the preset's showMs4k prior unless measured), the route's fixed words and stages (no pushcore graph),
// the user's preset (its order and its numbers share, showMs4k, cpuMaxHeight: data). The CPU engine stops at x2 above the preset's
// height for Auto only (a fixed setting stays as it is); a route that renders any timestep per refresh takes every refresh its own
// frame where that fits. The Describe line words the plan's numbers.
inline constexpr const char* kPortableProvider = "push.portable";
inline PortablePlan DecidePortable(const PortableAsk& a)
{
    const PortableFacts& f = a.facts;
    PortablePlan r;
    if (!f.enable) { r.why = "PushMPC is off (Enable = 0)"; return r; }
    const LadderOrder& ord = policy::OrderOf(a.preset);
    const double fps = f.srcFps > 0 ? f.srcFps : 23.976, hz = f.displayHz > 0 ? f.displayHz : kDesktopHz;
    const double showMs = f.showMs >= 0 ? f.showMs : policy::NumberOf(ord.policy, policy::Num::ShowMs4k) * (double(f.height) * double(f.height) * 16.0 / 9.0) / (3840.0 * 2160.0);
    const int cpuMaxHeight = int(policy::NumberOf(ord.policy, policy::Num::CpuMaxHeight));
    const bool capped = !f.gpu && f.height > cpuMaxHeight;
    Settings s = ForRoute(Settings{}, a.route);
    s.smoother = f.smoother == PM_SMOOTHER_AUTO ? kAuto : f.smoother == PM_SMOOTHER_OFF ? kOff : f.smoother;
    const uint32_t width = uint32_t(f.height * 16.0 / 9.0);   // the 16:9 of the showMs prior (the facts carry the height only)
    Source src; src.fps = fps; src.h = uint32_t(f.height); src.w = width;
    Display d; d.refreshHz = hz; d.vrr = f.vrr == 1;
    Gpu g; g.family = kFamUnknown; g.available = g.hardware = 0; g.stages = kRoutes[a.route].stages;
    g.engineRows = { { kPortableProvider, kPortableMaxK, 0, { f.pairMs, f.genMs, f.gpu ? showMs : 0.0, !f.gpu }, capped ? 2 : 0, f.anyPhasePerRefresh } };
    const Choice c = Decide<NoText>(ord, s, src, d, Costs{}, g);
    r.budgetMs = c.budgetMs;
    char b[256];
    if (f.smoother == PM_SMOOTHER_OFF) { r.why = "Smoother off: no frame generation"; return r; }
    r.k = std::max(1, c.multiplier); r.costMs = c.fgRowMs;
    if (c.everyRefresh) {
        r.mode = PortablePlan::EveryRefresh;
        snprintf(b, sizeof(b), "every screen refresh its own frame (%.1f of %.1f ms per source frame)", r.costMs, r.budgetMs);
    } else if (f.smoother >= 2) {
        r.mode = PortablePlan::K;
        snprintf(b, sizeof(b), "x%d (your setting); measured %.1f ms per source frame of %.1f ms%s", r.k, r.costMs, r.budgetMs,
                 r.costMs > r.budgetMs ? (f.gpu ? ": over the budget, expect dropped frames" : ": over the CPU budget, expect dropped frames") : "");
    } else {
        r.mode = r.k > 1 ? PortablePlan::K : PortablePlan::Off;
        const FgSearch& m = c.fgSearch;
        const std::string stop = m.overRefresh ? "display x" + std::to_string(m.stopAt - 1) : m.stopAt ? "the budget stops x" + std::to_string(m.stopAt)
                               : capped ? "capped at x2 above " + std::to_string(cpuMaxHeight) + "p" : "the engine's most";
        if (m.overRefresh && m.stopAt == 2) snprintf(b, sizeof(b), "Auto: the display (%.2f Hz) is not faster than the source (%.3f fps): x1", hz, fps);
        else if (r.k == 1) snprintf(b, sizeof(b), f.gpu ? "Auto: the GPU path is too slow here (x2 needs %.1f ms per source frame, budget %.1f ms): x1" : "Auto: the CPU is too slow here (x2 needs %.1f ms per source frame, budget %.1f ms): x1", g.engineRows[0].cost.At(2), r.budgetMs);
        else snprintf(b, sizeof(b), "Auto: x%d (%s%s; %.1f ms per source frame of %.1f ms; motion %.1f ms, each generated frame %.1f ms%s)", r.k, stop.c_str(),
                      m.lastFit > r.k ? (f.vrr == 0 ? ", the even cadence at a fixed refresh" : ", the even cadence at a fixed refresh (assumed)") : f.vrr == 1 ? ", VRR" : "", r.costMs, r.budgetMs, f.pairMs, f.genMs,
                      f.gpu ? ", the player's share per shown frame included" : "");
    }
    r.why = b;
    return r;
}

}  // namespace pm
