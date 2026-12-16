// PushMPC filter: the deliverer's timing rules (CPushMpcFilter::DelivererLoop / CopierLoop), header-only so
// logic_test can test them without the filter (P71, from P68 compare.md #7).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <vector>
#include "../../../logic/auto/pair_rate.h"   // the one cadence rule and the choice per pair
#include "../../../logic/auto/plan_types.h"   // GraphMultOf
#include "../../../logic/settings/same_graph.h"   // SamePlan

namespace pm {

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
// CAD-19 / CAD-3b5: the half's even tag: the applied graph k when its next lower multiplier t (>= 2) plays evenly on the display (VRR, or
// a whole refresh per output frame) and, with seen cadences, builds at t for all of them within the core's ceiling; else 0 (m_halfEvenFor)
inline int HalfEvenFor(int k, int t, bool vrr, double refreshHz, double fps, const double* cad, size_t nCad, int ceiling)
{
    const bool even = t >= 2 && (vrr || CadenceEven(refreshHz, fps * double(t))) && (!nCad || BuiltMult(fps * double(t), cad, nCad, ceiling));
    return even ? k : 0;
}
// CAD-4i (item D): the step of ScrExpected's window count: part B (plan > 0) at level 0 plays R = plan x 1000 / planStepMs whatever cadence plays
// -> planStepMs; part A, the 2X and source levels and no plan step -> srcStepMs (as before). Caller: AdmissionTick, plan read under the tick's core lock (every m_runSettings writer holds m_coreLock)
inline double WindowStepMs(uint32_t plan, int level, double planStepMs, double srcStepMs) { return plan && level <= 0 && planStepMs > 0 ? planStepMs : srcStepMs; }
// CAD-3b11a: one ask equals another byte for byte (S = the core's settings: 4-byte fields only, no padding). The per-pair call keeps the
// copy the core refused (run settings + k) and tries again only when k or the running graph's settings differ from it (SameAsk false);
// the copier compares Auto's newest ask with the one the live apply used (a differing one stays pending)
template <class S> inline bool SameAsk(const S& a, const S& b) { return std::memcmp(&a, &b, sizeof(S)) == 0; }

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
// The deliverer's late rules and the held-on-time rule live in logic/measure/pacing.h (pm::measure, one definition for every route).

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
