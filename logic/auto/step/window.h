// pm::step, the admission window: the evidence one 250 ms window gives (delivery counts, the screen gate, the swap and grace
// excuses; moved whole from filter/src/PushMpcAdmission.h) and the pure step that classifies it (Classify: late, grace, excused,
// judged). No clock, lock, log or thread: the host fills WindowFacts and carries out what comes back.
#pragma once
#include <algorithm>
#include <cstdint>

namespace pm::step {
// Every number of the window step, verbatim, in one place (the values: kParams)
struct Params {
    double windowMs;                      // one admission window
    int histWins;                         // windows in each delivery history
    double probeMs;                       // a step up this fresh is taken back after one bad window
    double backoffResetMs, backoffStartS; // this long after the last step up the backoff starts over, at this many seconds
    int minFrames;                        // a window with fewer generated frames is no evidence
    double lateFrac, lateFrac4;           // late share: two windows in a row (one while probing); the last four at full groups
    int minFrames4;                       // the last four together are no evidence with fewer generated frames
    int graceSevereLate;                  // a grace window counts from this many late frames (and more than half)
    double scrSevereMiss, scrMiss;        // missing on screen: in all of the last 2 s; in scrMissWins windows / the probing window
    int scrMissWins, scrMissNeed, scrCostWins;   // the windows looked at for scrMiss, this many of them missing; cost over budget in this many of the last four known
    double swapExcuseMs;                  // a swap excuses or holds its windows this long at most (measured swaps 1563-2864 ms start -> retire)
    double oldRuleLogMs;                  // log only: the old rule's would-be step is written this often at most
    // the moves (move.h)
    double budgetFrac;                    // the share of the output interval a full group may cost
    int upCleanWins; double probeUpMs;    // clean windows before a frame-rate level goes up; a level that cannot be predicted is tried after this long
    double doubleWithinMs, backoffMinS, backoffMaxS, backoffFactor;   // a step down this soon after a step up multiplies the backoff, inside these bounds
    double rateOver, rateHoldS;           // a faster playback rate: full groups over the new budget by this factor step at once; the hold after it
    int graceDown;                        // grace windows after a step down
    // Auto's better-plan path (the host's tick)
    double upgradeWatchFromMs, upgradeWatchMs;   // an upgrade that leaves full groups this long after it (from, until) did not hold
    double graphWaitMs, costChangeWaitMs;        // no cost-driven change this soon after a new graph; after the last cost change
    double upgradeBudgetFrac;                    // an upgrade must be predicted inside this share of the budget
    double failedUpgradeBarMs;                   // a graph whose upgrade did not hold is not tried again this long
    double updaterAfterMs;                       // the updater starts this long into Active playback at full groups
    int graceStart, graceRun, graceSeek;  // grace windows at least: after activation or an old graph's retire (the first GPU batches run cold); after Run; after a seek (P71: armed at the first submit after the flush)
    uint32_t heldShareMinTested; double heldShareLogged;   // the core's held share counts from this many tested frames on (~4 s at 24 fps) and is logged once at this share (animation-like). Log only: Auto's animation signal is ContentDetect's class alone (PushMpcAuto.h). No measurement backs either (arch-rule 3 open)
    uint32_t settingsReadTicks, learnedSaveTicks;   // the Auto tick (one a second) re-reads the settings every this many ticks (a settings serial change at the next tick); saves the learned costs every this many (and at stop). Not measured: a disk / registry cadence, no Auto decision
};
// By name: a field added in the middle moves no value (the compiler refuses a wrong order)
inline constexpr Params kParams = {
    .windowMs = 250.0, .histWins = 4, .probeMs = 1500.0, .backoffResetMs = 15000.0, .backoffStartS = 1.0, .minFrames = 3,
    .lateFrac = 0.25, .lateFrac4 = 0.12, .minFrames4 = 8, .graceSevereLate = 6, .scrSevereMiss = 0.30, .scrMiss = 0.10,
    .scrMissWins = 6, .scrMissNeed = 4, .scrCostWins = 3, .swapExcuseMs = 3500.0, .oldRuleLogMs = 5000.0,
    .budgetFrac = 0.92, .upCleanWins = 4, .probeUpMs = 30000.0, .doubleWithinMs = 3000.0, .backoffMinS = 2.0, .backoffMaxS = 30.0,
    .backoffFactor = 2.0, .rateOver = 1.15, .rateHoldS = 1.0, .graceDown = 2,
    .upgradeWatchFromMs = 2500.0, .upgradeWatchMs = 10000.0, .graphWaitMs = 10000.0, .costChangeWaitMs = 20000.0, .upgradeBudgetFrac = 0.95,
    .failedUpgradeBarMs = 300000.0, .updaterAfterMs = 20000.0, .graceStart = 8, .graceRun = 2, .graceSeek = 2,
    .heldShareMinTested = 96, .heldShareLogged = 0.20, .settingsReadTicks = 2, .learnedSaveTicks = 30,
};
}  // namespace pm::step

