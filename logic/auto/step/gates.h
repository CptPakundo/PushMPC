// pm::step, the Auto tick's small gates (a08): a method that did not start, the route term Decide sees while the route's state dwells, the
// content class Decide sees until a change settled, Neural Rendering Auto's hold until the next scene cut. Facts in (read once by the host),
// one pure step each, what to log and store out. No clock, lock, log or thread. RouteDwell and NrCutHold came word for word from the
// filter's Auto header.
#pragma once
#include <algorithm>
#include <cstdint>
#include <string_view>
#include "../../../base/utf8.h"         // stored::Bytes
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
// W3c-2: the filter's Auto tick feeds it (routes/dshow/src/facts_builder.cpp AutoLoop: the cut count, the Step call, the apply-now clamp).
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

// What this GPU turned out not to run: out of what Auto may pick
inline void StrikeCaps(Gpu& g, uint32_t caps, const std::wstring& why)
{
    g.available &= ~caps; g.srWaysLost |= caps & PUSHCORE_SRLOST_WAYS;
    for (uint32_t c = 0; c < kCapCount; ++c) if (caps >> c & 1u) g.reason[c] = why;
}

// The upscaler the running graph lost while the file plays (PushCoreStats.srLost: capability bits, said at a cut). The first loss of a file takes it out of what
// Auto may pick (Strike) and asks for one new plan, the next choice; a later one asks for nothing: the plain resize the core shows stays. Kept over a pause, a
// seek and every new graph of the file (the host keeps it where those do not reach), never stored: as an upscaler that fails at open.
// An optional way to enlarge that did not start (PUSHCORE_SRLOST_WAYS) goes the same road, so no plan pays for it; it is no upscaler: one may still stop after it
struct LostUpscalers {
    enum class Say { Nothing, Replace, Stays };
    uint32_t struck = 0, seen = 0;
    Say Take(uint32_t lost)
    {
        const uint32_t fresh = lost & ~seen; seen |= lost;
        if (!fresh || ((fresh & ~PUSHCORE_SRLOST_WAYS) && (struck & ~PUSHCORE_SRLOST_WAYS))) return fresh ? Say::Stays : Say::Nothing;
        struck |= fresh; return Say::Replace;
    }
    // the upscaler of a core method (PUSHCORE_SR_METHOD_*) is struck: a graph that runs it waits for its replacement
    bool Has(uint32_t method) const { const uint32_t cap = UpRowOf(UpscalerOfCore(method)).cap; return cap < kCapCount && (struck >> cap & 1u); }
    Say Take(const PushCoreStats& st, bool ok) { return Take(ok ? st.srLost : 0u); }
    static constexpr const wchar_t* kWhy = L"stopped while this file played";
    void Strike(Gpu& g) const { StrikeCaps(g, struck, kWhy); }
    // the status text's part, every host's, behind its own: which upscaler stopped, or that the plain resize stays (both choices stopped); "" while none has
    std::wstring Status() const
    {
        if (seen & ~struck) return L"; upscaler: plain resize (the next choice stopped too)";
        for (const UpRow& r : kUpRows) if (r.cap < kCapCount && (struck >> r.cap & 1u)) return std::wstring(L"; ") + r.name + L": " + kWhy;
        return {};
    }
    static const char* Line(Say s)   // the one log line of a loss, every host's
    { return s == Say::Replace ? "Auto: the upscaler stopped while the file plays, or its optional way did not start: the next choice takes its place, not offered again for this file" :
             "Auto: the upscaler that took over stopped too: the plain resize stays for this file"; }
};

