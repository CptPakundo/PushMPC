// logic/auto/nr_cost.h - what Neural Rendering costs: the size it works at (one row per size policy of the engine), the size scale of its
// prior, the learned cost by work size, and the margins the plan keeps for it. Pure: no OS call, GPU or clock.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include "plan_costs.h"   // Costs; the settings (kNrSizeNative), the engine's size numbers
#include "sizes.h"

namespace pm {

// The engine's size policies (pipeline::NrSizePolicy), one row each
struct NrSize { int policy, boxH; const wchar_t* label; };   // boxH: the height of the 16:9 box it fits the input into, 0 = none
inline constexpr int kNrSizeRealtime = 0, kNrSize480 = 2, kNrSize720 = 3, kNrSize900 = 4, kNrSize1440 = 5, kNrSizeAuto = 6;   // the engine's numbers; kNrSizeNative: settings.h
inline constexpr NrSize kNrSizes[] = { { kNrSizeRealtime, 1080, L"1080p" }, { kNrSizeNative, 0, L"native" }, { kNrSize480, 480, L"480p" }, { kNrSize720, 720, L"720p" },
    { kNrSize900, 900, L"900p" }, { kNrSize1440, 1440, L"1440p" }, { kNrSizeAuto, 1080, L"1080p" } };
constexpr bool NrSizesInOrder() { for (size_t i = 0; i < std::size(kNrSizes); ++i) if (kNrSizes[i].policy != int(i)) return false; return true; }
static_assert(NrSizesInOrder() && kNrSizeRealtime == int(PUSHCORE_NR_SIZE_REALTIME) && kNrSizeAuto == int(PUSHCORE_NR_SIZE_AUTO), "kNrSizes: index = the engine's number");
// the policy's row; null = a manual percent + 100 (125..200) or no policy
inline constexpr const NrSize* NrSizeOf(int size) { return size >= 0 && size < int(std::size(kNrSizes)) ? &kNrSizes[size] : nullptr; }

// W4c: Neural Rendering's learned cost by the size it works at and its temporal flag.
// The engine's NR work size (veyra pipeline::ResolutionPlan, read in the PushFPS 4.5.4 headers): size Native = the NR input;
// Realtime (the engine default: Custom and an older core) / Auto / P480..P1440 fit it into a 16:9 box of that height, never
// enlarged. W4f: the input is NR's INPUT = the SR OUTPUT (pushcore logs "[pipeline-order] SR -> NR -> residual -> FG"; a
// 1080p source with SR to 4K and the Native dials logs "nr=3840x2160", harness route, NRT1): Decide passes the enlarged size
// when the plan enlarges, else the source; LearnCosts passes the running graph's output size (pushcore's output = the SR
// output). Every size policy takes that input (Realtime too: the engine fits the NR input into its box; for a source below
// 1080p with SR this is inferred from the engine's ResolutionPlan, not seen in a log). Recording and planning both use this
// function, so one configuration round-trips exactly at or above its measured work size (W4e: the size is kept with the
// value; an older value without it floors at its class representative and over-counts below it, W4d). A value a W4c-W4e
// build stored while SR enlarged was divided by the source's Mpx: it now plans high (e.g. ~4x for 1080p -> 4K Native).
inline constexpr int kNrCostClasses = 4;
inline constexpr double kNrCostClassMpx[kNrCostClasses] = { 1920.0 * 1080 / 1e6, 2560.0 * 1440 / 1e6, 3840.0 * 2160 / 1e6, 7680.0 * 4320 / 1e6 };
inline constexpr int kNrCostClassH[kNrCostClasses] = { 1080, 1440, 2160, 4320 };
static_assert(sizeof(Costs{}.nrPerMpx) / sizeof(Costs{}.nrPerMpx[0]) == kNrCostClasses, "Costs.nrPerMpx: one row per class");
inline constexpr double kNrBoxAspectW = 16.0, kNrBoxAspectH = 9.0;
inline double NrWorkMpx(double w, double h, int size)
{
    if (w <= 0 || h <= 0) return 0;
    const NrSize* row = NrSizeOf(size);
    const int lim = row ? row->boxH : 0;
    if (lim > 0) {
        const double fit = std::min({ 1.0, lim * kNrBoxAspectW / kNrBoxAspectH / w, lim / h });
        if (fit < 1.0) { w = double(std::max(1u, uint32_t(w * fit) & ~1u)); h = double(std::max(1u, uint32_t(h * fit) & ~1u)); }
    }
    return w * h / 1e6;
}
// W4f: the unmeasured prior's size scale (work Mpx over 1080p's). Measured (NRT1, RTX 5090, harness, model B, one clip):
// 4K / 1080p work = 2.84x for 4x the pixels (10.18 vs 3.59 ms; 2.7-2.9 across the grids), so sub-linear; the orchestrator's
// call: 3.0 at 4K, rounded up for caution. 1080p..4K: r^(ln 3 / ln 4) (1 at 1080p, 3 at 4K); above 4K nothing is measured,
// so no further discount: linear from the 4K point (3 x r / 4); never below 1. 1440p 1.578, 5K 5.333, 8K 12.
inline constexpr double kNrSizeScaleK = 0.7924812503605781;   // ln 3 / ln 4
inline constexpr double kNrScale4k = 3.0;   // 4K over 1080p, measured 2.84
inline double NrSizeScale(double mpx)
{
    const double r = mpx / kNrCostClassMpx[0];
    if (!(r > 1.0)) return 1.0;
    return r <= 4.0 ? std::pow(r, kNrSizeScaleK) : kNrScale4k * r / 4.0;
}
// NRS7 / S11: NR priority Performance's work-size steps are the policy data's nr.size levels, largest first (types.json, push.nr:
// native, 5 = 1440p, realtime = the 1080p box). Auto lowers NR's work size along these before any frame generation multiplier step-down;
// NR priority Visuals and a size the presets do not set (Custom / an older core: the engine's default) never move. The one size
// parser: an engine number, or native / realtime (-1: none). The reader declares these natives (NrSizeDeclared, policy.h Declared),
// so a level it cannot read fails the parse at start with its reason. The quiet-PC measurement may re-size the costs
// (kNrFgMargin4kMs, the NR priors); the raise spare below is its only copy.
inline int NrSizeParse(std::string_view v) { return v == "native" ? kNrSizeNative : v == "realtime" ? kNrSizeRealtime : v.size() == 1 && NrSizeOf(v[0] - '0') ? v[0] - '0' : -1; }
inline std::pair<const std::string, std::set<std::string>> NrSizeDeclared()
{
    std::set<std::string> n{ "native", "realtime" };
    for (size_t i = 0; i < std::size(kNrSizes); ++i) n.insert(std::to_string(i));
    return { "nr.size/push.nr", n };
}
// NRS7: a size above the running one needs this much more room (the kTierHoldMs idiom: 1.5 ms covers twice the 12-06 row-to-row
// drift of the learned terms), so a step down does not flip back on the next re-plan
constexpr double kNrSizeUpSpareMs = 1.5;
// NRS7: a work-size order for the apply gate (larger = more NR work); a manual percent (125..200) by its percent of 4K's height
inline constexpr int kNrRankNative = 100000, kNrPercentBase = 100, kNrPercentMin = 125, kNrPercentMax = 200;
inline int NrSizeRank(int size)
{
    if (const NrSize* row = NrSizeOf(size)) return row->boxH ? row->boxH : kNrRankNative;
    return size >= kNrPercentMin && size <= kNrPercentMax ? (size - kNrPercentBase) * int(kTargets[kTarget4k].h) / kNrPercentBase : 0;
}
inline const wchar_t* NrSizeLabel(int size) { const NrSize* row = NrSizeOf(size); return row ? row->label : L"manual"; }
// W4g: the learned cross-class scale's curve: NrSizeScale above 1080p (the prior's curve), linear in pixels at or below it
// (a value measured below 1080p scales up by its pixels to 1080p first: the over-count-safe side; NrSizeScale's floor of 1
// would plan a 720p measurement at 4K at only 3x its own ms)
inline double NrSizeCurve(double mpx)
{
    const double r = std::max(1e-6, mpx) / kNrCostClassMpx[0];
    return r <= 1.0 ? r : NrSizeScale(mpx);
}
// the work-size class: the nearest representative by pixel ratio
inline constexpr double kNrFar = 1e30;
inline int NrCostClass(double mpx)
{
    int best = 0; double bd = kNrFar;
    for (int i = 0; i < kNrCostClasses; ++i) { const double d = std::abs(std::log(std::max(1e-6, mpx) / kNrCostClassMpx[i])); if (d < bd) { bd = d; best = i; } }
    return best;
}
inline std::wstring NrCostSlotName(int cls, bool temporal) { return std::format(L"NrMpx-{}-t{}", kNrCostClassH[cls], temporal ? 1 : 0); }
// W4e: the companion value: the work Mpx the slot's value was measured at (PushMpcLearned.h pairs it by session)
inline std::wstring NrAtSlotName(int cls, bool temporal) { return std::format(L"NrAtMpx-{}-t{}", kNrCostClassH[cls], temporal ? 1 : 0); }
inline constexpr double kNrAtMpxLo = 0.01, kNrAtMpxHi = 50;
// The learned NR ms for a plan at `mpx` work megapixels: the same class + temporal flag -> its per-Mpx value x mpx, never below
// per-Mpx x the size it was measured at (W4e: nrAtMpx; a value without a stored size - an older key - floors at the class
// representative as in W4d: the old NrMs never plans below itself, and such a value measured below its class size plans above
// its own measurement); else the nearest measured class of the same flag, its measured ms scaled by the size curve (W4g:
// NrSizeCurve, the prior's NrSizeScale above 1080p, pixels below; was the pixel ratio) but never below that measured ms; else
// the other flag the same way. The same class stays linear per Mpx (a small step at class boundaries).
// Temporal on with only temporal-off measurements: NOT MODELLED (no factor): the temporal-off number, so the temporal pass's own
// cost is under-counted until a temporal-on graph is measured. The reverse (only temporal-on measured) over-counts. The old
// "NrMs" (one ms value, recorded without size / temporal) counts as the 1080p temporal-off class at 1920x1080 when that class has
// no new value (the old route's Realtime size fit; a smaller source then was smaller work: unknowable, taken as 1080p).
// false: nothing learned (the caller uses the priors).
inline bool NrPlanMs(const Costs& c, double mpx, bool temporal, double& out)
{
    double per[kNrCostClasses][2], at[kNrCostClasses][2]; bool has[kNrCostClasses][2];
    for (int i = 0; i < kNrCostClasses; ++i)
        for (int t = 0; t < 2; ++t) {
            per[i][t] = c.nrPerMpx[i][t]; has[i][t] = c.nrLearnedAt[i][t] && c.nrPerMpx[i][t] > 0;
            at[i][t] = c.nrAtMpx[i][t] > 0 ? c.nrAtMpx[i][t] : kNrCostClassMpx[i];   // W4e: the measured size, else the class
        }
    if (!has[0][0] && c.learnedNr && c.nrMs > 0) { per[0][0] = c.nrMs / kNrCostClassMpx[0]; at[0][0] = kNrCostClassMpx[0]; has[0][0] = true; }
    const int want = NrCostClass(mpx);
    for (int pass = 0; pass < 2; ++pass) {
        const int t = (pass == 0) == temporal ? 1 : 0;
        if (has[want][t]) { out = per[want][t] * std::max(mpx, at[want][t]); return true; }   // W4d/W4e: never below its measured ms
        int best = -1; double bd = kNrFar;
        for (int i = 0; i < kNrCostClasses; ++i)
            if (has[i][t]) { const double d = std::abs(std::log(kNrCostClassMpx[i] / kNrCostClassMpx[want])); if (d < bd) { bd = d; best = i; } }
        if (best >= 0) { out = per[best][t] * at[best][t] * std::max(1.0, NrSizeCurve(mpx) / NrSizeCurve(at[best][t])); return true; }   // W4g
    }
    return false;
}
// NRS6: frame generation beside NR, a margin at every FG fit test (PlanState::fits), waived for the running tier (its in-session
// learned costs already carry the rise; a margin there would step the running graph down by itself). NRS4 measured, native 4K
// 59.94p, RTX 5090: with FG beside NR the learned Base4kMs rose 1.55 -> ~3.5 ms and NR 1.034 -> ~1.15 ms per Mpx (+~1.0 ms at
// 8.29 Mpx), ~3 ms in all, which the plan did not count. 2.5 ms at 4K, scaled by the frame size the base term uses (pixFg) [I:
// one clip, one card; the split between the base and NR terms is not separated]. Only nr && multiplier >= 2; x1 never sees it.
constexpr double kNrFgMargin4kMs = 2.5;
// NRS6: the learned NR (the NR stage's own timing) under-read the graph's NR by 19-26 % (NRS2; NRS4: native 4K 1.034 ms per Mpx =
// 8.58 ms vs the harness's 60p graph p95 11.59 ms on the same clip). Where the NR prior is a guess, a learned value is planned x 1.25.
constexpr double kNrLearnedUnderRead = 1.25;
// NRS6: only a family whose NR prior is measured (FamilyFacts.nrMeasured) plans NR at no less than the prior x the size scale (the NRS5
// floor); a guessed prior never overrides a real measurement.

} // namespace pm
