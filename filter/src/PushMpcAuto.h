// PushMPC "Auto": the upgrade ladder.
//
//  1. Frame generation first. The method by GPU family (RTX 50/40/30: NVIDIA VFG, then DLSS-G, PushFlow, FSR FG;
//     RTX 20: DLSS-G through the community port once its self-test passed, then PushFlow, NVOF FG, FSR FG; GTX: the same
//     port on GTX 16, then PushFlow, FSR FG; Radeon: PushFlow, then FSR FG (FSR 4 ML on RX 9000), then AMD FRC; Intel:
//     PushFlow, then FSR FG), the next one only when the method is not available on this GPU or cannot reach 2x
//     within the budget. The multiplier with the method's base quality (VFG Medium, PushFlow Balanced): the largest M
//     whose output fits the display (fps x M <= refresh x 1.02) and whose predicted p95 GPU cost fits the budget
//     (source interval x 0.85), with the upscaler at its lowest Auto level; among those the one with the shortest
//     longest on-screen hold, a tie going to the cadence-even one (refresh / (fps x M) within 2 % of a whole number;
//     every M while VRR is active), then to the larger ("highest that fits").
//  2. Then the upgrade to High (PushFlow: Quality) only if it fits at that SAME multiplier with at least 3 ms p95 to
//     spare. A multiplier step is never given up for it. The user's "FG quality" overrides this.
//  3. Then the rest of the budget goes to RTX VSR quality 1 -> 4. Frame generation is never lowered to raise VSR.
//  4. A source already at the output size gets no artifact reduction from Auto (measured no closer to the original);
//     the user's own level applies it.
//  5. Neural Rendering (DLSS 5 NR, setting CleanUp): never chosen by Auto. Off unless the user turns it on (it changes
//     the look of the picture and is very heavy); a stored legacy Auto is Off. When on, its cost (per family, then
//     measured) counts against the budget like every other stage.
//  6. SDR to HDR Auto: on when Windows HDR is on for the window's display and the source is SDR: RTX Video HDR on an
//     NVIDIA RTX card, else PushMPC's own inverse tone map (BT.2446 method A) in the filter.
//  7. Deband Auto (PushMPC's own pass on the source): on for 8-bit SDR sources with a low bitrate; never on 10-bit or
//     HDR; it may never cost a frame generation step.
//  8. The VSR style (RTX VSR model family) Auto: High bitrate wherever its files are there (least flicker, closest to
//     the original, measured), else Standard; never Streaming (halos).
//  9. The renderer's own work per shown frame counts against the same GPU budget (ShowCost): its HDR to SDR tone map
//     (an HDR source with Windows HDR off) and the desktop composition of a window (not fullscreen). HDR to SDR Auto puts
//     the tone map where it is cheaper for the plan: in PushMPC (once per source frame, before frame generation) or in the
//     renderer (once per shown frame); with frame generation that is PushMPC. On a fixed refresh, a multiplier that shows a
//     new frame on every refresh must fit with kFixedRefreshSpareMs to spare (a late frame there repeats a whole refresh;
//     VRR absorbs it), so windowed playback at the budget edge takes the next even cadence (240 Hz: 5x) instead.
// The costs start from the measured RTX 5090 tables (times a per-card factor) and are refined from pushcore's GPU
// timings and PushFlow's once-per-card speed test (Costs, HKCU\Software\PushMPC\Learned).
#pragma once
#include <windows.h>
#include "../../logic/vrr/policy.h"   // pure VRR decisions shared with the portable routes (NvCapable)
#include "../../logic/auto/motion.h"   // activeFg: FG off is no method (CoreFg)
#include "../../platform/gpu/nvidia/nvapi.h"   // NVAPI loader + DRS structures
#include "PushMpcPacing.h"   // kCadenceTolerance, WholeMult / CadenceEven (the one cadence rule)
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
#include "PushMpcSettings.h"
#include "PushMpcAnimeSr.h"   // anime upscalers: models, costs, PickAnimeSr
#include "../../pushmpc/include/pushmpc/content_detect.h"   // DrawnPolicy: what drawn / drawn CG get

namespace pm {

// ------------------------------------------------------------------------------------------------ inputs
struct Display {
    std::wstring name = L"display";   // monitor friendly name
    double refreshHz = 60.0;          // exact rational rate of the mode
    UINT width = 1920, height = 1080; // desktop mode
    bool hdr = false;                 // Windows HDR (advanced colour) on for this display
    bool vrr = false;                 // variable refresh active for MPC-HC's window (detected, or the user's override)
    bool vrrKnown = false;            // false: could not be determined (fixed refresh assumed)
    std::wstring vrrHow;              // how vrr was decided (status line)
    bool vrrCapable = false;          // the display can do G-SYNC / VRR in this mode (NVIDIA), whatever the profile says
    bool battery = false;             // the system runs on battery (GetSystemPowerStatus)
    bool fullscreen = false;          // the player's window covers its monitor (no desktop composition); false = windowed or unknown
    bool operator==(const Display& o) const { return name == o.name && std::fabs(refreshHz - o.refreshHz) < 0.01 && width == o.width && height == o.height && hdr == o.hdr && vrr == o.vrr && battery == o.battery && fullscreen == o.fullscreen; }
};
// The armed held-frame route's own GPU work (round 6): pushcore's measured route block (PushCoreStats, structSize >=
// PUSHCORE_STATS_SIZE_ROUTE_COST), outside the graph's stage costs that fgScale / base4k learn from. Per kind the median
// per event (ms; <= 0 = not measured) and the share of the source frames it runs on (0..1): the held-frame / flash test
// on every queued frame, the source repair on the frames it repairs, the hold compose on the pairs it composes.
struct RouteCost {
    double testMs = -1, repairMs = -1, composeMs = -1;
    double repairShare = 0, composeShare = 0;
    // round 12b: the measured hold compose carried line-art protection (pushcore's stage block measured composeLine).
    // Line art is composed inside the hold compose, on every generated frame of a composed pair, so composeMs x
    // composeShare counts it already; Decide then leaves out its line-art prior (lineMs), which counted it a second time
    // (mpcfix F2L, window 9: 0.49 ms per source frame in the route term beside the 1.8 ms prior at 10x). Set by the hosts'
    // one reader (PushMpcRouteCost.h RouteCostFromStats); false for a core without the stage block.
    bool lineInCompose = false;
};
// What the route adds per source frame on average. FG admission and Auto both predict a sustained rate (the presenter's
// queue absorbs a single slow frame; the stage costs beside it are medians too), so each kind counts its median times
// the share of frames it runs on; 0 when nothing is measured. Kept apart from the learned costs: a measurement of this
// stream in this route state, never stored, never folded into fgScale or base4k. FG admission adds it to its prediction;
// Decide counts it in every plan with frame generation (round 10, the user's "Count the cost"; Choice.routeMs).
inline double RouteMeanMs(const RouteCost& r)
{
    auto share = [](double s) { return std::isfinite(s) ? std::clamp(s, 0.0, 1.0) : 0.0; };
    auto ms = [](double v) { return v > 0 && std::isfinite(v) ? v : 0.0; };
    return ms(r.testMs) + ms(r.repairMs) * share(r.repairShare) + ms(r.composeMs) * share(r.composeShare);
}
// Round 12b: the term counts the line-art compose (the compose carried line art and its part of the term is measured):
// Decide leaves out the line-art prior then (RouteCost.lineInCompose)
inline bool RouteCountsLineArt(const RouteCost& r)
{
    return r.lineInCompose && r.composeMs > 0 && std::isfinite(r.composeMs) && std::isfinite(r.composeShare) && r.composeShare > 0;
}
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
struct Source {
    UINT w = 1920, h = 1080;
    double fps = 23.976;      // in stream time (playback rate included); the PLAN cadence = StepTracker::Plan, the fastest seen (whichever part plays)
    bool hdr = false;         // PQ / HLG
    double bppEq = -1;        // H.264-equivalent bits per pixel per frame (< 0 = unknown)
    bool tenBit = false;      // P010 input (10-bit)
    double heldShare = -1;    // held frames pushcore found (share of the last ~10 s; < 0 = not measured)
    int contentClass = 0;     // ContentDetect's class of the picture now (pushmpc/content_detect.h: 0 measuring, 1 hand-drawn
                              // animation, 2 3D CG animation, 3 live action, 4 game footage), measured per shot with hysteresis
    float contentConf = 0;    // its smoothed probability
    bool contentCg = false;   // drawn, and rendered 3D CG (cel-shaded / toon-rendered) rather than hand-drawn (ContentDetect)
    int showChoice = -1;      // the user's own mode for this show (0 Full, 1 Camera only, 2 Off; -1 none): a preference, not detection
    RouteCost route;          // the held-frame route's measured work while it is armed (nothing measured / not armed: no term)
    double cad[4] = {}; size_t nCad = 0;   // CAD-3b5: the seen cadences (fps, rate included; StepTracker::seen); none = part A. fps is their fastest, so Decide's multiplier is the smallest k (CAD-4f)
    int nrCut = 0;            // W3c, Neural Rendering Auto (NrCutHold): 0 none, 1 NR held on until the next scene cut (the
                              // measured hand-drawn switch-off waits for it), 2 off since that cut (until an input change / new file)
};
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
// The GPU (pushcore_capabilities): family and what it can run with the installed files. Bit numbers = PUSHCORE_CAP_*.
enum GpuFamily : uint32_t { kFamUnknown = 0, kRtx50, kRtx40, kRtx30, kRtx20, kGtx, kRdna4, kRdna3, kRdna2, kRdna1, kAmdOther, kIntel, kOtherGpu };
enum Cap : uint32_t { kCapVfg = 0, kCapDlssg, kCapPushFlow, kCapFsrFg, kCapFsr4Fg, kCapFrc, kCapRtxVsr, kCapVsrFamilies, kCapFsrSr, kCapNis, kCapRtxHdr, kCapNr, kCapDlssgLite, kCapNvofFg,
                     kCapXefg = 14, kCapVplFi = 15, kCapXessSr = 16, kCapIvsr = 17, kCapZludaVsr = 18, kCapHelixFg = 19, kCapHlxFsr4 = 20, kCapAnimeSr = 21,
                     kCapCount };   // = PUSHCORE_CAP_* (PUSHCORE_CAP_COUNT 22)
struct Gpu {
    uint32_t family = kRtx50;          // default for the headless test: this machine
    uint32_t available = 0xFFFFFFFFu;  // bit per Cap
    uint32_t hardware = 0xFFFFFFFFu;   // bit per Cap: the GPU could run it (with its files); 0 = a GPU limit
    std::wstring name;
    std::wstring reason[kCapCount];    // why not available
    // Intel video methods: the self-tests' measured numbers (pushcore_capabilities reason[] of an available cap)
    double ivsrMs4k = -1;              // Intel VSR, 1080p -> 4K blit, ms
    double vplMs1080 = -1;             // Intel VPL FI, ms per source frame at 1080p 2x
    bool vplGate = false;              // VPL passed the default-on gate (discrete Arc, quality and speed margins)
    double xessMs4k = -1;              // Intel XeSS SR, ms per frame for a 4K output (its self-test)
    double xefgMs4k = -1;              // Intel XeSS FG, ms per generated frame for a 4K output (its self-test)
    // W3d: the loaded core takes Neural Rendering Auto's preset dials (pushcore_features2 PUSHCORE_FEATURE2_NR_DIALS); false =
    // an older core: an Auto preset runs with the engine's default look and says so (Choice.nrCoreDials, NrFillCore)
    bool nrDials = true;
    bool has(uint32_t cap) const { return (available >> cap) & 1u; }
    bool hw(uint32_t cap) const { return (hardware >> cap) & 1u; }
    bool nvidia() const { return family >= kRtx50 && family <= kGtx; }
    // P832: native (NVIDIA) VFG: RTX 30 / 40 / 50; RTX 20 and GTX take VFG through DirectML (Experimental) like AMD / Intel
    bool nativeVfg() const { return family >= kRtx50 && family <= kRtx30; }
    bool rtx() const { return family >= kRtx50 && family <= kRtx20; }
};
// P654: the method's name on this GPU: VFG without native VFG (a known AMD / Intel / other family; P832: RTX 20, GTX) is the DirectML port
inline const wchar_t* FgMethodLabel(FgMethod m, const Gpu& g)
{
    return m == FgMethod::Vfg && g.family != kFamUnknown && !g.nativeVfg() ? L"DirectML VFG (Experimental)" : FgMethodLabel(m);
}
inline const wchar_t* FamilyName(uint32_t f)
{
    static const wchar_t* n[] = { L"unknown GPU", L"RTX 50", L"RTX 40", L"RTX 30", L"RTX 20", L"GTX", L"RX 9000", L"RX 7000", L"RX 6000", L"RX 5000", L"Radeon", L"Intel", L"other GPU" };
    return f < 13 ? n[f] : n[0];
}
// GPU time relative to the RTX 5090 for the priors, before anything was measured (estimates)
inline double CardFactor(const std::wstring& name, uint32_t family)
{
    auto has = [&](const wchar_t* s) { std::wstring a = name; for (auto& c : a) c = wchar_t(towupper(c)); std::wstring b = s; for (auto& c : b) c = wchar_t(towupper(c)); return a.find(b) != std::wstring::npos; };
    struct E { const wchar_t* k; double f; };
    static const E table[] = { { L"5090", 1.0 }, { L"4090", 1.0 }, { L"5080", 1.6 }, { L"4080", 1.7 }, { L"5070 TI", 2.0 }, { L"5070", 2.5 }, { L"4070 TI", 2.3 },
        { L"4070", 2.8 }, { L"5060", 3.5 }, { L"4060", 4.5 }, { L"3090", 2.7 }, { L"3080", 3.0 }, { L"3070", 4.0 }, { L"3060", 5.5 }, { L"2080", 4.0 },
        { L"2070", 5.5 }, { L"2060", 8.0 }, { L"9070 XT", 2.2 }, { L"9070", 2.6 }, { L"9060", 4.0 }, { L"7900", 2.4 }, { L"7800", 3.5 }, { L"7700", 4.0 },
        { L"7600", 6.0 }, { L"6900", 3.5 }, { L"6800", 4.0 }, { L"6700", 5.5 }, { L"6600", 7.5 }, { L"5700", 8.0 } };
    for (const auto& e : table) if (has(e.k)) return e.f;
    return family == kRtx50 || family == kRtx40 ? 2.0 : family == kRtx30 ? 3.5 : 5.0;
}

// A GPU where PushFlow (RIFE) often cannot keep up and FSR 3.1 frame generation is the cold-start default (T5b item 2):
// NVIDIA GTX (no tensor cores), RX 5000 and older Radeon, Intel integrated graphics (not Arc), other GPUs (Snapdragon
// Adreno and the rest). Only the cold start is decided by this list: once PushFlow's speed test has run on the card
// (Costs.pfBenched), the measured costs decide between PushFlow and FSR FG like everywhere else.
inline bool IsWeakGpu(uint32_t family, const std::wstring& name)
{
    if (family == kGtx || family == kRdna1 || family == kAmdOther || family == kOtherGpu) return true;
    if (family == kIntel) {
        std::wstring a = name; for (auto& ch : a) ch = wchar_t(towupper(ch));
        return a.find(L"ARC") == std::wstring::npos;   // "Intel(R) Arc(TM) B580" is discrete-class; "Iris Xe", "UHD", "Graphics" are not
    }
    return false;
}

// Frame generation methods as Auto sees them (index = FgMethod - 1 = PUSHCORE_FG_*)
enum FgKey : int { kKeyVfgLow = 0, kKeyVfgMed, kKeyVfgHigh, kKeyDlssg, kKeyPfFast, kKeyPfBal, kKeyPfQual, kKeyFsr, kKeyFrc, kKeyNvof,
                   kKeyVpl = 10, kKeyXefg = 11, kKeyDlssgLite = 12, kKeyHelixFg = 13, kFgKeys };
// DLSS-G's quality values: 0 = standard, kDlssgLiteQ = FG Lite (RTX 50's performance mode; RTX 30's community port
// preset C), offered where pushcore reports PUSHCORE_CAP_DLSSG_LITE
inline constexpr int kDlssgLiteQ = 1;

// Budget priors of line-art protection (compose on every generated frame, ms per generated frame at 4K) and of the sign
// FIND (ms per source frame at 4K work size); research §9: 1-2 ms per source frame at 8x 4K, 0.3-0.6 ms. The sign hold's
// is the default of Costs.signs4k until this GPU measured it (round 12b, LearnRest).
inline constexpr double kLineArtMs4k = 0.2, kSignsMs4k = 0.45;

// Measured costs (RTX 5090), ms per source frame at p95 for a
// 4K output; refined by measurement (fgScale per method and quality, PushFlow's own speed test).
struct Costs {
    // FG batch p95 per multiplier M = 2..16 at 3840x2160 after VSR (the slower of the two runs, 3840x2080 x 1/0.963;
    // 3x and 7x interpolated). The old single 7.4 ms per frame was High's. 10x, 12x and 16x Medium: measured 2026-11-26
    // the same way (RTX 5090, clip A 1080p -> 3840x2080 VSR 4, two runs; batch p95 26.6 / 31.9 / 42.3 ms, 8x 20.3 in the
    // same runs: about 2.6 ms per generated frame); 9x, 11x, 13x-15x interpolated. High above 8x: 8x plus 9.4 ms per frame (not measured).
    double vfgMedium[15] = { 4.22, 7.12, 10.02, 13.78, 14.91, 18.71, 22.51, 25.09, 27.66, 30.38, 33.09, 35.80, 38.51, 41.22, 43.93 };
    // vfgHigh 10x-16x: extrapolated (8x + 9.4 ms per frame) until the phase-4 harness run (--backend vfg --q 2 --multiplier 10/12/16)
    double vfgHigh[15]   = { 9.39, 17.72, 26.04, 34.74, 44.14, 53.50, 62.91, 72.32, 81.73, 91.14, 100.55, 109.96, 119.37, 128.78, 138.19 };
    double vfgLowShare = 0.40;                      // VFG Low ~0.35-0.4 x Medium (1080p quality runs)
    // DLSS-G with FidelityFX flow: flow + refine per source frame, then per generated frame (2x 1.47, 4x 3.87 p95)
    double dlssgFlow = 1.8, dlssgPerFrame = 1.2;
    // FG Lite: each generated frame skips the second network (the port's RTX 3070 figures: -29..-34 % per generated
    // frame at 2x, -45 % at 4x); a prior until measured (fgScale[kKeyDlssgLite])
    double dlssgLiteShare = 0.62;
    // HelixSR frame generation (FidelityFX frame interpolation + its own work): the 2x frame about FSR FG's cost, each further
    // generated frame ~0.3 of it (HelixSR's BC-250 1080p figures: 2.1 ms for 2x, 3.2 ms for all three of 4x); a prior
    double helixNextShare = 0.3;
    // PushFlow (4K p95, gpu-best 4b): first generated frame of a pair, each further one; Fast, Balanced, Quality
    double pfFirst[3] = { 4.49, 5.68, 11.96 }, pfNext[3] = { 3.15, 3.93, 11.40 };
    bool pfBenched = false;                         // replaced by PushFlowBench on this card (already absolute)
    // PushFlow above 4x (flow once, PUSHCORE_FEATURE_PUSHFLOW16): each frame of a pair after the first is a rebuild from
    // the grids alone (one full-size pass, no network). Prior: not measured yet (an estimate for a 4K rebuild on the
    // RTX 5090); the speed test measures it per tier (PfRebuild*, pfRebuildBenched) and fgScale learns the rest
    double pfRebuild[3] = { 0.8, 0.8, 0.8 };
    bool pfRebuildBenched = false;
    double fsrFg = 4.2;                            // FSR 3.1 FG 2x incl. FidelityFX flow
    // NVOF FG 2x: NVIDIA's optical-flow engine (fixed time per source frame, off the shaders; Turing's NVOFA about half
    // the speed of Ampere+'s) + FSR 3.1's interpolation without its own flow (~60 % of fsrFg). RTX 5090, clip A 1080p ->
    // 4K NIS, 2x: graph span 4.9-5.0 ms against FSR FG's 3.0 ms (T5b, 2026-11-25)
    double nvofEngine = 2.0, nvofInterpShare = 0.6;
    bool nvofTuring = false;                        // set by Decide for RTX 20 / GTX 16
    double frc = 6.7;                               // AMD FRC 2x
    // Intel VPL AI frame interpolation: ms per source frame at 1080p 2x (an estimate for Arc until its self-test measured it;
    // then that number, absolute), per further generated frame the same again, with the output pixels
    double vplFi = 12.0; bool vplMeasured = false;
    // Intel VSR (the driver's video processor super resolution): ms for a 4K output (estimate; the self-test's measurement)
    double ivsrSr = 2.0; bool ivsrMeasured = false;
    double ivsrScale = 1.0; bool learnedIvsr = false;   // learned measured/prior ratio (pushcore's srMs while it runs)
    // Intel XeSS frame generation (headless swap chain): the graph's flow + refine per source frame (as DLSS-G's), XeFG's
    // interpolation per generated frame at 4K (estimate for Arc with the card factor; learned through fgScale)
    double xefgFlow = 1.8, xefgPerFrame = 4.0; bool xefgMeasured = false;   // measured: per frame absolute (the self-test)
    // Intel XeSS SR (temporal, XMX on Arc): ms for a 4K output (estimate; the self-test's measurement), learned ratio
    double xessSr = 3.5; bool xessMeasured = false;
    double xessScale = 1.0; bool learnedXess = false;
    double vsrUp[4] = { 0.61, 0.76, 1.59, 2.40 };   // RTX VSR standard 1080p -> 4K, median
    double vsrUpHb[4] = { 1.19, 1.80, 2.73, 4.40 }; // VFX "high bitrate" 16..19 (measured, gpu-best 4b)
    double vsrUpSt[4] = { 1.59, 1.59, 4.52, 4.52 }; // VFX "streaming" 21 (tiers 1-2) / 23 (tiers 3-4)
    double vsrAr[4] = { 1.46, 3.60, 5.70, 7.77 };   // 4K -> 4K artifact reduction (L2, L3 interpolated)
    double fsrSr = 0.65, nisSr = 0.19;              // FSR upscale incl. its flow, NIS (4K)
    double deband1080 = 0.15;                       // deband pass at 1080p (medium), p95 prior
    double vsrP95 = 1.20;
    double base4k = 0.45;                           // colour, conversion, upload (whole graph minus stages)
    double signs4k = kSignsMs4k;                    // the sign hold (the subtitle pass over the whole picture) at 4K: prior, then measured (LearnRest)
    double nrMs = 4.0;                             // Neural Rendering p95 (prior; per family below until measured)
    // W4c: NR measured per processed megapixel, by work-size class (kNrCostClassMpx) and temporal flag ([class][temporal]);
    // the old learned "NrMs" counts as the 1080p temporal-off class (NrPlanMs)
    double nrPerMpx[4][2] = {};
    bool nrLearnedAt[4][2] = {};
    // W4e: the work size (Mpx) each nrPerMpx value was measured at (0 = unknown, an older key: the class representative)
    double nrAtMpx[4][2] = {};
    double hdr4k = 2.0;                             // RTX Video HDR at 4K (prior)
    double itm4k = 0.2;                             // PushMPC's inverse tone map in the filter (estimate)
    // The renderer's work per SHOWN frame at 4K (MPC Video Renderer, RTX 5090), seen as the extra VFG batch time at 10x in
    // the 2026-11-26 MPC-HC runs (harness without a renderer 26.6 ms p95): clip A SDR fullscreen 27.2, windowed 30.5;
    // a 4K HDR10 episode on the SDR desktop fullscreen 31.0, windowed 34.0. So about 0.33 ms per shown frame for the desktop
    // composition of a window and 0.38 ms for the renderer's HDR to SDR tone map. Priors until the phase-4 A/B (MPC-VR's
    // own Times(ms) line, Y410 vs PushMPC's tone map).
    double rendererTm4k = 0.38;                     // the renderer's HDR to SDR tone map, per shown frame
    double compose4k = 0.33;                        // desktop composition of a windowed player, per shown frame
    double coreTm4k = 0.10;                         // PushMPC's tone map at ingress (PushFPS BT.2390), per source frame (estimate)
    double guardScore = 0.3;                        // the cut guard's own test per source frame (scene score + Fourier-Mellin: 0.25-0.29 ms, round 5)
    double guardFlow = 1.0;                         // the cut guard's NVOF pass per source frame: +1.0 ms graph time at 1080p, RTX 5090 (round 4)
    double card = 1.0;                              // CardFactor for the priors (or the measured one, ApplyMeasuredCard)
    bool cardMeasured = false;                      // card comes from this GPU's own speed test, not the name table
    double vsrScale = 1.0;                          // learned measured/prior ratio for VSR
    double fgScale[kFgKeys] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };   // learned measured/prior ratio per method and quality
    bool fgLearned[kFgKeys] = {};
    bool learnedVsr = false, learnedNr = false, learnedHdr = false, learnedDeband = false;
    bool learnedBase = false;                       // base4k from the measured graph minus its stages (LearnCosts)
    bool learnedSigns = false;                      // signs4k measured (LearnRest): the graph's rest minus base4k while the sign hold runs
    // anime upscalers (PushMpcAnimeSr.h): measured ms per input megapixel on this card per model (< 0 = not yet)
    double animeSrLearned[11] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    double animeSrMs = 0;                           // set by Decide: the chosen anime upscaler's cost a frame
    // not a cost: the running graph's cut guard for Decide's hysteresis (1 with optical flow, 0 scene score only, -1 no
    // graph or no frame generation). Set by the caller from the applied settings; never learned or saved.
    int guardFlowRunning = -1;
    // P583 (E, not costs either): the running graph's frame generation for Decide's tier hysteresis (TierHoldMs): method
    // (FgMethod as int, 0 = none), quality (as Choice::fgQuality), built multiplier. Set by the caller from the applied
    // settings; never learned or saved. Unset (0 / -1 / 0) = no running tier: Decide as before.
    int fgRunningMethod = 0, fgRunningQ = -1, fgRunningMult = 0;
    // P597 (design notes-p579 3B, not a cost): the running VFG graph has rung 2 (the fast model, quality-1 per pair, live)
    // loaded. Set by the caller from the ladder's availability; never learned or saved. False = Decide as before.
    bool rung2Loaded = false;
    // P676 (B1, not a cost): the FG ladder's per-frame-cost cap on Auto's own upscaler choices (runtime only, never learned or
    // saved). Nested codes, larger = cheaper: 1 = Auto's anime upscaler off (the driver / shader upscaler instead), 2..4 = also
    // RTX VSR level at most 3..1 (clamped at the fill, after frame generation is planned), 5 = also Auto's deband off (P801, the
    // last rung; after frame generation is planned). Pinned values ignore it. 0 = no cap.
    int ladderUpCap = 0;
    // NRS7 (not a cost): the running graph's NR work size (PushCoreSettings.nrSize, -1 = no NR running / unknown). Set by the caller
    // from the applied settings (SetRunningTier); never learned or saved. Decide's NR-size step (NR priority Performance) needs
    // kNrSizeUpSpareMs more to plan a size above it, with no FG tier hold and no margin waiver (so a raise does not bounce).
    int nrRunningSize = -1;
};
inline constexpr int kLadderUpCapMax = 5;  // P676: the most per-frame-cost steps the ladder can ask (bounds the re-asks)
// P597 (B): with rung 2 loaded, the RUNNING VFG tier (q >= 1, multipliers up to the running one) is costed in the tier /
// multiplier choice at the fast model's per-pair cost (q-1): rung 2 carries an overrun live, so Auto does not swap to a
// q-1 graph at the same multiplier. P603: on both presets (Prefer visuals too: P603 R3, running High 4x over budget keeps
// High 4x at the same VSR level where the gated rule stepped to 3x); the swap behind it after 10 s is Rung2SwapLatch. The VSR
// fill, the quality upgrade and the predicted plan stay on the true cost (else the fill takes the room and rung 2 never leaves).
inline bool Rung2Carries(const Costs& c, FgMethod m, int q, int mm)
{
    return c.rung2Loaded && m == FgMethod::Vfg && c.fgRunningMethod == int(FgMethod::Vfg) && q >= 1 && q == c.fgRunningQ && mm >= 2 && mm <= c.fgRunningMult;
}
// P583 (design notes-p579 3E): Auto's memory of the running FG tier. A candidate that LOWERS the running FG quality must beat
// it by more than kTierHoldMs: the running (method, quality) gets that much more budget at multipliers up to the running one
// (the cut guard's kGuardFlowHoldMs idiom). Raises get no slack (they keep the 5 % spare). 1.5 ms: the 12-06 logs showed
// Medium 8x predicted 27.3-28.1 of 28.4 ms with sub-ms row-to-row drift of the learned terms (a knife edge of <= 0.8 ms);
// 1.5 ms covers about twice that and is about 5 % of that budget. From logs + replay, not from a perf number on this PC.
constexpr double kTierHoldMs = 1.5;
// the running graph's FG tier (method, quality, multiplier up to the running one): TierHoldMs' slack and the NR margin's waiver
inline bool IsRunningTier(const Costs& c, FgMethod m, int q, int mm)
{
    if (c.fgRunningMethod == 0 || c.fgRunningQ < 0 || c.fgRunningMult < 2) return false;
    return int(m) == c.fgRunningMethod && q == c.fgRunningQ && mm <= c.fgRunningMult;
}
inline double TierHoldMs(const Costs& c, FgMethod m, int q, int mm) { return IsRunningTier(c, m, q, mm) ? kTierHoldMs : 0.0; }
// NRS6: frame generation beside NR, a margin at every FG fit test (pickFor, fitsAt), waived for the running tier (its in-session
// learned costs already carry the rise; a margin there would step the running graph down by itself). NRS4 measured, native 4K
// 59.94p, RTX 5090: with FG beside NR the learned Base4kMs rose 1.55 -> ~3.5 ms and NR 1.034 -> ~1.15 ms per Mpx (+~1.0 ms at
// 8.29 Mpx), ~3 ms in all, which the plan did not count. 2.5 ms at 4K, scaled by the frame size the base term uses (pixFg) [I:
// one clip, one card; the split between the base and NR terms is not separated]. Only nr && multiplier >= 2; x1 never sees it.
constexpr double kNrFgMargin4kMs = 2.5;
// NRS6: the learned NR (the NR stage's own timing) under-read the graph's NR by 19-26 % (NRS2; NRS4: native 4K 1.034 ms per Mpx =
// 8.58 ms vs the harness's 60p graph p95 11.59 ms on the same clip). Where the NR prior is a guess, a learned value is planned x 1.25.
constexpr double kNrLearnedUnderRead = 1.25;
// NRS6: GPU classes whose NR prior is measured (RTX 50: 4.0 ms at 1080p, x3.0 at 4K = 12.0 >= the 11.59 ms measured, NRS4). Only these
// plan NR at no less than the prior x the size scale (the NRS5 floor); a guessed prior (RTX 40 x1.5, RTX 30 / others x4, RDNA3 30 ms,
// RDNA4 7.2 ms) never overrides a real measurement.
inline bool NrPriorMeasured(uint32_t family) { return family == kRtx50; }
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

