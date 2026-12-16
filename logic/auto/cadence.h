// logic/auto/cadence.h - the one cadence rule and what a frame may cost: whole counts of refreshes or frames, the longest hold on
// screen, the share of the source interval a plan may use, the one multiplier search. Every route's Auto reads it (the plan, the deliverer's pacing in
// routes/dshow/src/PushMpcPacing.h). Pure, plain C++17, the standard library only.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace pm {

// The one cadence rule (CAD-1 part B): a / b is a whole number k >= 1 within 2 % -> k, else 0. Refresh per output frame
// (CadenceEven: one new frame per k refreshes) and output rate per source cadence (part B: R = M_c * fps_c for every seen
// cadence; 24p and 30p share R = 8 x 29.97 with M = 10 / 8; 24p and 25p share none up to 10x -> a fixed M, part A).
inline constexpr double kCadenceTolerance = 0.02;
inline int WholeMult(double a, double b)
{
    if (!(b > 0)) return 0;
    const double r = a / b, k = std::round(r);
    return k >= 1 && std::fabs(r - k) / k <= kCadenceTolerance ? int(k) : 0;
}
inline bool CadenceEven(double refresh, double outFps) { return WholeMult(refresh, outFps) > 0; }
// Part B's built multiplier at on-screen rate R: the largest M_c = WholeMult(R, fps_c) over the cadences (the graph is built
// at it; one cadence = the submit path's per-pair k), 0 = part A (no cadence, one not whole at R or below 2x: never live, or above the ceiling).
inline int BuiltMult(double R, const double* fps, size_t n, int ceiling)
{
    int m = 0;
    for (size_t i = 0; i < n; i++) { const int k = WholeMult(R, fps[i]); if (k < 2) return 0; m = std::max(m, k); }
    return m <= ceiling ? m : 0;
}

// The longest time one output frame stays on screen (ms): with VRR 1 / fps; on a fixed refresh round(k) refreshes for an
// even cadence and ceil(k) for an uneven one (k = refresh / fps).
inline constexpr double kNoHoldMs = 1e9;   // no output rate
inline double HoldMs(double refreshHz, bool vrr, double outFps)
{
    if (outFps <= 0) return kNoHoldMs;
    if (vrr) return 1000.0 / outFps;
    const double k = refreshHz / outFps;
    const double n = CadenceEven(refreshHz, outFps) ? std::round(k) : std::ceil(k);
    return std::max(1.0, n) * 1000.0 / refreshHz;
}
// The best multiplier on this screen among those offered, smallest first: the shortest longest hold, a tie going to the even cadence, then to the larger
inline constexpr double kSameHoldMs = 0.05;
struct BestOnScreen {
    int k = 0; double holdMs = kNoHoldMs; bool even = false;   // k 0: none offered yet, the first one is taken
    void Offer(int m, double refreshHz, bool vrr, double srcFps)
    {
        const double hold = HoldMs(refreshHz, vrr, srcFps * m); const bool e = vrr || CadenceEven(refreshHz, srcFps * m);
        if (!k || hold < holdMs - kSameHoldMs || (std::fabs(hold - holdMs) <= kSameHoldMs && (e || !even))) *this = { m, hold, e };
    }
};
// One new frame on every refresh at a fixed refresh rate (kFixedRefreshSpareMs)
inline constexpr double kEveryRefreshBelow = 1.5;   // refreshes per output frame
inline bool EveryRefresh(double refreshHz, bool vrr, double outFps) { return !vrr && outFps > 0 && refreshHz / outFps < kEveryRefreshBelow; }
// CAD-4h: the applied source (CAD-5: replaces the filter's applied fps) and the one rule for "the source moved" since it, two bits that
// the callers take apart: kFpsMoved = fps over 3 % off the applied one (applied 0 = none yet; today's NR input, inputsBase, capOnlyInput),
// kSeenMoved = the seen-cadence count changed (src.nCad; ruling 12-08: an input beside the ladder ask = the seamless swap, never inputsBase / NR)
struct AppliedSource { double fps = 0; size_t seen = 0; };
// kLostMoved beside them: the applied plan's upscaler is struck (gates.h LostUpscalers), an input of the same kind as kSeenMoved
enum : int { kFpsMoved = 1, kSeenMoved = 2, kLostMoved = 4 };
constexpr double kFpsMovedFrac = 0.03;   // the 3 % rule above: the Auto thread's one re-decide band for a re-measured fps (shared with the open's check)
template <class S> inline int SourceMoved(const S& src, const AppliedSource& a) { return (a.fps > 0 && std::fabs(src.fps - a.fps) / a.fps > kFpsMovedFrac ? kFpsMoved : 0) | (std::max<size_t>(src.nCad, 1) != std::max<size_t>(a.seen, 1) ? kSeenMoved : 0); }   // CAD-8: one seen cadence is fps itself (cad.sameAsk): 0 <-> 1 no input

// ---- what the plan may use
// the plan's share of the source interval is preset data (policy.h Num::Share, read by decide.h, portable_k.h and apple_convert.h)
inline constexpr double kRefreshSlack = 1.02;     // output fps <= refresh x 1.02
inline constexpr double kHighSpareMs = 3.0;       // High (PushFlow Quality) only with this much p95 to spare (fg.quality hold "auto" until M6: HoldSpareMs)
// Fixed refresh (no VRR): a multiplier whose output reaches one new frame per refresh (refresh / fps < 1.5) has no slack
// for a late frame (it repeats a whole refresh, the hold doubles), so it must fit with this much more to spare. Measured
// (2026-11-26, 240 Hz windowed, 10x): clip A at a graph p95 of 34.9 of the 35.4 ms budget played clean; a 4K HDR episode
// at 40.0 dropped frames.
inline constexpr double kFixedRefreshSpareMs = 1.0;

// The one multiplier search ("highest that fits"; decide.h PickMultiplier calls it for every route): from 2x up to maxM,
// it stops at the first multiplier whose output passes the refresh (x kRefreshSlack) or that does not fit (fits(mm): the caller's
// budget test); among the ones kept (keep(mm): part B's pass-0 test) the best on this screen. Numbers only: the callers word the why.
struct MultSearch { int best = 1, lastFit = 1, stopAt = 0; bool overRefresh = false; BestOnScreen on; };   // stopAt 0: it reached maxM
template <class Fits, class Keep> inline MultSearch SearchMultiplier(double fps, double refreshHz, bool vrr, int maxM, Fits&& fits, Keep&& keep)
{
    MultSearch r;
    for (int mm = 2; mm <= maxM && !r.stopAt; ++mm) {
        if (fps * mm > refreshHz * kRefreshSlack) r.stopAt = mm, r.overRefresh = true;
        else if (!fits(mm)) r.stopAt = mm;
        else if (keep(mm)) { r.lastFit = mm; r.on.Offer(mm, refreshHz, vrr, fps); }
    }
    r.best = std::max(1, r.on.k);
    return r;
}

} // namespace pm
