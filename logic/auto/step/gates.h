// pm::step, the Auto tick's small gates (a08): a method that did not start, the route term Decide sees while the route's state dwells, the
// content class Decide sees until a change settled, Neural Rendering Auto's hold until the next scene cut. Facts in (read once by the host),
// one pure step each, what to log and store out. No clock, lock, log or thread. RouteDwell and NrCutHold came word for word from the
// filter's Auto header.
#pragma once
#include <cstdint>
#include "../methods.h"                 // MethodOf
#include "../../settings/settings.h"   // NrAutoPick

namespace pm {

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

}  // namespace pm

namespace pm::step {

// A method that did not start. changed: pushcore's running method moved at this tick; fallback: pushcore says it runs its own fallback;
// asked / running: the applied ask's method and the one that runs (core ids). Out: the method not offered again in this session
// (FgMethod::Auto: none)
struct MethodFacts { bool changed, fallback; uint32_t asked, running; };
inline FgMethod MethodStruck(const MethodFacts& f)
{
    return f.changed && f.fallback && f.asked != f.running ? MethodOf(f.asked) : FgMethod::Auto;
}

// P583 (E): until an arm / disarm held kRouteDwellMs, Decide sees the route term Auto last settled on. counted: the route counts now;
// seenCounted: what the last settled choice counted. True: Decide sees the settled term, not the live one. Steps the dwell every tick
struct RouteTermFacts { bool counted, seenCounted; double nowMs; };
inline bool RouteTermHeld(RouteDwell& dwell, const RouteTermFacts& f)
{
    const bool settled = dwell.Settled(f.counted, f.nowMs);
    return !settled && f.counted != f.seenCounted;
}

// P258/P264: a content class the running plan was not made with drives a plan change only once settled. Keys are class * 2 + CG: the
// measured one, the plan's, the settle gate's; settled and stamp are the gate's verdict. Out: the key Decide sees (the plan's until
// settled), change (a settled change), the status box's picture item, line (the verdict is logged: once per class change and verdict)
struct SettleFacts { int key, planKey, gateKey; bool settled; uint64_t stamp; };
enum class SettlePicture { None, Measure, Check };
struct SettleOut { int seeKey = 0; bool change = false, line = false; SettlePicture picture = SettlePicture::None; };
inline SettleOut SettleTick(uint64_t logged[2], const SettleFacts& f)
{
    SettleOut o; o.seeKey = f.key;
    if (f.key / 2 == 0) o.picture = SettlePicture::Measure;
    if (f.key == f.planKey) return o;
    const bool own = f.gateKey == f.key;   // the gate judges this class
    if (own && !f.settled && f.key / 2 != 0) o.picture = SettlePicture::Check;
    if (own && f.settled) o.change = true;
    else o.seeKey = f.planKey;
    if (own && logged[f.settled ? 1 : 0] != f.stamp) { logged[f.settled ? 1 : 0] = f.stamp; o.line = true; }
    return o;
}

// W3c-2: Neural Rendering Auto's cut hold with its cut count: one monotone scene-cut count from per-source deltas (the meter's cut-closed
// shots; pushcore's cut guard count, which counts only with frame generation: a lower reading = a new core, re-based without adding).
// The class is the one Decide sees (after the settle step). Out: Source::nrCut and what it was
struct NrHoldState { NrCutHold hold; uint64_t cuts = 0, meterSeen = 0, coreSeen = 0; };
struct NrHoldFacts { bool newFile; uint64_t meterNow; bool coreRead; uint64_t coreNow; bool nrAuto; NrPreset preset; int contentClass; bool contentCg, nrRunning, input; };
struct NrHoldOut { int nrCut = 0, was = 0; };
inline NrHoldOut NrHoldTick(NrHoldState& st, const NrHoldFacts& f)
{
    if (f.newFile) st.hold.NewFile();
    st.cuts += f.meterNow - st.meterSeen; st.meterSeen = f.meterNow;
    if (f.coreRead) { if (f.coreNow > st.coreSeen) st.cuts += f.coreNow - st.coreSeen; st.coreSeen = f.coreNow; }
    NrHoldOut o; o.was = st.hold.state;
    o.nrCut = st.hold.Step(f.nrAuto, f.nrAuto && !NrAutoPick(f.preset, f.contentClass, f.contentCg).on, f.nrRunning, st.cuts, f.input);
    return o;
}

}  // namespace pm::step