// Round 12b: what the graph's measured rest (its span minus the timed stages, the cut guard and deband; ms at 4K per card
// factor, as base4k is kept) teaches. The sign hold (PUSHCORE_HOLD_SIGNS: the subtitle pass over the whole picture) runs
// inside that rest, and Decide counts it apart (signs4k), so:
//   - sign hold off: the rest is base4k (as before);
//   - sign hold on: base4k is left alone and the rest minus base4k is signs4k. Before, the sign hold's cost went into
//     base4k (window 9, F2L: "unstaged" 0.45 -> 2.85 ms once it was on), Decide added the sign-hold prior on top, and the
//     inflated base4k was saved and used for every video.
// The base it is measured against: base4k when this session measured it with the sign hold off (baseThisSession), else
// the prior: a stored base4k may still hold a sign hold's cost from before this rule (it would leave signs4k near 0).
// Smoothed as the other learned costs (the first value taken, then halfway to each new one; a stored value counts as
// the first). Returns what it learned.
enum class RestLearned { None, Base, Signs };
inline constexpr double kSigns4kMin = 0.01;   // the stored floor (a learned value must be > 0): "no measurable cost"
inline RestLearned LearnRest(Costs& c, double rest4k, bool signsRan, bool baseThisSession)
{
    if (!std::isfinite(rest4k)) return RestLearned::None;
    auto ema = [](double& v, double x) { v = v * 0.5 + x * 0.5; };
    if (!signsRan) {
        const double v = std::clamp(rest4k, 0.2, 20.0);
        if (!c.learnedBase) c.base4k = v; else ema(c.base4k, v);
        c.learnedBase = true;
        return RestLearned::Base;
    }
    const double ref = baseThisSession ? c.base4k : Costs{}.base4k;
    const double v = std::clamp(rest4k - ref, kSigns4kMin, 20.0);
    if (!c.learnedSigns) c.signs4k = v; else ema(c.signs4k, v);
    c.learnedSigns = true;
    return RestLearned::Signs;
}

