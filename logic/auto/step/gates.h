// pm::step, the Auto tick's small gates (a08): a method that did not start, the route term Decide sees while the route's state dwells, the
// content class Decide sees until a change settled, Neural Rendering Auto's hold until the next scene cut. Facts in (read once by the host),
// one pure step each, what to log and store out. No clock, lock, log or thread. RouteDwell and NrCutHold came word for word from the
// filter's Auto header.
#pragma once
#include <cstdint>
#include "../methods.h"                 // MethodOf
#include "../plan_types.h"              // Display
#include "window.h"                     // kParams
#include "ladder.h"                     // LadderPlanStale, UpgradeDidNotHold, AutoUpgradeHeldLadder (AutoGate)
#include "../../settings/settings.h"   // NrAutoPick
#include "../nr_cost.h"                 // NrSizeRank (IsUpgrade)

namespace pm {

// P583 (E): the held-frame route's arm / disarm counts for Auto only once that state held kRouteDwellMs (the 12-06 logs: the
// gate flapped every 2-7 s and every arm re-ran the stateless Decide). Until then the measured-cost path's pacing applies.
constexpr double kRouteDwellMs = 10000.0;
// P583 (E): FG quality as an "up is better" rank for the lateral rule (VFG and PushFlow only; other methods: -1 = no lateral)
inline int LateralRank(const PushCoreSettings& a)
{
    const FgMethod m = MethodOf(a.fgBackend);
    return m == FgMethod::Vfg ? int(a.vfgQuality) : m == FgMethod::PushFlow ? int(a.fgTier) : -1;
}
inline bool IsUpgrade(const PushCoreSettings& from, const PushCoreSettings& to)
{
    return to.multiplier > from.multiplier || (to.sr && (!from.sr || to.srQuality > from.srQuality || (to.multiplier >= from.multiplier && LeavesLastResort(from.srMethod, to.srMethod)))) || (to.nr && !from.nr) ||
           (to.nr && from.nr && NrSizeRank(int(to.nrSize)) > NrSizeRank(int(from.nrSize))) ||   // NRS7: a larger NR work size
           (to.multiplier == from.multiplier && to.fgBackend == from.fgBackend && (to.vfgQuality > from.vfgQuality || to.fgTier > from.fgTier || (from.fgLite && !to.fgLite)));
}
// P583 (E): a lateral trade at the same multiplier and method: the FG quality one way and the upscaler's level the other
// (q1 L3 -> q0 L4 and back: IsUpgrade counted both directions as an upgrade). Applies only on an input change, a content
// settle, or while the running plan is over budget (the admission stepped down or rung 2 carries it); never from "room for
// more" and never on a route arm alone.
inline bool LateralTrade(int fromQ, int toQ, int fromL, int toL)
{
    return (toQ > fromQ && toL < fromL) || (toQ < fromQ && toL > fromL);
}
inline bool LateralApplies(bool inputs, bool contentSettle, bool overBudget) { return inputs || contentSettle || overBudget; }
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

// the route's verdicts on a tick, both hosts (lifted from the filter's tick and the mpv engine): due = an arm / disarm switch (decide
// again); grew = the counted term grew and Auto may step down (Smoother Auto, no forced multiplier, no input change); take = a growth
// nothing decides (a fixed Smoother or a forced multiplier) is counted at once; stays = a disarm (gone) with no input change and no
// other due step (the filter's NR switch-off, the mpv engine's content handover) keeps the choice. An input change decides its own way.
struct RouteVerdicts { bool due, grew, take, stays; };
inline RouteVerdicts RouteVerdictsOf(bool switched, bool grown, bool smootherAuto, bool forced, bool inputs, bool gone = false, bool otherDue = false)
{ const bool grew = grown && smootherAuto && !forced && !inputs; return { switched, grew, grown && !grew && !inputs, gone && !inputs && !otherDue }; }
// lifted from the tick: lateral = the P583 trade (same multiplier and method, both upscaled, FG quality and VSR level opposite ways);
// up = an upgrade that is neither a growth step-down nor lateral
struct PlanMove { bool lateral, up, multiplier; };   // S6a: multiplier = the plan moves the FG multiplier (up or down) off the running graph's
inline PlanMove PlanMoveOf(const PushCoreSettings& cur, const PushCoreSettings& next, bool growStep)
{
    const bool lateral = !growStep && next.multiplier == cur.multiplier && next.fgBackend == cur.fgBackend && next.sr && cur.sr &&
                         LateralRank(cur) >= 0 && LateralTrade(LateralRank(cur), LateralRank(next), int(cur.srQuality), int(next.srQuality));
    return { lateral, !growStep && !lateral && IsUpgrade(cur, next), next.multiplier != cur.multiplier };
}
// lifted from the tick (values: kParams data): a graph whose upgrade did not hold is barred for a while (the route's and the cost path's
// check); the measured-cost path waits on a young graph, after a recent cost change, and for an upgrade over the budget's share or barred
inline bool FailedUpgradeBarred(bool failed, double sinceMs) { return failed && sinceMs < kParams.failedUpgradeBarMs; }
struct CostWaitFacts { double sinceGraphMs; bool costChanged; double sinceCostMs; bool up; double predictedMs, budgetMs; bool failed; double sinceFailedMs; };
inline bool CostPathWaits(const CostWaitFacts& f)
{
    return f.sinceGraphMs < kParams.graphWaitMs || (f.costChanged && f.sinceCostMs < kParams.costChangeWaitMs) ||
           (f.up && (f.predictedMs > f.budgetMs * kParams.upgradeBudgetFrac || FailedUpgradeBarred(f.failed, f.sinceFailedMs)));
}
// P583 (E): until an arm / disarm held kRouteDwellMs, Decide sees the route term Auto last settled on. counted: the route counts now;
// seenCounted: what the last settled choice counted. True: Decide sees the settled term, not the live one. Steps the dwell every tick
struct RouteTermFacts { bool counted, seenCounted; double nowMs; };
// the same dwell's verdict on the tick: an arm / disarm (switchOrGone) not yet held that long is not taken; an input change decides at once
inline bool RouteDwellHolds(bool dwellOk, bool inputs, bool switchOrGone) { return !dwellOk && !inputs && switchOrGone; }
// a09 (d): the path that applies a plan differing from the running graph, in the tick's order: the route's own switch (no input
// change), a growth step-down, Neural Rendering's switch-off at the cut (no input change), a held ladder lowering that lands; None =
// the regular way (the measured-cost path, or the input change). The filter's apply chain and the decision record (AutoWhyOf) read it
enum class ApplyPath { None, Route, Grow, NrCut, HeldEnd };
inline ApplyPath ApplyPathOf(bool inputs, bool routeDue, bool growStep, bool nrDue, bool heldEnd)
{ return !inputs && routeDue ? ApplyPath::Route : growStep ? ApplyPath::Grow : nrDue && !inputs ? ApplyPath::NrCut : heldEnd ? ApplyPath::HeldEnd : ApplyPath::None; }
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

// The base input change: the settings, the display or the source's frame rate moved since the applied plan. One rule, two readers in the
// tick: the NR hold (CapChange::Apart: the delivery cap is re-resolved later in the tick, its change is no input there) and the apply
// half (CapChange::Counts). fpsMoved: the source's rate left the applied one's band (the host's SourceMoved)
enum class CapChange { Counts, Apart };
inline bool InputMoved(const Settings& s, const Settings& applied, const Display& d, const Display& appliedD, bool fpsMoved, CapChange cap)
{
    return (cap == CapChange::Counts ? !(s == applied) : !SameExceptCap(s, applied)) || !(d == appliedD) || fpsMoved;
}
// The cap alone moved: an input where the cap counts, none where it is apart (the source's rate is the callers' term). Two readers in the
// apply half: no new try of the hold flags' swap (P464), and CapOnlyInput
inline bool CapAlone(const Settings& s, const Settings& applied, const Display& d, const Display& appliedD) { return InputMoved(s, applied, d, appliedD, false, CapChange::Counts) && !InputMoved(s, applied, d, appliedD, false, CapChange::Apart); }
// P756: the cap's change is the only input (a ladder cap lift): no ladder ask and no source move of any kind (the whole SourceMoved mask:
// rate or seen cadence). Held like no input while the ladder is off full, and no fresh start of the swap tries
inline bool CapOnlyInput(bool capAlone, bool askInput, int sourceMoved) { return capAlone && !askInput && sourceMoved == 0; }
// P464 (lifted from the apply's end): an input other than the cap alone lets the holds-only swap be tried (and its deferral logged) again
inline bool HoldsSwapFresh(bool inputsBase, bool capAlone) { return inputsBase && !capAlone; }
// The anime upscaler runs (the tick shows its model and time, else none): the stats answered, the core has the feature, a model of the table, a time measured
inline bool AnimeSrRuns(bool stats, bool feature, uint32_t model, double ms) { return stats && feature && model < uint32_t(kAnimeSrModels) && ms > 0; }
// The core's held share counts (for the log only): the core has held frames, the test runs on this graph and has seen kParams' floor of frames
inline bool HeldShareCounts(bool feature, bool active, uint32_t tested) { return feature && active && tested >= kParams.heldShareMinTested; }

// The running graph is steady: playback active, and no reload, pending settings or fault stands. The apply half applies only then (legacy
// and an output-health incident are its own terms beside it); the route watch counts only then a read of the running full graph: the stats
// answered and carry the route's cost (a reload's warm-up reports the route not armed: never taken for a disarm)
struct GraphFacts { bool active, reloading, settingsPending, faulted; };
inline bool GraphSteady(const GraphFacts& g) { return g.active && !g.reloading && !g.settingsPending && !g.faulted; }
inline bool RouteReadValid(bool stats, bool hasRouteCost, const GraphFacts& g) { return stats && hasRouteCost && GraphSteady(g); }

// The artifact meter (shadow mode) samples only while a rule it would key is on Auto; W3c-2: and while Neural Rendering is on its Auto
// (the meter's cut-closed shots are its hold's cut signal at 1x)
inline bool MeterInPlay(const Settings& s)
{
    return s.enable && (s.cleanUp == kAuto || s.cleanUp == kNrAuto || s.deband == kAuto || s.vsrStyle == VsrStyle::Auto || s.hdrBoost == HdrBoost::Auto);
}

// PushFlow's speed test: with frame generation, when PushFlow is the method or on a weak GPU with PushFlow installed (there the test
// decides PushFlow against FSR FG, so it also runs on the cold start with FSR FG first)
inline bool WeakWithPushFlow(const Gpu& g) { return IsWeakGpu(g.family, g.name) && g.has(kCapPushFlow); }
struct SpeedTestFacts { int multiplier; FgMethod method; bool weakPf; };
inline bool SpeedTestDue(const SpeedTestFacts& f) { return f.multiplier >= 2 && (f.method == FgMethod::PushFlow || f.weakPf); }

// CAD-11 (pm::reload::SwapKeepsRunning): Auto's plan whose seamless swap was refused or failed backs off and is tried again, kTries in all.
// Back-off 5 s doubling (5, 10 s; 3 tries span ~15 s plus Auto's own measured-cost waits): a swap open measured 1.8-16 s
// (CAD-10, P259), Busy clears at the running swap's retire and a retired graph's memory at its quiet close; a refusal lasting
// past that is the card's state, not a moment. S2e: the state's one home (the host keeps it under its Auto lock; AutoGate reads a copy)
struct SwapRetry {
    static constexpr int kTries = 3;
    static constexpr double kBackoffMs = 5000.0;
    uint64_t key = 0; int tries = 0; double nextMs = 0; bool asked = false;
    void Fail(uint64_t k, double nowMs) { tries = k == key ? tries + 1 : 1; key = k; nextMs = nowMs + kBackoffMs * double(1 << (tries - 1)); asked = false; }
    // true = this plan waits (backing off, or given up after kTries); another plan is never held
    bool Holds(uint64_t k, double nowMs) const { return tries > 0 && k == key && (tries >= kTries || nowMs < nextMs); }
    // Auto's gate, one call: an input change starts the tries afresh (also for a plan given up on); Hold = the plan waits;
    // CAD-13 Due = its back-off ran out: the plan (already chosen, its cost passed Decide; only the swap failed) is asked again
    // as its own input, once per failure (no measured-cost upgrade gate: that one is for new upgrades); None = no retry state.
    // CAD-14: the gate does not consume Due; Asked(k, true) does when the plan is handed over (Auto's apply), Asked(k, false)
    // re-arms it when the plan was dropped before it ran (P765 swap-start drop), so a later skip on the tick does not lose it
    // S6a (user card 12-13 14:5x "Hold steady"): while the back-off runs with a try left, a plan that moves the FG multiplier (up or
    // down) waits too, whatever its key; after the back-off or the last try Auto decides as before
    enum class Gate { None, Hold, Due };
    // S6b: the wait's end (0 = no wait: no failure, or the last try spent); the host publishes it lock-free for the delivery thread
    double WaitEndMs() const { return tries > 0 && tries < kTries ? nextMs : 0.0; }
    double WaitStartMs() const { return WaitEndMs() > 0 ? nextMs - kBackoffMs * double(1 << (tries - 1)) : 0.0; }   // S6c: the failure that started it
    bool Waits(double nowMs) const { return nowMs < WaitEndMs(); }
    bool HoldsMove(bool multiplierMoves, double nowMs) const { return multiplierMoves && Waits(nowMs); }   // S6c: the one hold term (At, AutoGate's step back)
    // S6c: the upgrade watch's clock (ms since the upgrade) without the part the wait held: a held step back is taken after the wait
    double WatchMs(double upSinceMs, double nowMs) const { const double s = nowMs - upSinceMs > WaitStartMs() ? nowMs - upSinceMs : WaitStartMs(), e = nowMs < WaitEndMs() ? nowMs : WaitEndMs(); return e > s ? upSinceMs - (e - s) : upSinceMs; }
    Gate At(uint64_t k, double nowMs, bool inputChange, bool multiplierMoves = false)
    {
        if (inputChange) *this = {};
        if (Holds(k, nowMs) || HoldsMove(multiplierMoves, nowMs)) return Gate::Hold;
        return tries == 0 || k != key || asked ? Gate::None : Gate::Due;
    }
    void Asked(uint64_t k, bool on) { if (k == key) asked = on; }
    bool operator==(const SwapRetry&) const = default;
};

// a10 (S2b): the 1 s Auto tick's exits in its order (its 13 early `continue`s, then the apply) as one pure step. The host fills what each
// gate reads as it computes it (an unreached gate keeps its passing default); S2d: the staleness, upgrade watch, same-graph leave and
// upgrade hold are ruled here from their facts; S2e: the swap retry too, on a copy of its state (a display move is never held). a12: it
// decides: the host asks it at each gate on the facts filled so far and acts on its exit. NrKeepDue: Neural Rendering's switch-off at the cut keeps all else (W3c-2)
enum class AutoExit : uint8_t { Unset, Quick, NoDisplay, NotSteady, Dropped, Stale, UpgradeBack, RouteStays, SameLeave, Lateral, UpgradeHeld, RetryHold, RouteBarred, CostWaits, Apply };
struct AutoFacts {
    bool quick = false, display = true; GraphFacts graph{ true, false, false, false }; bool legacy = false, health = false, dropped = false;
    LadderWord tickWord{}, nowWord{}; bool upArmed = false; double upSinceMs = 0.0; LadderPos upPos{}; bool upBackMoves = false;   // the tick's word read, the stale gate's read; the upgrade watch; S6c: the step back's PlanMove.multiplier
    bool inputs = false, gone = false, routeDue = false, grown = false, smootherAuto = false, growStep = false, nrDue = false, same = false, heldEnd = false;
    bool lateral = false, contentChange = false, overNow = false, up = false, capOnlyInput = false, askLowered = false, inputsBase = false, partSame = true;
    SwapRetry retry{}; uint64_t retryKey = 0; double retryNowMs = 0.0; bool displayMoved = false, multiplierMoves = false;   // S2e: the retry state as the tick read it (before its At); S6a: PlanMove.multiplier
    bool swapOpen = false, preHoldSame = false; int64_t appliedEpoch = -1; int appliedAsk = 0;   // S3b: the ladder's cost-seen view (a swap open, the plan before the holds, the last apply's epoch and ask)
    bool rateSame = false; int latched = 0;   // S3c: the same-graph store's view (the playback rate as Auto last saw it, the hold's latch)
    int capRaw = 0, capResolved = 0; bool planUser = false, capAlone = false, holdsViaSwap = false;   // S3c: the apply's plan terms (the cap Decide got, the user's own change, the cap alone moved, the hold flags ride a swap)
    bool failed = false; double sinceFailedMs = 0.0; CostWaitFacts cost{};
};
inline bool NrKeepDue(bool inputs, bool routeDue, bool growStep, bool nrDue) { return ApplyPathOf(inputs, routeDue, growStep, nrDue, false) == ApplyPath::NrCut; }
// S2f: the two input terms of the upgrade hold and the swap retry, one rule the host and AutoGate both read. capOnly (P756): a cap-only
// input, a lowered ladder ask with no other input or a held lowering's end does not lift the hold off full; fresh (CAD-12): an input other
// than the cap alone starts the swap tries afresh (before the hold, so a held plan asked again applies)
struct InputTerms { bool capOnly, fresh; };
inline InputTerms InputTermsOf(const AutoFacts& f) { return { f.capOnlyInput || (f.askLowered && !f.inputsBase) || f.heldEnd, f.inputsBase && !f.capOnlyInput }; }
// S3a: the tick's output (as TickOut): the exit and the state the host carries: the swap retry after its gate (the facts' copy when the
// gate is not reached; Asked at an apply of a due plan), its gate, and costChanged = the measured-cost path's 20 s restart (the host's stamp);
// S3b: routeTake = the tick takes the route's reading as seen (the host's RouteSeen::Take); ladSeen = the ladder's cost-seen word: Store
// ladSeenWord on the same graph (P690/P795), Unhold a held answer once the plan differs (the host's compare-exchange); heldAsk = the held ask after it;
// S3c: sameStore = the R-RATE1 store of the running graph for this rate (LadderSameGraphTick on the same graph); plan = the exit's plan
enum class LadderSeenAct : uint8_t { None, Store, Unhold };
// S3c: the plan an exit hands over (as TickOut's Plan). set: Back = the graph before the upgrade, Next = the tick's plan, Choice = the choice
// and content key only (the same graph), Content = the content key only (a kept lateral); the graphs, choice and key are the host's values.
// Back and Next assign appliedEpoch/Ask, pendAsk/pend, cap, holdsOnly; Back assigns noSwap; Next also assigns pendEpoch, user and the
// apply's cost-seen word, and sets noSwap only when true; holdsFresh (Next) resets the hold flags' swap state only when true
enum class AutoPlanSet : uint8_t { None, Back, Next, Choice, Content };
struct AutoPlan {
    AutoPlanSet set = AutoPlanSet::None; int64_t appliedEpoch = -1; uint32_t pendEpoch = 0; int appliedAsk = 0, pendAsk = 0, cap = 0; uint64_t seenWord = 0;
    bool pend = false, user = false, noSwap = false, holdsFresh = false, holdsOnly = false;
    bool operator==(const AutoPlan&) const = default;
};
struct AutoOut {
    AutoExit exit = AutoExit::Unset; SwapRetry retry{}; SwapRetry::Gate retryGate = SwapRetry::Gate::None; bool costChanged = false, routeTake = false, sameStore = false;
    LadderSeenAct ladSeen = LadderSeenAct::None; uint64_t ladSeenWord = 0; int heldAsk = 0; AutoPlan plan{};
    bool operator==(const AutoOut&) const = default;
};
inline AutoOut AutoGate(const AutoFacts& f)
{
    AutoOut o; o.retry = f.retry;
    const auto out = [&o](AutoExit e, bool cost = false, bool take = false) { o.exit = e; o.costChanged = cost; o.routeTake = o.routeTake || take; return o; };
    if (f.quick) return out(AutoExit::Quick);
    if (!f.display) return out(AutoExit::NoDisplay);
    if (!GraphSteady(f.graph) || f.legacy || f.health) return out(AutoExit::NotSteady);
    if (f.dropped) return out(AutoExit::Dropped);
    const LadderWord& t = f.tickWord; const LadderWord& n = f.nowWord;
    const auto plan = [&](AutoPlanSet s) { AutoPlan& p = o.plan; p.set = s; p.appliedEpoch = t.epoch; p.appliedAsk = t.costPending ? t.costAsk : 0; p.pendAsk = t.costAsk; p.pend = t.costPending; return &p; };
    if (LadderPlanStale(t.epoch, t.cap, t.costAsk, t.costPending, n.epoch, n.cap, n.costAsk, n.costPending)) return out(AutoExit::Stale);
    // S6b/S6c: inside a failed swap's retry wait a step back that moves the multiplier waits (the tick goes on to the later gates) unless no
    // generated frames are left; its watch's clock stops for the wait (the user's card: the level steady until the retry finishes, then decided)
    const bool backWaits = f.upBackMoves && !StepBackInPlace(f.upPos.level);
    if (UpgradeDidNotHold(f.upArmed, backWaits ? f.retry.WatchMs(f.upSinceMs, f.retryNowMs) : f.upSinceMs, f.upPos) && !f.retry.HoldsMove(backWaits, f.retryNowMs)) { plan(AutoPlanSet::Back)->noSwap = StepBackInPlace(f.upPos.level); return out(AutoExit::UpgradeBack, true); }   // P259: in place only with no generated frames left
    const RouteVerdicts rv = RouteVerdictsOf(f.routeDue, f.grown, f.smootherAuto, false, f.inputs, f.gone, f.nrDue); const bool route = f.routeDue || f.grown || f.gone;
    o.routeTake = rv.take || (rv.grew && !f.growStep);   // a growth nothing decides, or one Decide keeps: taken at once
    if (rv.stays) return out(AutoExit::RouteStays, true, true);
    if (f.same) {   // P718: the same-graph tick always ends there (LadderSameGraphTick's leave)
        const int code = t.costPending ? t.costAsk : 0; const bool held = code > 0 && LadderCostHeldNow(true, f.preHoldSame);
        o.ladSeen = LadderSeenAct::Store; o.heldAsk = held ? code : 0;
        o.ladSeenWord = LadderCostSeenPack({ t.epoch, code, LadderCostSameNow(true, f.swapOpen, t.epoch, f.appliedEpoch), LadderCostAppliedNow(t.epoch, code, f.appliedEpoch, f.appliedAsk), held });
        o.sameStore = LadderSameGraphTick(f.inputs, f.rateSame, LadderLiveRungOn(t.pos), t.cap, t.costAsk, f.latched).store;
        o.plan.set = AutoPlanSet::Choice; return out(AutoExit::SameLeave, false, route);
    }
    o.ladSeen = LadderSeenAct::Unhold;   // P795: the plan differs: a held answer is taken back
    if (f.lateral && !LateralApplies(f.inputs || f.heldEnd, f.contentChange, f.overNow)) { o.plan.set = AutoPlanSet::Content; return out(AutoExit::Lateral, false, route); }
    if (AutoUpgradeHeldLadder(f.up, f.inputs || f.heldEnd, InputTermsOf(f).capOnly, t.pos)) return out(AutoExit::UpgradeHeld);
    if (!f.displayMoved) o.retryGate = o.retry.At(f.retryKey, f.retryNowMs, InputTermsOf(f).fresh, f.multiplierMoves);
    if (o.retryGate == SwapRetry::Gate::Hold) return out(AutoExit::RetryHold);
    const ApplyPath path = ApplyPathOf(f.inputs, f.routeDue, f.growStep, f.nrDue, f.heldEnd);
    if (path == ApplyPath::Route && FailedUpgradeBarred(f.failed, f.sinceFailedMs)) return out(AutoExit::RouteBarred, false, true);
    const bool regular = path == ApplyPath::None && !f.inputs && o.retryGate != SwapRetry::Gate::Due && !f.partSame;   // the measured-cost path
    if (regular && CostPathWaits(f.cost)) return out(AutoExit::CostWaits);
    if (o.retryGate == SwapRetry::Gate::Due) o.retry.Asked(f.retryKey, true);   // CAD-14: the due plan is handed over
    AutoPlan& p = *plan(AutoPlanSet::Next); p.pendEpoch = t.epoch; p.seenWord = LadderCostSeenPack({ t.epoch, p.appliedAsk, false, p.appliedAsk > 0 });   // P690/P694: the apply's own word
    p.cap = LadderCapCarried(f.capRaw, f.capResolved); p.user = f.planUser; p.noSwap = f.displayMoved; p.holdsFresh = HoldsSwapFresh(f.inputsBase, f.capAlone); p.holdsOnly = f.holdsViaSwap;
    return out(AutoExit::Apply, regular || path == ApplyPath::Route || path == ApplyPath::Grow || path == ApplyPath::NrCut, true);
}

}  // namespace pm::step
