// The filter's 1 s Auto tick past its stations (routes/dshow/src/facts_builder.cpp AutoLoop), phase 2 of two (row e04b): pure. Phase 1
// (the host) reads its inputs once, the shared ones in one Auto-lock hold; this step runs inside that hold, asks AutoGate ONCE on the
// full facts (every exit reads only facts filled before its gate) and returns the plan, the values the host's lines name and the
// state the host writes back by exit (apply). The host's stores past each exit are its tiers: Stale < UpgradeBack < RouteStays < SameLeave.
#pragma once
#include "gates.h"   // AutoGate, the route verdicts, PlanMoveOf, the keeps' facts
#include "keeps.h"   // pm::Keep, HoldsKeep

namespace pm::step {

// the frame generation part of a graph's settings as Decide's terms (method, multiplier, quality) for the growth rule
inline Choice FgOf(const PushCoreSettings& p)
{
    Choice x; x.multiplier = int(p.multiplier); x.fgMethod = MethodOf(p.fgBackend); x.fgQuality = CoreFgQuality(x.fgMethod, p);
    return x;
}
// E04-16: the tick's settings read: a serial change, or settingsReadTicks station visits since the last read (another writer without a
// serial bump); an Auto run starts unread (SettingsSeen{}: its first visit reads, a save before StartAuto included). The host keeps what comes back
struct SettingsSeen { uint32_t serial = 0, sinceRead = kParams.settingsReadTicks; bool read = false; };
inline SettingsSeen SettingsReadStep(const SettingsSeen& was, uint32_t serial, uint32_t every = kParams.settingsReadTicks) { const uint32_t since = was.sinceRead + 1; const bool read = serial != was.serial || since >= every; return { read ? serial : was.serial, read ? 0u : since, read }; }
struct TickKey { uint64_t retryKey = 0; bool failed = false; double sinceFailedMs = 0.0; };   // the host's graph key facts of the plan
template <class P> struct AutoTickIn {
    AutoFacts af;                                   // the stations' facts, the tick word, LadNow, the upgrade watch, the swap retry
    Settings s, appliedS; Display d, appliedD; int moved = 0;   // the inputs and what Auto last took (pm::SourceMoved)
    P cur{}, next{}, beforeUpgrade{}; Choice c{}, runChoice{};  // the running graph, the plan (ToCore), the graph before an upgrade
    const P* recall = nullptr; Choice recallChoice{};           // R-RATE1: the graph this rate ran before (the host's lookup), if any
    WalkPolicy walk{ policy::Ref{} }; int ladAskActed = 0, ladHeldAsk = 0; bool ladSwapLatch = false;
    uint32_t rateSerial = 0, rateSeen = 0; int capKeepFor = 0, liveMax = 0; uint32_t animeMethod = 0; bool nrDue = false;
    RouteSeen::Due routeKind = RouteSeen::Due::None; bool routeCounted = false; RouteDwell dwell{}; double nowMs = 0.0;
    bool holdsSwapOk = false;                       // pm::reload::HoldsOnlyRoute says Swap
    bool freed = false;                             // the film broke since Auto's last word on the count (count.h Since)
};
template <class P> struct AutoTickOut {
    AutoFacts af; AutoOut o; P next{}; Choice c{}, cTake{};   // cTake: the choice as the inputs are taken (after the cap keeps)
    bool askInput = false, recalled = false, dwellOk = false, dwellHeld = false, routeGrew = false, growSame = false;
    KeepOut<P> held{}, st{}, rk{}; HoldsKeepOut hk{}; PlanMove move{}; ApplyPath path = ApplyPath::None;
    int capKeepFor = 0, ladAskActed = 0; uint32_t rateSeen = 0; RouteDwell dwell{}; RouteSeen::Due routeKind = RouteSeen::Due::None;
};
template <class P, class Key> inline AutoTickOut<P> AutoTick(AutoTickIn<P> in, const Key& keyed)
{
    AutoTickOut<P> t; AutoFacts& af = t.af; af = in.af; const LadderWord& w = af.tickWord;
    const bool displayMoved = !(in.d == in.appliedD);
    af.upBackMoves = PlanMoveOf(in.cur, in.beforeUpgrade, false).multiplier; af.retryNowMs = in.nowMs;   // S6b: one clock for the wait (UpgradeBack and the retry)
    // P690/P756: a pending ladder ask that moved is an Auto input (a fresh down ask, or the recovery's lowered ask); with nothing pending it is followed silently
    const bool inputsBase = af.inputsBase = InputMoved(in.s, in.appliedS, in.d, in.appliedD, (in.moved & kFpsMoved) != 0, CapChange::Counts);
    af.askLowered = LadderAskLowered(in.walk, w.costAsk, in.ladAskActed, w.costPending);
    t.askInput = LadderAskInput(w.costAsk, in.ladAskActed, w.costPending);
    const bool inputs = inputsBase || t.askInput || (in.moved & (kSeenMoved | kLostMoved));
    t.ladAskActed = inputs || !t.askInput ? w.costAsk : in.ladAskActed;
    af.capAlone = CapAlone(in.s, in.appliedS, in.d, in.appliedD); af.capOnlyInput = CapOnlyInput(af.capAlone, t.askInput, in.moved);
    // R-RATE1 (P713 d): back at a rate this playback ran before, same settings and display: its graph again (measured there)
    if (RateRecallAsks(inputsBase, in.rateSerial != in.rateSeen, in.s == in.appliedS && !displayMoved, w.costAsk, af.latched) && in.recall)
        in.next = *in.recall, in.c = in.recallChoice, t.recalled = true;
    P& next = in.next; Choice& c = in.c; const P preHold = next;   // P795: the plan before Auto's holds
    // R3: the keeps are ONE step (pm::Keep): the cap keeps, the route keep and the NR keep; the running choice read once
    KeepFacts<P> kf{ in.cur, in.runChoice, in.s }; kf.cap = in.s.autoCap; kf.capApplied = in.appliedS.autoCap; kf.capKeepFor = in.capKeepFor; kf.liveMax = in.liveMax; kf.animeMethod = in.animeMethod; kf.lost = (in.moved & kLostMoved) != 0;
    t.held = Keep(kCapHeld, kf, next, c); t.capKeepFor = kf.capKeepFor = t.held.capKeepFor;
    t.st = Keep(kCapStep, kf, next, c); if (t.st.kept) t.capKeepFor = t.st.capKeepFor;
    t.rateSeen = inputs ? in.rateSerial : in.rateSeen; t.cTake = c;   // an input takes the rate as seen
    // P583 (E): an arm / disarm counts only once the gate's state held kRouteDwellMs; an input change still decides at once
    t.routeKind = in.routeKind; t.dwell = in.dwell; t.dwellOk = t.dwell.Settled(in.routeCounted, in.nowMs);
    if ((t.dwellHeld = RouteDwellHolds(t.dwellOk, inputs, t.routeKind == RouteSeen::Due::Switch || t.routeKind == RouteSeen::Due::Gone))) t.routeKind = RouteSeen::Due::None;
    const RouteVerdicts rv = RouteVerdictsOf(t.routeKind == RouteSeen::Due::Switch, t.routeKind == RouteSeen::Due::Grew, in.s.smoother == kAuto, false, inputs, t.routeKind == RouteSeen::Due::Gone, in.nrDue);
    t.routeGrew = rv.grew;
    af.inputs = inputs; af.gone = t.routeKind == RouteSeen::Due::Gone; af.routeDue = rv.due; af.nrDue = in.nrDue; af.grown = t.routeKind == RouteSeen::Due::Grew; af.smootherAuto = in.s.smoother == kAuto;
    t.hk = HoldsKeep(in.cur, next, inputs, in.holdsSwapOk);   // P258 / P260: hold flags alone never rebuild mid-play
    t.growSame = SameGraph(next, in.cur); af.growStep = rv.grew && !t.growSame && RouteGrowthApplies(FgOf(in.cur), FgOf(next));
    // P583 (E): a route switch re-decides the multiplier only; W3c-2: a released NR switch-off changes Neural Rendering only
    kf.nrDue = in.nrDue;
    if (rv.due && !inputs) { kf.due = true; t.rk = Keep(kRouteKeep, kf, next, c); }
    if (NrKeepDue(inputs, rv.due, af.growStep, in.nrDue)) { kf.due = true; Keep(kNrOffKeep, kf, next, c); }
    af.same = SameGraph(next, in.cur); af.preHoldSame = SameGraph(preHold, in.cur); af.rateSame = t.rateSeen == in.rateSerial;
    af.heldEnd = LadderHeldEndBypass(in.ladHeldAsk, w.costAsk, w.costPending, !af.same, inputs, in.ladSwapLatch);   // P809
    t.move = PlanMoveOf(in.cur, next, af.growStep); af.lateral = t.move.lateral; af.up = t.move.up; af.multiplierMoves = t.move.multiplier;
    af.overNow = (af.nowWord.pos.level > 0 || af.nowWord.pos.rung2On) && LateralRank(next) < LateralRank(in.cur);   // over budget admits only a lowering trade
    const TickKey k = keyed(next, af.up); af.retryKey = k.retryKey; af.failed = k.failed; af.sinceFailedMs = k.sinceFailedMs;
    af.displayMoved = displayMoved; af.partSame = SameGraph(GraphPart(next), GraphPart(in.cur));
    t.path = ApplyPathOf(inputs, rv.due, af.growStep, in.nrDue, af.heldEnd);
    af.cost.up = af.up; af.cost.predictedMs = c.predictedMs; af.cost.budgetMs = c.budgetMs; af.cost.failed = af.failed; af.cost.sinceFailedMs = af.sinceFailedMs;
    af.cost.freed = in.freed && af.multiplierMoves;   // quality alone waits its time also here: a seek shows one change of the graph at the most
    af.planUser = !SameExceptCap(in.s, in.appliedS); af.holdsViaSwap = t.hk.swap;
    t.o = AutoGate(af); t.next = next; t.c = c;
    return t;
}

}  // namespace pm::step