struct Choice {               // resolved values for pushcore and the filter
    bool sr = false; int srLevel = 0; bool artifactReduction = false; UINT outW = 0, outH = 0;
    bool coreToneMap = false;            // HDR source, Windows HDR off: PushMPC tone-maps it to SDR (else the renderer); connect time
    std::wstring toneMapNote;
    int srFamily = 0;         // VsrStyle actually used (Standard for artifact reduction)
    Upscaler srMethod = Upscaler::Rtx;
    int animeModel = -1;      // srMethod Anime: the model (PushMpcAnimeSr.h index = PUSHCORE_ANIME_SR_*)
    int animeSrSkipLearned = -1;   // P333b: the model Auto skips because of its learned value (AnimeSrSkippedByLearned), else -1
    std::wstring animeSrNote; // what Auto made of the anime upscalers
    int multiplier = 1; bool nr = false; bool hdr = false; bool hdrItm = false; int built = 0;   // built: part B graph multiplier when > multiplier (PushMpcPacing.h BuiltMult), else part A
    bool nrAuto = false;      // NR runs as one of its Auto presets: pushcore gets nrDials (PushMpcNrWire.h NrFillCore); Custom: false
    NrDials nrDials = NrPresetDials(NrPreset::Balanced);
    bool nrCoreDials = true;  // W3d: Gpu.nrDials as Decide saw it (false: an Auto preset runs the engine's default look, NrFillCore)
    HdrBoost hdrBoost = HdrBoost::Off;   // resolved boost (never Auto): PushMPC's curve M, or RTX Video HDR's peak
    int rtxHdrPeak = 1000;               // RTX Video HDR peakNits for the boost (Low 500 / Medium 700 / High 1000)
    bool hdrLimit = true;                // the bright-scene limiter (PushMPC's curve, or on RTX Video HDR's output)
    bool guardFlow = false;              // the cut guard also uses NVIDIA's optical flow (else its scene score alone)
    std::wstring guardNote;
    std::wstring batteryNote;            // "on battery: light profile" when it applies
    FgMethod fgMethod = FgMethod::Vfg;   // the method in use (Auto never)
    int fgQuality = 1;        // VFG model 0..2, or PushFlow tier 0..2
    bool deband = false; int debandStrength = 1;
    int grainRemoval = 0;      // pushcore grainRemoval: 0 off, 1 on (pinned), 2 Auto (on while the grain meter has evidence)
    double grainStrength = 0.8;
    std::wstring grainNote;
    bool animation = false;   // treated as animation (Settings.animation On, or Auto: measured as hand-drawn animation)
    bool drawnCg = false;     // Auto: drawn, measured as rendered 3D CG (kPolicyDrawnCg: no sign hold, line art, anime deband, _DS)
    pushmpc::content::DrawnPolicy policy = pushmpc::content::kPolicyNotDrawn;   // what the drawn treatment includes
    std::wstring animNote;
    int animMode = 0;         // PUSHCORE_ANIM_*: 0 Full, 1 Camera only, 2 Off
    uint32_t holdFlags = 0;   // PUSHCORE_HOLD_* bits (pushcore_abi.h)
    std::wstring animModeNote;
    double predictedMs = 0, budgetMs = 0;
    double nrCountedMs = 0;   // W4a: the Neural Rendering cost the plan counted (0 with NR off)
    bool rung2Carried = false;   // P597 (B): the running VFG tier kept at this multiplier because rung 2 carries its overrun live
    double routeMs = 0;       // of predictedMs: the armed held-frame route's measured work (Source.route; 0 = none; counted since round 10)
    std::wstring smootherNote, sharperNote, cleanNote, hdrNote, debandNote, stoppedAt, fgNote, qualityNote;
    bool sameGraph(const Choice& o) const { return sr == o.sr && srLevel == o.srLevel && srFamily == o.srFamily && multiplier == o.multiplier && nr == o.nr && (!nr || (nrAuto == o.nrAuto && nrDials == o.nrDials)) && hdr == o.hdr && outW == o.outW && outH == o.outH && fgMethod == o.fgMethod && fgQuality == o.fgQuality && srMethod == o.srMethod && animeModel == o.animeModel; }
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
inline constexpr double kBudgetShare = 0.85;      // 15 % headroom against the p95 cost
inline constexpr double kRefreshSlack = 1.02;     // output fps <= refresh x 1.02
inline constexpr double kHighSpareMs = 3.0;       // High (PushFlow Quality) only with this much p95 to spare
// Fixed refresh (no VRR): a multiplier whose output reaches one new frame per refresh (refresh / fps < 1.5) has no slack
// for a late frame (it repeats a whole refresh, the hold doubles), so it must fit with this much more to spare. Measured
// (2026-11-26, 240 Hz windowed, 10x): clip A at a graph p95 of 34.9 of the 35.4 ms budget played clean; a 4K HDR episode
// at 40.0 dropped frames.
inline constexpr double kFixedRefreshSpareMs = 1.0;
// Low bitrate (for the Auto rules below that use it): H.264-equivalent bits per pixel per frame at or below this is
// "streaming level". Blu-ray 1080p H.264 at 25-35 Mbit/s is 0.5-0.7; a web stream 1080p24 at 6 Mbit/s H.264 is 0.12, YouTube AV1 at 2.5 Mbit/s ~0.09
// equivalent; a UHD Blu-ray HEVC at 60 Mbit/s is ~0.68 equivalent, a 4K HEVC web stream at 16.5 Mbit/s 0.19 (at
// 1080p quality, BitsPerPixel). Codec factors in CodecEfficiency.
inline constexpr double kLowBitrateBpp = 0.18;
inline constexpr double kDebandBpp8Bit = 0.25;
// anime round 5 (V10): deband Auto on for 8-bit animation whatever the bitrate (anime preset), Low from Blu-ray class up
inline constexpr bool kDebandAnimationAuto = true;
inline constexpr double kDebandAnimeLowBpp = 0.5;
// VSR style Auto: Blu-ray class at or above this (1080p H.264 remux 0.5-0.7, UHD HEVC ~0.68): high bitrate
inline constexpr double kHighBitrateBpp = 0.40;

// The longest time one output frame stays on screen (ms): with VRR 1 / fps; on a fixed refresh round(k) refreshes for an
// even cadence and ceil(k) for an uneven one (k = refresh / fps).
inline double HoldMs(const Display& d, double outFps)
{
    if (outFps <= 0) return 1e9;
    if (d.vrr) return 1000.0 / outFps;
    const double k = d.refreshHz / outFps;
    const double n = CadenceEven(d.refreshHz, outFps) ? std::round(k) : std::ceil(k);
    return std::max(1.0, n) * 1000.0 / d.refreshHz;
}
inline UINT Even(double v) { return UINT(v + 0.5) & ~1u; }

inline void TargetExtent(UpscaleTarget t, const Display& d, UINT& w, UINT& h)
{
    if (t == UpscaleTarget::Screen) t = d.height <= 1440 ? UpscaleTarget::P1440 : d.height <= 2160 ? UpscaleTarget::K4 : UpscaleTarget::K5;
    if (t == UpscaleTarget::P1440) { w = 2560; h = 1440; } else if (t == UpscaleTarget::K5) { w = 5120; h = 2880; } else { w = 3840; h = 2160; }
}
inline UpscaleTarget ResolvedTarget(UpscaleTarget t, const Display& d)
{
    if (t != UpscaleTarget::Screen) return t;
    return d.height <= 1440 ? UpscaleTarget::P1440 : d.height <= 2160 ? UpscaleTarget::K4 : UpscaleTarget::K5;
}

inline double Pix(UINT w, UINT h) { return double(w) * double(h) / (3840.0 * 2160.0); }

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
inline constexpr int kNrSizeRealtime = 0;
inline constexpr int kNrCostClasses = 4;
inline constexpr double kNrCostClassMpx[kNrCostClasses] = { 1920.0 * 1080 / 1e6, 2560.0 * 1440 / 1e6, 3840.0 * 2160 / 1e6, 7680.0 * 4320 / 1e6 };
inline constexpr int kNrCostClassH[kNrCostClasses] = { 1080, 1440, 2160, 4320 };
static_assert(sizeof(Costs{}.nrPerMpx) / sizeof(Costs{}.nrPerMpx[0]) == kNrCostClasses, "Costs.nrPerMpx: one row per class");
inline double NrWorkMpx(double w, double h, int size)
{
    if (w <= 0 || h <= 0) return 0;
    const int lim = size == kNrSizeRealtime || size == 6 ? 1080 : size == 2 ? 480 : size == 3 ? 720 : size == 4 ? 900 : size == 5 ? 1440 : 0;
    if (lim > 0) {
        const double fit = std::min({ 1.0, lim * 16.0 / 9.0 / w, lim / h });
        if (fit < 1.0) { w = double(std::max(1u, uint32_t(w * fit) & ~1u)); h = double(std::max(1u, uint32_t(h * fit) & ~1u)); }
    }
    return w * h / 1e6;
}
// W4f: the unmeasured prior's size scale (work Mpx over 1080p's). Measured (NRT1, RTX 5090, harness, model B, one clip):
// 4K / 1080p work = 2.84x for 4x the pixels (10.18 vs 3.59 ms; 2.7-2.9 across the grids), so sub-linear; the orchestrator's
// call: 3.0 at 4K, rounded up for caution. 1080p..4K: r^(ln 3 / ln 4) (1 at 1080p, 3 at 4K); above 4K nothing is measured,
// so no further discount: linear from the 4K point (3 x r / 4); never below 1. 1440p 1.578, 5K 5.333, 8K 12.
inline constexpr double kNrSizeScaleK = 0.7924812503605781;   // ln 3 / ln 4
inline double NrSizeScale(double mpx)
{
    const double r = mpx / kNrCostClassMpx[0];
    if (!(r > 1.0)) return 1.0;
    return r <= 4.0 ? std::pow(r, kNrSizeScaleK) : 3.0 * r / 4.0;
}
// NRS7: NR priority Performance's work-size steps, largest first (engine NrSizePolicy numbers: Native, 1440p, the 1080p box =
// Realtime). Auto lowers NR's work size along these before any frame generation multiplier step-down; NR priority Visuals and a
// size the presets do not set (Custom / an older core: the engine's default) never move. The quiet-PC measurement may re-size
// the costs (kNrFgMargin4kMs, the NR priors); these are the only copies of the steps and the raise spare.
inline constexpr int kNrSizeSteps[] = { kNrSizeNative, 5, kNrSizeRealtime };
// NRS7: a size above the running one needs this much more room (the kTierHoldMs idiom: 1.5 ms covers twice the 12-06 row-to-row
// drift of the learned terms), so a step down does not flip back on the next re-plan
constexpr double kNrSizeUpSpareMs = 1.5;
// NRS7: a work-size order for the apply gate (larger = more NR work); a manual percent (125..200) by its percent
inline int NrSizeRank(int size)
{
    return size == kNrSizeNative ? 100000 : size == 5 ? 1440 : size == kNrSizeRealtime || size == 6 ? 1080 : size == 4 ? 900 : size == 3 ? 720 : size == 2 ? 480
         : size >= 125 && size <= 200 ? (size - 100) * 2160 / 100 : 0;
}
inline const wchar_t* NrSizeLabel(int size) { return size == kNrSizeNative ? L"native" : size == 5 ? L"1440p" : size == kNrSizeRealtime || size == 6 ? L"1080p" : size == 4 ? L"900p" : size == 3 ? L"720p" : size == 2 ? L"480p" : L"manual"; }
// W4g: the learned cross-class scale's curve: NrSizeScale above 1080p (the prior's curve), linear in pixels at or below it
// (a value measured below 1080p scales up by its pixels to 1080p first: the over-count-safe side; NrSizeScale's floor of 1
// would plan a 720p measurement at 4K at only 3x its own ms)
inline double NrSizeCurve(double mpx)
{
    const double r = std::max(1e-6, mpx) / kNrCostClassMpx[0];
    return r <= 1.0 ? r : NrSizeScale(mpx);
}
// the work-size class: the nearest representative by pixel ratio
inline int NrCostClass(double mpx)
{
    int best = 0; double bd = 1e30;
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
        int best = -1; double bd = 1e30;
        for (int i = 0; i < kNrCostClasses; ++i)
            if (has[i][t]) { const double d = std::abs(std::log(kNrCostClassMpx[i] / kNrCostClassMpx[want])); if (d < bd) { bd = d; best = i; } }
        if (best >= 0) { out = per[best][t] * at[best][t] * std::max(1.0, NrSizeCurve(mpx) / NrSizeCurve(at[best][t])); return true; }   // W4g
    }
    return false;
}
inline double VsrCost(const Costs& c, int level, bool ar, double pix, int family = 0, Upscaler method = Upscaler::Rtx)
{
    if (level < 1) return 0;
    if (method == Upscaler::Fsr) return c.fsrSr * pix * c.vsrP95 * c.card;
    if (method == Upscaler::Nis) return c.nisSr * pix * c.vsrP95 * c.card;
    if (method == Upscaler::IntelVsr) return c.ivsrSr * pix * c.vsrP95 * c.ivsrScale * (c.ivsrMeasured ? 1.0 : c.card);
    if (method == Upscaler::Xess) return c.xessSr * pix * c.vsrP95 * c.xessScale * (c.xessMeasured ? 1.0 : c.card);
    if (method == Upscaler::Anime) return c.animeSrMs;   // absolute (PickAnimeSr)
    const double* table = ar ? c.vsrAr : family == int(VsrStyle::HighBitrate) ? c.vsrUpHb : family == int(VsrStyle::Streaming) ? c.vsrUpSt : c.vsrUp;
    return table[std::min(level, 4) - 1] * pix * c.vsrP95 * c.vsrScale * c.card;
}
inline double DebandCost(const Costs& c, int strength, UINT w, UINT h)
{
    const double k = strength <= 0 ? 0.6 : strength == 3 ? 1.2 : strength >= 2 ? 1.8 : 1.0;   // 3: the anime preset (2 iterations, radius 24)
    return c.deband1080 * k * double(w) * double(h) / (1920.0 * 1080.0);
}
inline int FgKeyOf(FgMethod m, int quality)
{
    switch (m) {
    case FgMethod::Vfg: return quality <= 0 ? kKeyVfgLow : quality >= 2 ? kKeyVfgHigh : kKeyVfgMed;
    case FgMethod::Dlssg: return quality == kDlssgLiteQ ? kKeyDlssgLite : kKeyDlssg;
    case FgMethod::PushFlow: return kKeyPfFast + std::clamp(quality, 0, 2);
    case FgMethod::Fsr: return kKeyFsr;
    case FgMethod::AmdFrc: return kKeyFrc;
    case FgMethod::Nvof: return kKeyNvof;
    case FgMethod::Vpl: return kKeyVpl;
    case FgMethod::XeFg: return kKeyXefg;
    case FgMethod::HelixFg: return kKeyHelixFg;
    default: return kKeyVfgMed;
    }
}
// NVIDIA VFG: up to 16x (8x in the SDK multiplier mode, above in its timestep mode); a pushcore without
// PUSHCORE_FEATURE_VFG16 stops at 8x (the filter lowers VfgCeiling() when it loads one).
inline int& VfgCeiling() { static int v = 16; return v; }
// PushFlow: up to 16x with a pushcore that has PUSHCORE_FEATURE_PUSHFLOW16 (above 4x "flow once": one network run per
// pair at the half-way time, every frame rebuilt from its grids at its own time); an older core stops at 4x (the callers
// lower PushFlowCeiling() when they load one). kPushFlowOnceAbove: from where pushcore uses flow once (PushFPS patch
// pushflow16, EnhanceGraph).
inline int& PushFlowCeiling() { static int v = 16; return v; }
inline constexpr int kPushFlowOnceAbove = 4;
// the largest multiplier any method of the loaded core makes (the clamp on what goes to pushcore)
inline int CoreCeiling() { return std::max(VfgCeiling(), PushFlowCeiling()); }
// The no-output guard (the filter): source frames keep going into pushcore while none has come out for this long (and for
// this many submits) -> the filter shows the source frames itself, so a stuck engine never leaves a black picture
inline constexpr double kNoOutputMs = 1500.0;
inline constexpr int kNoOutputSubmits = 24;
inline bool CoreOutputStalled(double msSinceOutput, int submitsSinceOutput, bool running)
{
    return running && submitsSinceOutput >= kNoOutputSubmits && msSinceOutput >= kNoOutputMs;
}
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
inline int MaxMultiplier(FgMethod m) { return m == FgMethod::Vfg ? VfgCeiling() : m == FgMethod::Dlssg || m == FgMethod::HelixFg ? 6 : m == FgMethod::PushFlow ? PushFlowCeiling() : m == FgMethod::Vpl || m == FgMethod::XeFg ? 4 : 2; }
// The prior (before fgScale): p95 GPU ms per source frame of the frame generation group at multiplier m.
// pix = output pixels / 4K. VFG and DLSS-G barely depend on the size (2.2-2.8 ms per Medium frame from 1080p to 4K).
inline double FgPrior(const Costs& c, FgMethod method, int quality, int m, double pix)
{
    if (m < 2) return 0;
    const double sizeVfg = 0.75 + 0.25 * pix;
    switch (method) {
    case FgMethod::Vfg: {
        const double med = c.vfgMedium[std::clamp(m, 2, 16) - 2], high = c.vfgHigh[std::clamp(m, 2, 16) - 2];
        const double v = quality >= 2 ? high : quality <= 0 ? med * c.vfgLowShare : med;
        return v * sizeVfg * c.card;
    }
    case FgMethod::Dlssg: return (c.dlssgFlow * pix + c.dlssgPerFrame * (quality == kDlssgLiteQ ? c.dlssgLiteShare : 1.0) * (m - 1) * sizeVfg) * c.card;
    case FgMethod::PushFlow: {
        const int t = std::clamp(quality, 0, 2);
        // up to 4x a network run per frame; above, flow once: the first frame of the pair (pack + network + rebuild), then
        // a rebuild per further frame
        // (a speed test from before the rebuild was measured: the rebuild prior scaled by the measured card)
        const double rebuild = c.pfRebuild[t] * (c.pfBenched && !c.pfRebuildBenched ? c.card : 1.0);
        const double v = m <= kPushFlowOnceAbove ? c.pfFirst[t] + c.pfNext[t] * (m - 2) : c.pfFirst[t] + rebuild * (m - 2);
        return v * (0.6 + 0.4 * pix) * (c.pfBenched ? 1.0 : c.card);
    }
    case FgMethod::Fsr: return c.fsrFg * pix * c.card;
    case FgMethod::AmdFrc: return c.frc * pix * c.card;
    case FgMethod::Nvof: return c.nvofEngine * (c.nvofTuring ? 2.0 : 1.0) + c.fsrFg * c.nvofInterpShare * pix * c.card;
    case FgMethod::Vpl: return c.vplFi * (pix / 0.25) * (m - 1) * (c.vplMeasured ? 1.0 : c.card);
    case FgMethod::XeFg: return (c.xefgFlow * c.card + c.xefgPerFrame * (m - 1) * (c.xefgMeasured ? 1.0 : c.card)) * pix;
    case FgMethod::HelixFg: return c.fsrFg * pix * c.card * (1.0 + c.helixNextShare * (m - 2));
    default: return 0;
    }
}
inline double FgCost(const Costs& c, FgMethod method, int quality, int m, double pix)
{
    return FgPrior(c, method, quality, m, pix) * c.fgScale[FgKeyOf(method, quality)];
}
// The renderer's work per source frame interval for m shown frames of pixShow (/ 4K): its HDR to SDR tone map unless
// PushMPC tone-maps (then PushMPC's own pass once per source frame of pixSrc), and the desktop composition of a window.
inline double ShowCost(const Costs& c, const Display& d, bool hdrToSdr, bool coreTm, int m, double pixShow, double pixSrc)
{
    const int shown = std::max(1, m);
    double ms = d.fullscreen ? 0.0 : c.compose4k * pixShow * shown;
    if (hdrToSdr) ms += coreTm ? c.coreTm4k * pixSrc : c.rendererTm4k * pixShow * shown;
    return ms * c.card;
}
// HDR to SDR Auto: PushMPC's tone map when it costs less than the renderer's at m shown frames per source frame
inline bool CoreToneMapCheaper(const Costs& c, int m, double pixShow, double pixSrc)
{
    return c.coreTm4k * pixSrc < c.rendererTm4k * pixShow * std::max(1, m);
}
// One new frame on every refresh at a fixed refresh rate (kFixedRefreshSpareMs)
inline bool EveryRefresh(const Display& d, double outFps) { return !d.vrr && outFps > 0 && d.refreshHz / outFps < 1.5; }
inline std::vector<FgMethod> FgOrder(const Gpu& g);
// The measured card factor (T5b item 11): where no per-method measurement exists, the priors scale with the card. The
// name table (CardFactor) is a guess; PushFlow's speed test (pushcore_pushFlowBench, run once per card, cached in
// HKCU\Software\PushMPC\Learned) is a measurement of this GPU's shader + ML throughput at the real size. Its Balanced
// first-frame p95, normalised to 4K, against the RTX 5090's 5.68 ms, replaces the table once it exists.
inline constexpr double kPfBalanced5090 = 5.68;
inline bool ApplyMeasuredCard(Costs& c)
{
    if (!c.pfBenched || c.pfFirst[1] <= 0) return false;
    c.card = std::clamp(c.pfFirst[1] / kPfBalanced5090, 0.25, 80.0);
    c.cardMeasured = true;
    return true;
}
// The order Auto tries the frame generation methods in, by GPU family. The weak GPUs
// (IsWeakGpu) start with FSR 3.1 FG until PushFlow's speed test has measured the card (the cold start), then PushFlow
// first again: Decide takes it only where its measured cost reaches 2x, else FSR FG (decided by the benchmark, never by a
// fixed table).
inline std::vector<FgMethod> FgOrder(const Gpu& g, const Costs& c)
{
    // HelixSR frame generation (where pushcore offers it: kCapHelixFg) before FSR FG: the same FidelityFX interpolation, 2x-6x
    if (IsWeakGpu(g.family, g.name) && !c.pfBenched) return { FgMethod::Nvof, FgMethod::HelixFg, FgMethod::Fsr, FgMethod::Vpl, FgMethod::XeFg, FgMethod::PushFlow, FgMethod::AmdFrc };
    return FgOrder(g);
}
inline std::vector<FgMethod> FgOrderFamily(const Gpu& g);
// P639: DirectML VFG (AMD / Intel / other GPUs, Experimental). pushcore offers kCapVfg there only while its self-test is pending
// or passed (the RTX 20 community-port precedent; a failure turns it off for this adapter + driver), so the rung is gated on the
// capability alone and goes right before PushFlow (VFG ahead of PushFlow is the order measured on NVIDIA; its cost prior off
// NVIDIA is unmeasured, the live costs correct it)
inline std::vector<FgMethod> FgOrder(const Gpu& g)
{
    std::vector<FgMethod> o = FgOrderFamily(g);
    // P832: also RTX 20 / GTX (no native VFG): there it lands after DLSS-G, right before PushFlow
    if (!g.nativeVfg() && g.has(kCapVfg) && std::find(o.begin(), o.end(), FgMethod::Vfg) == o.end()) {
        const auto pf = std::find(o.begin(), o.end(), FgMethod::PushFlow);
        o.insert(pf, FgMethod::Vfg);
    }
    return o;
}
// DirectML VFG makes at most 8x (the engine's limit); native NVIDIA VFG (RTX 30+) up to VfgCeiling()
inline int MaxMultiplier(FgMethod m, const Gpu& g) { return m == FgMethod::Vfg && !g.nativeVfg() ? std::min(MaxMultiplier(m), 8) : MaxMultiplier(m); }
inline int LiveMax(FgMethod m, const Gpu& g, bool ivsr, int cap) { return std::min(cap >= 2 ? cap : CoreCeiling(), ivsr ? 0 : m == FgMethod::Vfg && g.nativeVfg() ? MaxMultiplier(m, g) : m == FgMethod::PushFlow ? std::min(4, MaxMultiplier(m, g)) : 0); }   // CAD-4c: the highest k part B may vary live (pushcore liveMultiplierOk: VFG native NVIDIA its ceiling, PushFlow 2..4; Intel VSR, VPL, XeFG, DLSS-G, FSR FG, DirectML VFG rebuild), within Auto's delivery cap
inline std::vector<FgMethod> FgOrderFamily(const Gpu& g)
{
    switch (g.family) {
    // NVOF FG (NVIDIA's optical-flow hardware + FSR 3.1 interpolation) before FSR FG where the card has NVOFA: on held-out
    // frames it measured 30.29 dB against FSR FG's 29.96 and PushFlow Fast's 28.82 (synthetic pan/zoom, 1080p 30 -> 60,
    // RTX 5090, T5b), and its flow costs no shader time; Decide takes it only where it fits (else FSR FG)
    case kRtx50: case kRtx40: case kRtx30: return { FgMethod::Vfg, FgMethod::Dlssg, FgMethod::PushFlow, FgMethod::Nvof, FgMethod::Fsr };
    case kRtx20: return { FgMethod::Dlssg, FgMethod::PushFlow, FgMethod::Nvof, FgMethod::Fsr };
    // HelixSR FG (community, 2x-6x, where pushcore offers it: kCapHelixFg) after the vendor and PushFlow candidates, before FSR FG
    // GTX 10 / 16, RX 5000 and older Radeons, other GPUs: XeSS FG (any Shader Model 6.4 GPU since XeSS 2.1, after its self-test
    // passed on this card) right after PushFlow, before the 2x-only methods; Decide takes the first that reaches 2x in budget
    case kGtx: return { FgMethod::Dlssg, FgMethod::PushFlow, FgMethod::XeFg, FgMethod::HelixFg, FgMethod::Nvof, FgMethod::Fsr };   // DLSS-G: GTX 16 with the port only (kCapDlssg)
    // Intel: VPL AI frame interpolation first where it passed its default-on gate (discrete Arc: quality margin over a blend like
    // PushFlow Fast's on the probe material, <= 20.8 ms per source frame), then XeSS FG (Intel's own frame generation on the
    // XMX engines, the graph's flow as its motion; after its self-test), PushFlow, VPL as a candidate; Decide takes the first
    // that reaches 2x within the budget (costs: the self-tests' measurements, then live)
    case kIntel: return g.vplGate ? std::vector<FgMethod>{ FgMethod::Vpl, FgMethod::XeFg, FgMethod::PushFlow, FgMethod::HelixFg, FgMethod::Fsr }
                                  : std::vector<FgMethod>{ FgMethod::XeFg, FgMethod::PushFlow, FgMethod::Vpl, FgMethod::HelixFg, FgMethod::Fsr };
    case kOtherGpu: return { FgMethod::PushFlow, FgMethod::XeFg, FgMethod::HelixFg, FgMethod::Fsr };
    case kRdna1: case kAmdOther: return { FgMethod::PushFlow, FgMethod::XeFg, FgMethod::HelixFg, FgMethod::Fsr, FgMethod::AmdFrc };
    default: return { FgMethod::PushFlow, FgMethod::HelixFg, FgMethod::Fsr, FgMethod::AmdFrc };   // Radeon RX 6000+
    }
}
// pushcore's numbering of the upscaler (PUSHCORE_SR_METHOD_* = Upscaler - 1; Auto never reaches pushcore: RTX)
inline uint32_t CoreSrMethod(Upscaler u) { return u == Upscaler::Auto ? 0u : uint32_t(int(u) - 1); }
// pushcore's frame generation method (PUSHCORE_FG_* = FgMethod - 1; Auto: VFG); FG off (multiplier < 2) is none (motion rule)
inline uint32_t CoreFg(FgMethod m, int multiplier) { return motion::activeFg(m == FgMethod::Auto ? PUSHCORE_FG_VFG : uint32_t(int(m) - 1), uint32_t(std::max(multiplier, 0))); }
inline Upscaler UpscalerOfCore(uint32_t m) { return m <= 4u ? Upscaler(int(m) + 1) : m == 6u ? Upscaler::Anime : Upscaler::Rtx; }   // 6 = PUSHCORE_SR_METHOD_PMML
// The Intel methods' self-test numbers, which pushcore_capabilities puts in reason[] of an AVAILABLE capability ("ms4k="
// Intel VSR / XeSS SR, "gate passed ... ms=" VPL FI): every route calls this after copying the reasons
inline void ReadMeasured(Gpu& g)
{
    auto num = [&](uint32_t cap, const wchar_t* key) {
        if (!g.has(cap)) return -1.0;
        const size_t p = g.reason[cap].find(key);
        return p == std::wstring::npos ? -1.0 : _wtof(g.reason[cap].c_str() + p + wcslen(key));
    };
    g.ivsrMs4k = num(kCapIvsr, L"ms4k=");
    g.xessMs4k = num(kCapXessSr, L"ms4k=");
    g.xefgMs4k = num(kCapXefg, L"ms4k=");
    g.vplMs1080 = num(kCapVplFi, L"ms=");
    g.vplGate = g.has(kCapVplFi) && g.reason[kCapVplFi].rfind(L"gate passed", 0) == 0;
}
inline uint32_t CapOf(FgMethod m) { return m == FgMethod::Vfg ? kCapVfg : m == FgMethod::Dlssg ? kCapDlssg : m == FgMethod::PushFlow ? kCapPushFlow : m == FgMethod::Fsr ? kCapFsrFg : m == FgMethod::Nvof ? kCapNvofFg : m == FgMethod::Vpl ? kCapVplFi : m == FgMethod::XeFg ? kCapXefg : m == FgMethod::HelixFg ? kCapHelixFg : kCapFrc; }
// base quality, upgrade, and the fallback when the base cannot reach 2x (VFG: Medium -> High, Low; PushFlow: Balanced ->
// Quality, Fast); the user's FG quality fixes it (PushFlow: Low/Medium/High = Fast/Balanced/Quality)
struct Tiers { int base, upgrade, fallback; };
// lite: the GPU has DLSS-G's FG Lite (PUSHCORE_CAP_DLSSG_LITE): Auto keeps standard DLSS-G and takes FG Lite when that
// reaches a higher multiplier (a weaker card); the fixed quality Low means FG Lite, Medium / High standard
inline Tiers TiersOf(FgMethod m, FgQuality q, bool lite = false)
{
    if (m == FgMethod::Dlssg && lite) {
        if (q == FgQuality::Auto) return { 0, -1, kDlssgLiteQ };
        return { int(q) <= 0 ? kDlssgLiteQ : 0, -1, -1 };
    }
    if (m != FgMethod::Vfg && m != FgMethod::PushFlow) return { 0, -1, -1 };
    if (q != FgQuality::Auto) return { int(q), -1, -1 };
    return { 1, 2, 0 };
}
// P657: pushcore runs DirectML VFG (VFG on a known non-NVIDIA family, as FgMethodLabel) at quality 1..2 only
// (pushmpc::dmlvfg::ClampQuality), so Auto plans, costs and applies that quality; NVIDIA and an unknown GPU unchanged
inline bool DmlVfg(FgMethod m, const Gpu& g) { return m == FgMethod::Vfg && g.family != kFamUnknown && !g.nativeVfg(); }   // P832: + RTX 20 / GTX
inline int RunQuality(FgMethod m, int q, const Gpu& g) { return DmlVfg(m, g) ? std::clamp(q, 1, 2) : q; }
inline Tiers TiersOf(FgMethod m, FgQuality q, const Gpu& g)
{
    Tiers t = TiersOf(m, q, g.has(kCapDlssgLite));
    if (DmlVfg(m, g)) {
        t.base = RunQuality(m, t.base, g);
        if (t.upgrade >= 0) t.upgrade = RunQuality(m, t.upgrade, g);
        if (t.fallback >= 0) t.fallback = RunQuality(m, t.fallback, g);
    }
    return t;
}
inline const wchar_t* QualityName(FgMethod m, int q)
{
    if (m == FgMethod::PushFlow) return q <= 0 ? L"Fast" : q >= 2 ? L"Quality" : L"Balanced";
    if (m == FgMethod::Vfg) return q <= 0 ? L"Low" : q >= 2 ? L"High" : L"Medium";
    if (m == FgMethod::Dlssg && q == kDlssgLiteQ) return L"FG Lite";
    return L"";
}

