// PushMPC filter: the deliverer's timing rules (CPushMpcFilter::DelivererLoop / CopierLoop), header-only so
// filter\tools\auto_test.cpp can test them without the filter (P71, from P68 compare.md #7).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <vector>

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
// The deliverer's multiplier (m_mult) from the plan carried with the settings Auto applied, never the core's live per-pair k:
// plan = part B's plan multiplier (Choice.multiplier when Choice.built > it), 0 = part A -> the graph's own (its cap, VPL and
// FG fallbacks included, as before part B); a graph that fell back to no FG (1) paces at 1 either way.
inline uint32_t PlanMult(uint32_t graph, uint32_t plan) { const uint32_t g = graph ? graph : 1; return plan && g > 1 ? plan : g; }
// CAD-3b8: the inverse of ToCore / PlanOf for a Choice rewrite that keeps a graph (the graph that then runs carries its plan):
// plan below the graph (part B) -> multiplier = the plan, built = the graph; else (part A) -> the graph's multiplier, built 0
template <class C> inline void ChoiceMultOf(C& c, uint32_t graph, uint32_t plan) { const bool b = plan && graph > plan; c.multiplier = int(b ? plan : graph); c.built = b ? int(graph) : 0; }
// CAD-6: ToCore's ask from a Choice (moved verbatim from the filter): part B's plan = Choice.multiplier when Choice.built is above it, 0 = part A;
// the graph is built at max(multiplier, built) within 1..ceiling. ChoiceMultOf is its inverse
template <class C> inline uint32_t PlanOf(const C& c) { return c.built > c.multiplier && c.multiplier > 0 ? uint32_t(c.multiplier) : 0u; }
// CAD-16: a Choice's graph k (the multiplier its graph is built at: part B's built, else the plan's) = the running k the FG ladder holds
template <class C> inline int GraphMultOf(const C& c) { return std::max(c.multiplier, c.built); }
template <class P, class C> inline void AskMultOf(P& p, const C& c, int ceiling) { p.multiplier = uint32_t(std::clamp(GraphMultOf(c), 1, ceiling)); p.plan = PlanOf(c); }
// CAD-4d: the ONE re-gate for a rewrite that keeps the running route (same FG backend): part B survives only while that route
// varies k live (the core's liveMultiplierMax > 0, its one rule liveMultiplierOk; the graph M itself is bounded by Decide's LiveMax
// or is the running one); else part A at the plan's k (the rate the plan wanted), settings and choice together. Plan 0 = ChoiceMultOf.
template <class P, class C> inline void LivePlanOf(P& p, C& c, int liveMax)
{
    if (p.plan && p.multiplier > p.plan && liveMax <= 0) {
        p.multiplier = p.plan;
        p.plan = 0;
    }
    ChoiceMultOf(c, p.multiplier, p.plan);
}
// CAD-3b10: the submit path's per-pair k = BuiltMult for the one cadence playing now (CAD-4b: stepMs = the pair's own span snapped to a
// seen cadence, StepTracker::Seen, at the playback rate; 0 = none -> 0) at the plan's on-screen rate R = plan x 1000 / planStepMs, bounded by the running graph
// (its built multiplier; a higher k needs a rebuild). plan 0 (part A) -> R 0 -> 0 = no live call
// CAD-4b2: a GPU timing's label = the k the core stamped on its pair (PushCoreGpuTiming.pairMultiplier), 0 (an older core) -> today's label
inline int TimingK(uint32_t pairK, int label) { return pairK ? int(pairK) : label; }
// CAD-4g: the per-k FG fit: each sample normalised by its OWN k's prior and show cost (norm(k) -> FgNorm), r = max(ms - show, ms * 0.5) / prior,
// then one p95 over the ratios (index min(n - 1, n * 0.95)) for the one (method, quality) scale's EMA. Part A (plan 0): every sample at the label,
// a monotone map of ms -> bit for bit the pre-4h LearnCosts expression max(p95 - show, p95 * 0.5) / prior over the raw times. Under 48 samples
// or a prior <= 0 -> 0 (no fit). Part B: k = TimingK (the pair's stamped k). Caller: LearnCosts (its only FG fit since CAD-4h)
struct FgSample { uint32_t pairK; double ms; };
// the fit's sample floor and percentile: the pre-4h LearnCosts p95 over at least 48 FG samples, kept bit for bit (CAD-4g above)
constexpr size_t kFgFitMinSamples = 48; constexpr double kFgFitPct = 0.95;
struct FgNorm { double prior, show; };
template <class Norm> inline double FgFitRatio(uint32_t plan, int label, const FgSample* s, size_t n, Norm norm)
{
    std::vector<double> r;
    for (size_t i = 0; i < n; ++i) {
        const FgNorm k = norm(plan ? TimingK(s[i].pairK, label) : label);
        if (!(k.prior > 0)) return 0;
        r.push_back(std::max(s[i].ms - k.show, s[i].ms * 0.5) / k.prior);
    }
    if (r.size() < kFgFitMinSamples) return 0;
    std::sort(r.begin(), r.end());
    return r[std::min(r.size() - 1, size_t(r.size() * kFgFitPct))];
}
// CAD-4h: the applied source (CAD-5: replaces the filter's applied fps) and the one rule for "the source moved" since it, two bits that
// the callers take apart: kFpsMoved = fps over 3 % off the applied one (applied 0 = none yet; today's NR input, inputsBase, capOnlyInput),
// kSeenMoved = the seen-cadence count changed (src.nCad; ruling 12-08: an input beside the ladder ask = the seamless swap, never inputsBase / NR)
struct AppliedSource { double fps = 0; size_t seen = 0; };
enum : int { kFpsMoved = 1, kSeenMoved = 2 };
constexpr double kFpsMovedFrac = 0.03;   // the 3 % rule above: the Auto thread's one re-decide band for a re-measured fps (shared with the open's check)
template <class S> inline int SourceMoved(const S& src, const AppliedSource& a) { return (a.fps > 0 && std::fabs(src.fps - a.fps) / a.fps > kFpsMovedFrac ? kFpsMoved : 0) | (std::max<size_t>(src.nCad, 1) != std::max<size_t>(a.seen, 1) ? kSeenMoved : 0); }   // CAD-8: one seen cadence is fps itself (cad.sameAsk): 0 <-> 1 no input
// CAD-19 / CAD-3b5: the half's even tag: the applied graph k when its next lower multiplier t (>= 2) plays evenly on the display (VRR, or
// a whole refresh per output frame) and, with seen cadences, builds at t for all of them within the core's ceiling; else 0 (m_halfEvenFor)
inline int HalfEvenFor(int k, int t, bool vrr, double refreshHz, double fps, const double* cad, size_t nCad, int ceiling)
{
    const bool even = t >= 2 && (vrr || CadenceEven(refreshHz, fps * double(t))) && (!nCad || BuiltMult(fps * double(t), cad, nCad, ceiling));
    return even ? k : 0;
}
inline int PairMult(uint32_t plan, double planStepMs, double stepMs, uint32_t graph) { const double f = stepMs > 0 ? 1000.0 / stepMs : 0; return planStepMs > 0 ? BuiltMult(plan * 1000.0 / planStepMs, &f, 1, int(graph)) : 0; }
// CAD-4i (item D): the step of ScrExpected's window count: part B (plan > 0) at level 0 plays R = plan x 1000 / planStepMs whatever cadence plays
// -> planStepMs; part A, the 2X and source levels and no plan step -> srcStepMs (as before). Caller: AdmissionTick, plan read under the tick's core lock (every m_runSettings writer holds m_coreLock)
inline double WindowStepMs(uint32_t plan, int level, double planStepMs, double srcStepMs) { return plan && level <= 0 && planStepMs > 0 ? planStepMs : srcStepMs; }
// CAD-3b11a: one ask equals another byte for byte (S = the core's settings: 4-byte fields only, no padding). The per-pair call keeps the
// copy the core refused (run settings + k) and tries again only when k or the running graph's settings differ from it (SameAsk false);
// the copier compares Auto's newest ask with the one the live apply used (a differing one stays pending)
template <class S> inline bool SameAsk(const S& a, const S& b) { return std::memcmp(&a, &b, sizeof(S)) == 0; }
// CAD-3b10: the seen-copy reader (SourceInfo, switch 1): the count first, then the elements (the writer stores them before the count; a new
// stream's refill may mix old and new for one Auto tick, accepted); fps at the playback rate; returns how many it copied
template <class A, class N> inline size_t SeenFps(const A* ms, const N& n, double rate, double* out, size_t cap) { size_t m = 0; for (size_t i = 0, c = std::min<size_t>(n, cap); i < c; ++i) if (const double v = ms[i]; v > 1.0) out[m++] = 1000.0 / v * (rate > 0 ? rate : 1.0); return m; }
template <class S> inline bool SamePlan(const S& a, const S& b) { return PlanMult(a.multiplier, a.plan) == PlanMult(b.multiplier, b.plan); }   // CAD-3b9: two settings run the same plan (SameGraph)