namespace pm {

// One 250 ms admission window: generated frames presented, and late (dropped late, or Deliver returned more than half an
// output interval after the frame's time).
struct AdmWin { uint32_t pres, late; };

// The step-down rules (moved here unchanged from AdmissionTick, round 6, so a replay can test them): hist[0] is the
// newest of n (<= 4) windows. Two windows in a row more than a quarter late; while a step up is being probed, one; at
// full groups (level 0), more than 12 % late over the last four.
inline bool AdmissionBad(const AdmWin* hist, int n, int level, bool probing)
{
    auto lateFrac = [](const AdmWin& w) { return (w.pres + w.late) ? double(w.late) / double(w.pres + w.late) : 0.0; };
    bool bad = false;
    if (n >= 2) {
        const AdmWin& a = hist[0]; const AdmWin& b = hist[1];
        bad = a.pres + a.late >= step::kParams.minFrames && b.pres + b.late >= step::kParams.minFrames && lateFrac(a) > step::kParams.lateFrac && lateFrac(b) > step::kParams.lateFrac;
    }
    if (!bad && probing && n >= 1) {
        const AdmWin& a = hist[0];
        bad = a.pres + a.late >= step::kParams.minFrames && lateFrac(a) > step::kParams.lateFrac;
    }
    if (!bad && n >= 4 && level == 0) {
        uint32_t p = 0, l = 0;
        for (int i = 0; i < 4; ++i) { p += hist[i].pres; l += hist[i].late; }
        bad = p + l >= uint32_t(step::kParams.minFrames4) && double(l) > step::kParams.lateFrac4 * double(p + l);
    }
    return bad;
}

// A grace window (after activation, a handover, Run, a seek: the first GPU batches run cold) is left out of the history
// unless it is severe: at least 6 generated frames late and more than half of them (moved here from AdmissionTick, P71).
inline bool GraceSevere(uint64_t pres, uint64_t late) { return late >= uint64_t(step::kParams.graceSevereLate) && late * 2 > pres + late; }

// P278 (P274 run B, P275 diagnosis): during a seamless swap the playing graph went to the 2X midpoints for ~1.5 s
// although its measured full groups (30.3 ms) stayed inside the budget (38.4 ms): its generated frames were delivered
// 2-4 ms late while the new graph was being created beside it (the idle quick graph's teardown, a new D3D12 device, the
// optical-flow session), and 33 of 248 over 1 s tripped the four-window 12 % rule by 1.3 points. That lateness is the
// overlap's creation work, not this graph's groups: while the swap is open, for at most kSwapExcuseMs from its start, a
// window whose measured cost fits the budget is left out unless it is severe (GraceSevere: a severe window still steps
// down at once). After that the normal rules apply. true = this window's late frames do not count.
constexpr double kSwapExcuseMs = 2000.0;   // 8 windows of 250 ms (P278's fixed span; P289: the filter uses the one below)
inline bool SwapExcused(bool swapOpen, double msSinceSwapStart, bool costFits, uint64_t pres, uint64_t late, double capMs = kSwapExcuseMs)
{
    return swapOpen && msSinceSwapStart >= 0.0 && msSinceSwapStart <= capMs && costFits && late > 0 && !GraceSevere(pres, late);
}
// P289 (P286 analysis): the swap excuse is tied to the swap's state: from the swap's start to its handover (the new graph
// being created beside the playing one), at most kSwapExcuseBeforeHandoverMs (measured swaps 1563-2864 ms start ->
// retire); still only while the cost fits and the window is not severe. After the handover the window is left out
// anyway (AdmissionOverlapLeftOut).
constexpr double kSwapExcuseBeforeHandoverMs = step::kParams.swapExcuseMs;
inline bool SwapExcusedBeforeHandover(bool swapOpen, bool handedOver, double msSinceSwapStart, bool costFits, uint64_t pres, uint64_t late)
{
    return !handedOver && SwapExcused(swapOpen, msSinceSwapStart, costFits, pres, late, kSwapExcuseBeforeHandoverMs);
}
// P351 (P349 (2): the busy-lock fallback, P324, judged with the swap state of the last locked window, up to 759 ms old,
// and with no cost figures, so the swap excuse could never apply there): when the core lock has been busy for several
// windows, the swap excuse may apply ONLY when the swap's own live flags (set without the lock) say a swap is open NOW and
// not yet handed over, using the last locked window's cost figures (predicted full groups, budget) if they are at most
// kBusyCostMaxAgeMs old; the excuse's own rules then hold as for a locked window (start..handover, <= 3.5 s, cost fits,
// not severe). Otherwise nothing changes: no excuse, real lateness keeps counting. Returns the path taken.
constexpr double kBusyCostMaxAgeMs = 1000.0;
enum class BusySwapPath : uint8_t { Excused, NoLiveSwap, CostsStale, NotExcused };
inline BusySwapPath BusyLockSwapExcuse(bool liveOpen, bool liveHandedOver, double liveMsSinceSwapStart, double costAgeMs,
                                       double lastPredictedFull, double lastBudget, uint64_t pres, uint64_t late)
{
    if (!liveOpen || liveHandedOver || liveMsSinceSwapStart < 0.0) return BusySwapPath::NoLiveSwap;
    if (costAgeMs < 0.0 || costAgeMs > kBusyCostMaxAgeMs || lastPredictedFull <= 0.0 || lastBudget <= 0.0) return BusySwapPath::CostsStale;
    return SwapExcusedBeforeHandover(true, false, liveMsSinceSwapStart, lastPredictedFull <= lastBudget, pres, late) ? BusySwapPath::Excused : BusySwapPath::NotExcused;
}
inline const char* BusySwapPathText(BusySwapPath p)
{
    switch (p) {
    case BusySwapPath::Excused: return "swap excuse from the live swap flags (open, before the handover) and the last locked cost figures";
    case BusySwapPath::NoLiveSwap: return "no swap excuse: the live swap flags say no swap open before a handover now";
    case BusySwapPath::CostsStale: return "no swap excuse: no locked cost figures from the last 1 s";
    default: return "no swap excuse: the excuse's rules do not hold (cost over the budget, severe, clean or past 3.5 s)";
    }
}
// P289 (P286 analysis section 2, P285 runs 1 and 6): between a handover and the old graph's retire (seamless swap:
// handover -> retire; quick start: quick handover -> quick retire) a window's deliveries are the OLD graph's last frames
// while the stats and the level are the NEW graph's (no measured groups yet: cost -1). Such a window says nothing about
// either graph: it is left out, severe or not (no step down, not pushed into the history, no clean window), as the plain
// reload leaves its windows out; the retire then starts the new graph at full groups with its grace windows.
// Returns the trace's exit reason, or nullptr = not in an overlap (the normal rules apply).
// P302 (P299 review 5): the left-out span is capped in time, kOverlapLeftOutCapMs from the handover (the swap excuse's
// cap; P286 measured handover -> retire well under it): an old graph that keeps trickling frames but never retires does
// not keep admission switched off; past the cap the windows are judged by the normal rules (AdmissionOverlapPastCap).
// msSinceHandover < 0 = unknown (no handover time): not capped.
constexpr double kOverlapLeftOutCapMs = kSwapExcuseBeforeHandoverMs;
inline bool AdmissionOverlapPastCap(bool oldGraphAttached, double msSinceHandover)
{
    return oldGraphAttached && msSinceHandover >= kOverlapLeftOutCapMs;
}
inline const char* AdmissionOverlapLeftOut(bool oldGraphAttached, bool swap, double msSinceHandover = -1.0)
{
    if (!oldGraphAttached || AdmissionOverlapPastCap(oldGraphAttached, msSinceHandover)) return nullptr;
    return swap ? "left out: handover..retire (the old graph's last frames, the new graph's level)"
                : "left out: quick handover..quick retire (the quick graph's last frames, the full graph's level)";
}

// P726 (orchestrator 12-06): while ANY swap is open (start..retire or abandon, the quick start included) the ladder takes no step at all
// (no cost rung, half, 2X, rung 2 or frame-rate rung, no up-step) and the window is not counted (it measures the swap transient); only the
// catastrophic backstop (screen gate on, level < 2) steps, checked first. After the landing the windows are judged again, the cost rung first.
// P729 (orchestrator 12-06 14:15): the hold is CAPPED at kSwapHoldMaxMs per open swap (the P289 excuse limit, = kSwapExcuseBeforeHandoverMs,
// asserted in auto_test): past it, or with no known age, the windows take the pre-P726 path again (P289: severe and past-3.5 s windows count;
// P302: an old graph attached past the overlap cap is judged normally). This also bounds the no-screen-gate case (no backstop) and the
// handover-to-retire span, which no timer ends. The quick start counts as a swap, capped the same way (its age from the quick handover)
inline constexpr double kSwapHoldMaxMs = step::kParams.swapExcuseMs;
enum class LadderWinPath { Judge, Backstop, SwapHold, RetryHold };   // S6b: RetryHold = SwapHold's hold for a failed swap's retry wait (Classify)
// the open swap's age: the larger known age of the traced span (m_trSwapOpen from m_trSwapQpc: swap start, or the quick handover for the
// quick start) and the core's overlap (m_swap from m_swapQpc); -1 if none is open or no age is known
inline double LadderSwapOpenAgeMs(bool trOpen, double msSinceTrStart, bool swapOpen, double swapMs)
{
    const double a = trOpen ? msSinceTrStart : -1.0, b = swapOpen ? swapMs : -1.0;
    return a > b ? a : b;
}
inline LadderWinPath LadderWindowPath(bool screenOn, int level, bool catastrophic, bool anySwapOpen, double msOpen)
{
    if (screenOn && level < 2 && catastrophic) return LadderWinPath::Backstop;
    return anySwapOpen && msOpen >= 0.0 && msOpen < kSwapHoldMaxMs ? LadderWinPath::SwapHold : LadderWinPath::Judge;
}

// P455 (P454's trigger, orchestrator decisions 12-05 19:12): the old rules (AdmissionBad) only raise a SUSPICION; an FG
// step-down needs the screen to confirm it. All 9 logged step-downs of runs r9/r10 happened while the screen showed
// 207-238 presents/s with 0 dropped in the renderer: the late count mixed real losses with hand-over timing the renderer
// absorbs. One ScrWin per 250 ms admission window:
//   expected  = frames the clock expects on screen (output rate at the current level x the window's length, capped at the refresh)
//   drawn     = the renderer's IQualProp FramesDrawn delta; rdrop = FramesDroppedInRenderer delta; qpOk = both read, no reset
//   costKnown / costOver = locked cost figures this window (busy lock: the last locked ones when <= 1 s old) and predicted > budget
//   transition = a swap overlap open, the quick start (incl. its full-graph build), or < 1.5 s after a teardown event
// A window misses when (expected - drawn + rdrop) > max(2 frames, the threshold x expected).
constexpr int kScrWins = 8;                  // 2 s of history
constexpr double kScrTeardownMs = 1500.0;    // no step-down this long after a retire / quick handover / idle-graph close
// P456: a window whose screen term is not known: Stuck = this filter delivered frames but the renderer's drawn AND dropped
// counts both stood still; Reset = a counter went backwards; Straddle = an FG level / multiplier change inside the window
// (the filter does not record the multiplier per delivered frame, so the expected figure is not known: expected = 0).
// An unknown window never counts as missing (no backstop, no screen step-down from it).
enum class ScrUnknown : uint8_t { No = 0, Stuck, Reset, Straddle };
struct ScrWin { uint32_t expected = 0, drawn = 0, rdrop = 0; bool qpOk = false, costKnown = false, costOver = false, transition = false; ScrUnknown unknown = ScrUnknown::No; };
enum class ScrWhy { No, CostAndScreen, SevereScreen, Catastrophic, Transition, NoScreenMiss, Unknown };
inline const char* ScrWhyText(ScrWhy w)
{
    switch (w) {
    case ScrWhy::CostAndScreen: return "cost+screen"; case ScrWhy::SevereScreen: return "severe screen"; case ScrWhy::Catastrophic: return "catastrophic";
    case ScrWhy::Transition: return "transition"; case ScrWhy::NoScreenMiss: return "screen ok";
    case ScrWhy::Unknown: return "screen unknown (renderer counters stuck or reset): the delivery counts decide this window"; default: return "no";
    }
}
inline double ScrMissFrac(const ScrWin& w)
{
    if (!w.qpOk || !w.expected || w.unknown != ScrUnknown::No) return 0.0;
    const double m = double(w.expected) - double(w.drawn) + double(w.rdrop);
    return m > 2.0 ? m / double(w.expected) : 0.0;
}
struct ScreenGate {
    ScrWin h[kScrWins] = {}; int n = 0;   // h[0] newest
    void Push(const ScrWin& w) { for (int i = kScrWins - 1; i > 0; --i) h[i] = h[i - 1]; h[0] = w; if (n < kScrWins) ++n; }
    void Reset() { n = 0; }
    // windows among the last `last` that miss more than thr (transition windows never count, except for the backstop)
    int Missing(int last, double thr, bool countTransitions) const
    {
        int c = 0;
        for (int i = 0; i < (n < last ? n : last); ++i) c += (countTransitions || !h[i].transition) && ScrMissFrac(h[i]) > thr;
        return c;
    }
    // the catastrophic backstop: more than half the frames missing on screen for 2 s; steps down even inside a swap
    bool Catastrophic() const { return n >= kScrWins && Missing(kScrWins, 0.50, true) >= kScrWins; }
    // suspicion = the old rules' verdict (AdmissionBad); probing = a step up < 1.5 s ago (one-window take-back, screen-confirmed)
    ScrWhy Decide(bool suspicion, bool probing) const
    {
        if (Catastrophic()) return ScrWhy::Catastrophic;
        if (!n) return ScrWhy::No;
        if (h[0].transition) return ScrWhy::Transition;
        // P456: stuck / reset renderer counters: no screen evidence this window; the caller falls back to today's rule (ScrBad)
        if (h[0].unknown == ScrUnknown::Stuck || h[0].unknown == ScrUnknown::Reset) return ScrWhy::Unknown;
        // contention the GPU timings cannot see (another process): > 30 % missing in all of the last 8 windows (2 s)
        if (n >= kScrWins && Missing(kScrWins, step::kParams.scrSevereMiss, false) >= kScrWins) return ScrWhy::SevereScreen;
        if (!suspicion) return ScrWhy::No;
        if (probing) return ScrMissFrac(h[0]) > step::kParams.scrMiss ? ScrWhy::CostAndScreen : ScrWhy::NoScreenMiss;
        // sustained overload the GPU timings see: > 10 % missing in 4 of the last 6 windows, cost over budget in 3 of the
        // last 4 windows that had cost figures
        int known = 0, over = 0;
        for (int i = 0; i < (n < 4 ? n : 4); ++i) if (h[i].costKnown) { ++known; over += h[i].costOver; }
        if (Missing(step::kParams.scrMissWins, step::kParams.scrMiss, false) >= step::kParams.scrMissNeed && known >= step::kParams.scrCostWins && over >= step::kParams.scrCostWins) return ScrWhy::CostAndScreen;
        return ScrWhy::NoScreenMiss;
    }
    static bool Steps(ScrWhy w) { return w == ScrWhy::CostAndScreen || w == ScrWhy::SevereScreen || w == ScrWhy::Catastrophic; }
};
// P460: the screen evidence for Auto's delivery check (the P370 cap). The delivery thread pushes every admission window's
// screen figures here (its own history: m_scrGate is reset at every step, flush and stop); the counts only grow, and the
// Auto loop takes their change over its 10-s window. A window counts when the renderer's counters were read and are
// trusted and no transition was open; "confirmed" = the P455 threshold (> 10 % missing in 4 of the last 6 such windows)
// held after that window. No cost term: the P370 cap is for frames that come late although the GPU timings fit.
constexpr uint64_t kCapScreenMinWins = 20;   // of ~40 windows per 10 s; fewer -> no screen evidence (today's rule)
struct CapScreen {
    ScreenGate g;
    uint64_t valid = 0, confirmed = 0, expected = 0, missing = 0;
    void Push(const ScrWin& w)
    {
        if (!w.qpOk || w.unknown != ScrUnknown::No || w.transition || !w.expected) return;
        g.Push(w); ++valid; expected += w.expected;
        const double m = double(w.expected) - double(w.drawn) + double(w.rdrop);
        if (m > 0) missing += uint64_t(m);
        if (g.Missing(step::kParams.scrMissWins, step::kParams.scrMiss, false) >= step::kParams.scrMissNeed) ++confirmed;
    }
};
// the delivery check with the screen's word (deltas over one Auto window): late frames cap only when the screen confirms
// them; too few trusted windows (no IQualProp, counters fallen back, transitions) -> the delivery counts alone (before P460)
inline bool DeliveryCapConfirmed(bool lateNow, uint64_t validWins, uint64_t confirmedWins)
{
    return lateNow && (validWins < kCapScreenMinWins || confirmedWins > 0);
}
// P456: the renderer's counters per window (AdmissionTick reads IQualProp once per window and passes the values here).
// Stuck or reset -> the window's screen term is unknown (ScrUnknown); kScrUnknownFallback such windows in a row -> the
// stream falls back to the rule without IQualProp (today's rule, the delivery counts) for good; Read returns true once then.
constexpr int kScrUnknownFallback = 4;
struct ScrCounters {
    int lastDrawn = -1, lastDropped = -1, unknownRun = 0; bool fallback = false;
    bool Read(int dr, int dp, uint64_t deliveredW, ScrWin& w)
    {
        bool tripped = false;
        if (lastDrawn >= 0) {
            if (dr < lastDrawn || dp < lastDropped) w.unknown = ScrUnknown::Reset;
            else if (deliveredW > 0 && dr == lastDrawn && dp == lastDropped) w.unknown = ScrUnknown::Stuck;
            else { w.qpOk = true; w.drawn = uint32_t(dr - lastDrawn); w.rdrop = uint32_t(dp - lastDropped); }
            if (w.unknown != ScrUnknown::No) { if (++unknownRun >= kScrUnknownFallback && !fallback) fallback = tripped = true; }
            else unknownRun = 0;
        }
        lastDrawn = dr; lastDropped = dp;
        return tripped;
    }
    void Lost() { lastDrawn = lastDropped = -1; unknownRun = 0; }   // no IQualProp this window: no baseline
};
// P456: the step-down verdict of a judged window: without the renderer's counters (or after the stream fell back) the old
// rules alone (the suspicion, today's rule); a window whose screen term is unknown: today's rule for that window only
inline bool ScrBad(bool screenOn, ScrWhy gate, bool suspicion)
{
    if (!screenOn) return suspicion;
    return gate == ScrWhy::Unknown ? suspicion : ScreenGate::Steps(gate);
}

}  // namespace pm

