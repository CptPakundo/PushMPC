// pm, the ladder: the rungs below full groups (rung 2, the half, the per-frame-cost ask, the frame-rate levels), the controller that
// walks them (LadderCtl, LadderCtlDown / Up / Tick) and their timers. Moved whole and unchanged from routes/dshow/src/PushMpcAdmission.h;
// no clock, lock, log or thread.
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include "window.h"
#include "../plan_types.h"
#include "../policy_set.h"        // the loaded policy set (OrderOf) over the one reader (ladder.h) and the walk (nextDown / nextUp)

namespace pm {

// named for the numbers guard when the block moved here (values as before): the level word sent for rung 2, the rank of the 2X
// midpoints in LadderRank (the cost codes: the policy's rungs, ../ladder.h)
inline constexpr int kSentRung2 = 3, kRank2X = 3;

// P333 (run r3-07, 12-05): Auto's step back from an upgrade that did not hold (the admission stepped down within 10 s of
// the take-over). P259 rebuilt it in place always (no second graph beside a GPU that could not hold the first); in run
// r3-07 the step-down was to the 2X midpoints and the in-place rebuild cost a second native upscaler create and about
// 1.3 s at the source rate. Now only a step back with no generated frames left (level 2) rebuilds in place; at the 2X
// midpoints (level 1) it goes through the seamless swap (which still refuses for memory or a running handover).
inline bool StepBackInPlace(int fgLevel) { return fgLevel >= 2; }
// P492 (ladder rung 2): the fgLevel the filter sends for the level its ladder wants. 3 = the VFG fast model per pair (full
// multiplier, lower cost) only where it exists (rung2: a VFG graph whose core reports the fast model loaded,
// pm::Rung2Available in PushMpcRouteCost.h); elsewhere 3 -> 0: rung 2 is skipped, never turned into a step-down.
// 0..2 as wanted; anything else clamped to 0..2 as before.
inline int LadderLevelSent(int wanted, bool rung2)
{
    if (wanted == kSentRung2) return rung2 ? kSentRung2 : 0;
    return wanted < 0 ? 0 : wanted > 2 ? 2 : wanted;
}
// P497 (the filter ladder, rung 2 wired): the admission level stays 0..2; rung2On = "level 0 on the VFG fast model" (rate
// held). The FG step-down is the last rung: a step down at level 0 takes rung 2 first where it is available; without it
// (VPL, other routes, no model, older core) every decision is the old 0 -> 1 -> 2 path.
struct LadderState { int level; bool rung2On; };
inline int LadderWanted(int level, bool rung2On) { return level == 0 && rung2On ? kSentRung2 : level; }
// rung 2 back to the normal model: the normal model's cost cannot be measured while the fast one runs, so clean time
// decides (ladder.md): >= 4 s clean (16 windows) and >= 2 s since the last ladder change
inline constexpr int kRung2UpCleanWins = 16;
inline constexpr double kRung2UpMinGapMs = 2000.0;
// P498 (a): the same 30 s probe levels 1/2 have: >= 4 clean windows and >= 30 s since the last probe or ladder change, so a
// stream with sparse late frames (never 16 clean in a row) does not stay on the fast model for good
inline constexpr int kRung2ProbeCleanWins = 4;
inline constexpr double kRung2ProbeMs = 30000.0;
// P508 flip damping: a return from rung 2 that re-trips soon (a load the fast model absorbs) makes the next return wait
// longer: the clean windows needed grow by kRung2DampFactor per re-trip (4 s, 16 s, then capped at the 30 s probe). A step
// DOWN is never delayed. needWins = 16 = the old rule (identity while nothing re-trips)
inline constexpr double kRung2RetripMs = 30000.0;   // a re-entry within 30 s of the last return counts; later = reset
inline constexpr int kRung2DampFactor = 4;
inline constexpr int kRung2DampMaxWins = 120;       // 30 s
inline constexpr int kRung2RetripsCap = 8;
// called when a step DOWN enters rung 2 from the normal model; msSinceReturn < 0 = never returned from rung 2
inline int Rung2RetripsAfterEntry(int retrips, double msSinceReturn)
{
    if (msSinceReturn < 0 || msSinceReturn >= kRung2RetripMs) return 0;
    return retrips + 1 > kRung2RetripsCap ? kRung2RetripsCap : retrips + 1;
}
// P511: any OTHER rung-2 entry (a playback-rate change, the level 1 -> rung 2 step up) never counts as a re-trip but must not
// reuse an old episode's count: reset when never returned or the last return is >= 30 s old, else keep the count as it is
inline int Rung2RetripsAtOtherEntry(int retrips, double msSinceReturn)
{
    return (msSinceReturn < 0 || msSinceReturn >= kRung2RetripMs) ? 0 : retrips;
}
inline int Rung2UpCleanWinsFor(int retrips, int factor = kRung2DampFactor)
{
    long long w = kRung2UpCleanWins;
    for (int i = 0; i < retrips && w < kRung2DampMaxWins; ++i) w *= factor;
    return w > kRung2DampMaxWins ? kRung2DampMaxWins : int(w);
}
inline bool LadderRung2Up(bool rung2On, int goodWins, double msSinceChange, double msSinceProbe = 0.0, int needWins = kRung2UpCleanWins)
{
    if (!rung2On) return false;
    if (goodWins >= needWins && msSinceChange >= kRung2UpMinGapMs) return true;
    return goodWins >= kRung2ProbeCleanWins && msSinceProbe >= kRung2ProbeMs;
}
// P498 (b): a playback-rate change whose full groups no longer fit takes rung 2 first where available (rate held); an FG
// level above 0, rung 2 already on, or no fast model takes the old cost-sized step. true = take rung 2
inline bool RateChangeTakesRung2(int level, bool rung2On, bool rung2Avail) { return level == 0 && !rung2On && rung2Avail; }
// P498 (f): the catastrophic backstop never waits for rung 2 (a failing rung 2 would need another 2 s of screen history
// before the FG step): it takes the old step (rung 2 off) at once
inline LadderState LadderDownBackstop(int level) { return { level + 1 > 2 ? 2 : level + 1, false }; }
// P591 (C, design notes-p579 s3C; orchestrator order 12-06): the generic rung list. Live rungs only; a position is one of
//   full (level 0, normal model, built multiplier) -> fast (rung 2: level 0 on the VFG fast model) -> half (level 0 at the live
//   half-step k/2, normal model) -> 2X midpoints (level 1) -> none (level 2).
// Rungs that do not exist on this graph are skipped: no fast model (q0 graph, Ada High, VRAM gate, VPL, knob 0) -> full -> half;
// no half-step (k/2 < 2, odd k, uneven cadence, a pinned multiplier, no live multiplier path) -> the old path. The half-step is
// a live multiplier change through the delivery cap (the ladder publishes a cap, the Auto loop merges it: LadderCapMerged); swap
// rungs (VSR level down, anime -> VSR) never sit in this list: they run BEHIND an active live rung (SwapRungAllowed).
struct LadderPos { int level = 0; bool rung2On = false; bool halfOn = false; };
inline bool operator==(const LadderPos& a, const LadderPos& b) { return a.level == b.level && a.rung2On == b.rung2On && a.halfOn == b.halfOn; }
// a15 / S8d: the Auto policy (S12: its handle in the loaded set) that orders the rungs (LadderWalk). No default: a RungAvail or
// MoveFacts that leaves it out does not compile; the delivery side fills it from the one seed (the graph build) and Auto's tick
struct WalkPolicy { policy::Ref v; constexpr explicit WalkPolicy(policy::Ref p) : v(p) {} };
struct RungAvail { WalkPolicy preset; bool fast = false; int half = 0;   // half = the half-step multiplier (0 = none)
                  int cost = 0; };   // P673: the per-frame-cost rung's ask (Auto-published code, 0 = no cheaper graph at this multiplier / pinned)
// 0 full, 1 fast, 2 half, 3 2X, 4 none
inline int LadderRank(const LadderPos& p) { return p.level >= 2 ? 4 : p.level == 1 ? kRank2X : p.halfOn ? 2 : p.rung2On ? 1 : 0; }
// CAD-18: the ladder's multiplier rung goes to the NEXT LOWER multiplier of the graph k: part B (plan below the graph) -> part A at the
// plan (graph 5x, plan 4 -> 4x: 120 -> 96 fps on 24p, the same graph, live by liveMultiplierOk); part A (plan 0) -> k/2 (even k >= 4); else 0
inline int LadderNextLowerMult(int k, int plan) { return plan >= 2 && k > plan ? plan : k >= 4 && !(k & 1) ? k / 2 : 0; }
// the half-step multiplier for a graph k (+ its plan): LadderNextLowerMult when Auto owns the multiplier (not pinned), the backend can
// change it live (pushcore liveMultiplierOk) and its cadence is even on the display (Decide's EveryRefresh / cadence rule, passed in)
inline int LadderHalfMult(int k, bool autoOwnsMult, bool liveOk, bool evenCadence, int plan = 0)
{
    return autoOwnsMult && liveOk && evenCadence ? LadderNextLowerMult(k, plan) : 0;
}
// P613: the half-step is a LIVE rung on the SAME graph (a live multiplier change stamps no teardown): the live-rung time the swap
// needs (LiveRungAccum) keeps running across fast -> half, and with no fast model the swap runs behind the half-step
inline bool LadderLiveRungOn(const LadderPos& p) { return LadderRank(p) > 0; }
// Auto's upgrade watch (lifted from the tick): an apply arms it when it is an upgrade without an input change or the held ask's end
// (else the apply ends it); it starts at the upgrade, or later at a late reload of the same graph taken over after it;
// the upgrade did not hold when the ladder is off full groups on any live rung (P498 rung 2, P648 the half too) inside the watch window
inline bool UpgradeWatchArms(bool up, bool inputs, bool heldEnd) { return up && !inputs && !heldEnd; }
inline int64_t UpgradeWatchStart(int64_t upgradeQpc, int64_t lateAdoptQpc, bool sameGraph) { return upgradeQpc && lateAdoptQpc > upgradeQpc && sameGraph ? lateAdoptQpc : upgradeQpc; }
inline bool UpgradeDidNotHold(bool armed, double sinceMs, const LadderPos& p) { return armed && sinceMs > step::kParams.upgradeWatchFromMs && sinceMs < step::kParams.upgradeWatchMs && LadderLiveRungOn(p); }
// P501/P756: no Auto upgrade while the ladder is off full (rung 2 carries the load, the half-step, level > 0: 2X or no generated
// frames): the upgrade waits (re-decided on a later tick) instead of counting as "not an upgrade" (which would skip the budget check
// and the 5-minute block). An input that is ONLY the delivery cap's change (a ladder cap lift) does not bypass it while level > 0;
// any other input (settings, display, frame rate, the cost ask) and every step-down apply. true = hold the upgrade now (S2d: moved here from PushMpcAdmission.h, AutoGate's rule)
inline bool AutoUpgradeHeldLadder(bool up, bool inputs, bool capOnlyInput, const LadderPos& p)
{
    return up && (inputs ? (capOnlyInput && p.level > 0) : (p.rung2On || p.halfOn || p.level > 0));
}
// P713 (orchestrator 12-06 (d)): the R-RATE1 rate-graph restore and store bypass the upscaler cap and the hold: off while the word
// carries a cost ask; also while the hold is latched (P713 addition: the new-graph gap, where the word's ask reads 0)
inline bool LadderRateRestoreOk(int costAsk, int holdLatched) { return costAsk <= 0 && holdLatched < 2; }
// P718 (orchestrator 12-06, revive): Auto's same-graph tick. store: the R-RATE1 store of the graph this rate holds (steady, full groups,
// no live rung, no ladder cap, and not planned under a cost ask or a latched hold: the P713 gate). leave: the tick always ends there
// (pre-P667 shape; P667 had put the store inside a comment, which made the tick's exit the store's condition and let the other ticks
// fall through into the change path)
struct LadderSameGraphOut { bool store = false, leave = true; };
inline LadderSameGraphOut LadderSameGraphTick(bool inputs, bool rateSame, bool liveRungOn, int cap, int costAsk, int holdLatched)
{
    return { !inputs && rateSame && !liveRungOn && cap == 0 && LadderRateRestoreOk(costAsk, holdLatched), true };
}
// R-RATE1 (lifted from the tick): back at a rate this playback ran before (an input change that moved the rate, same settings and display)
inline bool RateRecallAsks(bool inputsBase, bool rateMoved, bool same, int costAsk, int holdLatched) { return inputsBase && rateMoved && same && LadderRateRestoreOk(costAsk, holdLatched); }
// P613: no half rung when it would change nothing: the ladder cap off and the applied multiplier already at or below the half
// (a delivery cap at 4 under k 8 would make the half a no-op rung with no relief)
inline int LadderHalfAvail(int halfMult, int appliedMult, int ladderCap)
{
    return ladderCap <= 0 && appliedMult > 0 && appliedMult <= halfMult ? 0 : halfMult;
}
// P613: the published half is frozen while the ladder cap is on (from the UNCAPPED k: after 8x -> 4x, recomputing from the applied
// multiplier would give 2); with the cap off it follows k
inline int LadderHalfPublished(int prevHalf, int ladderCap, int k, bool autoOwnsMult, bool liveOk, bool evenCadence, int plan = 0)
{
    return ladderCap > 0 ? prevHalf : LadderHalfMult(k, autoOwnsMult, liveOk, evenCadence, plan);
}
// P663: the half-step's inputs from their sources. k = the running GRAPH k (CAD-18/19: the applied ask's graph multiplier, m_halfGraphK;
// under part B the plan k is lower), not the plan k (m_mult).
// liveMultMax: PushCoreStats.liveMultiplierMax as the delivery tick cached it (0 = an older core, a failed call, no live path);
// statsOk: that cache was taken on this graph (its ladder epoch); handover: an old graph was still attached when it was taken
// (the stats then describe the NEW graph while the cached k is still the old one's: no half). autoOwnsMult: Auto's s.smoother == kAuto
// (pinned values win). evenFor: the graph k whose next lower multiplier Auto found even on the display (Decide's own test at
// LadderNextLowerMult: d.vrr || CadenceEven(refresh, fps * t)), 0 = none; a value for another multiplier (a stale Auto tick) counts as uneven.
struct LadderHalfSrc { int appliedMult = 0; bool statsOk = false; int liveMultMax = 0; bool handover = false; bool autoOwnsMult = false; int evenFor = 0; int plan = 0; };   // CAD-18: appliedMult = the GRAPH k, plan = its plan (0 = part A)
// the one reader of the core field: 0 for a failed call or an older core (structSize below the live multiplier block, liveMultSize =
// PUSHCORE_STATS_SIZE_LIVE_MULT), which never half-steps
inline int LadderLiveMultMax(bool statsOk, uint32_t structSize, uint32_t liveMultSize, uint32_t liveMultiplierMax) { return statsOk && structSize >= liveMultSize ? int(liveMultiplierMax) : 0; }
inline bool LadderHalfLiveOk(const LadderHalfSrc& s) { return s.statsOk && !s.handover && s.appliedMult >= 2 && s.appliedMult <= s.liveMultMax; }
inline bool LadderHalfEven(const LadderHalfSrc& s) { return s.evenFor > 0 && s.evenFor == s.appliedMult; }
inline int LadderHalfFromSrc(int prevHalf, int ladderCap, const LadderHalfSrc& s)
{
    return LadderHalfPublished(prevHalf, ladderCap, s.appliedMult, s.autoOwnsMult, LadderHalfLiveOk(s), LadderHalfEven(s), s.plan);
}
// the ladder's cap merged with the delivery check's own (both 0 = none): the lower non-zero wins. The ladder never writes into
// the delivery check's DeliveryCap (its 60 s lift rule and failure counts stay its own)
inline int LadderCapMerged(int deliveryCap, int ladderCap)
{
    if (deliveryCap <= 0) return ladderCap > 0 ? ladderCap : 0;
    if (ladderCap <= 0) return deliveryCap;
    return deliveryCap < ladderCap ? deliveryCap : ladderCap;
}
// P618 (P613 gap 1): the P461/P464 keep (quality / VSR level held at the cap step) is keyed to the cap that armed it and clears
// once the merged cap Auto sees differs. With the ladder cap dropped from the merge while the swap latch holds, a keep armed by a
// ladder half-step clears, so the swap behind it is not clamped (VSR L1 -> L4 can land); a delivery cap still in force keeps it
inline bool CapKeepCleared(int capKeepFor, int mergedCapNow) { return capKeepFor > 0 && mergedCapNow != capKeepFor; }
// a live multiplier change that the ladder itself asked for (TryApplyLive keeps the ladder position and the P508 re-trip count
// for it: no NewGraph / AdmissionNewGraph reset): down = the ladder cap went on and the multiplier landed on it; up = the
// ladder cap came off and the multiplier went back above the cap it had
inline bool LadderMultStep(int was, int now, int ladderCapBefore, int ladderCapNow)
{
    if (was == now || now <= 0) return false;
    if (ladderCapNow > 0 && ladderCapBefore != ladderCapNow && now == ladderCapNow && now < was) return true;
    return ladderCapNow <= 0 && ladderCapBefore > 0 && was == ladderCapBefore && now > was;
}
// the half-step is asked on the delivery thread and lands later (the Auto loop applies it): while it is pending the ladder
// takes no further step (the 8x windows stay late until it lands); after kHalfPendingMaxMs it gives up: the cap comes off,
// the half-step counts as unavailable on this graph and the next step (2X) is taken. The backstop never waits.
inline constexpr double kHalfPendingMaxMs = 3000.0;
enum class HalfPending { Wait, Landed, GiveUp };
inline HalfPending HalfPendingState(int appliedMult, int halfMult, double msPending)
{
    if (appliedMult == halfMult) return HalfPending::Landed;
    return msPending >= kHalfPendingMaxMs ? HalfPending::GiveUp : HalfPending::Wait;
}
// P673 (round A of the per-frame-cost rung, wiring off): the pending cost rung's state per admission tick. Signals from the Auto side
// (round B): swapOpened = a rebuild under the ask is in flight; sameGraph = Decide under the ask returned the running graph (nothing
// cheaper: give up at once); landed = the rebuild retired at the cheaper plan. No swap opened within kCostPendingMaxMs -> give up;
// an opened swap waits up to kCostSwapMaxMs (a hung swap must not hold the half forever; value chosen, not measured)
inline constexpr double kCostPendingMaxMs = 10000.0;
inline constexpr double kCostSwapMaxMs = 30000.0;
// P795: held = Auto's plan under the ask is the running graph only because one of its holds (P464 / P461 cap keep, holds-only keep,
// P583 route keep) keeps the dearer plan back (from the seen alone: it survives an epoch move)
// S6b: retryWait = a failed swap's back-off runs (SwapFacts.retryWait): the pending half neither counts, gives up nor lands
struct LadderCostSig { bool swapOpened = false; bool sameGraph = false; bool landed = false; bool held = false; bool retryWait = false; };
enum class CostPending { Wait, Landed, GiveUp };
inline CostPending CostPendingState(const LadderCostSig& s, double msPending)
{
    if (s.landed) return CostPending::Landed;
    if (s.sameGraph) return CostPending::GiveUp;
    return msPending >= (s.swapOpened ? kCostSwapMaxMs : kCostPendingMaxMs) ? CostPending::GiveUp : CostPending::Wait;
}
// P624 (FG ladder part 8, round A: pure helpers the filter wiring calls; notes-p624). The delivery thread's half-step state:
// pos (the rung), cap (the ladder cap it publishes, 0 = none), pending (the half asked, not landed yet), halfDead (the half gave up
// on this graph). While pending the position is {0, rung2On kept, halfOn}: it ranks as half, but the fast model is still sent until
// the half lands (else the normal model runs k in between).
struct LadderCtl { LadderPos pos; int cap = 0; bool pending = false; double pendingMs = 0.0; bool halfDead = false;
                   int halfRetrips = 0; double msSinceHalfUp = -1.0;   // P629: half re-trips (P508-style), -1 = never left the half upward
                   int liftedCap = 0;   // P667: the cap half -> up lifted, until the applied multiplier left it (no k/4 half meanwhile)
                   // P673: the per-frame-cost rung (a GATE in front of the frame-rate steps, no rank of its own): asked = pending (pos
                   // unchanged, rate held), the ask code; taken = landed (no re-ask); dead = gave up (the next down step is the half)
                   // P676: taken is the landed CODE (0 = none): a tighter (larger) code published later re-arms the rung, bounded by
                   // the policy's state table (../ladder.h); after landed the ask (the cap) stays in force, after a give-up it falls back to the last landed code (0 = withdrawn)
                   bool costPending = false; double costPendingMs = 0.0; int costAsk = 0; int costTaken = 0; bool costDead = false;
                   // P764 (orchestrator 12-06): a failed LOWERING (the recovery's dearer ask gave up) blocks only further lowering;
                   // the down ask (a cheaper code under load) stays alive, so the upscaler step stays the first rung
                   // P773 (orchestrator 12-06): a timed retry, not the whole source: lowerRetryMs counts down (LadderCtlTick), then
                   // lowerDead clears; each further failure on this source doubles the wait (lowerFails; only a source change clears both)
                   bool lowerDead = false; int lowerFails = 0; double lowerRetryMs = 0.0;
                   // P787 (orchestrator 12-06): a DOWN give-up (costDead) gets the same timed retry (deadFails, deadRetryMs): until then no
                   // down ask and no lowering; else the cap stayed at the taken code for the whole source after the load was gone
                   int deadFails = 0; double deadRetryMs = 0.0;
                   // P795 (orchestrator 12-06): costHeld = a pending LOWERING whose dearer plan Auto holds back (set fresh every tick); it
                   // waits with no timer, never blocks a step-down; costWithdrawn = this step withdrew it (no failure: ask back to taken)
                   bool costHeld = false; bool costWithdrawn = false; };
// P773: the wait before the retry after the n-th failed lowering: 30 s (the cap of the lowering's own damping, P756 LadderCostLowerWins:
// kRung2DampMaxWins windows = kRung2ProbeMs), doubling per further failure on the same source, the exponent clamped at 6 (32 min)
inline constexpr double kCostLowerRetryMs = 30000.0;
inline constexpr int kCostLowerRetryShiftMax = 6;
inline constexpr int kCostLowerFailsCap = 64;
inline double LadderCostLowerRetryMs(int fails, double baseMs = kCostLowerRetryMs)
{
    const int sh = fails <= 1 ? 0 : (fails - 1 > kCostLowerRetryShiftMax ? kCostLowerRetryShiftMax : fails - 1);
    return baseMs * double(1 << sh);
}
// P787 (orchestrator 12-06): a LOWERING whose plan under the dearer ask is the running graph (sameGraph: nothing dearer to build) is no
// failure: it lands at once (taken = ask), no retry timer, no dead bit, no hold. A DOWN ask's same graph still gives up (nothing cheaper)
// S16 (P2b): the ctl's ask is a LOWERING (it gives up less than the taken code) under the walk's policy: a depth compare, not an index one
inline bool LadderLowering(const LadderCtl& c, WalkPolicy p) { return LadderDeeper(policy::OrderOf(p.v), c.costTaken, c.costAsk); }
inline bool LadderCostLowerSame(const LadderCtl& c, WalkPolicy p, const LadderCostSig& s) { return LadderLowering(c, p) && s.sameGraph && !s.landed && !s.held; }
// P795 (orchestrator 12-06): "nothing dearer to build" is judged BEFORE Auto's holds: a lowering whose dearer plan is only HELD back does
// not land (P787 would have moved taken down onto the held graph, then the next lowering, ... and the full graph all at once when the
// hold ended); it waits pending with no timer, no dead bit and no hold, and is re-checked when the hold ends (one code at a time). It
// overrides landed and both timers. Only at full: off full (a backstop step, a half) the tick withdraws it (no failure)
inline bool LadderCostLowerHeld(const LadderCtl& c, WalkPolicy p, const LadderCostSig& s) { return c.costPending && LadderLowering(c, p) && s.held; }
inline LadderCtl LadderCostWithdraw(LadderCtl c) { c.costPending = false; c.costPendingMs = 0.0; c.costAsk = c.costTaken; c.costHeld = false; c.costWithdrawn = true; return c; }
// P629 (decision 0): the clean-time rule for half -> up, damped by re-entries of the half soon after leaving it upward: 16, 64, 120 windows
inline int LadderHalfUpWins(const LadderCtl& c) { return Rung2UpCleanWinsFor(c.halfRetrips); }
// CAD-21/22 (orchestrator 12-09, decision A): ONE timed retry per stretch. The clean-window count measures nothing about the lifted k (the
// running graph's cost is the capped k's), so after a re-trip of the half (halfRetrips >= 1, sticky for the stretch: LadderCtlDown /
// LadderCtlUp below; a source change clears it) the lift also needs liftFits = Auto's Decide WITHOUT the ladder cap plans a k above the
// cap on its measured costs (its own budget margin; published every Auto tick, m_ladLiftFits). The clean windows stay as the hysteresis
inline bool LadderHalfUpOk(const LadderCtl& c, int goodWins, bool liftFits) { return goodWins >= LadderHalfUpWins(c) && (c.halfRetrips == 0 || liftFits); }
// invariant: a ladder cap needs a position at half or below (else the multiplier sticks at k/2 on full groups)
inline bool LadderCapOk(const LadderPos& p, int cap) { return cap <= 0 || LadderRank(p) >= 2; }
// the one-line sweep at the top of the admission tick: full / fast with no half pending and a cap still set -> clear the cap
inline bool LadderCapSweep(const LadderPos& p, bool pending, int cap) { return p.level == 0 && !p.halfOn && !pending && cap != 0; }
inline RungAvail LadderAvailNow(const LadderCtl& c, RungAvail a) { if (c.halfDead) a.half = 0; if (c.costDead || !LadderDeeper(policy::OrderOf(a.preset.v), a.cost, c.costTaken)) a.cost = 0; return a; }
// P667: the delivery tick's rung availability (the one owner; the rows call it too). halfPub = the published half, halfFor = the applied
// multiplier it was computed from (one load), appliedNow = the applied multiplier now. With the cap off: no half computed for another
// multiplier (a lift landing between the two loads) and none while a lifted cap has not left the screen yet (8 -> 4 -> 2 otherwise)
// P681 (B2a): cost = Auto's published per-frame-cost code (m_ladderCostNext), through LadderAvailNow (dead / <= taken -> 0)
inline RungAvail LadderAvailLive(const LadderCtl& c, WalkPolicy p, bool fast, int halfPub, int halfFor, int appliedNow, int cost = 0)
{
    int half = LadderHalfAvail(halfPub, appliedNow, c.cap);
    if (c.cap <= 0 && (halfFor != appliedNow || (c.liftedCap > 0 && appliedNow == c.liftedCap))) half = 0;
    return LadderAvailNow(c, { p, fast, half, cost });
}
// P681 (B2a): THE switch of the per-frame-cost rung's delivery side. Off: the deliverer passes cost 0 (identical behaviour).
// P733: ON. Auto plans under the ladder word's ask (P690/P694), the taken / dead memory survives the new graph the landing makes
// (P683/P721 keepCost + re-seed), and the five switch rows (asked -> landed, same graph / timeout -> gave up, the landing keeps the cap,
// a source change clears) pass through LadderTickTop
inline constexpr bool kLadderCostLive = true;
// P733 (orchestrator 12-06 14:22): the code the delivery side passes. While ANY swap is open (the same span LadderWindowPath holds) the
// cost rung waits until it closes (never two rebuilds at once); past the 3.5 s hold cap a counted window follows the P289 / P302 rules and
// may take a frame-rate rung as the stuck-swap fallback (Auto's LadderCostStepOpen is the publish side; this closes the publish lag)
inline int LadderCostDeliverCode(bool live, int next, bool swapOpen) { return live && !swapOpen ? next : 0; }
// P745 (retire lag): Auto's 1 s tick wakes early on a playback-rate change OR a ladder new graph / epoch-only landing (the cost code is
// zeroed there and republished only by Auto's tick: waking it within ~50 ms keeps the first post-landing step from skipping the cost rung)
// P773: and on a P765 plan drop (dropWoke / dropNow = m_planDropSerial), so the replan does not wait for the 1 s tick (no hold for a drop)
inline bool AutoTickWakes(uint32_t rateWoke, uint32_t rateNow, uint32_t ladWoke, uint32_t ladNow, uint32_t dropWoke = 0, uint32_t dropNow = 0) { return rateNow != rateWoke || ladNow != ladWoke || dropNow != dropWoke; }
// P749 (hold until republished): after a ladder landing (new graph or epoch-only; landSerial = m_ladWakeSerial) the step-down takes no
// rung (frame-rate, half, 2X or rung 2) until Auto has published its cost code for that landing (pubFor = the serial Auto read at the
// top of the tick that published) or kPostLandHoldMs passed; the catastrophic backstop still steps. A negative age (the landing came in
// after the window's clock was read) counts as 0 (held)
inline constexpr double kPostLandHoldMs = 1000.0;
inline bool LadderPostLandHeld(bool backstop, uint32_t landSerial, uint32_t pubFor, double sinceLandMs) { return !backstop && landSerial != pubFor && std::max(0.0, sinceLandMs) < kPostLandHoldMs; }
// P738 (orchestrator 12-06 14:31): a pending cost ask whose swap is open past kSwapHoldMaxMs (or of unknown age, as P729) stays pending
// (the swap is not cancelled; kCostSwapMaxMs still ends it), but a SEVERE window (GraceSevere: the P289 meaning, excuse ordinary windows,
// never severe ones) releases its hold for that step: the down step may take the next rung (LadderCtlDown: rung 2, half, 2X or the
// frame-rate step); an ordinary window still waits for the landing. A pending half still holds
inline bool LadderCostHoldReleased(bool costPending, bool anySwapOpen, double msOpen, bool severe)
{
    return costPending && anySwapOpen && !(msOpen >= 0.0 && msOpen < kSwapHoldMaxMs) && severe;
}
// P681: stepDown's early return: no ordinary step while the half or the cost rung is pending (the backstop still steps); P738: a released
// cost hold (LadderCostHoldReleased) no longer holds
// P795: a HELD pending lowering holds nothing (no swap is coming): the window goes to LadderCtlDown, which withdraws it
inline bool LadderStepHeld(const LadderCtl& c, bool backstop, bool costRelease = false) { return !backstop && (c.pending || (c.costPending && !c.costHeld && !costRelease)); }
// P738: a FRESH cost ask (stepDown's "upscaler step asked" branch): pending after the step, not before (a released step keeps it pending)
inline bool LadderCostAskedNow(const LadderCtl& before, const LadderCtl& after) { return !before.costPending && after.costPending; }
// P757/P765: the ladder word's cost ask or its pending bit moved since a plan was made (the plan's word vs now)
inline bool LadderPlanAskMoved(int askT, bool pendT, int askN, bool pendN) { return askN != askT || pendN != pendT; }
// P757: the Auto tick's plan is stale when the ladder word moved since its one read (P667: epoch or cap; P757: the cost ask or its pending
// bit too). Else a cost ask made between the word read and the apply misses the latch's yield (LadderSwapLatchTick read the old
// bit) and the apply goes out without it: the ask's own rebuild then follows the latch's swap back to back. Scalars (LadderWord is
// defined further down)
inline bool LadderPlanStale(uint32_t epT, int capT, int askT, bool pendT, uint32_t epN, int capN, int askN, bool pendN)
{
    return epN != epT || capN != capT || LadderPlanAskMoved(askT, pendT, askN, pendN);
}
// P765 (orchestrator 12-06): the second check, at the swap start (the copier, a seamless swap would open now): a cost ask or its pending
// bit moved since the plan was made (an ask between the Auto tick's re-read and the copier's pickup) -> the plan is dropped (no swap, no
// frame-rate rung, no delivery hold); Auto's next tick plans under the ask (a pending moved ask is an input: LadderAskInput) and swaps once
inline bool LadderSwapStartDrop(bool swapNow, int planAsk, bool planPend, int askN, bool pendN) { return swapNow && LadderPlanAskMoved(planAsk, planPend, askN, pendN); }
// P667: the ladder cap a live apply carries (TryApplyLive's LadderMultStep): the raw ladder cap when it is the cap Decide got, else 0
inline int LadderCapCarried(int raw, int resolved) { return raw > 0 && resolved == raw ? raw : 0; }
// a15 (S8b): the delivery side's next policy edge (the walk and order Auto's cost step walks, LadderCostNext) from the ladder's state:
// the rungs at the taken code's tiers; the half type = the graph's live list [k, half] (no half and not on it: one entry), at its bottom off
// full. Facts: the policy's other down types (S10: from the data), and "rungs unreachable off full and off the bridge" (rank >= 2, or an ask
// already pending), for two reasons: P673's timing rule (the ask holds the rate while pending: from full groups or the bridge only)
// and DR-a15f (at the half a plan under the ask latches the halved multiplier and bakes it into the graph). A cost edge saves when
// its code reaches Auto's published one (a.cost; below it Auto's walk passed it); the half is taken as it stands. "" = no edge (also
// with no parsed policy, reported at start): the mechanisms below the policy act (rung 2 before it; 2X and none after it, a15d)
inline std::string LadderWalk(const LadderCtl& c, const RungAvail& a, bool down)
{
    const LadderOrder& o = policy::OrderOf(a.preset.v);
    if (!o.ok) return {};
    const bool off = LadderRank(c.pos) >= 2;
    policy::State s; for (auto& t : o.facts) s.facts.push_back({ t, 0, 0 });
    const int n = a.half >= 2 || c.pos.halfOn ? 2 : 1; s.levels[o.half] = n; s.tier[o.half] = off ? n - 1 : 0;
    for (auto& k : o.rungs) { const int t = CostTier(o, k.type, c.costTaken); s.tier[k.type] = t; if (off || c.costPending) s.facts.push_back({ k.type, t, t }); }
    int at = c.costTaken;   // S15: the walk's state; a cost edge is the order's next state down from it (the walker passes through)
    const auto eff = [&](const policy::Edge& e) {
        const CostState* want = LadderAt(o, a.cost); const int to = LadderDown(o, at); const CostState* reach = LadderAt(o, to);
        const bool cost = LadderRungIndex(o, e.type) >= 0, saves = cost && a.cost > 0 && want && reach && reach->depth >= want->depth;
        if (cost && !saves) at = to;
        return costs::Estimate{ double(saves), double(saves), cost ? costs::Confidence::Measured : costs::Confidence::None };
    };
    return (down ? policy::nextDown(o.types, o.policy, s, eff) : policy::nextUp(o.types, o.policy, s, eff)).edge.type;
}
// one step down. The backstop takes the old FG step at once (never waits for a pending half; a held cap stays, rank >= 2). Otherwise
// nothing while the half is pending; entering the half sets the cap and the pending state and keeps rung 2 as it was.
// The backstop reads no rung (S8d: its own function, so it needs no RungAvail)
inline LadderCtl LadderCtlBackstop(LadderCtl c)
{
    const LadderState s = LadderDownBackstop(c.pos.level);
    if (c.pending) c.cap = 0;   // P629 B: a half that had not landed gives its cap up (else 2X -> half returns capped with no timer)
    c.pos = { s.level, false, false }; c.pending = false; c.pendingMs = 0.0;
    return c;
}
inline LadderCtl LadderCtlDown(LadderCtl c, RungAvail a, bool backstop, bool costRelease = false)
{
    if (backstop) return LadderCtlBackstop(c);
    // P795: a bad window while a lowering is held: withdraw it only (no step, no ask: Auto republishes its code for the taken ask first,
    // the filter runs the P773 end path); the next bad window asks a cheaper code fresh
    if (!c.pending && c.costPending && c.costHeld) return LadderCostWithdraw(c);
    if (c.pending || (c.costPending && !costRelease)) return c;   // P673: a pending cost rung holds the rate too (only the backstop steps); P738: unless released (severe, past the swap hold)
    a = LadderAvailNow(c, a);
    const int r = LadderRank(c.pos);
    if (r == 0 && a.fast) { c.pos = { 0, true, false }; return c; }   // rung 2: the live bridge, before the walk (a15d)
    const std::string e = LadderWalk(c, a, true); const LadderOrder& o = policy::OrderOf(a.preset.v);
    if (LadderRungIndex(o, e) >= 0) { c.costPending = true; c.costPendingMs = 0.0; c.costAsk = a.cost; return c; }   // P673: the cheaper per-frame graph (pos unchanged, rate held)
    if (!e.empty() && e == o.half) {   // the half: the cap and the pending state; rung 2 kept as it was
        c.pos = { 0, c.pos.rung2On, true }; c.cap = a.half; c.pending = true; c.pendingMs = 0.0;
        if (c.halfRetrips == 0) c.halfRetrips = Rung2RetripsAfterEntry(0, c.msSinceHalfUp);   // P629: a down entry soon after leaving it upward; CAD-21: sticky
        return c;
    }
    c.pos = { r <= 2 ? 1 : 2, false, false };   // the mechanisms below the policy: 2X, then none
    return c;
}
// the pending half per admission tick: Landed -> rung 2 off (NOT a return from rung 2: no return stamp, LadderRung2Returned);
// GiveUp (3 s) -> the cap comes off, the half is dead on this graph, the next rung (2X) is taken. The caller stores the level
// first and rung 2 after (P498 d).
inline LadderCtl LadderCtlTick(LadderCtl c, WalkPolicy p, int appliedMult, double dtMs, const LadderCostSig& cs = {}, double lowerRetryBaseMs = kCostLowerRetryMs)
{
    if (c.msSinceHalfUp >= 0.0) c.msSinceHalfUp += dtMs < 0 ? 0.0 : dtMs;   // P629: every tick, pending or not
    if (c.liftedCap > 0 && appliedMult != c.liftedCap) c.liftedCap = 0;     // P667: the lift landed (or another change came)
    if (c.lowerDead) {   // P773: the failed lowering's retry timer (before the pending block: never counted in the tick that sets it)
        c.lowerRetryMs -= dtMs < 0 ? 0.0 : dtMs;
        if (c.lowerRetryMs <= 0.0) { c.lowerDead = false; c.lowerRetryMs = 0.0; }
    }
    if (c.costDead) {   // P787: the down give-up's retry timer (same rules); <= 0 -> the down ask and the lowering are allowed again
        c.deadRetryMs -= dtMs < 0 ? 0.0 : dtMs;
        if (c.deadRetryMs <= 0.0) { c.costDead = false; c.deadRetryMs = 0.0; }
    }
    c.costHeld = false; c.costWithdrawn = false;   // P795: fresh every tick
    if (LadderCostLowerHeld(c, p, cs)) {   // P795: held back by Auto: at full it waits (no timer, no failure); off full it is withdrawn
        if (c.pos == LadderPos{} && c.cap <= 0 && !c.pending) { c.costHeld = true; c.costPendingMs = 0.0; }
        else c = LadderCostWithdraw(c);
    }
    else if (c.costPending) {   // P673: its own timer, above the half's early return (both can be pending); never moves pos or cap
        c.costPendingMs += dtMs < 0 ? 0.0 : dtMs;
        CostPending h = CostPendingState(cs, c.costPendingMs);
        if (h == CostPending::GiveUp && LadderCostLowerSame(c, p, cs)) h = CostPending::Landed;   // P787: nothing dearer to build -> lands
        if (h == CostPending::Landed) { c.costPending = false; c.costPendingMs = 0.0; c.costTaken = c.costAsk; }
        else if (h == CostPending::GiveUp) {   // P764: a lowering gives up into lowerDead, a down ask into costDead
            if (LadderLowering(c, p)) {     // P773: lowerDead until the retry timer ran out (30 s, doubling per further failure)
                c.lowerFails = c.lowerFails < kCostLowerFailsCap ? c.lowerFails + 1 : c.lowerFails;
                c.lowerDead = true; c.lowerRetryMs = LadderCostLowerRetryMs(c.lowerFails, lowerRetryBaseMs);
            }
            else {   // P787: costDead until its retry timer ran out (30 s, doubling per further down failure on this source)
                c.deadFails = c.deadFails < kCostLowerFailsCap ? c.deadFails + 1 : c.deadFails;
                c.costDead = true; c.deadRetryMs = LadderCostLowerRetryMs(c.deadFails, lowerRetryBaseMs);
            }
            c.costPending = false; c.costPendingMs = 0.0; c.costAsk = c.costTaken;
        }
    }
    if (!c.pending || cs.retryWait) return c;   // S6b: inside a failed swap's retry wait the half neither counts, gives up nor lands
    c.pendingMs += dtMs < 0 ? 0.0 : dtMs;
    const HalfPending h = HalfPendingState(appliedMult, c.cap, c.pendingMs);
    if (h == HalfPending::Landed) { c.pending = false; c.pendingMs = 0.0; c.pos.rung2On = false; }
    else if (h == HalfPending::GiveUp) { c.pending = false; c.pendingMs = 0.0; c.cap = 0; c.halfDead = true; c.pos = { 1, false, false }; }
    return c;
}
// one step up (the caller's clean-time rule gates it; P508-damped from the half). No step while the half is pending. A held cap
// returns 2X to the half (not the fast model with the cap on); half -> up lifts the cap (the caller counts the fast
// entry with Rung2RetripsAtOtherEntry). Entering the half from 2X with no cap set asks it (pending).
// P721 (B2b-2b part 1b): no up-step while the half OR the per-frame-cost step is pending (the up would fight the step still landing);
// one predicate for every up-step caller (half up, rung-2 return, level > 0 up)
inline bool LadderUpOk(const LadderCtl& c) { return !c.pending && !c.costPending; }
// P676/P721: Auto offers the cost step only Active, at a running FG multiplier the plan keeps, and never while ANY swap is open (two
// rebuilds never at once) or the latch's own rebuild is asked
inline bool LadderCostStepOpen(bool active, int runMult, int planMult, bool latch, bool asked, bool swapOpen) { return active && runMult >= 2 && planMult == runMult && !swapOpen && !(latch && asked); }
inline LadderCtl LadderCtlUp(LadderCtl c, RungAvail a)
{
    if (!LadderUpOk(c)) return c;
    a = LadderAvailNow(c, a);
    if (c.cap > 0) a.half = c.cap;
    // one rung up (the caller's clean-time rule gates it, P508 damping): none -> 2X -> the half where it exists (mechanisms); off the half
    // = the policy's fg.multiplier up edge, to rung 2 where it exists; else full
    const int r = LadderRank(c.pos);
    const LadderPos n = r == 4 ? LadderPos{ 1, false, false } : r == kRank2X ? (a.half >= 2 ? LadderPos{ 0, false, true } : LadderPos{ 0, a.fast, false })
                      : LadderWalk(c, a, false) == policy::OrderOf(a.preset.v).half && !policy::OrderOf(a.preset.v).half.empty() ? LadderPos{ 0, a.fast, false } : LadderPos{};
    if (LadderRank(c.pos) == 2) { c.liftedCap = c.cap; c.cap = 0; c.msSinceHalfUp = 0.0; }   // P629: left the half upward (gate: LadderHalfUpWins)
    else if (n.halfOn && c.cap <= 0) { c.cap = a.half; c.pending = true; c.pendingMs = 0.0; }   // CAD-21: an entry from below keeps the re-trip count
    c.pos = n;
    return c;
}
// P756 (C1, recovery order): the per-frame-cost ask comes back down one code at a time, LAST in the recovery (at full: level 0, no rung 2,
// no half, no cap, nothing pending; the caller's clean-time rule gates it). taken N > 1 -> ask N-1 through the same pending / landed path
// (the dearer graph is a rebuild; landed -> taken = ask; give-up -> ask back to taken: the cheaper graph keeps running, no new swap, no
// re-ask; P764: the give-up sets lowerDead, which blocks only further lowering, never the down ask; P773: until its retry timer ran out,
// 30 s doubling per further failure on the source). taken 1 -> the memory clears (ask 0: Auto plans uncapped through its own upgrade
// path). A dead cost rung or a failed lowering still waiting for its retry lowers nothing (P787: the dead bit has its own retry timer too;
// a lowering with nothing dearer to build lands, LadderCostLowerSame)
inline bool LadderCostLowerOk(const LadderCtl& c) { return c.pos == LadderPos{} && c.cap <= 0 && LadderUpOk(c) && !c.costDead && !c.lowerDead && c.costTaken > 0; }
// P764: the cost ask's end in one tick (was = before the tick, nc = after): gave up = a dead bit newly set; landed = the pending ended otherwise
// P795: withdrawn = a held lowering taken back (no landing, no failure: no window reset, no timer)
// S16 (P2b): lowering = the ended ask was a lowering (LadderLowering on the ctl before the tick)
struct LadderCostEnd { bool landed = false; bool gaveUp = false; bool withdrawn = false; bool lowering = false; };
inline LadderCostEnd LadderCostEnded(const LadderCtl& was, const LadderCtl& nc, WalkPolicy p)
{
    if (!was.costPending || nc.costPending) return {};
    if (nc.costWithdrawn) return { false, false, true, LadderLowering(was, p) };
    const bool g = (nc.costDead && !was.costDead) || (nc.lowerDead && !was.lowerDead) || nc.lowerFails != was.lowerFails || nc.deadFails != was.deadFails;
    return { !g, g, false, LadderLowering(was, p) };
}
// P773 (orchestrator 12-06): a cost give-up (a down ask or a lowering) starts the same after-landing hold as a landing (the filter stores
// m_ladLandQpc and bumps m_ladWakeSerial: Auto wakes within ~50 ms, LadderPostLandHeld holds every rung but the backstop until Auto
// republished or 1 s). Until then Auto's published code was computed above the pending ask (a lowering: = the taken code, which
// LadderAvailNow zeroes), so a bad window in that gap would take a frame-rate rung instead of the upscaler step
// P795: a withdrawn held lowering too (Auto's code was computed above the pending lower ask: it republishes for the taken ask first)
inline bool LadderCostEndHolds(const LadderCostEnd& e) { return e.gaveUp || e.withdrawn; }
// the clean time a lowering needs: the half's rule, damped (P508-style 16, 64, 120 windows) by down asks soon after a lowering (critic: else
// lower -> land -> re-ask -> land -> lower loops with two rebuilds per cycle)
inline int LadderCostLowerWins(const LadderCtl& c, int lowerRetrips) { const int a = LadderHalfUpWins(c), b = Rung2UpCleanWinsFor(lowerRetrips); return a > b ? a : b; }
// S15: the ask is the order's next state UP from the taken one (an own up list walks its own states); up at the top (or none: a code
// this order does not hold) clears
inline LadderCtl LadderCostLower(LadderCtl c, WalkPolicy p)
{
    if (!LadderCostLowerOk(c)) return c;
    const int up = LadderUp(policy::OrderOf(p.v), c.costTaken);
    if (up <= 0) { c.costAsk = 0; c.costTaken = 0; c.costPendingMs = 0.0; return c; }
    c.costAsk = up; c.costPending = true; c.costPendingMs = 0.0;
    return c;
}
// a new graph (swap retire, quick start, handover, reload, a non-ladder live change: NewGraph): everything clears
inline LadderCtl LadderCtlNewGraph() { return {}; }
// P683 (B2b-1): the per-frame-cost rung's memory beyond a new graph (the landing swap is itself one: LadderCtlNewGraph wipes the ctl;
// since P721 LadderWordNewGraph keeps the word's ask unless a source change is pending). A filter member on the delivery thread; cleared on a source change. askEpoch = the word's epoch at
// a fresh ask (pending false -> true), kept while it stays pending (B2b-2: landed = the capped plan runs on a later epoch)
constexpr uint32_t kNoWalk = ~0u;
// S18 (DR-P1 :28): Auto's per-tick publish to the delivery side, ONE 64-bit store: the landing serial it read (pubFor), the policy
// handle it planned under and that handle's next cost code; the graph thread zeroes only the code (kLadderPubNoNext keeps the rest)
struct LadderPub { uint32_t pubFor = 0, walk = 0; int next = 0; };
static_assert(policy::kIndexBits + policy::kGenBits == 16, "a handle fills the publish word's 16 bits");
inline uint64_t LadderPubPack(const LadderPub& p) { return (uint64_t(p.pubFor) << 32) | (uint64_t(p.walk & 0xFFFFu) << 16) | uint64_t(uint16_t(p.next)); }
inline LadderPub LadderPubUnpack(uint64_t v) { return { uint32_t(v >> 32), uint32_t(v >> 16) & 0xFFFFu, int(uint16_t(v)) }; }
constexpr uint64_t kLadderPubNoNext = ~uint64_t(0xFFFFu);   // fetch_and mask: the code goes, the serial and the handle stay
struct LadderCostMem { int ask = 0; bool pending = false; double pendingMs = 0.0; int taken = 0; bool dead = false; uint32_t askEpoch = 0;
                       bool lowerDead = false; int lowerFails = 0; double lowerRetryMs = 0.0;   // P764/P773: survive a new graph (the retry timer too), cleared by a source change (as dead)
                       int deadFails = 0; double deadRetryMs = 0.0;   // P787: the dead bit's retry timer, the same lifetime
                       // CAD-20: the half's P629 re-trip back-off is per stretch, not per graph (a lift that returns as a swap must not reset it)
                       int halfRetrips = 0; double msSinceHalfUp = -1.0;
                       uint32_t walk = kNoWalk; };   // S18 (DR-P1 P3): the policy handle these codes belong to (none yet: the first walk adopts them)
inline LadderCostMem LadderCostMemOf(const LadderCtl& c, LadderCostMem m, uint32_t epoch)
{
    if (c.costPending && !m.pending) m.askEpoch = epoch;
    m.ask = c.costAsk; m.pending = c.costPending; m.pendingMs = c.costPendingMs; m.taken = c.costTaken; m.dead = c.costDead; m.lowerDead = c.lowerDead;
    m.lowerFails = c.lowerFails; m.lowerRetryMs = c.lowerRetryMs; m.deadFails = c.deadFails; m.deadRetryMs = c.deadRetryMs;
    m.halfRetrips = c.halfRetrips; m.msSinceHalfUp = c.msSinceHalfUp;
    return m;
}
inline LadderCostMem LadderCostMemFor(const LadderCostMem& m, bool sourceChanged) { return sourceChanged ? LadderCostMem{} : m; }
// S18 (DR-P1 P3): a code is a code of one policy's order. Under another handle the ask and the give-up memory clear and taken re-seeds
// as the new order's longest down prefix the running graph holds (no rung type deeper than the old taken code gave up); no rebuild
inline LadderCostMem LadderCostMemWalk(const LadderCostMem& m, WalkPolicy p)
{
    if (m.walk == p.v.h || m.walk == kNoWalk) { LadderCostMem a = m; a.walk = p.v.h; return a; }
    const LadderOrder &was = policy::OrderOf(policy::Ref{ m.walk }), &now = policy::OrderOf(p.v);
    LadderCostMem c; c.walk = p.v.h; c.halfRetrips = m.halfRetrips; c.msSinceHalfUp = m.msSinceHalfUp;
    for (int k = LadderDown(now, 0); k > 0; k = LadderDown(now, k)) {
        bool held = true;
        for (const auto& r : now.rungs) held = held && CostTier(now, r.type, k) <= CostTier(was, r.type, m.taken);
        if (!held) break;
        c.taken = c.ask = k;
    }
    return c;
}
inline LadderCtl LadderCtlReseed(LadderCtl c, const LadderCostMem& m)
{
    c.costAsk = m.ask; c.costPending = m.pending; c.costPendingMs = m.pendingMs; c.costTaken = m.taken; c.costDead = m.dead; c.lowerDead = m.lowerDead;
    c.lowerFails = m.lowerFails; c.lowerRetryMs = m.lowerRetryMs; c.deadFails = m.deadFails; c.deadRetryMs = m.deadRetryMs;
    c.halfRetrips = m.halfRetrips; c.msSinceHalfUp = m.msSinceHalfUp;
    return c;
}
// P690 (B2b-2a): Auto -> delivery: what Auto saw under the ask. epoch = the word's epoch of Auto's tick, code = the pending ask it planned
// under (0 = none), same = its plan equals the RUNNING graph with nothing outstanding (no swap open, not on the epoch it applied on: an
// in-place / live apply clears the settings flag before the epoch moves). One 64-bit atomic; 0 = inert (code 0 never matches an ask)
// P694: applied = Auto applied under THIS ask (code) on this epoch (its rebuild / live apply is outstanding)
// P795: held = the plan is the running graph only after Auto's holds (LadderCostHeldNow: the plan before the holds differs)
struct LadderCostSeen { uint32_t epoch = 0; int code = 0; bool same = false; bool applied = false; bool held = false; };
inline uint64_t LadderCostSeenPack(const LadderCostSeen& s) { return (uint64_t(s.epoch) << 32) | (s.held ? 0x400u : 0u) | (s.applied ? 0x200u : 0u) | (uint64_t(uint8_t(s.code)) << 1) | (s.same ? 1u : 0u); }
inline LadderCostSeen LadderCostSeenUnpack(uint64_t v) { return { uint32_t(v >> 32), int(uint8_t(v >> 1)), (v & 1u) != 0, (v & 0x200u) != 0, (v & 0x400u) != 0 }; }
// P795: Auto's same-graph tick: held when the plan made before the holds was NOT the running graph (samePre = SameGraph(preHold, cur))
inline bool LadderCostHeldNow(bool sameAfter, bool samePre) { return sameAfter && !samePre; }
// P795: a plan-differs tick takes a stale held / same answer back (else a held pending lowering would wait on an old answer)
inline LadderCostSeen LadderCostSeenUnheld(LadderCostSeen s) { if (s.held) { s.held = false; s.same = false; } return s; }
// P809 (orchestrator 12-06): a held lowering whose hold ends WITHOUT an input (route keep, holds-only keep): the plan-differs tick lands it
// as the lowered-ask input does (no 10 s / 20 s measured-cost gates, no "did not hold" watch). Not while the swap latch holds (that tick
// did not yield to the cost step: the latch's rebuild may be in flight); an input already takes the input path
inline bool LadderHeldEndBypass(int heldAsk, int ask, bool pending, bool planDiffers, bool inputs, bool swapLatched)
{
    return planDiffers && pending && !inputs && !swapLatched && heldAsk > 0 && heldAsk == ask;
}
inline bool LadderCostSameNow(bool sameGraph, bool swapOpen, uint32_t epoch, int64_t appliedEpoch) { return sameGraph && !swapOpen && int64_t(epoch) != appliedEpoch; }
inline bool LadderCostAppliedNow(uint32_t epoch, int code, int64_t appliedEpoch, int appliedAsk) { return code > 0 && appliedAsk == code && int64_t(epoch) == appliedEpoch; }
// P694: a fresh ask (pending false -> true against the memory): the delivery side zeroes the seen word before publishing it (a seen from an
// earlier ask, e.g. before a source change, cannot answer it)
inline bool LadderCostFreshAsk(const LadderCtl& c, const LadderCostMem& m) { return c.costPending && !m.pending; }
// P756 (C1): the Auto input from the ladder's cost ask: only while it is PENDING and differs from the ask acted on (a fresh down ask, or the
// recovery's lowered ask: its dearer graph applies at once, else the measured-cost path's 10 s / 20 s gates outlast the 10 s pending timer).
// A move with nothing pending (a give-up's fall back, a landing, a source change, taken 1 -> 0) follows silently: no new swap at once
inline bool LadderAskInput(int ask, int acted, bool pending) { return pending && ask != acted; }
// lowered = the recovery's pending ask gives up less than the one acted on (P756 C1: its dearer per-frame plan applies at once; S16: depth)
inline bool LadderAskLowered(WalkPolicy p, int ask, int acted, bool pending) { return pending && LadderDeeper(policy::OrderOf(p.v), acted, ask); }
// the delivery tick's signal for the pending cost rung: landed = the capped plan runs on a later graph than the ask's; sameGraph = Auto's
// plan under the ask is the graph that ran at the ask (nothing cheaper: give up); swapOpened = a swap is open, the graph moved, or Auto
// applied under the ask on the ask's graph (its rebuild is outstanding: the 30 s timer, not the 10 s one; P694: the explicit applied bit,
// not "not same": another apply on the epoch only blocks "same" and the 10 s timer gives up)
inline LadderCostSig LadderCostSigFrom(const LadderCostMem& m, uint32_t epochNow, const LadderCostSeen& seen, bool swapOpen)
{
    LadderCostSig s;
    if (!m.pending || m.ask <= 0) return s;
    const bool match = seen.code == m.ask;
    s.landed = match && seen.same && seen.epoch == epochNow && epochNow != m.askEpoch;
    s.sameGraph = match && seen.same && seen.epoch == m.askEpoch && epochNow == m.askEpoch && !swapOpen;
    s.swapOpened = swapOpen || epochNow != m.askEpoch || (match && seen.applied && seen.epoch == m.askEpoch);
    s.held = match && seen.same && seen.held && seen.epoch == epochNow && !swapOpen;   // P795: from the seen alone (survives an epoch move)
    return s;
}
// P630 (1): the playback-rate-change cost step (level 1 or 2) is backstop-class: one backstop step per level up to the target. A
// pending half gives its cap up (P629 B); a landed half keeps it (rank >= 2, LadderCapOk holds). Always takes one step, even at the
// target: the filter calls it only at level 0 (the rate-change branch requires level == 0)
inline LadderCtl LadderCtlBackstopTo(LadderCtl c, int targetLevel)
{
    c = LadderCtlBackstop(c);
    while (c.pos.level < targetLevel && c.pos.level < 2) c = LadderCtlBackstop(c);
    return c;
}
// P630 (2): the flush up (level > 0, "full groups fit"). With a held cap the applied multiplier is k/2, so the fit was measured at
// the half: land on the half with the cap kept (half -> up then waits LadderHalfUpWins); no cap: full groups as before
inline LadderCtl LadderCtlFlushUp(LadderCtl c)
{
    c.pos = c.cap > 0 ? LadderPos{ 0, false, true } : LadderPos{ 0, false, false };
    c.pending = false; c.pendingMs = 0.0;
    return c;
}
// P707 (orchestrator 12-06): on the cost rung's LANDING the window history and good count clear (the cheaper plan is judged on fresh
// windows) and grace 2 leaves out the window that straddles the landing unless severe (the half's give-up reset)
// P713 (orchestrator 12-06 (c)): and the screen gate resets (Catastrophic() must not fire from the 8 pre-landing windows)
struct LadderAdmReset { int histN = 0, good = 0, grace = 0; bool scrReset = false; };
inline LadderAdmReset LadderCostLandAdm(bool costLanded, int histN, int good, int grace)
{
    if (!costLanded) return { histN, good, grace, false };
    return { 0, 0, std::max(grace, 2), true };
}
// a real return from rung 2 (stamps m_rungs.rung2.at for P508): rung 2 off onto full groups; the half landing is not one
inline bool LadderRung2Returned(const LadderPos& was, const LadderPos& now) { return was.rung2On && !now.rung2On && !now.halfOn && now.level == 0; }
// P659 (review p653 finding 1): the ladder's published state is ONE atomic word {graph epoch, cap, level, half, rung 2}, so a
// step judged on an old graph's windows can never land on a new graph (the copier's new graph bumps the epoch, the tick's store
// compare-exchanges the whole word it read) and rung 2 / the level / the half / the cap are never published apart
// P681 (B2a): + the per-frame-cost rung's ask and whether it is pending (bit 5); those bits were free, so a word with no cost packs to
// the same value as before. S15: the ask is a state code of the policy's table (kLadderWordStates, ../ladder.h, checked at parse): its
// low three bits in bits 2-4 (where asks 0..7 always were), its high two in the free bits 6-7
struct LadderWord { uint32_t epoch = 0; LadderPos pos; int cap = 0; int costAsk = 0; bool costPending = false; };
constexpr uint64_t LadderPack(const LadderWord& w)
{
    return (uint64_t(w.epoch) << 32) | (uint64_t(uint16_t(w.cap)) << 16) | (uint64_t(uint8_t(w.pos.level)) << 8) | (w.costPending ? 0x20u : 0u)
         | (uint64_t(w.costAsk & 0x7) << 2) | (uint64_t(w.costAsk & 0x18) << 3) | (w.pos.halfOn ? 2u : 0u) | (w.pos.rung2On ? 1u : 0u);
}
constexpr LadderWord LadderUnpack(uint64_t v)
{
    LadderWord w; w.epoch = uint32_t(v >> 32); w.cap = int(uint16_t(v >> 16)); w.pos.level = int(uint8_t(v >> 8));
    w.costAsk = int(((v >> 2) & 0x7u) | ((v >> 3) & 0x18u)); w.costPending = (v & 0x20u) != 0;
    w.pos.halfOn = (v & 2u) != 0; w.pos.rung2On = (v & 1u) != 0; return w;
}
static_assert(kLadderWordStates == 0x20 && LadderUnpack(LadderPack(LadderWord{ 0, {}, 0, kLadderWordStates - 1, true })).costAsk == kLadderWordStates - 1);
// a new graph since the word a tick read (the record's flag)
inline bool LadderNewGraphSince(uint64_t seen, uint64_t now) { return LadderUnpack(now).epoch != LadderUnpack(seen).epoch; }
// the copier's new graph: epoch + 1, rung 2 / half / cap cleared, the level set (level < 0 keeps the current one); one atomic step.
// Returns the word it replaced
// P721: keepCost carries the cost ask + pending into the new graph (the landing swap keeps the cap: Auto never reads ask 0 between the
// swap's retire and the next admission tick's re-seed); false (a source change pending) clears them as before
template <class AtomicU64>
inline uint64_t LadderWordNewGraph(AtomicU64& word, int level, bool keepCost = false)
{
    uint64_t cur = word.load();
    for (;;) {
        const LadderWord o = LadderUnpack(cur); LadderWord n;
        n.epoch = o.epoch + 1; n.pos.level = level < 0 ? o.pos.level : level;
        if (keepCost) { n.costAsk = o.costAsk; n.costPending = o.costPending; }
        if (word.compare_exchange_weak(cur, LadderPack(n))) return cur;
    }
}

}  // namespace pm