// The Deliver lead. Stock MPC-VR's "adjust present time" sleeps until (the frame's time - half a refresh period, whole ms)
// before Present: delivering a little later than that makes it present at once, at the time the deliverer chose. hz = the
// exact refresh rate of the display that shows the player's window (Auto's QueryDisplay, read again every second, so a
// move to another display or a mode change follows). Before P71 it was the primary display's integer Hz, read once per
// process: wrong for a player on a secondary display, after a refresh change, and by 0.1 ms at 59.94 / 119.88 Hz.
constexpr int kLeadMarginUs = 400;
inline int LeadUsFor(double hz)
{
    if (!(hz > 1.0) || !std::isfinite(hz)) hz = 60.0;
    return std::max(0, int(500000.0 / hz) - kLeadMarginUs);
}

// The source pair an output lies in, from the submitted source timestamps (a map pts -> anything): the span from the latest
// submitted pts <= pts to the next one (a real frame: its own interval to the next source frame). 0 = not known (a
// neighbour missing, not increasing, longer than 1 s): the caller uses the median step. Timestamps in 100 ns of stream
// time, as the deliverer's clock (the splitter divides them by the playback rate).
template <class Map>
inline int64_t PairSpan100ns(const Map& submitted, int64_t pts)
{
    const auto next = submitted.upper_bound(pts);
    if (next == submitted.end() || next == submitted.begin()) return 0;
    const int64_t span = int64_t(next->first) - int64_t(std::prev(next)->first);
    return span > 0 && span <= 10000000 ? span : 0;
}
// The deliverer's late rules (P71: `step` is the pair's own span, the median source step only when it is not known; before
// P71 always the median, so on VFR content a long pair's frames were judged against the short median and dropped).
// A generated frame: later than half an output interval of its pair. A real frame: later than its source interval.
inline bool LateGenerated(int64_t late, int64_t step, uint32_t mult) { return late > step / int64_t(std::max<uint32_t>(1, mult)) / 2; }
inline bool LateReal(int64_t late, int64_t step) { return late > step; }
// P368/P370: a delivered generated frame for the FG admission. lateAtStart = stream time at the Deliver call's start - sample
// start, lateAfter = the same after the call returned (the old stamp), refresh = one refresh of the window's display (all 100 ns).
// Late at hand-over -> counted. On time after the call -> not counted. On time at the start but held by the renderer:
// a hold up to 1.5 refreshes (MPC-VR's Present(1,0) waiting for one vblank) is NOT counted; a longer stall IS counted.
// refresh <= 0 (display not read yet): the old rule. Never counts a frame the old rule does not.
inline bool AdmissionLateGenerated(int64_t lateAtStart, int64_t lateAfter, int64_t step, uint32_t mult, int64_t refresh)
{
    if (!LateGenerated(lateAfter, step, mult)) return false;
    if (refresh <= 0) return true;
    if (LateGenerated(lateAtStart, step, mult)) return true;
    return lateAfter - lateAtStart > refresh + refresh / 2;
}