namespace pm::step {

// State, evidence part: what the windows left behind (delivery thread)
struct Evidence {
    AdmWin hist[4] = {}; int histN = 0;         // newest first
    AdmWin histOld[4] = {}; int histOldN = 0;   // P376: the old count's shadow history (log only)
    int good = 0;                               // clean windows in a row
    ScreenGate scr;
};
// State, pace part: host ticks (Facts carry now and the tick rate), the backoff and the change count
struct Pace { int64_t lastUp = 0, lastDown = 0, lastProbe = 0, holdUntil = 0; double backoffS = 1.0; int changes = 0; };
inline double TickMs(int64_t ticks, double freq) { return double(ticks) * 1000.0 / freq; }

// nothing is judged (not running, admission off, a single multiplier, a reload): the evidence starts over
inline void NotJudged(Evidence& e) { e.histN = 0; e.good = 0; e.scr.Reset(); }

// Facts of one window: the one set the filter fills and the trace reader parses (tests/contract/step_trace.h).
// the renderer's own counts for one window (the screen evidence)
struct Screen { uint32_t expected = 0, drawn = 0, rdrop = 0; bool known = false; ScrUnknown unknown = ScrUnknown::No; int qpState = -1; };

// one 250 ms admission window: delivery counts and the window's own facts
struct WindowSample {
    double nowMs = 0, winMs = -1;
    int level = 0; uint32_t mult = 0; double srcStepMs = 0, refreshHz = 0;
    uint64_t pres = 0, late = 0, dropped = 0, lateRaw = 0, heldOnTime = 0;
    Screen scr;
    bool holdExcused = false, heldNetOn = false;
};
// the core's measured costs as the window saw them (today's stats; later the measurement account)
struct CostFacts {
    int statsOk = -1, busyRun = 0;
    double fullRecentMs = -1; int fullRecentN = 0; double reducedRecentMs = -1; int reducedRecentN = 0;
    double ratio = -1, routeMs = 0, predictedFull = -1, budget = -1, ageMs = -1;
};
// the seamless swap / quick start as the window saw it (-1 = no such moment)
struct SwapFacts {
    bool open = false, oldAttached = false, quickPhase = false, traceOpen = false, transition = false;
    bool retryWait = false;   // S6b: a failed swap's back-off runs with a try left (SwapRetry::Waits; the user's card "Hold steady")
    double msSinceStart = -1, msSinceHandover = -1, msSinceTeardown = -1;
    uint32_t landSerial = 0;
    double coreMs = -1;   // the core's own swap age (the record tail; the filter reads it under the lock)
};

// What another thread writes (grace, level) comes in as read and goes out as an action
struct WindowFacts {
    int64_t q = 0; double freq = 1.0;
    bool running = true; int grace = 0;
    WindowSample w; SwapFacts swap;   // counts, level, hold excuse; the swap as the window saw it
    ScrWin scr; bool screenOn = false, lateLoadHit = false;
    bool holdExempt = false, heldNet = false;
    bool fullFits = false, busyJudged = false; BusySwapPath busyPath = BusySwapPath::NoLiveSwap;
};
enum class WinClass : uint8_t { NotRunning, Backstop, Overlap, HoldExcuse, Grace, SwapExcuse, SwapHold, Judged };
struct Window {
    WinClass cls = WinClass::Judged; LadderWinPath path = LadderWinPath::Judge; double swapOpenMs = -1.0;
    bool graceUsed = false, severe = false;   // action: the host takes one grace window off; severe = a grace window that counts
    bool suspicion = false, probing = false, bad = false; ScrWhy gate = ScrWhy::No;
    bool oldWouldStep = false; uint32_t oldPres = 0, oldLate = 0, oldHeld = 0; int oldN = 0;   // P376 (log only)
};

// One window through the exits in their order: not running, the catastrophic backstop, the overlap, the hold excuse, grace, the
// swap excuse, the swap hold; a window that passes them all is pushed into the histories and judged (suspicion, screen gate, bad)
inline Window Classify(Evidence& e, Pace& p, const WindowFacts& f, const Params& P = kParams)
{
    Window w;
    if (!f.running) { NotJudged(e); w.cls = WinClass::NotRunning; return w; }
    e.scr.Push(f.scr);
    w.swapOpenMs = LadderSwapOpenAgeMs(f.swap.traceOpen, f.swap.msSinceStart, f.swap.open, f.swap.coreMs);
    w.path = LadderWindowPath(f.screenOn, f.w.level, e.scr.Catastrophic(), f.swap.traceOpen || f.swap.open, w.swapOpenMs);
    if (w.path == LadderWinPath::Backstop) { w.cls = WinClass::Backstop; return w; }
    // S6b (user card 12-13 14:5x "Hold steady"): a failed swap's retry wait holds as an open swap does, uncapped (the back-off bounds it)
    if (w.path == LadderWinPath::Judge && f.swap.retryWait) w.path = LadderWinPath::RetryHold;
    if (AdmissionOverlapLeftOut(f.swap.oldAttached, f.swap.open, f.swap.msSinceHandover)) { e.good = 0; w.cls = WinClass::Overlap; return w; }
    if (f.w.holdExcused && f.w.late > 0) { e.good = 0; w.cls = WinClass::HoldExcuse; return w; }
    if (f.grace > 0) {
        w.graceUsed = true;
        if (!GraceSevere(f.w.pres, f.w.late)) { e.histN = 0; e.good = 0; w.cls = WinClass::Grace; return w; }
        w.severe = true;
    }
    if (f.busyJudged ? f.busyPath == BusySwapPath::Excused : SwapExcusedBeforeHandover(f.swap.open, f.swap.oldAttached, f.swap.coreMs, f.fullFits, f.w.pres, f.w.late)) {
        e.good = 0; w.cls = WinClass::SwapExcuse; return w;
    }
    if (w.path == LadderWinPath::SwapHold || w.path == LadderWinPath::RetryHold) { e.good = 0; w.cls = WinClass::SwapHold; return w; }
    const int last = P.histWins - 1;
    for (int i = last; i > 0; --i) e.hist[i] = e.hist[i - 1];
    e.hist[0] = { uint32_t(f.w.pres), uint32_t(f.w.late) };
    const uint64_t lateOldW = f.w.dropped + f.w.lateRaw;
    const bool oldExcused = (f.w.holdExcused && lateOldW > 0) || (!f.busyJudged && SwapExcusedBeforeHandover(f.swap.open, f.swap.oldAttached, f.swap.coreMs, f.fullFits, f.w.pres, lateOldW));
    if (e.histN == 0) e.histOldN = 0;
    if (!oldExcused) {
        for (int i = last; i > 0; --i) e.histOld[i] = e.histOld[i - 1];
        e.histOld[0] = { uint32_t(f.w.pres), uint32_t(lateOldW) };
        e.histOldN = std::min(P.histWins, e.histOldN + 1);
    }
    e.histN = std::min(P.histWins, e.histN + 1);
    w.probing = p.changes && f.w.level < 2 && TickMs(f.q - p.lastUp, f.freq) < P.probeMs && p.lastUp > p.lastDown;
    w.suspicion = AdmissionBad(e.hist, e.histN, f.w.level, w.probing);
    w.gate = f.screenOn ? e.scr.Decide(w.suspicion, w.probing) : ScrWhy::No;
    w.bad = ScrBad(f.screenOn && !f.lateLoadHit, w.gate, w.suspicion);
    if (f.holdExempt && !f.heldNet && !w.suspicion && f.w.level < 2 && AdmissionBad(e.histOld, e.histOldN, f.w.level, w.probing)) {
        w.oldWouldStep = true; w.oldN = e.histOldN;
        for (int i = 0; i < e.histOldN; ++i) { w.oldPres += e.histOld[i].pres; w.oldLate += e.histOld[i].late; w.oldHeld += e.hist[i].late; }
        e.histOldN = 0;
    }
    e.good = (f.w.late == 0) ? e.good + 1 : 0;
    if (TickMs(f.q - p.lastUp, f.freq) > P.backoffResetMs) p.backoffS = P.backoffStartS;
    return w;
}

}  // namespace pm::step
