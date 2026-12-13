// pm::step, the Auto tick's plan (a08): what Decide is asked this tick and what the delivery side is told. Facts in (PlanFacts: the
// one read of the ladder word, the clock, the graph that runs; PlanIn: Decide's inputs), one pure step (PlanTick: the swap latch,
// the multiplier hold, the lift trial, the cap read, Decide, the next cost code), actions out (PlanOut: the choice, the settings copy
// Decide saw, what to log and publish). No clock, lock, log, thread or host call: the host reads the facts once, stores what another thread
// reads and writes the lines. The helpers below came word for word from the filter's admission and Auto headers.
#pragma once
#include "move.h"
#include "types.h"
#include "../decide.h"
#include "../policy.h"
#include "../policy_builtin.h"

namespace pm {

// the cap the Auto tick hands Decide, read AFTER the latch update. Latched with the swap asked (sticky until the retire): the delivery
// cap alone. Latched, no swap asked: the merged cap (a same-graph k/2 -> k live raise under load would reset the ladder). The P461 keep then
// clears through CapKeepCleared(keepFor, this): a non-swap trial keeps it armed.
inline int LadderCapResolved(int deliveryCap, int ladderCap, bool latched, bool swapAsked)
{
    if (latched && swapAsked) return deliveryCap > 0 ? deliveryCap : 0;
    return LadderCapMerged(deliveryCap, ladderCap);
}
// P629 L: the Auto tick reads the ladder cap ONCE and keeps both values: raw (the lift reads it) and resolved (Decide reads it).
// LadderLiftApply takes this pair, never a bare int: a resolved 0 (latched + swap asked) must not read as "lift owed" at k/2
struct LadderCapRead { int raw = 0, resolved = 0; };
inline LadderCapRead LadderCapReadOnce(int deliveryCap, int ladderCap, bool latched, bool swapAsked)
{
    return { ladderCap > 0 ? ladderCap : 0, LadderCapResolved(deliveryCap, ladderCap, latched, swapAsked) };
}
// P707 (B2b-2a part 2): the multiplier hold. Auto latches the running multiplier (>= 2) at a fresh or raised PENDING cost ask and caps
// Decide's copy of the settings at it while the ask stays > 0 (pending or landed; a give-up that falls back to a lower code keeps it, no
// re-latch), so the cheaper per-frame plan does not raise the frame rate. Ask 0 clears only after kLadderMultHoldClearMs with no ask (the
// new-graph gap: the word's ask is 0 until the delivery tick re-seeds it; askSeen survives the gap, so the re-seeded ask is not fresh);
// clearNow (a new source) clears at once
inline constexpr double kLadderMultHoldClearMs = 2500.0;   // > two Auto ticks (one a second)
// P713 (orchestrator 12-06 (a)): after a source clear the old source's ask may still be on the word (the delivery tick clears it later):
// suppress = no latch and no "seen" until Auto has read ask 0 once (Active or not). (b): the clear clock runs only while Active (not
// Active: frozen, nothing latches; clearNow and the ask-0 read still apply)
struct LadderMultHold { int latched = 0, askSeen = 0; double lastAskMs = 0.0; bool suppress = false; };
inline LadderMultHold LadderMultHoldTick(LadderMultHold h, int ask, bool pending, int runMult, double nowMs, bool clearNow = false, bool active = true)
{
    if (clearNow) { h = {}; h.suppress = true; }
    if (ask <= 0) h.suppress = false;
    if (!active) { if (h.askSeen > 0) h.lastAskMs = nowMs; return h; }
    if (h.suppress) return h;
    if (ask > 0) {
        if (pending && ask > h.askSeen && runMult >= 2) h.latched = runMult;
        h.askSeen = ask;   // a give-up's lower code is seen (no re-latch); a later raise above it re-latches
        h.lastAskMs = nowMs;
    } else if (h.askSeen > 0 && nowMs - h.lastAskMs >= kLadderMultHoldClearMs) h = {};
    return h;
}
inline int LadderMultHoldCap(int resolved, const LadderMultHold& h)
{
    if (h.latched < 2) return resolved;
    return resolved >= 2 ? std::min(resolved, h.latched) : h.latched;
}
// swap rungs (VSR level down, anime upscaler -> RTX VSR) run only behind an active live rung that has held >= 10 s, never during
// a swap and never within 3 s of a retire (P450 guard b). msSinceRetire < 0 = no retire yet
inline constexpr double kSwapBehindLiveMs = 10000.0, kSwapAfterRetireMs = 3000.0;
// a15d: settle behind a live rung is a stepper mechanism (like the bridge); the order of record is the policy's down list
inline bool SwapRungAllowed(bool liveRungOn, double msLiveRungOn, bool swapping, double msSinceRetire)
{
    return liveRungOn && msLiveRungOn >= kSwapBehindLiveMs && !swapping && (msSinceRetire < 0 || msSinceRetire >= kSwapAfterRetireMs);
}
// P603 (P591 Left b): the swap behind the live rung. Set when SwapRungAllowed; then it HOLDS through the swap (SwapRungAllowed is false
// while swapping: without the latch Auto would flip back to the carried graph mid-swap). Cleared at the first retire after it was set
// (the swap retire: the ladder cap comes off there too) or when the live rung is off with no swap open (a clean return to full groups
// on the normal model before any swap started). While set, Auto sees no rung 2 (Running.rung2Loaded false): the true tier cost decides.
// P607 (R-b): an Auto apply made while latched (m_applied changes at once, the swap opens later) counts as swapping until the
// retire or kSwapAskHoldMs (msSinceAsk < 0 = no apply since the latch set), so a clean return in that gap cannot flip Auto back.
inline constexpr double kSwapAskHoldMs = 10000.0;
inline bool Rung2SwapLatch(bool latched, bool liveRungOn, double msLiveRungOn, bool swapping, double msSinceRetire, bool retiredSinceLatch,
                           double msSinceAsk = -1.0)
{
    if (latched) return !retiredSinceLatch && (liveRungOn || swapping || (msSinceAsk >= 0 && msSinceAsk < kSwapAskHoldMs));
    return SwapRungAllowed(liveRungOn, msLiveRungOn, swapping, msSinceRetire);
}
// P603/P681: the Auto tick's one latch verdict: Rung2SwapLatch, then the rebuild rule (orchestrator 12-06: never two rebuilds at once):
// a pending cost rung goes first unless the latch's own rebuild is in flight (asked or a swap open). ev: what the loop logs; a set the
// yield vetoes is kLatchKept (nothing logged or reset), kLatchYield = the yield alone cleared a held latch
enum SwapLatchEv { kLatchKept, kLatchSet, kLatchYield, kLatchCleared }; struct SwapLatchTick { bool on; SwapLatchEv ev; };
inline SwapLatchTick LadderSwapLatchTick(bool was, bool liveRungOn, double msLiveRungOn, bool swapping, double msSinceRetire, bool retiredSinceLatch,
                                         double msSinceAsk, bool costPending, bool rebuildInFlight)
{
    const bool raw = Rung2SwapLatch(was, liveRungOn, msLiveRungOn, swapping, msSinceRetire, retiredSinceLatch, msSinceAsk), on = raw && (!costPending || rebuildInFlight);
    return {on, on == was ? kLatchKept : on ? kLatchSet : raw ? kLatchYield : kLatchCleared};
}
// P607 (R-a): the live-rung time that SwapRungAllowed needs is ACCUMULATED across re-entries: added while the live rung is on
// (dt clamped, so a stalled tick cannot latch at once), kept through offs shorter than kLiveGapResetMs (longer than the P508 30 s
// re-trip window: a load that comes back every 35 s with a 4 s dwell each time still reaches 10 s), zeroed after a 120 s off gap
// and on any new graph (the caller passes newGraph on a teardown stamp change). Loads recurring slower than every 2 min still bounce.
inline constexpr double kLiveGapResetMs = 120000.0, kLiveAccumMaxDtMs = 1500.0;
struct LiveAccum { double onMs = 0.0, offMs = 0.0; };
inline LiveAccum LiveRungAccum(LiveAccum a, bool liveOn, double dtMs, bool newGraph)
{
    if (newGraph) a = {};
    const double dt = dtMs < 0 ? 0.0 : dtMs > kLiveAccumMaxDtMs ? kLiveAccumMaxDtMs : dtMs;
    if (liveOn) { a.onMs += dt; a.offMs = 0.0; }
    else { a.offMs += dt; if (a.offMs >= kLiveGapResetMs) a.onMs = 0.0; }
    return a;
}
// a15: the policy the ladder's order walks: the built-in of the user's preset (schema/auto, embedded by gen.js), read with this
// binary's version (kBinaryVersion: gen.js copies it from filter/src/version.h), parsed once. err: why it failed (the filter's
// start line reports it, S8b W1)
struct LadderOrder { policy::Types types; policy::Policy policy; bool ok = false; std::string err; };
inline LadderOrder LadderOrderParse(const std::string& tb, const std::string& pb, const std::string& version)
{
    LadderOrder o;
    o.ok = policy::parseTypes(tb, version, nullptr, o.types, o.err) && policy::parsePolicy(pb, o.types, o.policy, o.err);
    return o;
}
inline LadderOrder LadderOrderLoad(std::string_view id)
{
    std::string tb, pb, none;
    for (auto& f : policy::builtin::kFiles) (std::string_view(f.id) == "types" ? tb : std::string_view(f.id) == id ? pb : none) = f.bytes;
    LadderOrder o = LadderOrderParse(tb, pb, policy::builtin::kBinaryVersion);
    if (!o.ok) o.err = std::string(id) + ": " + o.err;
    return o;
}
inline const LadderOrder& LadderOrderOf(AutoPreset p)
{
    static const LadderOrder vis = LadderOrderLoad("visuals"), smo = LadderOrderLoad("smoothness");
    return p == AutoPreset::Smoothness ? smo : vis;
}
// the start report: "ok", or each failed built-in with its error (without a policy the ladder has no cost step and no half)
inline std::string LadderOrderReport()
{
    std::string r;
    for (AutoPreset p : { AutoPreset::Visuals, AutoPreset::Smoothness }) if (!LadderOrderOf(p).ok) r += (r.empty() ? "" : "; ") + LadderOrderOf(p).err;
    return r.empty() ? "ok" : "FAILED " + r;
}
// P676 (B1) / a15: the FG ladder's next per-frame-cost step = the policy's next down edge among the cost types (kCostCodes), from
// the tiers the taken code holds; the walk keeps fg.on, the running multiplier and the NR size (no path mid-video). base = Auto's
// plan this tick; trial(k) = Decide under Running.ladderUpCap k with the multiplier capped at the running one: an edge saves what
// its code's plan saves when it keeps the multiplier, the FG method and quality (else nothing: passed through, P809 0 -> 5).
// 0 = no cheaper graph at this multiplier (pinned values ignore the cap, so a pinned upscaler gives the same plan -> 0)
template <class Trial> inline int LadderCostNext(const LadderOrder& o, const Choice& base, int taken, Trial&& trial)
{
    if (base.multiplier < 2 || !o.ok) return 0;
    policy::State s; s.facts = { { "fg.on", 0, 0 }, { "fg.multiplier", 0, 0 }, { "nr.size", 0, 0 } };
    for (auto& c : kCostCodes) s.tier[c.type] = CostTier(c.type, taken);
    const policy::Answer a = policy::nextDown(o.types, o.policy, s, [&](const policy::Edge& e) {
        const Choice t = trial(CostCodeOf(e.type, e.to));
        const bool cheaper = t.multiplier == base.multiplier && t.fgMethod == base.fgMethod && t.fgQuality == base.fgQuality && t.predictedMs < base.predictedMs - 1e-6;
        const double saves = cheaper ? base.predictedMs - t.predictedMs : 0.0;
        return costs::Estimate{ saves, saves, costs::Confidence::Measured };
    });
    return a.edge.set() ? CostCodeOf(a.edge.type, a.edge.to) : 0;
}

}  // namespace pm