// P374: the held-on-time rule is the default; PUSHMPC_TEST_HOLD_EXEMPT=0 (exactly) restores the old rule (old stamp decides).
inline bool HoldExemptFromEnv(const char* e) { return !(e && e[0] == '0' && !e[1]); }

// P376 (P375 critic b): the held-on-time rule's safety net. Fed once per 250 ms admission window with that window's
// generated frames delivered and held on time: held share > 30 % (at least 8 delivered) in 12 windows in a row (3 s;
// the P298 r8 runs' longest such run was 9) -> active: held rows count as late again (the old rule) for the FG admission
// and the Auto cap; 8 windows in a row (2 s) at or below 30 % -> off again. Window() is true when 'active' changed.
inline constexpr int kHeldNetEnterWins = 12, kHeldNetExitWins = 8;
struct HeldShareNet {
    bool active = false;
    int run = 0;
    bool Window(uint64_t delivered, uint64_t held)
    {
        const bool high = delivered >= 8 && held * 10 > delivered * 3;
        if (!active) {
            run = high ? run + 1 : 0;
            if (run < kHeldNetEnterWins) return false;
        } else {
            run = high ? 0 : run + 1;
            if (run < kHeldNetExitWins) return false;
        }
        active = !active; run = 0;
        return true;
    }
};
// P376: a rate limit for counterfactual log lines: at most one per minMs; the lines held back are counted for the next one
struct LogGate {
    double lastMs = -1e300;
    uint32_t held = 0;
    bool Allow(double nowMs, double minMs)
    {
        if (nowMs - lastMs < minMs) { ++held; return false; }
        lastMs = nowMs;
        return true;
    }
    uint32_t TakeHeld() { const uint32_t n = held; held = 0; return n; }
};

} // namespace pm