// Anime round 5: Auto's animation mode until the user's verdict on the split-screen pairs (V1-V4: "Camera only" answers
// set it to 1). 0 Full, 1 Camera only, 2 Off. One value for every drawn picture: no class is remembered per show.
inline constexpr int kAnimModeAuto = 0;
// Flash / impact protection (HoldTransients) is OFF in Auto (the user's decision, 2026-12-03: interpolation always runs;
// before, 2026-11-26 to 12-03, it was on for every video). HoldTransients = On restores that behaviour exactly: flashes,
// impact and inserted frames held whole on every video (live action: the still-shot test) and Animation Off's flash test
// (heldFrames 3). The scene-cut guard is separate; with Flash protection Off it interpolates a brightness step inside the
// same shot (P55, VfgShotChange.hlsl rule 8), with it On it cuts there as before.
// Pop-in protection (HoldUnexplained, P55, the user's decision 2026-12-03 "separate switch, keep on"): on animation,
// objects no motion explains (smears, objects that appear) are shown as drawn. Its own switch, ON in Auto; before P55
// it rode on Flash protection, so turning that off (b3770df) had removed it.
// Line-art protection is OFF in Auto (P27, 2026-12-03): its per-pixel test compares each generated frame with the nearest
// real frame warped by the camera only, so a character moving against the camera had its in-between outlines replaced
// by flat colour (the Animation On "wet paint" garble; the user's blind pair picked it off). LineArt = On still turns it on.
inline constexpr bool kHoldTransientsAuto = false, kHoldLiveTransientsAuto = true, kLineArtAuto = false;
inline constexpr bool kHoldUnexplainedAuto = true;
// item 4: the sign hold (typeset signs, burned-in lines and credits standing over a pan) on animation
inline constexpr bool kSignsAuto = true;
// P305 (the user's decision 12-05): Auto's anime upscaler beside the driver's Video Super Resolution (above DVD size)
// can cost a frame generation step (1080p drawn on a 4K 240 Hz screen: 10x -> 9x by the cost estimate). The presets
// decide: Prefer visuals (the default) keeps the anime upscaler at the lower step, Prefer smoothness keeps the higher step
// with the driver's Video Super Resolution. withAnime: Auto's choice with the anime upscaler; withVsr: the same input
// without it. A pinned upscaler never comes here (pinned values win).
// Film-grain removal (R10 part 1, settings plumbing): Prefer visuals and Prefer smoothness both leave it to the meter
// (Auto = pushcore 2: on while the meter has evidence); a pinned On / Off wins in both presets.
inline int GrainRemovalValue(const Settings& s, AutoPreset /*preset: both the same*/)
{
    return s.grainRemoval == kOff ? 0 : s.grainRemoval == kAuto ? 2 : 1;
}
inline Choice AnimeSrOrFgStep(AutoPreset preset, Choice withAnime, Choice withVsr)
{
    if (withVsr.multiplier <= withAnime.multiplier) return withAnime;   // no frame generation step lost
    const size_t cut = withAnime.animeSrNote.find(L"; before the driver's");
    const std::wstring cand = withAnime.animeSrNote.substr(0, cut);
    if (preset == AutoPreset::Smoothness) {
        withVsr.animeSrNote = std::format(L"candidate {}; it would lower frame generation to {}x: Prefer smoothness keeps {}x with the driver's Video Super Resolution",
                                          cand, withAnime.multiplier, withVsr.multiplier);
        return withVsr;
    }
    withAnime.animeSrNote += std::format(L"; frame generation {}x instead of {}x: Prefer visuals keeps the anime upscaler", withAnime.multiplier, withVsr.multiplier);
    return withAnime;
}
// the cut guard's hysteresis (P324): how far over the budget a running guard with optical flow may stay
constexpr double kGuardFlowHoldMs = 1.0;
inline Choice Decide(const Settings& s, const Source& src, const Display& d, const Costs& costsIn, const Gpu& g = Gpu{})
{
    Choice r;
    Costs c = costsIn;
    // RTX VSR on GTX 16 (unlock Gtx16Vsr): no tensor cores, the HMMA work runs on the FP16 units at a fraction of the
    // rate, so its prior is 4x the RTX card factor until the running graph has measured it (vsrScale learned)
    if (g.family == kGtx && !c.learnedVsr) c.vsrScale *= 4.0;
    c.nvofTuring = g.family == kGtx || g.family == kRtx20;
    // DLSS-G on RTX 20 runs NVIDIA's Ada kernels re-targeted to Turing by the community port (SM75 images, FP16 tensor
    // cores, no FP8): its prior is 1.5x the card-scaled one until the running graph has measured it (fgScale learned)
    // GTX 16 has no tensor cores (FP16 units instead): 4x, as for RTX VSR there
    for (int k : { int(kKeyDlssg), int(kKeyDlssgLite) }) {
        if (g.family == kRtx20 && !c.fgLearned[k]) c.fgScale[k] *= 1.5;
        if (g.family == kGtx && !c.fgLearned[k]) c.fgScale[k] *= 4.0;
    }
    // FSR upscaling on RX 7000 / RX 6000 is FSR 4.1 INT8 where the driver offers it (the shipped upscaler DLL carries the
    // INT8 provider): ~4.1 ms to 4K on an RX 7800 XT, about twice the FSR 3.1 prior with that card's factor; RX 9000 runs
    // the FP8 model on its matrix units. The running graph's measurement replaces it (vsrScale learned).
    // RX 6000 (RDNA 2): FSR Upscaling 4.1 came with AMD FSR SDK 2.4.0 / upscaler 4.1.2 (October 2026; SDK release notes:
    // "Added support for AMD FSR Upscaling 4.1 on AMD Radeon RX 6000 Series (RDNA 2 architecture) discrete GPUs") and
    // Adrenalin 26.10.1; with an older driver the same DLL runs FSR 3.1 there, and the measurement corrects the prior.
    if ((g.family == kRdna3 || g.family == kRdna2) && !c.learnedVsr) c.fsrSr *= 2.0;
    // HLX FSR 4 (HelixSR: AMD's FSR 4 network as compute shaders) is the FSR upscaler on RX 5000 / GTX where pushcore offers
    // it: ~4x FSR 3.1's prior until measured (HelixSR's BC-250 figures: 8 ms to 4K for the full network)
    if ((g.family == kRdna1 || g.family == kGtx) && g.has(kCapHlxFsr4) && !c.learnedVsr) c.fsrSr *= 4.0;
    const double fps = src.fps > 1 ? src.fps : 23.976;
    r.budgetMs = 1000.0 / fps * kBudgetShare;
    // --- animation: held drawings are re-timed by pushcore whenever frame generation runs (unless Off)
    if (s.animation == kOff) { r.animation = false; r.animNote = L"off (held drawings are not re-timed)"; }
    else if (s.animation != kAuto) { r.animation = true; r.animNote = L"on"; }
    else if (src.contentClass == 1 && src.contentCg) {
        r.animation = true; r.drawnCg = true;
        r.animNote = std::format(L"on, drawn animation measured in the picture ({:.0f} %), rendered 3D CG: held drawings re-timed, no sign hold, line art, anime deband or _DS upscaler", 100.0 * src.contentConf);
    }
    else if (src.contentClass == 1) { r.animation = true; r.animNote = std::format(L"on, hand-drawn animation measured in the picture ({:.0f} %)", 100.0 * src.contentConf); }
    else if (src.contentClass > 1) {
        static const wchar_t* kWhat[5] = { L"", L"", L"3D CG animation", L"live action", L"game footage" };
        r.animation = false; r.animNote = std::format(L"off, {} measured in the picture ({:.0f} %); held frames are still re-timed", kWhat[src.contentClass], 100.0 * src.contentConf);
    }
    // not decided yet: off (the safe side: line art, sign hold, the anime deband preset and upscaler stay off; held
    // frames are still re-timed by pushcore's own partial-hold gate). The whole-frame held share alone called 4K live
    // action "animation" on 62 % of its run time in the round-2 corpus, so it is no longer a decision input.
    else { r.animation = false; r.animNote = L"Auto, measuring (off until the picture is measured as drawn animation)"; }
    // what the drawn treatment includes (content_detect.h DrawnPolicy): the user's Animation On is hand-drawn's
    r.policy = !r.animation ? pushmpc::content::kPolicyNotDrawn : r.drawnCg ? pushmpc::content::kPolicyDrawnCg : pushmpc::content::kPolicyHandDrawn;
    // --- the animation mode (round 5): the setting, else the user's own choice for this show, else Auto's default
    {
        static const wchar_t* kModeName[3] = { L"Full", L"Camera only", L"Off" };
        if (s.animMode >= 0 && s.animMode <= 2) { r.animMode = s.animMode; r.animModeNote = std::wstring(kModeName[r.animMode]); }
        else if (src.showChoice >= 0 && src.showChoice <= 2) { r.animMode = src.showChoice; r.animModeNote = std::wstring(kModeName[r.animMode]) + L", this show's choice"; }
        else { r.animMode = kAnimModeAuto; r.animModeNote = std::wstring(kModeName[r.animMode]) + L" (Auto)"; }
        const bool trans = s.holdTransients == kOff ? false : s.holdTransients == kAuto ? kHoldTransientsAuto : true;
        const bool popin = s.holdUnexplained == kOff ? false : s.holdUnexplained == kAuto ? kHoldUnexplainedAuto : true;   // P55: on animation (the core also checks the drawn evidence per pair)
        const bool line = s.lineArt == kOff ? false : s.lineArt == kAuto ? (kLineArtAuto && r.animation && r.policy.lineArt) : true;
        const bool signs = kSignsAuto && r.animation && r.policy.signHold && s.lineArt != kOff;   // follows the line-art switch (no page control of its own)
        // the sign hold's text gate follows the measured class (content_detect.h SignGateFor), not the treatment asked for
        const bool strict = pushmpc::content::SignGateFor(src.contentClass, src.contentClass == 1 && src.contentCg) == pushmpc::content::SignGate::Strict;
        r.holdFlags = (trans ? 1u : 0u) | (line ? 2u : 0u) | (signs ? 4u : 0u) | (trans && (s.holdTransients != kAuto || kHoldLiveTransientsAuto) ? 8u : 0u) |
                      (signs && strict ? 32u : 0u) | (popin && r.animation ? 64u : 0u);
    }
    const bool lowBitrate = src.bppEq >= 0 && src.bppEq <= kLowBitrateBpp;
    const std::wstring rateNote = src.bppEq < 0 ? L"bitrate unknown" : std::format(L"{} bitrate ({:.2f} bits per pixel)", lowBitrate ? L"low" : L"high", src.bppEq);

    // the Intel self-tests' measurements are the priors (absolute: measured on this GPU)
    if (g.ivsrMs4k > 0 && !c.ivsrMeasured) { c.ivsrSr = g.ivsrMs4k; c.ivsrMeasured = true; }
    if (g.vplMs1080 > 0 && !c.vplMeasured) { c.vplFi = g.vplMs1080; c.vplMeasured = true; }
    if (g.xessMs4k > 0 && !c.xessMeasured) { c.xessSr = g.xessMs4k; c.xessMeasured = true; }
    if (g.xefgMs4k > 0 && !c.xefgMeasured) { c.xefgPerFrame = g.xefgMs4k; c.xefgMeasured = true; }
    // Intel's upscalers (Auto, no RTX VSR): XeSS SR (temporal AI on an Intel GPU's XMX engines) and Intel VSR (the driver's
    // video processor) are candidates against FSR / NIS by cost, in that order of expected quality: Auto takes the first
    // that costs no frame generation step against the shader upscaler and fits the budget (the same costs, measured where
    // known). XeSS SR also on the GPUs without a better upscaler (GTX, RX 5000 and older, other GPUs: DP4a), after its self-test.
    const bool xessFamily = g.family == kIntel || g.family == kGtx || g.family == kRdna1 || g.family == kAmdOther || g.family == kOtherGpu;
    const bool xessAuto = g.has(kCapXessSr) && xessFamily;
    if (s.upscaler == Upscaler::Auto && !g.has(kCapRtxVsr) && (xessAuto || g.has(kCapIvsr))) {
        // no driver Video Super Resolution here (XeSS SR is a shader upscaler): Auto's anime upscaler comes first on
        // drawn animation, as on every GPU without one (content_detect.h AutoAnimeSrBesideVsr, every player)
        // P302 (the user's decision 12-05): with Intel VSR too above DVD size (AutoAnimeSrBesideVsr(true, src.h))
        const bool animeFirst = !g.has(kCapIvsr) || pushmpc::content::AutoAnimeSrBesideVsr(true, src.h);
        if (animeFirst && g.has(kCapAnimeSr)) {
            Gpu ga = g; ga.available &= ~((1u << kCapXessSr) | (1u << kCapIvsr));   // no recursion back into this branch
            Choice ca = Decide(s, src, d, c, ga);
            if (ca.srMethod == Upscaler::Anime) {
                if (!g.has(kCapIvsr)) return ca;
                ca.animeSrNote += std::format(L"; before the driver's Video Super Resolution: drawn, above DVD size ({} lines)", src.h);
                Gpu gv = g; gv.available &= ~(1u << kCapAnimeSr);   // the same input with Intel VSR (P305: the presets decide)
                return AnimeSrOrFgStep(s.preset, std::move(ca), Decide(s, src, d, costsIn, gv));
            }
        }
        Settings sf = s; sf.upscaler = g.has(kCapFsrSr) ? Upscaler::Fsr : Upscaler::Nis;
        Choice cf = Decide(sf, src, d, c, g);
        std::wstring why;
        for (const Upscaler u : { Upscaler::Xess, Upscaler::IntelVsr }) {
            if (u == Upscaler::Xess ? !xessAuto : !g.has(kCapIvsr)) continue;
            const wchar_t* name = u == Upscaler::Xess ? L"XeSS SR" : L"Intel VSR";
            Settings si = s; si.upscaler = u;
            Choice ci = Decide(si, src, d, c, g);
            if (!ci.sr) return cf;   // nothing to upscale: the same either way
            if (ci.multiplier >= cf.multiplier && (ci.predictedMs <= ci.budgetMs || ci.predictedMs <= cf.predictedMs)) {
                ci.sharperNote += std::format(L" ({}: no frame generation step lost){}", name, why);
                return ci;
            }
            why += std::format(L" ({} would cost frame generation: {}x instead of {}x, or {:.1f} of {:.1f} ms)", name, ci.multiplier, cf.multiplier, ci.predictedMs, ci.budgetMs);
        }
        cf.sharperNote += why;
        return cf;
    }
    // --- the upscaler: RTX VSR on NVIDIA RTX, else FSR, else NIS (the user's choice when this GPU can run it)
    Upscaler method = g.has(kCapRtxVsr) ? Upscaler::Rtx : g.has(kCapFsrSr) ? Upscaler::Fsr : Upscaler::Nis;
    std::wstring methodNote;
    if (s.upscaler == Upscaler::Rtx && !g.has(kCapRtxVsr)) methodNote = L" (RTX VSR: " + g.reason[kCapRtxVsr] + L")";
    else if (s.upscaler == Upscaler::Fsr && !g.has(kCapFsrSr)) methodNote = L" (FSR: " + g.reason[kCapFsrSr] + L")";
    else if (s.upscaler == Upscaler::IntelVsr && !g.has(kCapIvsr)) methodNote = L" (Intel VSR: " + g.reason[kCapIvsr] + L")";
    else if (s.upscaler == Upscaler::Xess && !g.has(kCapXessSr)) methodNote = L" (XeSS SR: " + g.reason[kCapXessSr] + L")";
    else if (s.upscaler == Upscaler::Anime && !g.has(kCapAnimeSr)) methodNote = L" (anime upscaler: " + g.reason[kCapAnimeSr] + L")";
    else if (s.upscaler != Upscaler::Auto) method = s.upscaler;
    r.srMethod = method;
    bool rtxSr = method == Upscaler::Rtx;

    // --- output size: VSR to the target, or the source size (a source at or above the target: artifact reduction)
    UINT tw, th; TargetExtent(s.target, d, tw, th);
    const double scale = std::min(double(tw) / src.w, double(th) / src.h);
    const bool fillsScreen = s.target == UpscaleTarget::Screen && d.height < 1440 && std::min(double(d.width) / src.w, double(d.height) / src.h) <= 1.05;
    const bool atOutput = scale <= 1.05 || (fillsScreen && s.sharper == kAuto);
    UINT upW = src.w, upH = src.h;
    if (!atOutput) { upW = Even(src.w * scale); upH = Even(src.h * scale); }

    // --- anime upscalers (PushMpcAnimeSr.h): animation only, and only when the picture is enlarged (they are 2x / 4x
    // models, no artifact reduction at the output size). Asked for (Upscaler Anime): the setting's model or Auto's; Auto:
    // the best fitting one where the driver's Video Super Resolution (RTX VSR, ZLUDA VSR, Intel VSR) is not available, and
    // before it once the verdict sets kAnimeSrBeforeDriverVsr (content_detect.h, every player); HDR by AutoAnimeSrTakesTransfer
    // (pushcore feeds the model its SDR-like proxy: allowed)
    r.animeModel = -1;
    c.animeSrMs = 0;
    // Upscaler Anime is a pin (pinned values win): it runs from the first frame on any content the GPU can enlarge,
    // without waiting for the drawn-animation verdict; Auto's own choice still waits for it
    const bool asked = s.upscaler == Upscaler::Anime;
    if (g.has(kCapAnimeSr) && (asked || (r.animation && r.policy.animeUpscaler)) && !atOutput && src.h <= 1080) {
        const bool driverVsr = g.has(kCapRtxVsr) || g.has(kCapIvsr);   // the driver VSRs this Auto runs (RTX VSR, Intel VSR)
        const bool autoWants = s.upscaler == Upscaler::Auto && c.ladderUpCap < 1 && pushmpc::content::AutoAnimeSrBesideVsr(driverVsr, src.h) &&
                               pushmpc::content::AutoAnimeSrTakesTransfer(pushmpc::content::AnimeSrFeed::PushcoreProxy, src.hdr ? 16 : 1);
        // the _DS (denoise + sharpen) variants only where the policy allows them (hand-drawn): on rendered CG they are
        // further from the master than the default scaler (measured), so the plain model even at a low bitrate
        // pinned with no model inside the share (pinned values win): the lightest one, over the budget (the note says so)
        const AnimeSrPick pick = PickAnimeSrOrLightest(src.w, src.h, upW, upH, src.fps, lowBitrate && r.policy.animeUpscalerDs, c.card, c.animeSrLearned,
                                                       asked ? AnimeSrModelIndex(s.animeModel) : -1, asked);
        r.animeSrNote = asked ? L"pinned: " + pick.note : pick.note;
        if (!asked) r.animeSrSkipLearned = AnimeSrSkippedByLearned(pick, src.w, src.h, upW, upH, src.fps, lowBitrate && r.policy.animeUpscalerDs, c.card, c.animeSrLearned);
        if ((asked || autoWants) && pick.model >= 0) {
            method = Upscaler::Anime; r.animeModel = pick.model; c.animeSrMs = pick.ms;
            if (!asked && driverVsr) r.animeSrNote += std::format(L"; before the driver's Video Super Resolution: drawn, above DVD size ({} lines)", src.h);
        }
        else if (!asked && s.upscaler != Upscaler::Auto && pick.model >= 0)   // P324: the pin is the reason, not the size
            r.animeSrNote = L"candidate " + pick.note + L"; Upscaler pinned to " + (s.upscaler == Upscaler::Rtx ? std::wstring(L"RTX VSR") : std::wstring(UpscalerStr(s.upscaler)));
        else if (!asked && !autoWants && pick.model >= 0) r.animeSrNote = L"candidate " + pick.note + std::format(L"; the driver's Video Super Resolution stays first at DVD size and below ({} lines)", src.h);
        else if (!asked && autoWants && driverVsr) r.animeSrNote = L"none fits beside the rest (" + pick.note + L"); the driver's Video Super Resolution instead";
    } else if (asked) {
        r.animeSrNote = !g.has(kCapAnimeSr) ? L"pinned, not available" : src.h > 1080 ? L"pinned, not used: the source is above 1080 lines" : L"pinned, not used: the picture is not enlarged";
    }
    if (method == Upscaler::Anime && r.animeModel < 0) method = g.has(kCapRtxVsr) ? Upscaler::Rtx : g.has(kCapFsrSr) ? Upscaler::Fsr : Upscaler::Nis;
    r.srMethod = method;
    rtxSr = method == Upscaler::Rtx;

    // --- SDR to HDR (display mode first: it is part of the base cost)
    if (s.sdrToHdr == kOff) { r.hdr = false; r.hdrNote = L"off"; }
    else if (src.hdr) { r.hdr = false; r.hdrNote = L"off, the video is already HDR"; }
    else if (!d.hdr) { r.hdr = false; r.hdrNote = L"off, Windows HDR is off"; }
    else {
        r.hdr = true;
        // the method: PushMPC's curve on every GPU (the default); RTX Video HDR only when asked for and available
        r.hdrItm = !(s.hdrMethod == HdrMethod::Rtx && g.has(kCapRtxHdr));
        // the boost: Auto by the source (High for a clean source, Low at a low bitrate (kLowBitrateBpp))
        std::wstring why;
        if (s.hdrBoost != HdrBoost::Auto) r.hdrBoost = s.hdrBoost;
        else if (src.bppEq >= 0 && src.bppEq <= kLowBitrateBpp) { r.hdrBoost = HdrBoost::Low; why = std::format(L", low bitrate ({:.2f} bits per pixel)", src.bppEq); }
        else if (src.tenBit || src.bppEq > kDebandBpp8Bit) { r.hdrBoost = HdrBoost::High; why = src.tenBit ? L", 10-bit source" : std::format(L", high bitrate ({:.2f} bits per pixel)", src.bppEq); }
        else { r.hdrBoost = HdrBoost::Medium; why = src.bppEq < 0 ? L", bitrate unknown" : std::format(L", {:.2f} bits per pixel", src.bppEq); }
        r.rtxHdrPeak = r.hdrBoost == HdrBoost::Low ? 500 : r.hdrBoost == HdrBoost::Medium ? 700 : 1000;
        const std::wstring boost = r.hdrBoost == HdrBoost::Off ? L"boost off (SDR at 203 cd/m2)" : std::wstring(L"boost ") + HdrBoostStr(r.hdrBoost) + (s.hdrBoost == HdrBoost::Auto ? why : L"");
        std::wstring method = r.hdrItm ? L"PushMPC's curve" : std::format(L"RTX Video HDR, peak {} cd/m2", r.rtxHdrPeak);
        if (r.hdrItm && s.hdrMethod == HdrMethod::Rtx) method += L"; RTX Video HDR: " + g.reason[kCapRtxHdr];
        if (!r.hdrItm && r.hdrBoost == HdrBoost::Off) method = L"PushMPC's curve (boost off)";
        if (r.hdrBoost == HdrBoost::Off) r.hdrItm = true;   // Off: the direct mapping, the same on every GPU
        r.hdrLimit = s.hdrLimit && r.hdrBoost != HdrBoost::Off;
        r.hdrNote = std::wstring(s.sdrToHdr == kAuto ? L"on, Windows HDR is on" : L"on") + L" (" + method + L", " + boost
                  + (r.hdrBoost == HdrBoost::Off ? L"" : r.hdrLimit ? L", bright scenes limited" : L", no bright-scene limit") + L")";
    }

    // --- sharpening: fixed level, Off, or Auto (starts at level 1; artifact reduction only on a low bitrate, RTX only)
    bool srOn = false; int level = 0;
    if (s.sharper == kOff) { srOn = false; }
    else if (s.sharper != kAuto) { srOn = !(atOutput && !rtxSr); level = srOn ? s.sharper : 0; }
    else if (!atOutput) { srOn = true; level = 1; }
    else { srOn = false; } // decided after frame generation
    if (!rtxSr && srOn) level = 1;   // FSR / NIS have no levels
    // the Auto preset: Prefer visuals gives RTX VSR its top level BEFORE frame generation is planned; Prefer smoothness
    // gives it what frame generation leaves (the ladder below). VSR costs little next to frame generation (cost table,
    // 1080p to 4K: level 4 about 2.4 ms standard / 4.4 ms high bitrate; VFG High 4x about 26 ms)
    const bool vsrFirst = s.preset == AutoPreset::Visuals &&s.sharper == kAuto && rtxSr && srOn && !atOutput;
    if (vsrFirst) level = 4;
    const double pixOut = Pix(atOutput ? src.w : (s.sharper == kOff ? src.w : upW), atOutput ? src.h : (s.sharper == kOff ? src.h : upH));
    const double pixFg = s.sharper == kOff || atOutput ? Pix(src.w, src.h) : Pix(upW, upH);
    const bool upscaled = srOn && !atOutput;   // W4f: NR's work size below (NR runs on the SR output)

    // --- HDR to SDR (an HDR source with Windows HDR off): who tone-maps, and the renderer's work per shown frame
    const bool hdrToSdr = src.hdr && !d.hdr;
    const double pixSrc = Pix(src.w, src.h);
    auto coreTmAt = [&](int m) {
        return hdrToSdr && (s.hdrToSdr == HdrToSdr::PushMpc || (s.hdrToSdr == HdrToSdr::Auto && CoreToneMapCheaper(c, m, pixFg, pixSrc)));
    };
    auto show = [&](int m) { return ShowCost(c, d, hdrToSdr, coreTmAt(m), m, pixFg, pixSrc); };

    // --- VSR style: the user's, or Auto by the bitrate (streaming needs RTX 30+; both VFX families need their files)
    int family = int(VsrStyle::Standard);
    std::wstring styleNote;
    if (rtxSr && !atOutput) {
        VsrStyle st = s.vsrStyle;
        if (st == VsrStyle::Auto) {
            // the high bitrate style wherever its files are there, at every bitrate; never the streaming style. MEASURED
            // (RTX 5090, 2026-12-02, real excerpts against their originals, in motion): the standard style at level 4
            // flickers on still areas (held anime 0.81 RMS codes from frame to frame against 0.09 for a plain resize; high
            // bitrate level 4: 0.23) and the streaming style rings (halos ~3.7x a plain resize's); high bitrate was closer
            // to the original than the standard style on 37 of 45 inputs, the compressed web-stream ones included
            if (g.has(kCapVsrFamilies)) { st = VsrStyle::HighBitrate; styleNote = L", high bitrate style"; }
            else st = VsrStyle::Standard;
        } else if (st != VsrStyle::Standard && !g.has(kCapVsrFamilies)) {
            styleNote = L", standard style (" + g.reason[kCapVsrFamilies] + L")"; st = VsrStyle::Standard;
        } else if (st != VsrStyle::Standard) styleNote = std::format(L", {} style", VsrStyleLabel(st));
        family = int(st);
    }
    r.srFamily = family;

    // --- deband (PushMPC's pass on the source; 8-bit SDR only)
    const bool debandEligible = !src.hdr && !src.tenBit;
    const bool debandRate = src.bppEq >= 0 && (lowBitrate || src.bppEq <= kDebandBpp8Bit);
    bool deband = false;
    if (s.deband == kOff) r.debandNote = L"off";
    else if (!debandEligible) r.debandNote = src.hdr ? L"off, HDR source (banding is rare there)" : L"off, 10-bit source (banding is rare there)";
    else if (s.deband != kAuto) { deband = true; r.debandNote = L"on"; }
    else if (r.animation && kDebandAnimationAuto && r.policy.animeDeband) {
        // anime round 5: flat cel fills band in any 8-bit encode, so animation gets the pass whatever the bitrate, with
        // the anime preset (wider radius, less grain; grain seeded per drawing in pushcore); Blu-ray class keeps Low
        deband = true;
        r.debandNote = src.bppEq >= kDebandAnimeLowBpp ? std::format(L"on, animation (flat fills band), Low at {:.2f} bits per pixel", src.bppEq) : L"on, animation (flat fills band): anime preset";
    }
    else if (debandRate) { deband = true; r.debandNote = std::format(L"on, 8-bit source at {:.2f} bits per pixel", src.bppEq); }
    else r.debandNote = L"off, " + rateNote;
    r.debandStrength = int(s.debandStrength);
    if (deband && s.deband == kAuto && r.animation && kDebandAnimationAuto && r.policy.animeDeband) r.debandStrength = src.bppEq >= kDebandAnimeLowBpp ? 0 : 3;
    double debandMs = deband ? DebandCost(c, r.debandStrength, src.w, src.h) : 0.0;

    // NR cost by family until measured (heavy on RTX 30 and on the RX 7000 worker)
    // (W4c: a learned cost replaces it below, NrPlanMs, at the plan's NR work size and temporal flag)
    auto nrPriorOf = [&](double nrMs) { return g.family == kRtx50 ? nrMs : g.family == kRtx40 ? nrMs * 1.5 : g.family == kRtx30 ? nrMs * 4
                                                   : g.family == kRdna4 ? 6.0 * 1.2 : g.family == kRdna3 ? 30.0 : nrMs * 4; };
    double nrPrior = nrPriorOf(c.nrMs);
    double holdMs = 0;        // the sign hold while it is on (per source frame; below)
    double linePerGenMs = 0;  // line-art protection while it is on: it composes on every generated frame (below)
    auto lineMs = [&](int mm) { return linePerGenMs * std::max(0, mm - 1); };
    // the armed held-frame route's measured work (only with frame generation: the route runs only there): its own term in
    // every plan with frame generation (round 10, the user's "Count the cost": the highest multiplier that fits once drawn
    // animation is re-timed; RouteWatch says when it is counted). Never in fgScale / base4k / the learned costs.
    const double routeMs = RouteMeanMs(src.route);
    auto routeNote = [&]() { return routeMs > 0 ? std::format(L", {:.1f} ms of it the held-frame route", routeMs) : std::wstring(); };
    auto baseCost = [&](bool nr) {
        return c.base4k * pixFg * c.card + debandMs + holdMs + (nr ? nrPrior : 0) + (r.hdr ? (r.hdrItm ? c.itm4k : c.hdr4k * c.card) * pixFg : 0);
    };
    auto vsr = [&](int l) { return srOn ? VsrCost(c, l, atOutput, pixOut, family, method) : 0.0; };

    // --- frame generation: method, multiplier (base quality), then the quality upgrade
    struct Pick { FgMethod m = FgMethod::Vfg; int mult = 1; int q = 1; std::wstring stop; };
    // P597 (B): the FG cost the tier / multiplier choice counts (rung 2's per-pair cost for the running tier, Rung2Carries)
    auto fgChoiceCost = [&](FgMethod m, int q, int mm) { return FgCost(c, m, Rung2Carries(c, m, q, mm) ? q - 1 : q, mm, pixFg); };
    // NRS6: NR is in the base these fit tests see (planFg's withNr; the deband / sign-hold checks plan without NR); the margin
    // for FG beside NR (kNrFgMargin4kMs), waived for the running tier
    bool nrInBase = false;
    // NRS7: the NR size rung's steps (filled with the NR plan below; empty = NR's size does not move) and the one planFg took.
    // A step above the running size is costed with no FG tier hold and no margin waiver (the running graph's learned costs were
    // measured at the smaller size)
    struct NrStep { int size; double ms; bool above; };
    std::vector<NrStep> nrSteps;
    size_t nrStep = 0;
    bool nrAboveRunning = false;
    auto nrFgMargin = [&](FgMethod m, int q, int mm) { return nrInBase && mm >= 2 && (nrAboveRunning || !IsRunningTier(c, m, q, mm)) ? kNrFgMargin4kMs * pixFg : 0.0; };
    auto tierHoldFor = [&](FgMethod m, int q, int mm) { return nrAboveRunning ? 0.0 : TierHoldMs(c, m, q, mm); };
    auto costAt = [&](FgMethod m, int q, int mm, double base) { return base + vsr(level) + fgChoiceCost(m, q, mm) + c.guardScore * c.card + show(mm) + lineMs(mm) + routeMs; };   // the plan at mm (pickFor, fitsAt)
    const int liveCap = d.battery && s.onBattery == BatteryMode::Light ? 2 : s.autoCap;   // CAD-4e: Auto's caps as ONE value (delivery cap, battery Light 2x) for part B's live max: pass 0 and the outcome gate
    auto pickFor = [&](FgMethod m, int q, double base, std::wstring& stop) {
        // "Highest that fits": among the multipliers that fit the display and the budget, the one with the shortest
        // longest on-screen hold (fixed refresh: round(k) refreshes for an even cadence, ceil(k) for an uneven one; with
        // VRR 1 / fps, so the largest). A tie (within 0.05 ms) goes to the cadence-even one, then to the larger. So an
        // even multiplier wins whenever it is as smooth (5x over 6x-8x at 240 Hz), but Auto never drops to a much lower
        // multiplier just for evenness (High at 240 Hz: 4x, uneven, holds 12.5 ms; 2x, even, would hold 20.8 ms).
        int best = 1, lastFit = 1, skipped = 0;
        double bestHold = HoldMs(d, fps);
        bool bestEven = true;
        std::wstring brk;
        const int maxM = s.autoCap >= 2 ? std::min(MaxMultiplier(m, g), s.autoCap) : MaxMultiplier(m, g);
        int pass = src.nCad ? 0 : 1;   // CAD-3b6: pass 0 keeps only a whole count for every seen cadence (part B); none kept but some skipped: pass 1 = part A (today's loop)
        for (;; ++pass, best = lastFit = 1, bestHold = HoldMs(d, fps), bestEven = true, brk.clear()) {
        for (int mm = 2; mm <= maxM; ++mm) {
            const double out = fps * mm;
            if (out > d.refreshHz * kRefreshSlack) { brk = std::format(L"refresh {:.2f} Hz ({}x would be {:.1f} fps)", d.refreshHz, mm, out); break; }
            // the plan at mm: frame generation, the cut guard's test (always with frame generation), the renderer's work
            // for mm shown frames; one new frame per refresh on a fixed refresh needs kFixedRefreshSpareMs more
            const double cost = costAt(m, q, mm, base);
            const double spare = EveryRefresh(d, out) ? kFixedRefreshSpareMs : 0.0;
            const double tierHold = tierHoldFor(m, q, mm);   // P583: the running tier keeps its multiplier within kTierHoldMs
            if (cost > r.budgetMs + tierHold) { brk = std::format(L"GPU budget ({} {}x would take {:.1f} of {:.1f} ms{})", FgMethodLabel(m, g), mm, cost, r.budgetMs, routeNote()); break; }
            if (cost + spare > r.budgetMs + tierHold) {
                brk = std::format(L"GPU budget ({} {}x would take {:.1f} of {:.1f} ms{}; a new frame on every refresh of a fixed {:.2f} Hz needs {:.0f} ms spare)",
                                  FgMethodLabel(m, g), mm, cost, r.budgetMs, routeNote(), d.refreshHz, spare);
                break;
            }
            if (const double margin = nrFgMargin(m, q, mm); margin > 0 && cost + spare + margin > r.budgetMs + tierHold) {
                brk = std::format(L"GPU budget ({} {}x would take {:.1f} of {:.1f} ms{}; frame generation beside NR needs {:.1f} ms spare)",
                                  FgMethodLabel(m, g), mm, cost, r.budgetMs, routeNote(), margin);
                break;
            }
            if (!pass && !BuiltMult(out, src.cad, src.nCad, LiveMax(m, g, r.sr && r.srMethod == Upscaler::IntelVsr, liveCap)) && ++skipped) continue;
            lastFit = mm;
            const double h = HoldMs(d, out);
            const bool even = d.vrr || CadenceEven(d.refreshHz, out);
            const bool better = h < bestHold - 0.05 || (std::fabs(h - bestHold) <= 0.05 && (even && !bestEven || even == bestEven));
            if (best == 1 || better) { best = mm; bestHold = h; bestEven = even; }
        }
        if (pass || best >= 2 || !skipped) break; }
        if (brk.empty()) brk = maxM < MaxMultiplier(m, g) ? std::format(L"{}x: frames came late at {}x during this file (delivery measured)", maxM, maxM + 1)
                                                        : std::format(L"{}x, the most {} makes", maxM, FgMethodLabel(m, g));
        if (best >= 2 && !bestEven) brk = std::format(L"{}x is uneven at {:.2f} Hz but holds shortest ({:.1f} ms); next: {}", best, d.refreshHz, bestHold, brk);
        else if (lastFit > best) brk = std::format(L"cadence at {:.2f} Hz ({}x would not show frames shorter); next: {}", d.refreshHz, lastFit, brk);
        stop = pass && src.nCad ? L"part A, no whole count for every seen cadence; " + brk : brk;
        return best;
    };
    // Prefer visuals' VFG quality (set below): 0 High; 1 Medium (no RTX VSR level lets VFG High reach 2x); 2 Low (no level
    // lets VFG Medium reach 2x either)
    int visTier = 0;
    // the fit test pickFor uses, for one (method, quality, multiplier): the plan within the budget, plus the fixed-refresh spare
    auto fitsAt = [&](FgMethod m, int q, int mm, double base) { return costAt(m, q, mm, base) + (EveryRefresh(d, fps * mm) ? kFixedRefreshSpareMs : 0.0) + nrFgMargin(m, q, mm) <= r.budgetMs + tierHoldFor(m, q, mm); };   // P583 tier hold; NRS6 margin
    // only: try just this method (P837: the RX 9000 FSR 4 FG check below); FgMethod::Auto = the family order
    auto chooseFgIn = [&](double base, FgMethod only) {
        Pick p;
        if (s.smoother == kOff) { p.mult = 1; p.stop = L"off"; return p; }
        std::vector<FgMethod> order = only != FgMethod::Auto ? std::vector<FgMethod>{ only } : FgOrder(g, c);
        std::wstring notes;
        // animation: DLSS-G after PushFlow. On a big jump between two drawings (a fast pan on twos, RTX 5090, 2026-11-26)
        // DLSS-G with FidelityFX flow doubled and smeared the line art, while VFG and PushFlow kept the lines whole; VFG
        // stays first (as clean as PushFlow there, and up to the engine's full multiplier for the re-timed spans)
        if (r.animation) {
            const auto dl = std::find(order.begin(), order.end(), FgMethod::Dlssg), pf = std::find(order.begin(), order.end(), FgMethod::PushFlow);
            if (dl != order.end() && pf != order.end() && dl < pf) { order.erase(dl); order.insert(std::find(order.begin(), order.end(), FgMethod::PushFlow) + 1, FgMethod::Dlssg); }
        }
        if (IsWeakGpu(g.family, g.name) && !c.pfBenched && s.fgMethod == FgMethod::Auto) notes = L"cold start: FSR FG first until PushFlow's speed test has measured this GPU; ";
        if (s.fgMethod != FgMethod::Auto) {
            if (g.has(CapOf(s.fgMethod))) order.insert(order.begin(), s.fgMethod);
            else notes = std::format(L"{} not available ({}); ", FgMethodLabel(s.fgMethod, g), g.reason[CapOf(s.fgMethod)]);
        }
        for (size_t i = 0; i < order.size(); ++i) {
            const FgMethod m = order[i];
            if (i > 0 && m == order[0] && s.fgMethod != FgMethod::Auto) continue;
            if (!g.has(CapOf(m))) { notes += std::format(L"{} not available ({}); ", FgMethodLabel(m, g), g.reason[CapOf(m)]); continue; }
            const Tiers t = TiersOf(m, s.fgQuality, g);
            std::wstring stop;
            int q = t.base;
            int mult = s.smoother != kAuto ? std::min(s.smoother, MaxMultiplier(m, g)) : pickFor(m, q, base, stop);
            // Prefer visuals: the method's top quality at the highest multiplier that fits. VFG runs at High (the user,
            // 2026-12-02: "Prefer Visuals goes for VFG at high"); where High cannot reach 2x here, Decide lowers RTX VSR's
            // level below until it does. Other methods (PushFlow Quality): the top quality where it reaches 2x, else their
            // base quality
            bool vfgVisuals = false;
            if (s.preset == AutoPreset::Visuals && m == FgMethod::Vfg && s.fgQuality == FgQuality::Auto) {
                // a card too weak for VFG High at 2x at any RTX VSR level: VFG Medium, else VFG Low (Decide sets the tier)
                vfgVisuals = true; q = visTier == 2 ? t.fallback : visTier == 1 ? t.base : t.upgrade;
                if (s.smoother == kAuto) { stop.clear(); mult = pickFor(m, q, base, stop); }
                // a pinned multiplier stays ("pinned values win"); the quality is Auto's: the highest that fits there, else Low
                else if (s.smoother != kOff && visTier == 0) {
                    q = t.fallback;
                    for (const int cand : {t.upgrade, t.base}) if (cand >= 0 && fitsAt(m, cand, mult, base)) { q = cand; break; }
                }
            } else if (s.smoother == kAuto && s.preset == AutoPreset::Visuals && t.upgrade >= 0) {
                std::wstring s2; const int m2 = pickFor(m, t.upgrade, base, s2);
                if (m2 >= 2) { mult = m2; q = t.upgrade; stop = s2; }
            }
            // Prefer smoothness: the lowest quality (VFG Low, PushFlow Fast) where it reaches a higher multiplier
            if (s.smoother == kAuto && s.preset == AutoPreset::Smoothness &&t.fallback >= 0 && t.fallback != kDlssgLiteQ && mult >= 2) {
                std::wstring s2; const int m2 = pickFor(m, t.fallback, base, s2);
                if (m2 > mult) { mult = m2; q = t.fallback; stop = s2; }
            }
            // Prefer smoothness with a pinned multiplier: the base quality where it fits there, else the lowest (the multiplier stays)
            if (s.smoother >= 2 && s.preset == AutoPreset::Smoothness && s.fgQuality == FgQuality::Auto && t.fallback >= 0 && t.fallback != kDlssgLiteQ && !fitsAt(m, q, mult, base)) q = t.fallback;
            if (vfgVisuals) {}   // Prefer visuals' VFG tiers are decided above
            else if (s.smoother == kAuto && mult < 2 && t.fallback >= 0) { std::wstring s2; const int m2 = pickFor(m, t.fallback, base, s2); if (m2 >= 2) { mult = m2; q = t.fallback; stop = s2; } }
            // DLSS-G FG Lite: taken when it reaches a higher multiplier than standard DLSS-G (a card where standard does not fit)
            else if (s.smoother == kAuto && m == FgMethod::Dlssg && t.fallback == kDlssgLiteQ) {
                std::wstring s2; const int m2 = pickFor(m, kDlssgLiteQ, base, s2);
                if (m2 > mult) { mult = m2; q = kDlssgLiteQ; stop = s2; }
            }
            if (mult >= 2) {
                p.m = m; p.mult = mult; p.q = q; p.stop = stop.empty() ? L"fixed" : stop;
                if (!notes.empty()) p.stop = notes + p.stop;
                return p;
            }
            notes += std::format(L"{} cannot reach 2x ({}); ", FgMethodLabel(m, g), stop);
            if (s.fgMethod != FgMethod::Auto && m == s.fgMethod) break;   // a forced method: no other
        }
        p.mult = 1; p.stop = notes.empty() ? L"no frame generation method on this GPU" : notes;
        return p;
    };
    // P837 (item 4, pick b): on an RX 9000 with FSR 4 FG, Auto (method and multiplier Auto) takes FSR 4 FG at 2x whenever it
    // reaches 2x within the budget, unless a method earlier in the order reaches a HIGHER multiplier (PushFlow 3x+ at 240 Hz
    // stays). The order itself is unchanged (DirectML VFG keeps its rung); a pinned multiplier or method never comes here.
    // P841 (orchestrator): a VFG pick (DirectML VFG / VFG-EMA) is exempt and stays: the frontier audit ranked FSR 4 FG above
    // PushFlow / HelixFG, not above our VFG model; between FSR 4 FG and VFG the fidelity re-measure decides later
    auto chooseFg = [&](double base) {
        Pick p = chooseFgIn(base, FgMethod::Auto);
        if (g.family != kRdna4 || !g.has(kCapFsr4Fg) || s.fgMethod != FgMethod::Auto || s.smoother != kAuto) return p;
        if (p.m == FgMethod::Fsr || p.mult > 2 || (p.m == FgMethod::Vfg && p.mult >= 2)) return p;
        Pick f = chooseFgIn(base, FgMethod::Fsr);
        if (f.m != FgMethod::Fsr || f.mult < 2) return p;
        f.mult = 2;
        f.stop = p.mult >= 2 ? std::format(L"FSR 4 FG first on RX 9000 ({} reaches 2x too, no higher); {}", FgMethodLabel(p.m, g), f.stop)
                             : std::format(L"FSR 4 FG first on RX 9000; {}", f.stop);
        return f;
    };

    // the ONE frame generation plan (rules 1-3 and Prefer visuals' VFG step-down): the final method, multiplier and quality
    // for a cost base, and RTX VSR's level for it (from its entry value on every call). Every admission test (deband,
    // line art and sign hold below) compares this final outcome, so no preset path can cost a frame generation step behind a guard's back
    const int level0 = level;
    auto planAt = [&](double base) {
        level = level0;
        Pick fg = chooseFg(base);
        // Prefer visuals goes for VFG at High (the user, 2026-12-02): where VFG High cannot reach 2x next to RTX VSR level 4,
        // VSR comes down one level at a time until it does (VSR stays as high as VFG High allows). Where no level lets VFG
        // High reach 2x (a weak card): VFG Medium the same way from level 4 down, else VFG Low the same way, each at the full
        // multiplier it reaches at its level (the user, 2026-12-02: "Fall back to Medium", "Yes, step down", "Yes, allow
        // Low"; "dropping VFG's quality level hurts more than the upscaler's quality level"); where no VFG quality reaches 2x
        // at any level, the next method at its top quality next to level 4
        const bool vfgAuto = g.has(kCapVfg) && (s.fgMethod == FgMethod::Auto || s.fgMethod == FgMethod::Vfg) && s.fgQuality == FgQuality::Auto;
        // a pinned multiplier: RTX VSR level 4 first; where even VFG Low does not fit there, VSR comes down a level at a time
        if (vsrFirst && s.preset == AutoPreset::Visuals && vfgAuto && s.smoother >= 2 && fg.m == FgMethod::Vfg && fg.mult >= 2)
            while (level > 1 && !fitsAt(FgMethod::Vfg, fg.q, fg.mult, base)) { --level; fg = chooseFg(base); }
        // P832: on RTX 20 DLSS-G comes before DirectML VFG in the order: a DLSS-G pick at 2x+ stays (RTX VSR is not lowered for VFG)
        const bool dlssgAheadOfVfg = g.family == kRtx20 && fg.m == FgMethod::Dlssg && fg.mult >= 2;
        if (vsrFirst && s.preset == AutoPreset::Visuals && vfgAuto && s.smoother != kOff && !dlssgAheadOfVfg && !(fg.m == FgMethod::Vfg && fg.mult >= 2)) {
            auto vfg2 = [&] { return fg.m == FgMethod::Vfg && fg.mult >= 2; };
            const Pick fg4 = fg;
            // the notes name the VFG qualities the loop below tried (visTier 0 / 1 / 2 = TiersOf's upgrade / base / fallback),
            // each once: "VFG High, Medium and Low"; DirectML VFG runs 1..2 only (P657, tiers 2 / 1 / 1), so there "VFG High and Medium"
            const Tiers vt = TiersOf(FgMethod::Vfg, FgQuality::Auto, g);
            auto tried = [&](int n) {
                const int qs[3] = { vt.upgrade, vt.base, vt.fallback };
                std::vector<std::wstring> v;
                for (int i = 0; i < n; ++i) { std::wstring q = QualityName(FgMethod::Vfg, qs[i]); if (std::find(v.begin(), v.end(), q) == v.end()) v.push_back(q); }
                std::wstring o = L"VFG";
                for (size_t i = 0; i < v.size(); ++i) o += (i == 0 ? L" " : i + 1 == v.size() ? L" and " : L", ") + v[i];
                return o;
            };
            while (level > 1 && !vfg2()) { --level; fg = chooseFg(base); }
            for (int tier = 1; tier <= 2 && !vfg2(); ++tier) {
                visTier = tier; level = 4; fg = chooseFg(base);
                while (level > 1 && !vfg2()) { --level; fg = chooseFg(base); }
            }
            if (visTier > 0 && vfg2())
                fg.stop = std::format(L"{} cannot reach 2x; VFG {} {}x at RTX VSR level {}; {}", tried(visTier),
                                      QualityName(fg.m, fg.q), fg.mult, level, fg.stop);
            else if (!vfg2()) { level = 4; fg = fg4; fg.stop = tried(3) + L" cannot reach 2x at any RTX VSR level; " + fg.stop; }
            visTier = 0;
        }
        // no frame generation next to RTX VSR's top level (Prefer visuals): RTX VSR takes the highest level whose
        // plan fits the budget (the fill below raises it from level 1); level 4 alone may not fit on a weak card
        if (vsrFirst && fg.mult < 2) level = 1;
        return fg;
    };
    // NRS7 (the user, 12-07): NR priority Performance's work size is the rung after RTX VSR's level and before frame generation's
    // quality and multiplier (LAD1 order): the largest step whose final plan keeps the smallest step's FG method and quality at
    // its multiplier or more (when that is 2x or more). The search costs a step above the running size with kNrSizeUpSpareMs
    // more; the chosen step plans at its own cost
    auto planFg = [&](bool withNr) {
        nrInBase = withNr; nrStep = 0;
        auto at = [&](size_t i, bool search) {
            if (withNr && i < nrSteps.size()) { nrAboveRunning = search && nrSteps[i].above; nrPrior = nrSteps[i].ms + (nrAboveRunning ? kNrSizeUpSpareMs : 0.0); }
            return planAt(baseCost(withNr));
        };
        if (withNr && nrSteps.size() > 1)
            if (const Pick w = at(nrSteps.size() - 1, true); w.mult >= 2)
                for (Pick p; nrStep + 1 < nrSteps.size(); ++nrStep)
                    if (p = at(nrStep, true); p.mult >= w.mult && p.m == w.m && p.q == w.q) break;
        return at(nrStep, false);
    };

    // deband Auto must never cost a frame generation step
    if (deband && s.deband == kAuto) {
        const double keep = debandMs; debandMs = 0;
        const int without = planFg(false).mult;
        debandMs = keep;
        if (planFg(false).mult < without) { deband = false; debandMs = 0; r.debandNote = L"off, it would cost a frame generation step"; }
    }
    r.deband = deband;
    // film-grain removal (settings plumbing; the pass is not in yet): both presets the same, a pinned value wins
    r.grainRemoval = GrainRemovalValue(s, s.preset);
    r.grainStrength = s.grainStrength;
    r.grainNote = s.grainRemoval == kOff ? L"off" : s.grainRemoval != kAuto ? L"on (pinned)" : L"Auto: on while the grain meter has evidence";

    // line-art protection and the sign hold stay on; the multiplier drops to the highest that fits with them (round 11, the
    // user's "Allow the multiplier to drop", 2026-11-30; before it they gave way to a frame generation step). They go
    // only where keeping them would leave no frame generation at all: they act on generated frames only. pushcore still
    // drops them at run time when the measured p95 has no room (its safety net, not the plan)
    if (r.holdFlags & 6u) {
        const int without = planFg(false).mult;
        // round 12b: no line-art prior when the counted route term measured the line-art compose (it runs inside the
        // hold compose: RouteCost.lineInCompose); the prior stays for a plan without that measurement
        linePerGenMs = (r.holdFlags & 2u) && !RouteCountsLineArt(src.route) ? kLineArtMs4k * pixFg * c.card : 0.0;
        // the sign hold: its measured cost once learned (round 12b, LearnRest; kept out of base4k), else the prior
        holdMs = (r.holdFlags & 4u) ? c.signs4k * pixFg * c.card : 0.0;
        const int with = planFg(false).mult;
        const wchar_t* what = (r.holdFlags & 6u) == 6u ? L"line art and sign hold" : (r.holdFlags & 2u) ? L"line art" : L"sign hold";
        if (with < 2 && without >= 2) { r.holdFlags &= ~6u; holdMs = 0; linePerGenMs = 0; r.animModeNote += std::format(L"; {} off (with them no frame generation would fit)", what); }
        else if (with < without) r.animModeNote += std::format(L"; {} kept at {}x ({}x without them)", what, with, without);
    }

    // --- Neural Rendering (DLSS 5 NR, the AMD ports): only when the user turns it on (and this GPU has an NR runtime).
    // The general Auto never turns it on: it changes the look of the picture and is very heavy; a legacy Auto (kAuto) is
    // Off. Neural Rendering's own drop-down: Custom (kNrCustom) runs it with its own look. Its own Auto (kNrAuto) runs the
    // user's preset (NrAutoPick: the measured content class only, never the Animation setting or file names); pushcore gets
    // the preset's dials (r.nrAuto / r.nrDials -> PushMpcNrWire.h NrFillCore, autopick.h ToCore)
    bool nr = false;
    r.nrCoreDials = g.nrDials;
    if (s.cleanUp == kNrAuto) {
        if (!g.has(kCapNr)) r.cleanNote = L"off, " + g.reason[kCapNr];
        else {
            NrAutoChoice a = NrAutoPick(s.nrPreset, src.contentClass, src.contentCg);
            // W3c: a measured hand-drawn switch-off is held until the next scene cut (src.nrCut, NrCutHold), then stays off
            if (src.nrCut == 1 && !a.on) { a.on = true; a.why = L"hand-drawn animation measured: off at the next scene cut"; }
            else if (src.nrCut == 2) { a.on = false; a.why = L"hand-drawn animation, switched off at a scene cut (until a settings change or the next file)"; }
            nr = a.on; r.nrAuto = a.on; r.nrDials = a.d;
            // W3d: an older core cannot take the preset's dials: it runs the engine's default look (NrFillCore), said plainly
            r.cleanNote = !a.on ? std::format(L"off, {}: {}", NrPresetStr(s.nrPreset), a.why)
                        : g.nrDials ? std::format(L"on, {} ({})", NrPresetStr(s.nrPreset), a.why)
                        : std::format(L"on, engine default look (this engine cannot take preset settings; {})", a.why);
        }
    }
    else if (s.cleanUp != kNrCustom) { r.cleanNote = L"off"; }
    else if (!g.has(kCapNr)) { r.cleanNote = L"off, " + g.reason[kCapNr]; }
    else { nr = true; r.cleanNote = L"on"; }
    // battery Light runs without NR (its block below), so the FG plan never counts it (B2M finding 1)
    if (nr && d.battery && s.onBattery == BatteryMode::Light) { nr = false; r.nrAuto = false; r.cleanNote = L"off (on battery)"; }
    r.nr = nr;
    // W4a (orchestrator's call, no new local measurement): the prior is the 1080p work size. Until this PC has measured NR
    // (learnedNr), an Auto preset that runs at its own size on a core that takes the dials counts the prior scaled up with the
    // NR work size (W4f: NrSizeScale, 3x at 4K; W4a's was the pixel ratio), never below the prior: so the first plan does not
    // over-commit frame generation and step down later. Custom and an older core's default look keep the prior (their conditions match it). Temporal is not modelled.
    // W4c: the NR work size and temporal flag this plan runs (an Auto preset on a dials core: its size / temporal; Custom and an
    // older core: the engine default, Realtime, temporal off). A learned cost (any size / flag, NrPlanMs) replaces the prior; with
    // none, the prior x NrSizeScale (W4f: 3x at 4K, was W4a's pixel ratio 4x), never below it (Realtime never exceeds 1080p:
    // x1 as before). W4f: NR works on the SR output (SR -> NR), so the work size comes from the enlarged size when this plan
    // enlarges (upscaled: srOn && !atOutput, fixed before frame generation), else from the source.
    const bool nrDialsRun = nr && r.nrAuto && r.nrCoreDials;
    auto nrWorkMpxAt = [&](int size) { return NrWorkMpx(upscaled ? upW : src.w, upscaled ? upH : src.h, size); };
    const double nrWorkMpx = nrWorkMpxAt(nrDialsRun ? r.nrDials.size : kNrSizeRealtime);
    // NRS5 (interim, decision memo NRS1 section 4): a learned cost never plans below the prior x the size scale. The learned NR
    // (the NR stage's own timing) under-read the graph's NR by 19-26 % (NRS2 / NRS4: 4K native learned 1.034 ms per Mpx = 8.6 ms
    // vs the harness's 60p graph p95 11.6 ms on the same clip), so a 4K 59.94p plan opened frame generation beside NR and stepped
    // it down at run time. The floor is the default prior (Costs{}.nrMs), not a learned 1080p NrMs (which also sits in c.nrMs).
    // RTX 50 at 4K: 4.0 x 3.0 = 12.0 ms (>= the 11.6 ms measured). Until LearnCosts counts NR from the graph span.
    // NRS6: the floor only where the prior is measured (NrPriorMeasured: RTX 50); elsewhere the learned value x kNrLearnedUnderRead.
    const double nrPrior0 = nrPrior;
    auto nrMsAt = [&](double mpx) {
        const double nrFloorMs = nrPriorOf(Costs{}.nrMs) * NrSizeScale(mpx);
        if (double learnedNrMs = 0; NrPlanMs(c, mpx, nrDialsRun && r.nrDials.temporal, learnedNrMs))
            return NrPriorMeasured(g.family) ? std::max(learnedNrMs, nrFloorMs) : learnedNrMs * kNrLearnedUnderRead;
        return nrPrior0 * NrSizeScale(mpx);
    };
    if (nr) nrPrior = nrMsAt(nrWorkMpx);
    // NRS7 (the user, 12-07): NR priority Performance's size rung (planFg): the preset's size, then each smaller step (by work
    // Mpx). The measured-cost re-plan runs this same code, so over budget at run time lowers NR's size instead of the
    // multiplier. NR priority Visuals, Custom and an older core never move the size.
    if (nrDialsRun && s.nrPriority == NrPriority::Performance) {
        const double presetMpx = nrWorkMpxAt(r.nrDials.size), runMpx = c.nrRunningSize >= 0 ? nrWorkMpxAt(c.nrRunningSize) : 0.0;
        auto add = [&](int z) { const double mpx = nrWorkMpxAt(z); nrSteps.push_back({ z, nrMsAt(mpx), runMpx > 0 && mpx > runMpx + 1e-9 }); };
        add(r.nrDials.size);
        for (int z : kNrSizeSteps) if (nrWorkMpxAt(z) < nrWorkMpxAt(nrSteps.back().size) - 1e-9 && nrWorkMpxAt(z) <= presetMpx) add(z);
    }
    const Pick fg = planFg(nr);
    r.nrCountedMs = nr ? nrPrior : 0.0;
    if (nrStep > 0) {
        r.nrDials.size = nrSteps[nrStep].size;
        r.cleanNote += std::format(L"; work size {} to keep frame generation at {}x (NR priority: performance)", NrSizeLabel(r.nrDials.size), fg.mult);
    }
    r.multiplier = fg.mult; r.fgMethod = fg.m; r.fgQuality = fg.q; r.stoppedAt = fg.stop;

    // --- the quality upgrade at the same multiplier (Auto quality only)
    if (r.multiplier >= 2 && s.fgQuality == FgQuality::Auto) {
        const Tiers t = TiersOf(r.fgMethod, s.fgQuality, g);
        if (t.upgrade >= 0 && r.fgQuality == t.base) {
            const double now = baseCost(nr) + vsr(level) + FgCost(c, r.fgMethod, t.base, r.multiplier, pixFg) + show(r.multiplier) + lineMs(r.multiplier) + routeMs;
            const double up = baseCost(nr) + vsr(level) + FgCost(c, r.fgMethod, t.upgrade, r.multiplier, pixFg) + show(r.multiplier) + lineMs(r.multiplier) + routeMs;
            if (up <= r.budgetMs - kHighSpareMs) { r.fgQuality = t.upgrade; r.qualityNote = std::format(L"{} ({:.1f} ms of {:.1f}, 3 ms spare)", QualityName(r.fgMethod, t.upgrade), up, r.budgetMs); }
            else r.qualityNote = std::format(L"{} ({} at {}x would take {:.1f} of {:.1f} ms; it needs 3 ms spare)", QualityName(r.fgMethod, t.base),
                                             QualityName(r.fgMethod, t.upgrade), r.multiplier, up, r.budgetMs);
            (void)now;
        } else r.qualityNote = QualityName(r.fgMethod, r.fgQuality);
    } else if (r.multiplier >= 2) r.qualityNote = std::wstring(QualityName(r.fgMethod, r.fgQuality)) + L" (your choice)";

    // P801 (C2): the FG ladder's code 5 = Auto's deband off, the last per-frame-cost rung. After frame generation and its quality are
    // planned (the freed time never raises them: LadderUpCapNext needs the same FG plan) and before fixedCost; a pinned deband keeps it
    // P809: not under the battery Light profile (it turns the deband off below anyway: code 5 would plan the same graph and give up once)
    if (c.ladderUpCap >= 5 && deband && s.deband == kAuto && !(d.battery && s.onBattery == BatteryMode::Light)) {
        deband = false; debandMs = 0; r.deband = false; r.debandNote = L"off for now, to keep the frame rate";
    }

    // --- the rest goes to VSR (Auto): raise 1 -> 4 while it fits; frame generation is never lowered for it
    r.routeMs = r.multiplier >= 2 ? routeMs : 0.0;
    const double fixedCost = baseCost(nr) + FgCost(c, r.fgMethod, r.fgQuality, r.multiplier, pixFg) + show(r.multiplier) + lineMs(r.multiplier) + r.routeMs;
    const wchar_t* mname = method == Upscaler::Rtx ? L"RTX VSR" : method == Upscaler::Fsr ? L"FSR" : method == Upscaler::IntelVsr ? L"Intel VSR" : method == Upscaler::Xess ? L"XeSS SR" : method == Upscaler::Anime && r.animeModel >= 0 ? AnimeSrModel(r.animeModel).label : L"NIS";
    if (s.sharper == kAuto) {
        if (!atOutput) {
            // with frame generation the cut guard's test runs too (added to the plan below): every preset's fill counts it,
            // so a raised level never takes its plan over the budget
            const double guardMs = r.multiplier >= 2 ? c.guardScore * c.card : 0.0;
            // P324: the guard's optical flow is reserved before the fill (it guards against garbled cuts; the last VSR
            // level is a small sharpness step), when it fits at the starting level (with the running graph's hold)
            const double flowMs = r.multiplier >= 2 && g.rtx() ? c.guardFlow * c.card : 0.0;
            const double holdMs = c.guardFlowRunning == 1 ? kGuardFlowHoldMs : 0.0;
            const double flowRes = rtxSr && flowMs > 0 && fixedCost + guardMs + flowMs + vsr(level) <= r.budgetMs + holdMs ? flowMs : 0.0;
            // P676: the ladder's per-frame-cost cap (Auto's level only; a pinned level never reaches here)
            const int lvMax = c.ladderUpCap >= 2 ? std::max(1, 5 - std::min(c.ladderUpCap, 4)) : 4;   // P801: codes 4 and 5 keep level 1
            if (rtxSr) while (level < lvMax && fixedCost + guardMs + flowRes + vsr(level + 1) <= r.budgetMs) ++level;
            if (rtxSr && level > lvMax) level = lvMax;
            r.sharperNote = rtxSr ? std::format(L"level {}, to {}x{}", level, upW, upH) : std::format(L"{} to {}x{}", mname, upW, upH);
        } else if (scale > 1.05) {
            r.sharperNote = std::format(L"off, the video already fills the {}x{} screen", d.width, d.height);
        } else if (lowBitrate && rtxSr) {
            // artifact reduction of a low-bitrate picture already at the output size measured no closer to the original
            // than the picture as it is (-0.44 to +0.12 dB, RTX 5090, 2026-12-02): Auto leaves it off; the user's level applies
            r.sharperNote = std::format(L"off, the video is already {}x{} ({}; artifact reduction measured no closer to the original)", src.w, src.h, rateNote);
        } else {
            r.sharperNote = std::format(L"off, the video is already {}x{} ({})", src.w, src.h, rateNote);
        }
    } else if (s.sharper == kOff) r.sharperNote = L"off";
    else r.sharperNote = !srOn ? L"off, artifact reduction needs RTX VSR" : atOutput ? std::format(L"artifact reduction level {}", level)
                       : rtxSr ? std::format(L"level {}, to {}x{}", level, upW, upH) : std::format(L"{} to {}x{}", mname, upW, upH);
    r.sr = srOn; r.srLevel = srOn ? level : 0; r.artifactReduction = srOn && atOutput;
    if (r.artifactReduction) r.srFamily = int(VsrStyle::Standard);
    r.outW = srOn && !atOutput ? upW : src.w; r.outH = srOn && !atOutput ? upH : src.h;
    r.predictedMs = fixedCost + (srOn ? VsrCost(c, level, atOutput, pixOut, r.srFamily, method) : 0);
    // P597 (B): the running tier kept only because rung 2 carries it: its true plan (the fit test with the fixed-refresh spare) misses
    if (r.multiplier >= 2 && Rung2Carries(c, r.fgMethod, r.fgQuality, r.multiplier)) {
        const double trueCost = r.predictedMs + c.guardScore * c.card;
        r.rung2Carried = trueCost + (EveryRefresh(d, fps * r.multiplier) ? kFixedRefreshSpareMs : 0.0) > r.budgetMs + TierHoldMs(c, r.fgMethod, r.fgQuality, r.multiplier);
        if (r.rung2Carried) r.qualityNote += std::format(L"; VFG {} per pair on demand (rung 2) instead of a {} graph", QualityName(r.fgMethod, r.fgQuality - 1), QualityName(r.fgMethod, r.fgQuality - 1));
    }
    if (srOn && !atOutput) r.sharperNote += styleNote;
    if (!methodNote.empty()) r.sharperNote += methodNote;
    r.smootherNote = r.multiplier >= 2 ? std::format(L"{} {}x, {:.1f} fps{}", FgMethodLabel(r.fgMethod, g), r.multiplier, fps * r.multiplier,
                                                     r.qualityNote.empty() ? std::wstring() : L", " + r.qualityNote)
                                       : (s.smoother == kOff ? L"off" : L"off, " + r.stoppedAt);
    r.fgNote = r.multiplier >= 2 ? std::format(L"{} ({})", FgMethodLabel(r.fgMethod, g), QualityName(r.fgMethod, r.fgQuality)) : L"off";
    // the cut guard's optical flow (NVIDIA RTX's optical flow engine): with frame generation, when it fits in what is
    // left of the budget; otherwise the guard runs its scene score alone (the fallback)
    if (r.multiplier >= 2) r.predictedMs += c.guardScore * c.card;   // the guard's test always runs with frame generation
    if (r.multiplier >= 2 && g.rtx()) {
        const double flowMs = c.guardFlow * c.card;
        // hysteresis (P324): a running guard with optical flow keeps it unless it is more than kGuardFlowHoldMs over
        // (a guard change rebuilds the graph; a settings swap on the same clip must not flip it 3 -> 1)
        const bool fits = r.predictedMs + flowMs <= r.budgetMs;
        r.guardFlow = fits || (c.guardFlowRunning == 1 && (r.predictedMs + flowMs <= r.budgetMs + kGuardFlowHoldMs || r.rung2Carried));   // P597: a carried plan keeps the running guard (a guard change is a rebuild)
        if (r.guardFlow) r.predictedMs += flowMs;
        r.guardNote = r.guardFlow ? (fits ? std::wstring(L"with optical flow") : std::format(L"with optical flow (kept from the running graph, {:.1f} ms over)", r.predictedMs - r.budgetMs))
                                  : std::format(L"scene score only (optical flow would take {:.1f} ms more)", flowMs);
    } else r.guardNote = r.multiplier >= 2 ? L"scene score only (no NVIDIA optical flow)" : L"";
    if (const int b = s.smoother == kAuto ? BuiltMult(fps * r.multiplier, src.cad, src.nCad, LiveMax(r.fgMethod, g, r.sr && r.srMethod == Upscaler::IntelVsr, liveCap)) : 0; b > r.multiplier) r.built = b;   // CAD-4c: part B only where the final method varies k live (outcome gate); CAD-4e: liveCap, the same cap as pass 0
    // on battery (OnBattery = Light): frame generation 2x at most, VSR level 2 at most, no Neural Rendering / deband, SDR to HDR
    // boost Low, the cut guard without optical flow
    if (d.battery && s.onBattery == BatteryMode::Light) {
        if (r.multiplier > 2) { r.multiplier = 2; r.smootherNote = std::format(L"{} 2x (on battery)", FgMethodLabel(r.fgMethod, g)); }
        if (r.sr && r.srLevel > 2) { r.srLevel = 2; r.sharperNote = std::format(L"level 2 (on battery), to {}x{}", r.outW, r.outH); }
        r.stoppedAt = L"on battery: light profile (OnBattery = Same keeps the full one)";
        if (r.deband) { r.deband = false; r.debandNote = L"off (on battery)"; }
        if (r.hdr && (r.hdrBoost == HdrBoost::Medium || r.hdrBoost == HdrBoost::High)) { r.hdrBoost = HdrBoost::Low; r.rtxHdrPeak = 500; }
        if (r.guardFlow) { r.guardFlow = false; r.guardNote = L"scene score only (on battery)"; }
        r.batteryNote = L"on battery: light profile";
        // P820: the predicted cost describes the plan that runs (it was the pre-clamp plan's, so the FG ladder's base, Decide under
        // the resolved / hold cap, could cost a higher multiplier than every 2x trial). Same terms as fixedCost / VSR / the guard above
        debandMs = 0;
        r.predictedMs = baseCost(false) + FgCost(c, r.fgMethod, r.fgQuality, r.multiplier, pixFg) + show(r.multiplier) + lineMs(r.multiplier) + r.routeMs
                      + (r.sr ? VsrCost(c, r.srLevel, atOutput, pixOut, r.srFamily, method) : 0.0) + (r.multiplier >= 2 ? c.guardScore * c.card : 0.0);
    }
    // --- HDR to SDR: decided for the multiplier in use (the filter applies it when the player connects)
    r.coreToneMap = coreTmAt(r.multiplier);
    if (!src.hdr) r.toneMapNote = L"";
    else if (d.hdr) r.toneMapNote = L"none, Windows HDR is on (HDR10 to the renderer)";
    else if (s.hdrToSdr != HdrToSdr::Auto) r.toneMapNote = r.coreToneMap ? L"PushMPC (your choice)" : L"the renderer (your choice)";
    else {
        const double core = c.coreTm4k * pixSrc * c.card, rend = c.rendererTm4k * pixFg * std::max(1, r.multiplier) * c.card;
        const int shown = std::max(1, r.multiplier);
        r.toneMapNote = r.coreToneMap ? std::format(L"PushMPC, {:.2f} ms per source frame (the renderer: {:.2f} ms for {} shown frames)", core, rend, shown)
                                      : std::format(L"the renderer, {:.2f} ms for {} shown frames (PushMPC: {:.2f} ms)", rend, shown, core);
    }
    // P305: Auto's anime upscaler before the driver's Video Super Resolution: the presets decide a lost frame generation step
    if (s.upscaler == Upscaler::Auto && r.srMethod == Upscaler::Anime && r.animeModel >= 0 && (g.has(kCapRtxVsr) || g.has(kCapIvsr))) {
        Gpu gv = g; gv.available &= ~(1u << kCapAnimeSr);   // no recursion: without the anime upscaler this never comes back here
        return AnimeSrOrFgStep(s.preset, std::move(r), Decide(s, src, d, costsIn, gv));
    }
    return r;
}