// Grain removal is on, and the picture keeps its grain: the film's could not be measured (PushCoreStats.grainNoLevels),
// or the plan took it off (Choice.grainKept). Take: a tick's reading; true = the first time of either in this film, one log line (Line). Status: behind a host's
// own status text, while it holds
struct GrainKept {
    std::wstring now; bool bare = false, planned = false;   // which of the two was told
    std::string film;
    void Film(const std::string& name) { if (name != std::exchange(film, name)) bare = planned = false; }   // the one that plays from now on, by the name its costs are kept under (core_film.h Open): the same one opened again is told nothing twice
    bool Take(const PushCoreStats& st, bool ok, const Choice& c)
    {
        now = c.grainKept ? L"grain removal: " + c.grainNote : ok && st.grainNoLevels ? std::wstring(L"grain removal: no grain levels measured, the grain stays") : std::wstring();
        return !now.empty() && !std::exchange(c.grainKept ? planned : bare, true);
    }
    std::string Line() const { return stored::Bytes(now); }
    std::wstring Status() const { return now.empty() ? now : L"; " + now; }
};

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
// check); the measured-cost path waits on a young graph, after a recent cost change, and for an upgrade over the budget's share or barred.
// It moves what a frame costs, never the count of pictures (count.h). freed: a break let that count move: at once, where the film breaks anyway
inline bool FailedUpgradeBarred(bool failed, double sinceMs) { return failed && sinceMs < kParams.failedUpgradeBarMs; }
struct CostWaitFacts { double sinceGraphMs; bool costChanged; double sinceCostMs; bool up; double predictedMs, budgetMs; bool failed; double sinceFailedMs; bool freed = false; };
inline bool CostPathWaits(const CostWaitFacts& f)
{
    return (!f.freed && (f.sinceGraphMs < kParams.graphWaitMs || (f.costChanged && f.sinceCostMs < kParams.costChangeWaitMs))) ||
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
// The anime upscaler runs (the tick shows its model and time, else none): the stats answered, a model of the table, a time measured
inline bool AnimeSrRuns(bool stats, uint32_t model, double ms) { return stats && model < uint32_t(kAnimeSrModels) && ms > 0; }
// The core's held share counts (for the log only): the test runs on this graph and has seen kParams' floor of frames
inline bool HeldShareCounts(bool active, uint32_t tested) { return active && tested >= kParams.heldShareMinTested; }

// The running graph is steady: playback active, and no reload, pending settings or fault stands. The apply half applies only then (legacy
// and an output-health incident are its own terms beside it); the route watch counts only then a read of the running full graph: the stats
// answered (a reload's warm-up reports the route not armed: never taken for a disarm)
struct GraphFacts { bool active, reloading, settingsPending, faulted; };
inline bool GraphSteady(const GraphFacts& g) { return g.active && !g.reloading && !g.settingsPending && !g.faulted; }
inline bool RouteReadValid(bool stats, const GraphFacts& g) { return stats && GraphSteady(g); }

// The artifact meter (shadow mode) samples only while a rule it would key is on Auto; W3c-2: and while Neural Rendering is on its Auto
// (the meter's cut-closed shots are its hold's cut signal at 1x)
inline bool MeterInPlay(const Settings& s)
{
    return s.enable && (s.cleanUp == kAuto || s.cleanUp == kNrAuto || s.deband == kAuto || s.vsrStyle == VsrStyle::Auto || s.hdrBoost == HdrBoost::Auto);
}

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
    if (f.same) {   // P718: the same-graph tick always ends there
        const int code = t.costPending ? t.costAsk : 0; const bool held = code > 0 && LadderCostHeldNow(true, f.preHoldSame);
        o.ladSeen = LadderSeenAct::Store; o.heldAsk = held ? code : 0;
        o.ladSeenWord = LadderCostSeenPack({ t.epoch, code, LadderCostSameNow(true, f.swapOpen, t.epoch, f.appliedEpoch), LadderCostAppliedNow(t.epoch, code, f.appliedEpoch, f.appliedAsk), held });
        o.sameStore = LadderSameGraphTick(f.inputs, f.rateSame, LadderLiveRungOn(t.pos), t.cap, t.costAsk, f.latched);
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

// What the Auto tick watches between two decisions (moved from routes/dshow/src/PushMpcAuto.h, plan row e06): the held-frame
// route's measured cost, Neural Rendering's cut hold, the content class settling, frame generation giving way.
namespace pm {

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
//     nothing at once; a higher multiplier comes where the film breaks (count.h), what a frame may cost more through the
//     host's paced measured-cost path, which counts the disarm as a cost change and waits its own time from it (the filter's
//     20 s between cost changes; mpv's next re-decide). The gate's arm / disarm is the only hysteresis; no number of its own.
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
// W3c-2: the switch-off is due (applied at once, past the measured-cost path's 10 s / 20 s waits) while the hold is released
// (state 2) and the running graph still has NR on; derived every tick, so an early continue never loses it, and it ends by
// itself when the applied graph has NR off, on an input change or a new file (state 0)
inline bool NrCutDue(int holdState, bool runningNr) { return holdState == 2 && runningNr; }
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
// per shot). Before it has decided, Auto keeps the animation extras off. pushcore's held share is log only (step::kParams).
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

}  // namespace pm
