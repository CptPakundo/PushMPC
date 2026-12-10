// What the Windows hosts of Auto share beside the plan (logic/auto/decide.h): the time rules between two decisions (the held-frame
// route, Neural Rendering's cut hold, the delivery cap; they move with the stepper: logic/auto/step), the host player, its display.
#pragma once
#include <windows.h>
#include "../../logic/vrr/policy.h"   // pure VRR decisions shared with the portable routes (NvCapable)
#include "../../logic/auto/decide.h"   // Decide: the plan (with its facts, costs, GPU table, methods and the settings)
#include "../../platform/gpu/nvidia/nvapi.h"   // NVAPI loader + DRS structures
#include "../../platform/gpu/nvidia/drs_profile.h"   // NvApiIo: the VRR module's driver reader (one reader for state + probe)
#include "PushMpcPacing.h"   // the deliverer's timing rules (and the one cadence rule, logic/auto/cadence.h)
#include "../../logic/measure/step.h"   // StepTracker: the source frame interval + the one input-time check (TS-1)
#include <algorithm>
#include <cmath>
#include <climits>
#include <mutex>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <format>
#include <string>
#include <vector>
#include "../../platform/display/vrr_query.h"   // ProbeVrr: the VRR state of the window's display (NVIDIA / AMD)

namespace pm {

// ------------------------------------------------------------------------------------------------ time state (moves with the stepper: logic/auto/step)
// pushcore's route shares cover the source frames given to the graph in the last 3 s (PushCoreStats route block,
// routeShares in PushCoreGpu.cpp): a measurement window of the core, not a tuned number
inline constexpr double kRouteShareWindowS = 3.0;
// Round 10 ("Count the cost"): what Decide counts of the held-frame route, and when that changes the choice. The hosts
// (the filter's Auto tick, mpv's re-decide) feed it one stats read of the running full graph at a time.
//   - Counted from the first read at which the route has been armed for one share window (the shares are then of the
//     armed route only) and has a measurement: one Counted event, the host decides again at once.
//   - While it stays armed the term only goes up (a later read that measures more replaces it; one that measures less
//     does not): the route only ever lowers the choice while it is armed, so no measurement wobble can switch back and
//     forth. Each rise after Counted is one Grew event (and a new Generation()): the host decides again at once with the
//     higher term and applies the result only when frame generation steps down (RouteGrowthApplies; round 12, mpcfix F2:
//     counted at 2.1 ms, 10x stayed; the route measured 4.1 ms later and 10x delivered 159 of 216 fps). Whatever else a
//     higher term would change (the upscaler level, the extras) waits for the host's regular, paced decide, so a creeping
//     term cannot cause a series of reloads; as the term is a sticky maximum while armed, the step-downs are finite.
//   - Gone when the core reports the route not armed (the gate's own disarm): one Gone event. Round 15a (the user's 29.97
//     anime: 5x -> 6x at the disarm, the route armed again 10 s later and its term grew back over 6x): a disarm applies
//     nothing at once; a higher multiplier comes only through the host's paced measured-cost path, which counts the
//     disarm as a cost change and waits its own time from it (the filter's 20 s between cost changes; mpv has no paced
//     path: it goes up at its next content re-decide). The gate's arm / disarm is the only hysteresis; no number of its own.
//   - Round 15a: the term a disarmed arm had counted is kept for the file (Remembered(); the highest of its arms): when the
//     route arms again, that term counts at once (one Counted event, the host decides again: it starts covered), and a
//     reading of the new arm replaces it only when higher, as above. So an arm, a disarm and an arm again never step the
//     multiplier up and back down for a cost this file has measured already. Reset() (a new file) forgets it.
//   - A read that is not of a running full graph (a reload or its warm-up, a quick graph, no route block: valid false)
//     changes nothing, so a rebuild for the new multiplier never reads as a disarm.
// The hosts act on what changed since their last settled choice (RouteSeen below), not on the events alone: a re-decide
// can wait (mpv's drain before a reload, the filter's reload in flight), and mpv's watch outlives its filter instances.
// The VapourSynth route (vsplugin) decides once per open: it has no runtime re-decide of the route's cost (known).
class RouteWatch {
public:
    enum class Event { None, Counted, Grew, Gone };
    Event Observe(bool valid, bool armed, const RouteCost& cost, double tS)
    {
        if (!valid) { m_gap = true; return Event::None; }
        if (!armed) {
            const bool was = m_counted;
            if (was && RouteMeanMs(m_term) > RouteMeanMs(m_last)) m_last = m_term;   // round 15a: kept for this file's next arm
            Disarm();
            return was ? Event::Gone : Event::None;
        }
        // round 12c (window 5, mpcfix F2): after a rebuild pushcore's share window starts empty (repair 5.19 x 42 % right
        // after a reload against 2.87 x 68 % before), so the first readings of a new graph are held for one share window:
        // a gap in the valid reads (the filter's reload) or a host's Hold() (mpv's warm reload, which never reads invalid)
        if (m_gap) { m_gap = false; Hold(tS); }
        if (!m_armed) {
            m_armed = true; m_since = tS;
            // round 15a: an arm again in this file starts with the term an earlier arm counted (it starts covered)
            if (RouteMeanMs(m_last) > 0) { m_term = m_last; m_counted = true; m_remembered = true; ++m_gen; return Event::Counted; }
        }
        const double ms = RouteMeanMs(cost);
        if (tS - m_since < kRouteShareWindowS || tS < m_holdUntil || ms <= 0) return Event::None;
        const bool higher = ms > RouteMeanMs(m_term);
        // round 12b: once this arm's compose was measured with line art in it, a higher reading keeps that flag (pushcore's
        // budget can shed line art for a while; then it runs no line art and the prior must not come back on its own)
        if (higher) { const bool line = m_term.lineInCompose; m_term = cost; m_term.lineInCompose = cost.lineInCompose || line; m_remembered = false; }
        if (m_counted) { if (!higher) return Event::None; ++m_gen; return Event::Grew; }
        m_counted = true; ++m_gen;
        return Event::Counted;
    }
    RouteCost Term() const { return m_counted ? m_term : RouteCost{}; }   // Source.route
    bool Counted() const { return m_counted; }
    bool Armed() const { return m_armed; }
    // round 15a: the counted term is the one an earlier arm of this file measured (no reading of this arm above it yet)
    bool Remembered() const { return m_counted && m_remembered; }
    // changes whenever Term() does (Counted, each Grew, Gone, a Reset of a counted term) and never goes back, so a host's
    // copy from before a Reset never matches by chance
    uint32_t Generation() const { return m_gen; }
    void Hold(double tS) { m_holdUntil = std::max(m_holdUntil, tS + kRouteShareWindowS); }   // a new graph: its shares refill first
    // a new file: nothing of the last one's route counts (the term its arms measured is forgotten too)
    void Reset() { Disarm(); m_last = {}; }
private:
    void Disarm() { if (m_counted) ++m_gen; m_armed = m_counted = m_remembered = false; m_since = 0; m_term = {}; }
    bool m_armed = false, m_counted = false, m_remembered = false;
    double m_since = 0, m_holdUntil = 0;
    bool m_gap = false;
    uint32_t m_gen = 0;
    RouteCost m_term, m_last;
};
// What a host's last settled choice counted of the route (one per decision owner: the filter's Auto loop, each mpv
// filter instance). Switch = counted since: decide again and apply what comes out (round 10). Grew = the counted
// term rose since: decide again and apply only a step-down of frame generation (RouteGrowthApplies). Gone (round 15a) =
// the route disarmed since: the running choice stays (log it, Take()); a higher multiplier is the paced path's to make
// (RouteWatch above). Take() once the host has settled (applied the choice, or kept the one running), and at open.
struct RouteSeen {
    enum class Due { None, Switch, Grew, Gone };
    bool counted = false;
    uint32_t gen = 0;
    double ms = 0;   // the term that choice counted (RouteMeanMs; for the hosts' log lines)
    RouteCost term;  // that term itself
    Due Check(const RouteWatch& w) const
    {
        if (w.Counted() != counted) return w.Counted() ? Due::Switch : Due::Gone;
        return w.Counted() && w.Generation() != gen ? Due::Grew : Due::None;
    }
    void Take(const RouteWatch& w) { counted = w.Counted(); gen = w.Generation(); term = w.Term(); ms = RouteMeanMs(term); }
};
// Round 12 (the user's "Allow the multiplier to drop", for a term that grew after it was counted): the new choice is
// applied whole, and only when its frame generation multiplier is below the one running. A fixed Smoother or a host's
// forced multiplier is never stepped down (the hosts skip the growth path then; Decide keeps a fixed Smoother anyway).
inline bool RouteGrowthApplies(uint32_t runningMultiplier, uint32_t newMultiplier)
{
    return newMultiplier < runningMultiplier;
}
// W3c: Neural Rendering Auto's switch-off for measured hand-drawn animation lands at the next scene cut, not mid-shot. One
// Step per Auto tick, with the class Decide sees (after the settle gate). cuts: a scene-cut counter (the host's: the
// artifact meter's cut-closed shots + pushcore's cut guard count, which counts only with frame generation); the baseline is
// the count when the hold starts, and a counter that went down (a new core) re-bases. Without any cut signal (NR at 1x and no
// meter cut) the hold lasts until the next input change (settings / display / rate: a rebuild comes anyway) or a new file.
// W3c-2: the filter's Auto tick feeds it (PushMpcFilter.cpp AutoLoop: the cut count, the Step call, the apply-now clamp).
struct NrCutHold {
    int state = 0;            // Source::nrCut
    uint64_t baseCuts = 0;
    bool released = false;    // this Step released the hold at a cut (the host applies the plan at once)
    void NewFile() { *this = {}; }
    // nrAuto: the drop-down is Auto with an NR runtime; pickOff: NrAutoPick says off for the class Decide sees; nrRunning: the
    // running graph has NR on; inputChange: an input changed this tick (its rebuild carries the switch-off)
    int Step(bool nrAuto, bool pickOff, bool nrRunning, uint64_t cuts, bool inputChange) {
        released = false;
        if (!nrAuto || inputChange) { state = 0; return 0; }
        if (state == 2) return 2;
        if (state == 1) {
            if (!nrRunning) { state = 0; return 0; }        // W3c-3: NR stopped without an input change (e.g. a fallback): no hold
            if (!pickOff) { state = 0; return 0; }          // the class left hand-drawn before the cut: NR stays on, no flip
            if (cuts < baseCuts) baseCuts = cuts;            // the counter started again (a new core)
            if (cuts > baseCuts) { state = 2; released = true; }
            return state;
        }
        if (pickOff && nrRunning) { state = 1; baseCuts = cuts; }
        return state;
    }
};
// W3c-2: the switch-off is due (applied at once, past the measured-cost path's 10 s / 20 s waits) while the hold is released
// (state 2) and the running graph still has NR on; derived every tick, so an early continue never loses it, and it ends by
// itself when the applied graph has NR off, on an input change or a new file (state 0)
inline bool NrCutDue(int holdState, bool runningNr) { return holdState == 2 && runningNr; }
// W3c-3: the user notices every on-screen frame-rate change, so the release at the cut changes only Neural Rendering: on a
// route switch (P583, multiplier only) while the switch-off is due, no raise rides it (a step-down still applies); a raise
// from the freed cost comes later through the paced measured-cost path
inline uint32_t NrDueRouteMultiplier(bool nrDue, uint32_t running, uint32_t planned) { return nrDue && planned > running ? running : planned; }
// W3c-3: the graph a "did not hold" revert goes back to never has NR on once the hold released (state 2: Decide plans it off)
inline bool NrRevertNr(int holdState, bool beforeNr) { return holdState == 2 ? false : beforeNr; }
// W4g: the hold for a host whose only cut signal is pushcore's cumulative cut guard count (mpv native: d3d11_backend.cpp,
// read in its once-a-second route poll). Only increases count (a new core starts again at 0: re-based, no false cut); the
// hold steps with the class the host's next Decide sees. NR at 1x has no cut count: the hold lasts until a new file
// (NewFile) or an input change. `release` is one-shot: set when a Step released the hold, taken by the host's re-decide
// (a re-decide that cannot apply, e.g. another output size, does not loop: Decide plans NR off at the next one anyway).
struct NrCutHost {
    NrCutHold hold;
    uint64_t cuts = 0, seen = 0;
    bool release = false;
    void NewFile() { *this = {}; }
    void FeedCore(uint64_t coreCuts) { if (coreCuts > seen) cuts += coreCuts - seen; seen = coreCuts; }
    // nrAuto: the drop-down is Auto and this GPU has an NR runtime; nrRunning: the running graph has NR on
    int Step(bool nrAuto, NrPreset preset, int cls, bool cg, bool nrRunning, bool inputChange = false) {
        const bool pickOff = nrAuto && !NrAutoPick(preset, cls, cg).on;
        const int s = hold.Step(nrAuto, pickOff, nrRunning, cuts, inputChange);
        if (hold.released) release = true;
        return s;
    }
    bool TakeRelease() { const bool r = release; release = false; return r; }
};
// W4h: the VapourSynth route's hold lives in the per-stream memo (vs_content.h StreamMemo nrCut / nrFile): the instance
// that measures hand-drawn asks for it with its class re-add, the next instance starts held, counts pushcore's cut guard
// (NrCutHost) and at the cut asks for one more re-add that plans NR off. pushmpc.lua re-adds at most 2 times per file:
// reloadsLeft is what it passed (-1: not passed = the first add of a file, 2 left). A hold needs 2 left (the class re-add +
// the release); with fewer, the old switch-off at the class re-add (mid-shot) applies (spent = true, the host logs it).
inline constexpr int kVsReloadsPerFile = 2;
inline int NrMemoAsk(bool nrAuto, bool nrRunning, bool pickOff, int64_t file, int reloadsLeft, bool* spent = nullptr)
{
    if (spent) *spent = false;
    if (!nrAuto || !nrRunning || !pickOff || file < 0) return 0;
    if ((reloadsLeft < 0 ? kVsReloadsPerFile : reloadsLeft) < 2) { if (spent) *spent = true; return 0; }
    return 1;
}
// the state a new instance starts with: the memo's, only for the same known file and NR Auto; a hold (1) with no re-add
// left (a rate re-add used it) cannot release: 0 (spent: the switch-off rides this re-add, mid-shot)
inline int NrMemoStart(int memoState, int64_t memoFile, int64_t file, bool nrAuto, int reloadsLeft, bool* spent = nullptr)
{
    if (spent) *spent = false;
    if (!nrAuto || file < 0 || memoFile != file) return 0;
    if (memoState == 1 && reloadsLeft == 0) { if (spent) *spent = true; return 0; }
    return memoState;
}
// Animation (cartoons, anime) is found in the picture, never from a file or folder name: ContentDetect's class (held cels
// between drawing steps, hold lengths, flat colour, line and palette statistics, measured with evidence that builds up
// per shot). Before it has decided, Auto keeps the animation extras off. kAnimationHeldShare is pushcore's whole-frame
// held share, kept for the log only.
inline constexpr double kAnimationHeldShare = 0.20;
// P264: mid-play, a content class the running plan was not made with changes the plan only once SETTLED. P258's check
// (the latest 0.5 s window's probability) was ~0.9-1.0 right after any flip, since a flip needs several confident
// windows (P262: pk-a's wrong "not drawn" passed at 92 % and turned back 12 s later). Settledness is now a running
// majority of ContentDetect's own window votes since the class changed: the class has held for at least the needed
// time (counted in evaluated windows, so pause and seeks do not count as evidence) and >= kContentSettleShare of the
// windows in that span voted the class. When the image model is present (evidence in the last 3 s), the majority of its
// own readings in the span must agree too. Needed time: first decision (the plan was made while measuring) 5 s, as
// before; a later change 10 s with the model, 20 s on the hand-built cues only (pk-a's wrong class held 12 s).
inline constexpr double kContentSettleSec = 5.0, kContentSettleModelSec = 10.0, kContentSettleCuesSec = 20.0;
inline constexpr float kContentSettleShare = 0.8f;
inline constexpr double kContentWindowSec = 0.5;   // ContentDetector::kStepSec
class ContentSettleGate {
public:
    struct Verdict {
        bool settled = false, modelPresent = false, modelAgrees = false, firstDecision = false;
        double heldSec = 0, needSec = 0;
        float share = 0;                 // share of the span's windows that voted the class
        int modelReadings = 0;           // the image model's readings in the span
        uint64_t stamp = 0;              // class change counter (log throttle)
    };
    void Reset() { m_key = -1; m_n = 0; m_head = 0; m_held = 0; m_sinceModel = 1 << 20; ++m_stamp; }
    // one evaluated ContentDetect window: the class key (class * 2 + CG), its drawn probability and the image model's own
    // (< 0: no model evidence in this window). evidence false: a still window (ContentDetect State::still) that added no
    // evidence: it is not a vote and does not count toward the settle time (only windows with motion do)
    void Push(int key, float drawnShare, float imageDrawn, bool evidence = true) {
        if (!evidence) return;
        if (key != m_key) { m_key = key; m_n = 0; m_head = 0; m_held = 0; ++m_stamp; }
        m_ring[m_head] = { drawnShare, imageDrawn }; m_head = (m_head + 1) % kRing; if (m_n < kRing) ++m_n;
        ++m_held; m_sinceModel = imageDrawn >= 0 ? 0 : m_sinceModel + 1;
    }
    int Key() const { return m_key; }
    // firstDecision: the running plan was made while measuring (class 0)
    Verdict Evaluate(bool firstDecision) const {
        Verdict v; v.stamp = m_stamp; v.firstDecision = firstDecision;
        v.heldSec = m_held * kContentWindowSec;
        v.modelPresent = m_sinceModel <= int(3.0 / kContentWindowSec);
        v.needSec = firstDecision ? kContentSettleSec : v.modelPresent ? kContentSettleModelSec : kContentSettleCuesSec;
        const int cls = m_key / 2;
        if (cls == 0 || m_n == 0) return v;   // measuring: nothing to settle
        const bool drawn = cls == 1;          // ContentDetect kDrawn; every other class is "not drawn"
        const int span = std::min(m_n, std::max(1, int(v.needSec / kContentWindowSec + 0.5)));
        int agree = 0, mAgree = 0;
        for (int i = 1; i <= span; ++i) {
            const Window& w = m_ring[(m_head - i + kRing) % kRing];
            agree += ((w.pd >= 0.5f) == drawn) ? 1 : 0;
            if (w.img >= 0) { ++v.modelReadings; mAgree += ((w.img >= 0.5f) == drawn) ? 1 : 0; }
        }
        v.share = float(agree) / float(span);
        v.modelAgrees = v.modelReadings > 0 && 2 * mAgree > v.modelReadings;
        v.settled = v.heldSec >= v.needSec && v.share >= kContentSettleShare && (!v.modelPresent || v.modelAgrees);
        return v;
    }
private:
    static constexpr int kRing = 64;   // 32 s of windows (>= kContentSettleCuesSec)
    struct Window { float pd = 0, img = -1; };
    Window m_ring[kRing];
    int m_key = -1, m_n = 0, m_head = 0, m_held = 0, m_sinceModel = 1 << 20;
    uint64_t m_stamp = 0;
};
// P583 (E): a lateral trade at the same multiplier and method: the FG quality one way and the upscaler's level the other
// (q1 L3 -> q0 L4 and back: IsUpgrade counted both directions as an upgrade). Applies only on an input change, a content
// settle, or while the running plan is over budget (the admission stepped down or rung 2 carries it); never from "room for
// more" and never on a route arm alone.
inline bool LateralTrade(int fromQ, int toQ, int fromL, int toL)
{
    return (toQ > fromQ && toL < fromL) || (toQ < fromQ && toL > fromL);
}
inline bool LateralApplies(bool inputs, bool contentSettle, bool overBudget) { return inputs || contentSettle || overBudget; }
// P583 (E): the held-frame route's arm / disarm counts for Auto only once that state held kRouteDwellMs (the 12-06 logs: the
// gate flapped every 2-7 s and every arm re-ran the stateless Decide). Until then the measured-cost path's pacing applies.
constexpr double kRouteDwellMs = 10000.0;
struct RouteDwell {
    bool state = false; double sinceMs = -1;
    bool Settled(bool counted, double nowMs)
    {
        if (sinceMs < 0 || counted != state) { state = counted; sinceMs = nowMs; }
        return nowMs - sinceMs >= kRouteDwellMs;
    }
};

// Round 12b (orchestrator, 2026-11-30): a grown route term also applies at once when frame generation keeps its
// multiplier and method but steps its quality down (VFG High -> Medium -> Low, PushFlow Quality -> Balanced -> Fast,
// DLSS-G standard -> FG Lite): the same "frame generation gives way" as a lower multiplier, so the running plan does not
// stay over Decide's own budget until the next paced decide (engine_test: x5 kept by VFG High -> Medium from 10.3 ms).
// A change of the VSR level or the extras alone still waits.
inline bool FgQualityLower(FgMethod m, int running, int next)
{
    if (m == FgMethod::Dlssg) return next == kDlssgLiteQ && running != kDlssgLiteQ;
    if (m == FgMethod::Vfg || m == FgMethod::PushFlow) return next < running;
    return false;
}
inline bool RouteGrowthApplies(const Choice& running, const Choice& next)
{
    if (RouteGrowthApplies(uint32_t(running.multiplier), uint32_t(next.multiplier))) return true;
    return next.multiplier == running.multiplier && next.multiplier >= 2 && next.fgMethod == running.fgMethod && FgQualityLower(running.fgMethod, running.fgQuality, next.fgQuality);
}

// ------------------------------------------------------------------------------------------------ rules
// The delivery check (the filter, every 10 s of playback): this many generated frames dropped or shown late in the window
// means the multiplier does not hold here even when the GPU timings fit (the renderer's own per-frame work, for one, is
// not in them): Auto caps the multiplier one step lower (DeliveryCap below)
inline bool DeliveryOverloaded(uint64_t lateFrames, uint64_t generatedFrames)
{
    return lateFrames >= 10 && lateFrames * 100 >= generatedFrames;
}
// The cap the delivery check keeps for one file: a multiplier that came late caps Auto one step below it; after a clean
// stretch (60 s, doubled for each time that multiplier failed, at most 16 min) the cap opens one step again, so Auto
// can go back up. Within the cap Auto's usual rules pick (VRR: the largest that fits; a fixed refresh: the shortest hold,
// a tie going to the even cadence).
struct DeliveryCap {
    int cap = 0;                 // 0 = none
    int fails[kMaxSmoother + 2] = {};
    double cleanMs = 0;          // clean playback since the last change
    // one 10-s window at the applied multiplier; true when the cap changed
    bool Update(bool overloaded, int applied, double windowMs)
    {
        if (overloaded && applied > 2) {
            ++fails[std::min(applied, kMaxSmoother + 1)];
            cap = applied - 1; cleanMs = 0;
            return true;
        }
        if (overloaded) { cleanMs = 0; return false; }
        if (!cap) return false;
        cleanMs += windowMs;
        const int n = std::max(1, fails[std::min(cap + 1, kMaxSmoother + 1)]);
        if (cleanMs < std::min(60000.0 * double(1 << std::min(n - 1, 4)), 960000.0)) return false;
        cap = cap + 1 >= kMaxSmoother ? 0 : cap + 1; cleanMs = 0;
        return true;
    }
};
// P461: the delivery cap just tightened (none -> a cap, or a lower cap): that step changes the multiplier alone, which
// pushcore applies live (no swap); the frame generation quality and the VSR level stay as they run for that step, so a cap
// never turns into a seamless swap (run r11: 8x q0 -> 4x q1). A later decision may still change them on its own
inline bool CapJustTightened(int capNow, int capApplied) { return capNow > 0 && (capApplied <= 0 || capNow < capApplied); }
// P464: a cap step lowers the multiplier alone (pushcore's live path, liveMultiplierOk). At the lower multiplier Decide may
// also flip fields that path rebuilds for: the upscaler (Prefer smoothness: AnimeSrOrFgStep takes the anime upscaler once
// the cap evens the two multipliers), the cut guard's optical flow (more room at a lower multiplier) and the hold flags
// (deferred since the last input change; the cap counts as one). They stay as they run for the step. P = PushCoreSettings.
// Returns what was kept: 1 the upscaler (method, anime model, style, level), 2 the cut guard, 4 the hold flags.
template <class P> inline unsigned CapStepKeepRunning(const P& cur, P& next)
{
    unsigned kept = 0;
    if (next.sr && cur.sr && (next.srMethod != cur.srMethod || next.animeSrModel != cur.animeSrModel || next.srFamily != cur.srFamily)) {
        next.srMethod = cur.srMethod; next.animeSrModel = cur.animeSrModel; next.srFamily = cur.srFamily; next.srQuality = cur.srQuality; kept |= 1u;
    }
    if (next.cutGuard != cur.cutGuard) { next.cutGuard = cur.cutGuard; kept |= 2u; }
    if (next.holdFlags != cur.holdFlags) { next.holdFlags = cur.holdFlags; kept |= 4u; }
    return kept;
}
// P464: while the cap whose step kept the running choice stays, a later decision at the same multiplier does not switch the
// upscaler to an anime model (animeMethod = PUSHCORE_SR_METHOD_PMML): heavier, and a rebuild; a lighter switch stays free
template <class P> inline bool CapHoldUpscaler(const P& cur, P& next, uint32_t animeMethod)
{
    if (!next.sr || !cur.sr || next.srMethod != animeMethod || (cur.srMethod == animeMethod && next.animeSrModel == cur.animeSrModel)) return false;
    next.srMethod = cur.srMethod; next.animeSrModel = cur.animeSrModel; next.srFamily = cur.srFamily; next.srQuality = cur.srQuality;
    return true;
}
// ------------------------------------------------------------------------------------------------ bitrate
inline double CodecEfficiency(DWORD fourcc)
{
    auto is = [&](const char* f) { return fourcc == DWORD(f[0] | (f[1] << 8) | (f[2] << 16) | (f[3] << 24)); };
    if (is("HEVC") || is("hevc") || is("HVC1") || is("hvc1") || is("HEV1") || is("hev1") || is("H265") || is("x265")) return 1.6;
    if (is("AV01") || is("av01")) return 1.9;
    if (is("VP90") || is("vp90") || is("VP09") || is("vp09")) return 1.5;
    if (is("MPG2") || is("mpg2") || fourcc == 0xE06D8026 /* MEDIASUBTYPE_MPEG2_VIDEO Data1 */) return 0.6;
    if (is("WVC1") || is("wvc1")) return 0.9;
    return 1.0; // H.264 and anything else
}
inline double BitsPerPixel(double bitsPerSecond, UINT w, UINT h, double fps, DWORD fourcc)
{
    if (bitsPerSecond <= 0 || !w || !h || fps <= 0) return -1;
    // normalised to 1080p: a larger picture needs fewer bits per pixel for the same quality (bitrate ~ pixels^0.75, so
    // 4K needs about 2.8x the bits of 1080p, not 4x); the thresholds below are set at 1080p
    const double pix = double(w) * h;
    return bitsPerSecond * CodecEfficiency(fourcc) / (pix * fps) * std::pow(pix / (1920.0 * 1080.0), 0.25);
}

// P676 (B1): the FG ladder's next per-frame-cost step. base = Auto's plan this tick; trial(k) = Decide under Running.ladderUpCap k
// with the multiplier capped at the running one. The smallest code in (taken, kLadderUpCapMax] whose plan keeps the multiplier,
// the FG method and quality and costs strictly less; 0 = no cheaper graph at this multiplier (pinned values ignore the cap, so a
// pinned upscaler gives the same plan -> 0)
// P809: a pinned upscaler with Auto's deband on goes 0 -> 5 directly (codes 1-4 change nothing there); correct, no extra rule
template <class Trial> inline int LadderUpCapNext(const Choice& base, int taken, Trial&& trial)
{
    if (base.multiplier < 2) return 0;
    for (int k = std::max(0, taken) + 1; k <= kLadderUpCapMax; ++k) {
        const Choice t = trial(k);
        if (t.multiplier == base.multiplier && t.fgMethod == base.fgMethod && t.fgQuality == base.fgQuality && t.predictedMs < base.predictedMs - 1e-6) return k;
    }
    return 0;
}

// ------------------------------------------------------------------------------------------------ the host player
// Round 2 (MPC-BE): the player hosting this filter, from the process's exe name.
enum class Host { MpcHc, MpcBe, PotPlayer, Other };
inline Host HostFromExe(const std::wstring& exe)
{
    std::wstring n = exe;
    if (const size_t s = n.find_last_of(L"\\/"); s != std::wstring::npos) n.erase(0, s + 1);
    for (auto& ch : n) ch = wchar_t(towlower(ch));
    if (n.rfind(L"mpc-hc", 0) == 0) return Host::MpcHc;
    if (n.rfind(L"mpc-be", 0) == 0) return Host::MpcBe;
    if (n.rfind(L"potplayer", 0) == 0) return Host::PotPlayer;
    return Host::Other;
}
inline Host HostPlayer()
{
    static const Host h = [] { wchar_t p[MAX_PATH] = {}; GetModuleFileNameW(nullptr, p, MAX_PATH); return HostFromExe(p); }();
    return h;
}
inline const wchar_t* HostName(Host h)
{
    switch (h) { case Host::MpcHc: return L"MPC-HC"; case Host::MpcBe: return L"MPC-BE"; case Host::PotPlayer: return L"PotPlayer"; default: return L"the player"; }
}
inline const wchar_t* HostName() { return HostName(HostPlayer()); }
// the main window class: MPC-HC MediaPlayerClassicW, MPC-BE "MPC-BE" (mpc_defines.h MPC_WND_CLASS_NAMEW),
// PotPlayer x64 PotPlayer64 (unverified); another host: none (the display is then the primary monitor)
inline const wchar_t* HostWindowClass(Host h)
{
    switch (h) { case Host::MpcHc: return L"MediaPlayerClassicW"; case Host::MpcBe: return L"MPC-BE"; case Host::PotPlayer: return L"PotPlayer64"; default: return nullptr; }
}
// WM_COMMAND ID_FILE_REOPEN: 976 in MPC-HC and MPC-BE (resource.h of both); PotPlayer has no known reopen command
inline bool HostCanReopen(Host h) { return h == Host::MpcHc || h == Host::MpcBe; }

// ------------------------------------------------------------------------------------------------ the window's display
inline HWND PlayerWindow()
{
    const wchar_t* want = HostWindowClass(HostPlayer());
    if (!want) return nullptr;
    struct Ctx { HWND found; DWORD pid; const wchar_t* cls; } ctx = { nullptr, GetCurrentProcessId(), want };
    EnumWindows([](HWND h, LPARAM l) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(l);
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        wchar_t cls[64] = {};
        if (pid == c->pid && GetClassNameW(h, cls, 64) && wcscmp(cls, c->cls) == 0) { c->found = h; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}
// vrrMode: the user's override (Auto = detect); nvidia: the GPU is NVIDIA (VRR detection through NVAPI)
inline Display QueryDisplay(HWND wnd, VrrMode vrrMode = VrrMode::Auto, bool nvidia = true)
{
    Display d;
    HMONITOR mon = wnd ? MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi = {}; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return d;
    DEVMODEW dm = {}; dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
        d.width = dm.dmPelsWidth; d.height = dm.dmPelsHeight;
        if (dm.dmDisplayFrequency > 1) { d.refreshHz = dm.dmDisplayFrequency; d.refreshRead = true; }
    }
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS && np) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) == ERROR_SUCCESS) {
            for (UINT32 i = 0; i < np; ++i) {
                const auto& p = paths[i];
                DISPLAYCONFIG_SOURCE_DEVICE_NAME sn = {};
                sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; sn.header.size = sizeof(sn);
                sn.header.adapterId = p.sourceInfo.adapterId; sn.header.id = p.sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS || wcscmp(sn.viewGdiDeviceName, mi.szDevice) != 0) continue;
                if (p.targetInfo.refreshRate.Denominator) { d.refreshHz = double(p.targetInfo.refreshRate.Numerator) / p.targetInfo.refreshRate.Denominator; d.refreshRead = true; }
                DISPLAYCONFIG_TARGET_DEVICE_NAME tn = {};
                tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME; tn.header.size = sizeof(tn);
                tn.header.adapterId = p.targetInfo.adapterId; tn.header.id = p.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS && tn.monitorFriendlyDeviceName[0]) d.name = tn.monitorFriendlyDeviceName;
                DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac = {};
                ac.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO; ac.header.size = sizeof(ac);
                ac.header.adapterId = p.targetInfo.adapterId; ac.header.id = p.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&ac.header) == ERROR_SUCCESS) { d.hdr = ac.advancedColorEnabled && !ac.wideColorEnforced; d.bitsPerColor = int(ac.bitsPerColorChannel); d.hdrRead = true; }
                break;
            }
        }
    }
    { RECT wr{}; d.fullscreen = wnd && GetWindowRect(wnd, &wr) && wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top && wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom; }
    if (vrrMode == VrrMode::On) { d.vrr = true; d.vrrKnown = true; d.vrrHow = L"assumed (your setting)"; }
    else if (vrrMode == VrrMode::Off) { d.vrr = false; d.vrrKnown = true; d.vrrHow = L"fixed refresh assumed (your setting)"; }
    else { const VrrProbe p = ProbeVrr(wnd, mi, nvidia); d.vrr = p.active; d.vrrKnown = p.known; d.vrrHow = p.how; d.vrrCapable = p.possible || p.caps; d.vrrReach = p.known ? p.reach : -1; }
    SYSTEM_POWER_STATUS ps{}; d.battery = GetSystemPowerStatus(&ps) && ps.ACLineStatus == 0;
    return d;
}

} // namespace pm