// ------------------------------------------------------------------------------------------------ source frame interval
// The source frame interval from the samples' timestamps (RC1 F8, F9), fed by the streaming thread. The first value: Interval() of
// the first kFirst steps (LAV delivers them within a few hundred ms) times the playback rate they were made at (the splitter divides
// timestamps by it), so `base` (cur: what plays now) is at 1.0x; a rate change only divides by the new rate. Then 3 windows in a row of
// kWindow steps whose median is not the same cadence (~4 s at 24 fps) re-measure `base` (a file whose frame rate really changes). A
// value re-measured or confirmed by 3 agreeing windows (the same count) is sustained: `seen` = the distinct sustained cadences (CAD-1
// part B), Plan() = the shortest (part A: the first value is provisional until sustained; never relaxes, kept over a seek; a new stream
// is a new StepTracker). Steps across a discontinuity (seek, flush, new segment: Reset) and outside 1..250 ms are not counted.
struct StepTracker {
    static constexpr size_t kFirst = 8, kWindow = 32;
    // the same cadence = within 10 %, the gate AND Interval()'s band: 1-ms-rounded stamps put one cadence on neighbours 3 % apart (33/34,
    // 41/42 ms), 24p/30p are 25 % apart; S3j: the wider 0.5..1.5 band blended a 24p burst into a stuck 30p value (CAD-3a table row)
    static constexpr double kSameCadence = 0.10;
    double base = 0;                 // the interval at 1.0x in ms, 0 = not measured yet
    long long last = LLONG_MIN;      // the previous timestamp (100 ns)
    std::vector<double> win, seen;   // seen: sustained intervals at 1.0x, each more than kSameCadence from the others
    int mismatch = 0, agree = 0;
    enum Event { None, First, Remeasured };
    void Reset() { last = LLONG_MIN; win.clear(); mismatch = agree = 0; }
    static bool Same(double a, double b) { return std::fabs(a - b) / b <= kSameCadence; }
    static double Median(std::vector<double> v)
    {
        if (v.empty()) return 0;
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        return v[v.size() / 2];
    }
    // the ONE estimator (first value and re-measure): the median rejects a dropped or repeated frame and the other cadence; the mean of
    // the steps of its cadence averages out 1-ms rounding and jitter (rounded 23.976: 41.71 over 32 steps, not 42.0)
    static double Interval(const std::vector<double>& v)
    {
        const double med = Median(v); double s = 0; int n = 0;
        for (double x : v) if (Same(x, med)) s += x, ++n;
        return n ? s / n : med;
    }
    double Step(double rate) const { return base > 0 ? base / (rate > 0 ? rate : 1.0) : 0; }
    double Plan(double rate) const { return seen.empty() ? Step(rate) : *std::min_element(seen.begin(), seen.end()) / (rate > 0 ? rate : 1.0); }
    double Seen(double ms) const { double c = 0; for (double s : seen) if (Same(ms, s) && (!c || std::fabs(ms - s) < std::fabs(ms - c))) c = s; return c; }   // CAD-4b (B1): the seen cadence nearest a 1.0x pair span within kSameCadence, 0 = none (a gap, a drop)
    void Sustained() { if (std::none_of(seen.begin(), seen.end(), [&](double c) { return Same(base, c); })) seen.push_back(base); }
    Event Add(long long pts, bool disc, double rate)
    {
        if (rate <= 0) rate = 1.0;
        const long long prev = last;
        last = pts;
        if (disc || prev == LLONG_MIN || pts <= prev) return None;
        const double step = double(pts - prev) / 1e4;
        if (step < 1.0 || step > 250.0) return None;
        win.push_back(step);
        if (base <= 0) {
            if (win.size() < kFirst) return None;
            base = Interval(win) * rate;
            win.clear();
            return First;
        }
        if (win.size() < kWindow) return None;
        const double med = Median(win), next = Interval(win) * rate;
        win.clear();
        if (Same(med, base / rate)) { mismatch = 0; if (++agree == 3) Sustained(); return None; }
        agree = 0;
        if (++mismatch < 3) return None;
        mismatch = 0;
        base = next;
        Sustained();
        return Remeasured;
    }
};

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