namespace pm::step {

// State of the plan across ticks (Auto thread). askQ: the apply asked while latched (the apply half sets it, PlanTick clears it)
struct PlanState {
    bool latch = false; int64_t latchTd = 0;           // P603: the swap behind the live rung; the teardown stamp it was set at
    LiveAccum acc; int64_t prevQ = 0, tdSeen = 0;      // P607: live-rung time summed over re-entries
    int64_t askQ = 0;
    LadderMultHold hold; LadderCapRead capRead;        // P707; P667: the cap Decide got
};
// Facts of one tick, each read once. dropped: the copier dropped the last plan since the last tick (P765); heldAsk: the pending
// ask the apply half last answered "same only after the holds" (P795: the latch does not yield to it)
struct PlanFacts {
    int64_t q; double freq;
    LadderPos pos; int cap, costAsk; bool costPending;   // the ladder word
    int64_t td;                                          // the last teardown stamp (0 = none yet)
    bool dropped, swapOpen, holdClear; int heldAsk;
    bool active; uint32_t fgRun; bool rung2Avail; const PushCoreSettings& applied;   // State's facts (types.h)
};
struct PlanIn { const Settings& s; const Source& src; const Display& d; const Costs& costs; const Gpu& g; };   // s.autoCap = the delivery cap
struct PlanOut {
    Choice choice; Settings asked; Running run;   // Decide's answer, the settings copy it saw (the hold in its cap), the Running it saw
    int runK = 0, costNext = 0;                   // the applied ask's graph k; the next cost code to publish (0 = none)
    SwapLatchEv latchEv = kLatchKept; bool retired = false; double liveOnMs = 0.0;   // the latch's line
    bool holdMoved = false, liftFits = false; int capRawWas = 0;
};

inline PlanOut PlanTick(PlanState& st, const PlanFacts& f, const PlanIn& in)
{
    PlanOut o;
    if (f.dropped) st.askQ = 0;
    // P607 (R-a): live-rung time accumulated across re-entries (kept through offs < 120 s, zeroed on a new graph: the next swap needs
    // 10 s on it); the first tick only starts the clock
    const bool liveOn = LadderLiveRungOn(f.pos);
    st.acc = LiveRungAccum(st.acc, liveOn, st.prevQ ? TickMs(f.q - st.prevQ, f.freq) : 0.0, f.td != st.tdSeen);
    st.prevQ = f.q; st.tdSeen = f.td;
    // P607 (R-b): an apply made while latched holds it; P681: a pending cost rung goes first (P795: a held lowering builds nothing)
    const SwapLatchTick lt = LadderSwapLatchTick(st.latch, liveOn, st.acc.onMs, f.swapOpen, f.td ? TickMs(f.q - f.td, f.freq) : -1.0, st.latch && f.td != st.latchTd,
        st.askQ ? TickMs(f.q - st.askQ, f.freq) : -1.0, f.costPending && !(f.heldAsk > 0 && f.heldAsk == f.costAsk), st.askQ != 0 || f.swapOpen);
    st.latch = lt.on; o.latchEv = lt.ev; o.retired = f.td != st.latchTd; o.liveOnMs = st.acc.onMs;
    if (lt.ev == kLatchSet) st.latchTd = f.td;
    if (lt.ev != kLatchKept) st.askQ = 0;
    o.run = State{ f.active, f.fgRun, f.applied, f.rung2Avail, st.latch, f.costAsk, f.cap }.running();
    // P707: the multiplier hold, latched at the ask; CAD-17: the running k = the applied ask's graph k. P713: Active gates the latch + clock
    o.runK = int(f.applied.multiplier);
    const int hw = st.hold.latched;
    st.hold = LadderMultHoldTick(st.hold, f.costAsk, f.costPending, o.runK, TickMs(f.q, f.freq), f.holdClear, f.active);
    o.holdMoved = st.hold.latched != hw;
    // CAD-22: one trial with the delivery cap and the hold but no ladder cap: does the half's lift fit (a k above the cap on Auto's
    // measured costs). The trial's swap verdict (P640 4) is gone: since CAD-24 it could not move the cap while a graph plays (counted)
    if (f.cap > 0 && f.active) {
        Settings ts = in.s; ts.autoCap = LadderMultHoldCap(in.s.autoCap, st.hold);
        const Choice tc = Decide(ts, in.src, in.d, in.costs, in.g, LiftTrial(o.run));
        o.liftFits = GraphMultOf(tc) > f.cap;
    }
    // CAD-24: while the latch holds with the cap on, the half's k is Auto's floor (Running.ladderFloor) and its cap: the latch keeps the merged cap
    o.capRawWas = st.capRead.raw;
    st.capRead = LadderCapReadOnce(in.s.autoCap, f.cap, st.latch && !o.run.ladderFloor, st.askQ != 0);
    o.asked = in.s; o.asked.autoCap = LadderMultHoldCap(st.capRead.resolved, st.hold);
    o.choice = Decide(o.asked, in.src, in.d, in.costs, in.g, o.run);
    // P676 (B1): trial Decide under the next ladder upscaler cap at the running multiplier -> the cost availability. P681/P721: no cost
    // code while any swap is open or the latch's own rebuild is asked; CAD-16: graph k against the running k
    if (LadderCostStepOpen(f.active, o.runK, GraphMultOf(o.choice), st.latch, st.askQ != 0, f.swapOpen)) {
        Settings ts = in.s; ts.autoCap = o.runK;
        o.costNext = LadderCostNext(LadderOrderOf(in.s.preset), o.choice, f.costAsk, [&](int k) { Running rt = o.run; rt.ladderUpCap = k; return Decide(ts, in.src, in.d, in.costs, in.g, rt); });
    }
    return o;
}

}  // namespace pm::step