// P676 (B1): the FG ladder's next per-frame-cost step. base = Auto's plan this tick; trial(k) = Decide under Costs.ladderUpCap k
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

// ------------------------------------------------------------------------------------------------ VRR (G-SYNC)
// Whether variable refresh is active for the display MPC-HC's window is on. NVIDIA: NVAPI (System32 nvapi64.dll, no SDK
// header or runtime shipped; function IDs and layouts from NVIDIA's MIT nvapi headers, as PushFPS's NvidiaVrr.h):
//   NvAPI_Disp_GetVRRInfo on the display's ID: bIsVRREnabled / bIsDisplayInVRRMode = VRR is running now;
//   NvAPI_DISP_GetMonitorCapabilities: the monitor supports VRR in the applied mode;
//   the driver profile (DRS) for mpc-hc64.exe, else the global one: two G-SYNC SCOPE values, both 0 off, 1 fullscreen
//   only, 2 fullscreen and windowed (PushFPS docs\NVIDIA_GSYNC_PROFILE_2026-11-14.md; Profile Inspector names):
//     VRR_MODE        0x1194F158 "GSYNC - Application Mode",
//     VRRREQUESTSTATE 0x1094F1F7 "GSYNC - Global Mode".
// The effective scope is the smaller of the two (each missing value = the driver default 1, fullscreen only). VRR
// counts as active when the monitor supports it in its mode and the scope covers the window: scope 2, or scope 1 with
// MPC-HC's window covering its monitor. The driver's "running" flag is display-wide, so it only confirms that
// prediction (it is not a signal of its own). Fullscreen <-> windowed during playback: the Auto thread re-queries the
// display every 2 s (pm::Display::operator== includes vrr), so a toggle re-runs the decision once.
// Windows' own "Variable refresh rate" switch (DirectXUserGlobalSettings VRROptimizeEnable) only lets older DirectX 11
// games use VRR. MPC Video Renderer presents with a flip-model swap chain only with its "Use Flip model" setting on or
// with HDR output; otherwise it uses a blt swap chain (DXGI_SWAP_EFFECT_DISCARD, Present(1, 0), no tearing flag), so
// windowed VRR then rests on the NVIDIA "fullscreen and windowed" scope (whether that Windows switch upgrades its blt
// swap chain to flip is not verified). It is logged.
// AMD (since PushFPS 4.5.3's PushFreeSync.h / PushAmdAdl.h, the same queries): AMD's Display Library (System32
// atiadlxx.dll) gives the display's FreeSync capability and whether FreeSync is switched on in AMD Software. It cannot
// say whether a flip is shown in VRR right now and has no per-program scope, so the NVIDIA rule's driver default is
// used: VRR counts as active when FreeSync is on and usable in the applied mode and MPC-HC's window covers its monitor
// (FreeSync engages for fullscreen flip presentation). Also asked when NVAPI does not know the display (a display on
// an AMD card next to an NVIDIA one). Intel and others: no public state: fixed refresh is assumed, and said so.
struct VrrProbe { bool known = false, active = false, possible = false, caps = false; int mode = -1, request = -1, scope = 1; std::wstring how;
                  bool running = false, amd = false, amdSupported = false, amdUsable = false; };   // raw facts too: vsplugin's vrr_probe.h decides through pm::vrr
// AMD FreeSync as ADL answers it (PushFPS PushFreeSync.h pushFreeSyncFrom): capStatus / stateStatus ADL return codes
// (0 = ADL_OK; a display without FreeSync makes the driver refuse the capability query), caps the capability bits
// (ADL_FREESYNC_CAP_DISPLAYSUPPORTED 1<<2, ADL_FREESYNC_CAP_CURRENTMODESUPPORTED 1<<3), useCases the use cases
// FreeSync is switched on for (0 = off)
struct FreeSyncState { bool supported = false, usableInMode = false, switchedOn = false; };
inline FreeSyncState FreeSyncFrom(int capStatus, int caps, int stateStatus, int useCases)
{
    FreeSyncState s;
    if (capStatus != 0) return s;
    s.supported = (caps & (1 << 2)) != 0;
    s.usableInMode = (caps & (1 << 3)) != 0;
    s.switchedOn = s.supported && s.usableInMode && stateStatus == 0 && useCases != 0;
    return s;
}
// the AMD decision (separate so the headless check can run it): the NVIDIA rule with the driver default scope
inline void VrrDecideAmd(VrrProbe& p, const FreeSyncState& f, bool fullscreen)
{
    p.known = true; p.amd = true; p.amdSupported = f.supported; p.amdUsable = f.usableInMode;
    p.caps = f.supported && f.usableInMode;
    p.possible = f.switchedOn;
    p.scope = f.switchedOn ? 1 : 0;   // the NVIDIA driver default, fullscreen only
    p.active = f.switchedOn && fullscreen;
    if (p.active) p.how = L"FreeSync for this window (AMD driver: on, player fullscreen)";
    else if (!f.supported) p.how = L"the monitor has no FreeSync (AMD driver)";
    else if (!f.usableInMode) p.how = L"FreeSync is not available in this display mode (AMD driver)";
    else if (!f.switchedOn) p.how = L"FreeSync is off in AMD Software";
    else p.how = L"FreeSync engages in fullscreen and the player is windowed (AMD driver)";
}
inline constexpr int kNvVrrScopeDefault = 1;   // the driver default of both values: fullscreen only
// the effective G-SYNC scope from the profile's two values (-1 = not set anywhere: driver default)
inline int VrrScope(int mode, int request)
{
    const int m = mode < 0 ? kNvVrrScopeDefault : std::clamp(mode, 0, 2), r = request < 0 ? kNvVrrScopeDefault : std::clamp(request, 0, 2);
    return std::min(m, r);
}
// the decision itself (separate so the headless check can run it): capable = the monitor can do VRR in its mode
inline void VrrDecide(VrrProbe& p, bool capable, bool running, bool fullscreen)
{
    p.scope = VrrScope(p.mode, p.request);
    const bool covers = p.scope == 2 || (p.scope == 1 && fullscreen);
    const wchar_t* other = running ? L"; VRR running for another program" : L"";
    const std::wstring values = std::format(L"NVIDIA profile: application mode {}, global mode {}", p.mode < 0 ? std::wstring(L"default") : std::to_wstring(p.mode),
                                            p.request < 0 ? std::wstring(L"default") : std::to_wstring(p.request));
    p.active = capable && covers;
    if (p.active)
        p.how = std::format(L"G-SYNC for this window ({}{}){}", p.scope == 2 ? L"fullscreen and windowed" : L"fullscreen only", p.scope == 1 ? L", player fullscreen" : L"",
                            running ? L", confirmed running by the driver" : L"");
    else if (!capable) p.how = L"the monitor or its mode has no VRR (NVIDIA driver)";
    else if (p.scope == 0) p.how = std::format(L"G-SYNC is off for this program ({}){}", values, other);
    else p.how = std::format(L"G-SYNC is fullscreen-only and the player is windowed ({}){}", values, other);
}
namespace detail {
// the DWORD value of a driver setting for this program's profile, else the global profile; -1 = not found / no NVAPI
inline void DrsRead(NvQuery q, const std::wstring& exe, int& mode, int& request)
{
    mode = request = -1;
    using Fn0 = int(__cdecl*)(void**);
    using Fn1 = int(__cdecl*)(void*);
    using FnProf = int(__cdecl*)(void*, void**);
    using FnFind = int(__cdecl*)(void*, wchar_t*, void**, DrsApplication*);
    using FnGet = int(__cdecl*)(void*, void*, uint32_t, DrsSetting*);
    auto create = reinterpret_cast<Fn0>(q(0x0694D52E)); auto load = reinterpret_cast<Fn1>(q(0x375DBD6B));
    auto global = reinterpret_cast<FnProf>(q(0x617BFF9F)); auto find = reinterpret_cast<FnFind>(q(0xEEE566B2));
    auto get = reinterpret_cast<FnGet>(q(0x73BF8338)); auto destroy = reinterpret_cast<Fn1>(q(0xDAD9CFF8));
    if (!create || !load || !global || !find || !get || !destroy) return;
    void* session = nullptr;
    if (create(&session) != 0 || !session) return;
    if (load(session) == 0) {
        void* app = nullptr; void* glob = nullptr;
        auto* a = new DrsApplication{}; a->version = uint32_t(sizeof(DrsApplication)) | (1u << 16);
        std::wstring name = exe; name.resize(std::min<size_t>(name.size(), 2047));
        std::vector<wchar_t> buf(name.begin(), name.end()); buf.push_back(0);
        if (find(session, buf.data(), &app, a) != 0) app = nullptr;
        global(session, &glob);
        auto* st = new DrsSetting{};
        auto read = [&](uint32_t id) -> int {
            for (void* prof : { app, glob }) {
                if (!prof) continue;
                *st = {}; st->version = uint32_t(sizeof(DrsSetting)) | (1u << 16);
                if (get(session, prof, id, st) == 0 && st->type == 0) return int(st->current.dword);
            }
            return -1;
        };
        mode = read(0x1194F158); request = read(0x1094F1F7);
        delete st; delete a;
    }
    destroy(session);
}
// DrsRead kept for 10 s (fast start): loading the driver's profile database takes 100-250 ms, and a connection asks for
// the display three times within a second; a change in the NVIDIA Control Panel shows within 10 s
inline void DrsReadCached(NvQuery q, const std::wstring& exe, int& mode, int& request)
{
    static std::mutex lock;
    static ULONGLONG at = 0;
    static int cachedMode = -1, cachedRequest = -1;
    static std::wstring cachedExe;
    std::lock_guard<std::mutex> lk(lock);
    const ULONGLONG now = GetTickCount64();
    if (!at || now - at >= 10000 || cachedExe != exe) {
        DrsRead(q, exe, cachedMode, cachedRequest);
        at = GetTickCount64(); cachedExe = exe;
    }
    mode = cachedMode; request = cachedRequest;
}
// AMD Display Library, as PushFPS's PushAmdAdl.h: structure layouts and entry points from AMD's public ADL interface
// (GPUOpen display-library adl_structures.h / adl_defines.h, MIT; no SDK file shipped). System32 copy only, pinned,
// one context; read only. PUSHMPC_NO_AMD_ADL=1 (or PushFPS's VEYRA_NO_AMD_ADL=1) skips it.
namespace adl {
struct Adapter {
    int size, index; char udid[256]; int bus, device, function, vendor;
    char adapterName[256], displayName[256]; int present, exist;
    char driverPath[256], driverPathExt[256], pnp[256]; int osDisplayIndex;
};
struct Display {
    int logical, physical, logicalAdapter, physicalAdapter, controller;
    char name[256], manufacturer[256]; int type, outputType, connector, mask, value;
};
struct Cap { int caps, minMicroHz, maxMicroHz; unsigned char label; char reserved[3]; int reservedEx[4]; };
static_assert(sizeof(Adapter) == 1572 && sizeof(Display) == 552 && sizeof(Cap) == 32, "ADL layouts");
struct Library {
    using Alloc = void*(__stdcall*)(int);
    using Create = int(__cdecl*)(Alloc, int, void**);
    using Count = int(__cdecl*)(void*, int*);
    using Adapters = int(__cdecl*)(void*, Adapter*, int);
    using Displays = int(__cdecl*)(void*, int, int*, Display**, int);
    using GetCap = int(__cdecl*)(void*, int, int, Cap*);
    using GetState = int(__cdecl*)(void*, int, int, int*, int*, int*, int*);
    void* context = nullptr; Count count = nullptr; Adapters adapters = nullptr; Displays displays = nullptr;
    GetCap getCap = nullptr; GetState getState = nullptr;
    bool ready() const { return context && count && adapters && displays && getCap && getState; }
};
inline void* __stdcall Allocate(int size) { return size > 0 ? std::malloc(size_t(size)) : nullptr; }
inline const Library& Lib()
{
    static const Library lib = [] {
        Library l;
        wchar_t skip[4]{};
        if ((GetEnvironmentVariableW(L"PUSHMPC_NO_AMD_ADL", skip, 4) && skip[0] == L'1') || (GetEnvironmentVariableW(L"VEYRA_NO_AMD_ADL", skip, 4) && skip[0] == L'1')) return l;
        wchar_t sys[MAX_PATH]{};
        const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return l;
        HMODULE m = LoadLibraryExW((std::wstring(sys) + L"\\atiadlxx.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return l;
        HMODULE pinned = nullptr; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(m), &pinned);
        auto create = reinterpret_cast<Library::Create>(GetProcAddress(m, "ADL2_Main_Control_Create"));
        Library t;
        t.count = reinterpret_cast<Library::Count>(GetProcAddress(m, "ADL2_Adapter_NumberOfAdapters_Get"));
        t.adapters = reinterpret_cast<Library::Adapters>(GetProcAddress(m, "ADL2_Adapter_AdapterInfo_Get"));
        t.displays = reinterpret_cast<Library::Displays>(GetProcAddress(m, "ADL2_Display_DisplayInfo_Get"));
        t.getCap = reinterpret_cast<Library::GetCap>(GetProcAddress(m, "ADL2_Display_FreeSync_Cap"));
        t.getState = reinterpret_cast<Library::GetState>(GetProcAddress(m, "ADL2_Display_FreeSyncState_Get"));
        if (!create || !t.count || !t.adapters || !t.displays || !t.getCap || !t.getState) return l;
        void* context = nullptr;
        if (create(&Allocate, 1, &context) != 0 || !context) return l;   // 1 = connected adapters only
        t.context = context;
        return t;
    }();
    return lib;
}
// FreeSync of the display with this GDI name (MONITORINFOEXW::szDevice); false = the AMD driver does not know it
inline bool QueryFreeSync(const wchar_t* gdiDevice, FreeSyncState& out)
{
    const Library& lib = Lib();
    if (!lib.ready() || !gdiDevice || !gdiDevice[0]) return false;
    char device[CCHDEVICENAME * 2]{};
    if (!WideCharToMultiByte(CP_ACP, 0, gdiDevice, -1, device, int(sizeof(device)), nullptr, nullptr)) return false;
    int count = 0;
    if (lib.count(lib.context, &count) != 0 || count <= 0 || count > 64) return false;
    std::vector<Adapter> list(static_cast<size_t>(count));
    for (auto& a : list) { std::memset(&a, 0, sizeof(a)); a.size = int(sizeof(Adapter)); }
    if (lib.adapters(lib.context, list.data(), int(sizeof(Adapter)) * count) != 0) return false;
    for (auto& a : list) {
        a.displayName[sizeof(a.displayName) - 1] = 0;
        if (std::strcmp(a.displayName, device) != 0) continue;
        int n = 0; Display* info = nullptr; int display = -1;
        if (lib.displays(lib.context, a.index, &n, &info, 0) == 0 && info && n > 0 && n <= 64)
            for (int i = 0; i < n; ++i)
                if (info[i].logicalAdapter == a.index && (info[i].value & 0x3) == 0x3) { display = info[i].logical; break; }   // connected | mapped
        std::free(info);
        if (display < 0) continue;
        Cap cap{}; int useCases = 0, defaults = 0, minHz = 0, maxHz = 0;
        const int capStatus = lib.getCap(lib.context, a.index, display, &cap);
        const int stateStatus = capStatus == 0 ? lib.getState(lib.context, a.index, display, &useCases, &defaults, &minHz, &maxHz) : capStatus;
        out = FreeSyncFrom(capStatus, cap.caps, stateStatus, useCases);
        return true;
    }
    return false;
}
}  // namespace adl
}  // namespace detail
inline bool WindowFullscreen(HWND wnd, const MONITORINFOEXW& mi)
{
    RECT wr{};
    return wnd && GetWindowRect(wnd, &wr) && wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top && wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom;
}
// AMD FreeSync for the window's display; false = the AMD driver does not know it
inline bool ProbeFreeSync(HWND wnd, const MONITORINFOEXW& mi, VrrProbe& p)
{
    FreeSyncState f;
    if (!detail::adl::QueryFreeSync(mi.szDevice, f)) return false;
    VrrDecideAmd(p, f, WindowFullscreen(wnd, mi));
    return true;
}
inline VrrProbe ProbeVrr(HWND wnd, const MONITORINFOEXW& mi, bool nvidia)
{
    VrrProbe p;
    if (!nvidia) {
        if (ProbeFreeSync(wnd, mi, p)) return p;
        p.how = L"not detected on this GPU (no NVIDIA or AMD driver answered for this display): fixed refresh assumed"; return p;
    }
    auto q = detail::NvApi();
    if (!q) { if (ProbeFreeSync(wnd, mi, p)) return p; p.how = L"NVAPI unavailable: fixed refresh assumed"; return p; }
    auto idByName = reinterpret_cast<int(__cdecl*)(const char*, uint32_t*)>(q(0xAE457190));
    struct Info { uint32_t version, flags, reserved[4]; };
    auto getVrr = reinterpret_cast<int(__cdecl*)(uint32_t, Info*)>(q(0xDF8FDA57));
    struct Caps { uint32_t version; uint16_t size; uint32_t infoType, connectorType; uint8_t valid; uint8_t data[49]; };
    static_assert(sizeof(Caps) == 68, "NV_MONITOR_CAPABILITIES_V1");
    auto getCaps = reinterpret_cast<int(__cdecl*)(uint32_t, Caps*)>(q(0x3B05C7E1));
    char name[CCHDEVICENAME * 2]{};
    WideCharToMultiByte(CP_ACP, 0, mi.szDevice, -1, name, int(sizeof(name)), nullptr, nullptr);
    uint32_t id = 0;
    if (!idByName || !getVrr || idByName(name, &id) != 0) { if (ProbeFreeSync(wnd, mi, p)) return p; p.how = L"NVAPI does not know this display: fixed refresh assumed"; return p; }
    Info info{}; info.version = uint32_t(sizeof(Info)) | (1u << 16);
    if (getVrr(id, &info) != 0) { p.how = L"NVAPI VRR query failed: fixed refresh assumed"; return p; }
    p.known = true;
    const bool running = (info.flags & 1u) || (info.flags & 16u);
    p.running = running;
    p.possible = (info.flags & 2u) || (info.flags & 4u);
    if (getCaps) { Caps c{}; c.version = uint32_t(sizeof(Caps)) | (1u << 16); c.size = uint16_t(sizeof(Caps)); c.infoType = 0x1002;
                   if (getCaps(id, &c) == 0 && (c.valid & 1u)) p.caps = (c.data[0] & 1u) && (c.data[0] & 16u); }
    wchar_t exe[MAX_PATH]{}; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    detail::DrsReadCached(q, exe, p.mode, p.request);
    RECT wr{}; bool fullscreen = false;
    if (wnd && GetWindowRect(wnd, &wr)) fullscreen = wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top && wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom;
    // the prediction for OUR window (G-SYNC is possible or running on the display, and the profile's scope covers the
    // window). capable is pm::vrr::NvCapable, the same rule as the portable routes (vsplugin's vrr_probe.h): the monitor's
    // capability bits alone no longer count (R3). The driver's "VRR running" flag is display-wide (any other program
    // presenting in VRR mode sets it); it shows that G-SYNC is switched on for the display.
    VrrDecide(p, vrr::NvCapable(p.possible, p.caps, running), running, fullscreen);
    return p;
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
        if (dm.dmDisplayFrequency > 1) d.refreshHz = dm.dmDisplayFrequency;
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
                if (p.targetInfo.refreshRate.Denominator) d.refreshHz = double(p.targetInfo.refreshRate.Numerator) / p.targetInfo.refreshRate.Denominator;
                DISPLAYCONFIG_TARGET_DEVICE_NAME tn = {};
                tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME; tn.header.size = sizeof(tn);
                tn.header.adapterId = p.targetInfo.adapterId; tn.header.id = p.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS && tn.monitorFriendlyDeviceName[0]) d.name = tn.monitorFriendlyDeviceName;
                DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac = {};
                ac.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO; ac.header.size = sizeof(ac);
                ac.header.adapterId = p.targetInfo.adapterId; ac.header.id = p.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&ac.header) == ERROR_SUCCESS) d.hdr = ac.advancedColorEnabled && !ac.wideColorEnforced;
                break;
            }
        }
    }
    { RECT wr{}; d.fullscreen = wnd && GetWindowRect(wnd, &wr) && wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top && wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom; }
    if (vrrMode == VrrMode::On) { d.vrr = true; d.vrrKnown = true; d.vrrHow = L"assumed (your setting)"; }
    else if (vrrMode == VrrMode::Off) { d.vrr = false; d.vrrKnown = true; d.vrrHow = L"fixed refresh assumed (your setting)"; }
    else { const VrrProbe p = ProbeVrr(wnd, mi, nvidia); d.vrr = p.active; d.vrrKnown = p.known; d.vrrHow = p.how; d.vrrCapable = p.possible || p.caps; }
    SYSTEM_POWER_STATUS ps{}; d.battery = GetSystemPowerStatus(&ps) && ps.ACLineStatus == 0;
    return d;
}

} // namespace pm
