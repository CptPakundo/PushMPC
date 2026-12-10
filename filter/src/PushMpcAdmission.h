// PushMPC filter: FG admission helpers (CPushMpcFilter::AdmissionTick), header-only so filter\tools\auto_test.cpp can
// test them without the filter.
//
// Round 6 (F5, the 9bf476f retest, run 20261129-201916): on a live clip with flashes the admission stepped 8x down to the
// 2X midpoints 0.2 s after pushcore held a flash pair whole, although the full groups measured 22.9 ms against a 30.7 ms
// budget. The GPU timings around it stayed flat (22-25 ms); each pair held whole was followed 8-16 ms later by one
// ~10-20 ms Deliver call into the renderer, after which every Deliver took one refresh and every generated frame
// counted as late (Deliver returned more than half an output interval after its time): 30 of 51 in that window, and
// the same in the next ones (every frame handed over in time, none dropped: the renderer one refresh behind, which
// lasts until a frame is dropped; at 15 s further stalls dropped three and ended it). The stall itself is fixed where it
// starts (round 6b: pushcore's hold compose no longer queues a GPU wait on the host's D3D11 context, HoldDefer.h).
// What stays here is bounded: while the measured cost (the full groups plus the route's work) fits the budget, the window
// with a whole-pair hold and the window after it are not evidence for a step down (a deliberate pass, the flash shown
// as drawn, is no group over the GPU budget); their late frames are counted apart (Auto's delivery check takes them out
// too; the filter's own stats lines and frame log still count every one). Nothing past those two windows is excused:
// a stall that lasts is a real fault, and the admission sees it. Masked holds (objects held on the armed route, often
// on every few pairs) never start it.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <format>
#include <string>
#include <string_view>

namespace pm {

// One 250 ms admission window: generated frames presented, and late (dropped late, or Deliver returned more than half an
// output interval after the frame's time).
struct AdmWin { uint32_t pres, late; };
// The step-down rules (moved here unchanged from AdmissionTick, round 6, so a replay can test them): hist[0] is the
// newest of n (<= 4) windows. Two windows in a row more than a quarter late; while a step up is being probed, one; at
// full groups (level 0), more than 12 % late over the last four.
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
    if (wanted == 3) return rung2 ? 3 : 0;
    return wanted < 0 ? 0 : wanted > 2 ? 2 : wanted;
}
// P497 (the filter ladder, rung 2 wired): the admission level stays 0..2; rung2On = "level 0 on the VFG fast model" (rate
// held). The FG step-down is the last rung: a step down at level 0 takes rung 2 first where it is available; without it
// (VPL, other routes, no model, older core) every decision is the old 0 -> 1 -> 2 path.
struct LadderState { int level; bool rung2On; };
inline int LadderWanted(int level, bool rung2On) { return level == 0 && rung2On ? 3 : level; }
inline LadderState LadderDown(int level, bool rung2On, bool rung2Avail)
{
    if (level == 0 && !rung2On && rung2Avail) return { 0, true };
    return { level + 1 > 2 ? 2 : level + 1, false };
}
// up from level 1: one rung, so to rung 2 where available; level 2 -> 1 as before
inline LadderState LadderUp(int level, bool rung2Avail)
{
    if (level == 1) return { 0, rung2Avail };
    return { level - 1 < 0 ? 0 : level - 1, false };
}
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
struct RungAvail { bool fast = false; int half = 0;   // half = the half-step multiplier (0 = none)
                  int cost = 0; };   // P673: the per-frame-cost rung's ask (Auto-published code, 0 = no cheaper graph at this multiplier / pinned)
// 0 full, 1 fast, 2 half, 3 2X, 4 none
inline int LadderRank(const LadderPos& p) { return p.level >= 2 ? 4 : p.level == 1 ? 3 : p.halfOn ? 2 : p.rung2On ? 1 : 0; }
inline LadderPos LadderDownList(const LadderPos& p, const RungAvail& a)
{
    const int r = LadderRank(p);
    if (r == 0 && a.fast) return { 0, true, false };
    if (r <= 1 && a.half >= 2) return { 0, false, true };
    if (r <= 2) return { 1, false, false };
    return { 2, false, false };
}
// one rung up: none -> 2X -> half (where it exists) -> fast (where it exists) -> full; the caller gates each step with its own
// clean-time rule (P508 damping on the returns from a live rung: Rung2UpCleanWinsFor)
inline LadderPos LadderUpList(const LadderPos& p, const RungAvail& a)
{
    const int r = LadderRank(p);
    if (r == 4) return { 1, false, false };
    if (r == 3) return a.half >= 2 ? LadderPos{ 0, false, true } : LadderPos{ 0, a.fast, false };
    if (r == 2) return { 0, a.fast, false };
    return { 0, false, false };
}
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
// for it: no Rung2NewGraph / AdmissionNewGraph reset): down = the ladder cap went on and the multiplier landed on it; up = the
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
struct LadderCostSig { bool swapOpened = false; bool sameGraph = false; bool landed = false; bool held = false; };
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
                   // kLadderUpCapMax; after landed the ask (the cap) stays in force, after a give-up it falls back to the last landed code (0 = withdrawn)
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
inline bool LadderCostLowerSame(const LadderCtl& c, const LadderCostSig& s) { return c.costAsk < c.costTaken && s.sameGraph && !s.landed && !s.held; }
// P795 (orchestrator 12-06): "nothing dearer to build" is judged BEFORE Auto's holds: a lowering whose dearer plan is only HELD back does
// not land (P787 would have moved taken down onto the held graph, then the next lowering, ... and the full graph all at once when the
// hold ended); it waits pending with no timer, no dead bit and no hold, and is re-checked when the hold ends (one code at a time). It
// overrides landed and both timers. Only at full: off full (a backstop step, a half) the tick withdraws it (no failure)
inline bool LadderCostLowerHeld(const LadderCtl& c, const LadderCostSig& s) { return c.costPending && c.costAsk < c.costTaken && s.held; }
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
inline RungAvail LadderAvailNow(const LadderCtl& c, RungAvail a) { if (c.halfDead) a.half = 0; if (c.costDead || a.cost <= c.costTaken) a.cost = 0; return a; }
// P667: the delivery tick's rung availability (the one owner; the rows call it too). halfPub = the published half, halfFor = the applied
// multiplier it was computed from (one load), appliedNow = the applied multiplier now. With the cap off: no half computed for another
// multiplier (a lift landing between the two loads) and none while a lifted cap has not left the screen yet (8 -> 4 -> 2 otherwise)
// P681 (B2a): cost = Auto's published per-frame-cost code (m_ladderCostNext), through LadderAvailNow (dead / <= taken -> 0)
inline RungAvail LadderAvailLive(const LadderCtl& c, bool fast, int halfPub, int halfFor, int appliedNow, int cost = 0)
{
    int half = LadderHalfAvail(halfPub, appliedNow, c.cap);
    if (c.cap <= 0 && (halfFor != appliedNow || (c.liftedCap > 0 && appliedNow == c.liftedCap))) half = 0;
    return LadderAvailNow(c, { fast, half, cost });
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
// P726 (orchestrator 12-06): while ANY swap is open (start..retire or abandon, the quick start included) the ladder takes no step at all
// (no cost rung, half, 2X, rung 2 or frame-rate rung, no up-step) and the window is not counted (it measures the swap transient); only the
// catastrophic backstop (screen gate on, level < 2) steps, checked first. After the landing the windows are judged again, the cost rung first.
// P729 (orchestrator 12-06 14:15): the hold is CAPPED at kSwapHoldMaxMs per open swap (the P289 excuse limit, = kSwapExcuseBeforeHandoverMs,
// asserted in auto_test): past it, or with no known age, the windows take the pre-P726 path again (P289: severe and past-3.5 s windows count;
// P302: an old graph attached past the overlap cap is judged normally). This also bounds the no-screen-gate case (no backstop) and the
// handover-to-retire span, which no timer ends. The quick start counts as a swap, capped the same way (its age from the quick handover)
inline constexpr double kSwapHoldMaxMs = 3500.0;
enum class LadderWinPath { Judge, Backstop, SwapHold };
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
// P738 (orchestrator 12-06 14:31): a pending cost ask whose swap is open past kSwapHoldMaxMs (or of unknown age, as P729) stays pending
// (the swap is not cancelled; kCostSwapMaxMs still ends it), but a SEVERE window (GraceSevere: the P289 meaning, excuse ordinary windows,
// never severe ones) releases its hold for that step: the down step may take the next rung (LadderDownList: rung 2, half, 2X or the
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
// one step down. The backstop takes the old FG step at once (never waits for a pending half; a held cap stays, rank >= 2). Otherwise
// nothing while the half is pending; entering the half sets the cap and the pending state and keeps rung 2 as it was.
inline LadderCtl LadderCtlDown(LadderCtl c, RungAvail a, bool backstop, bool costRelease = false)
{
    if (backstop) {
        const LadderState s = LadderDownBackstop(c.pos.level);
        if (c.pending) c.cap = 0;   // P629 B: a half that had not landed gives its cap up (else 2X -> half returns capped with no timer)
        c.pos = { s.level, false, false }; c.pending = false; c.pendingMs = 0.0;
        return c;
    }
    // P795: a bad window while a lowering is held: withdraw it only (no step, no ask: Auto republishes its code for the taken ask first,
    // the filter runs the P773 end path); the next bad window asks a cheaper code fresh
    if (!c.pending && c.costPending && c.costHeld) return LadderCostWithdraw(c);
    if (c.pending || (c.costPending && !costRelease)) return c;   // P673: a pending cost rung holds the rate too (only the backstop steps); P738: unless released (severe, past the swap hold)
    a = LadderAvailNow(c, a);
    {   // P673: the per-frame-cost gate: full with no fast model, or fast -> ask the cheaper per-frame graph first (pos unchanged); P738: never a re-ask while one is pending
        const int r = LadderRank(c.pos);
        if (!c.costPending && a.cost > 0 && ((r == 0 && !a.fast) || r == 1)) { c.costPending = true; c.costPendingMs = 0.0; c.costAsk = a.cost; return c; }
    }
    LadderPos n = LadderDownList(c.pos, a);
    if (n.halfOn && !c.pos.halfOn) {
        n.rung2On = c.pos.rung2On; c.cap = a.half; c.pending = true; c.pendingMs = 0.0;
        if (c.halfRetrips == 0) c.halfRetrips = Rung2RetripsAfterEntry(0, c.msSinceHalfUp);   // P629: a down entry soon after leaving it upward; CAD-21: sticky
    }
    c.pos = n;
    return c;
}
// the pending half per admission tick: Landed -> rung 2 off (NOT a return from rung 2: no return stamp, LadderRung2Returned);
// GiveUp (3 s) -> the cap comes off, the half is dead on this graph, the next rung (2X) is taken. The caller stores the level
// first and rung 2 after (P498 d).
inline LadderCtl LadderCtlTick(LadderCtl c, int appliedMult, double dtMs, const LadderCostSig& cs = {}, double lowerRetryBaseMs = kCostLowerRetryMs)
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
    if (LadderCostLowerHeld(c, cs)) {   // P795: held back by Auto: at full it waits (no timer, no failure); off full it is withdrawn
        if (c.pos == LadderPos{} && c.cap <= 0 && !c.pending) { c.costHeld = true; c.costPendingMs = 0.0; }
        else c = LadderCostWithdraw(c);
    }
    else if (c.costPending) {   // P673: its own timer, above the half's early return (both can be pending); never moves pos or cap
        c.costPendingMs += dtMs < 0 ? 0.0 : dtMs;
        CostPending h = CostPendingState(cs, c.costPendingMs);
        if (h == CostPending::GiveUp && LadderCostLowerSame(c, cs)) h = CostPending::Landed;   // P787: nothing dearer to build -> lands
        if (h == CostPending::Landed) { c.costPending = false; c.costPendingMs = 0.0; c.costTaken = c.costAsk; }
        else if (h == CostPending::GiveUp) {   // P764: a lowering (ask < taken) gives up into lowerDead, a down ask into costDead
            if (c.costAsk < c.costTaken) {     // P773: lowerDead until the retry timer ran out (30 s, doubling per further failure)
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
    if (!c.pending) return c;
    c.pendingMs += dtMs < 0 ? 0.0 : dtMs;
    const HalfPending h = HalfPendingState(appliedMult, c.cap, c.pendingMs);
    if (h == HalfPending::Landed) { c.pending = false; c.pendingMs = 0.0; c.pos.rung2On = false; }
    else if (h == HalfPending::GiveUp) { c.pending = false; c.pendingMs = 0.0; c.cap = 0; c.halfDead = true; c.pos = { 1, false, false }; }
    return c;
}
// one step up (the caller's clean-time rule gates it; P508-damped from the half). No step while the half is pending. A held cap
// returns 2X to the half (LadderUp would give the fast model with the cap on); half -> up lifts the cap (the caller counts the fast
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
    const LadderPos n = LadderUpList(c.pos, a);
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
struct LadderCostEnd { bool landed = false; bool gaveUp = false; bool withdrawn = false; };
inline LadderCostEnd LadderCostEnded(const LadderCtl& was, const LadderCtl& nc)
{
    if (!was.costPending || nc.costPending) return {};
    if (nc.costWithdrawn) return { false, false, true };
    const bool g = (nc.costDead && !was.costDead) || (nc.lowerDead && !was.lowerDead) || nc.lowerFails != was.lowerFails || nc.deadFails != was.deadFails;
    return { !g, g };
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
inline LadderCtl LadderCostLower(LadderCtl c)
{
    if (!LadderCostLowerOk(c)) return c;
    if (c.costTaken <= 1) { c.costAsk = 0; c.costTaken = 0; c.costPendingMs = 0.0; return c; }
    c.costAsk = c.costTaken - 1; c.costPending = true; c.costPendingMs = 0.0;
    return c;
}
// a new graph (swap retire, quick start, handover, reload, a non-ladder live change: Rung2NewGraph): everything clears
inline LadderCtl LadderCtlNewGraph() { return {}; }
// P683 (B2b-1): the per-frame-cost rung's memory beyond a new graph (the landing swap is itself one: LadderCtlNewGraph wipes the ctl;
// since P721 LadderWordNewGraph keeps the word's ask unless a source change is pending). A filter member on the delivery thread; cleared on a source change. askEpoch = the word's epoch at
// a fresh ask (pending false -> true), kept while it stays pending (B2b-2: landed = the capped plan runs on a later epoch)
struct LadderCostMem { int ask = 0; bool pending = false; double pendingMs = 0.0; int taken = 0; bool dead = false; uint32_t askEpoch = 0;
                       bool lowerDead = false; int lowerFails = 0; double lowerRetryMs = 0.0;   // P764/P773: survive a new graph (the retry timer too), cleared by a source change (as dead)
                       int deadFails = 0; double deadRetryMs = 0.0;   // P787: the dead bit's retry timer, the same lifetime
                       // CAD-20: the half's P629 re-trip back-off is per stretch, not per graph (a lift that returns as a swap must not reset it)
                       int halfRetrips = 0; double msSinceHalfUp = -1.0; };
inline LadderCostMem LadderCostMemOf(const LadderCtl& c, LadderCostMem m, uint32_t epoch)
{
    if (c.costPending && !m.pending) m.askEpoch = epoch;
    m.ask = c.costAsk; m.pending = c.costPending; m.pendingMs = c.costPendingMs; m.taken = c.costTaken; m.dead = c.costDead; m.lowerDead = c.lowerDead;
    m.lowerFails = c.lowerFails; m.lowerRetryMs = c.lowerRetryMs; m.deadFails = c.deadFails; m.deadRetryMs = c.deadRetryMs;
    m.halfRetrips = c.halfRetrips; m.msSinceHalfUp = c.msSinceHalfUp;
    return m;
}
inline LadderCostMem LadderCostMemFor(const LadderCostMem& m, bool sourceChanged) { return sourceChanged ? LadderCostMem{} : m; }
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
// P809: the log's name for a per-frame-cost code (code 5 = Auto's deband off; 1-4 the upscaler's)
inline const char* LadderStepName(int code) { return code >= 5 ? "deband" : "upscaler"; }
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
// P690: only a RAISED ask is an Auto input (acted = the ask last taken; the filter lets it follow a lower ask down without an input)
inline bool LadderAskRaised(int ask, int acted) { return ask > acted; }
// P756 (C1): the Auto input from the ladder's cost ask: only while it is PENDING and differs from the ask acted on (a fresh down ask, or the
// recovery's lowered ask: its dearer graph applies at once, else the measured-cost path's 10 s / 20 s gates outlast the 10 s pending timer).
// A move with nothing pending (a give-up's fall back, a landing, a source change, taken 1 -> 0) follows silently: no new swap at once
inline bool LadderAskInput(int ask, int acted, bool pending) { return pending && ask != acted; }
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
    c = LadderCtlDown(c, {}, true);
    while (c.pos.level < targetLevel && c.pos.level < 2) c = LadderCtlDown(c, {}, true);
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
// a real return from rung 2 (stamps m_rung2ReturnAt for P508): rung 2 off onto full groups; the half landing is not one
inline bool LadderRung2Returned(const LadderPos& was, const LadderPos& now) { return was.rung2On && !now.rung2On && !now.halfOn && now.level == 0; }
// the cap the Auto tick hands Decide, read AFTER the latch update. Latched with the swap asked (sticky until the retire) or the
// dropped-cap Decide a real swap (the filter's own live-able predicate says it needs a new graph): the delivery cap alone. Latched
// but not a real swap: the merged cap (a same-graph k/2 -> k live raise under load would reset the ladder). The P461 keep then
// clears through CapKeepCleared(keepFor, this): a non-swap trial keeps it armed.
inline int LadderCapResolved(int deliveryCap, int ladderCap, bool latched, bool swapAsked, bool realSwap)
{
    if (latched && (swapAsked || realSwap)) return deliveryCap > 0 ? deliveryCap : 0;
    return LadderCapMerged(deliveryCap, ladderCap);
}
// P629 L: the Auto tick reads the ladder cap ONCE and keeps both values: raw (the lift reads it) and resolved (Decide reads it).
// LadderLiftApply takes this pair, never a bare int: a resolved 0 (latched + swap asked) must not read as "lift owed" at k/2
struct LadderCapRead { int raw = 0, resolved = 0; };
inline LadderCapRead LadderCapReadOnce(int deliveryCap, int ladderCap, bool latched, bool swapAsked, bool realSwap)
{
    return { ladderCap > 0 ? ladderCap : 0, LadderCapResolved(deliveryCap, ladderCap, latched, swapAsked, realSwap) };
}
// TryApplyLive: what a landed live multiplier change resets. A ladder step (LadderMultStep on the caps the applied settings carried)
// keeps the position, re-trips and the ladder state (no Rung2NewGraph / AdmissionNewGraph) but still clears the window history and
// grace (the old multiplier's windows) and keeps the route hold
struct LiveApplyReset { bool newGraph = false, clearHist = false, routeHold = false, epochOnly = false; };
// P694: no multiplier change with the ladder's cost ask pending: the capped plan applied live (e.g. a VSR level) moves the epoch so the
// ask can land; window history and route hold stay. P699 (orchestrator 12-06): the EPOCH ONLY (LadderWordEpochOnly), not a new graph:
// the FG graph keeps its model, so rung 2 and the half-dead flag stay true
// P707 (orchestrator 12-06): the epoch-only bump only when FG method, FG quality and multiplier are unchanged (fgSame); any other live
// apply under the ask (e.g. an FG quality change) is a real new graph (the P694 route: Rung2NewGraph, window history kept)
inline LiveApplyReset LadderLiveApplyReset(bool multChanged, bool ladderStep, bool costPending = false, bool fgSame = true)
{
    if (!multChanged) return { costPending && !fgSame, false, false, costPending && fgSame };
    return { !ladderStep, true, true, false };
}
// P707: FG method (backend), FG quality (VFG quality, PushFlow tier, DLSS-G lite) and multiplier equal (S = PushCoreSettings)
template <class S>
inline bool LadderFgSame(const S& a, const S& b)
{
    return a.fgBackend == b.fgBackend && a.vfgQuality == b.vfgQuality && a.fgTier == b.fgTier && a.fgLite == b.fgLite && a.multiplier == b.multiplier;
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
// P707 (orchestrator 12-06): on the cost rung's LANDING the window history and good count clear (the cheaper plan is judged on fresh
// windows) and grace 2 leaves out the window that straddles the landing unless severe (the half's give-up reset)
// P713 (orchestrator 12-06 (c)): and the screen gate resets (Catastrophic() must not fire from the 8 pre-landing windows)
struct LadderAdmReset { int histN = 0, good = 0, grace = 0; bool scrReset = false; };
inline LadderAdmReset LadderCostLandAdm(bool costLanded, int histN, int good, int grace)
{
    if (!costLanded) return { histN, good, grace, false };
    return { 0, 0, std::max(grace, 2), true };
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
// P718: the R-RATE1 restore's lookup: the graph stored for this rate key, only when it was decided for the same settings and display
template <class Map, class S, class D>
inline const typename Map::mapped_type* RateGraphRecall(const Map& m, int key, const S& s, const D& d)
{
    const auto it = m.find(key);
    return it != m.end() && it->second.settings == s && it->second.display == d ? &it->second : nullptr;
}
// the cap lift, LEVEL-triggered: owed while the ladder cap is 0 and the applied multiplier still sits on the cap the last live apply
// carried (survives every Auto `continue` until it lands). A cap-only raise from there bypasses P501 AutoUpgradeHeldLadder (half -> up
// turns rung 2 on) and the failed-upgrade block, and must NOT stamp m_lastUpgradeQpc (P333 would read rung 2 as a failed upgrade)
struct LadderLift { bool owed = false, bypassHeld = false, bypassFailed = false, stampAllowed = true; };
inline LadderLift LadderLiftApply(const LadderCapRead& capRead, int appliedMult, int capAtLastLiveApply, bool capOnlyRaise, int nextMult)
{
    const bool owed = capRead.raw <= 0 && capAtLastLiveApply > 0 && appliedMult == capAtLastLiveApply;
    const bool lift = owed && capOnlyRaise && nextMult > appliedMult;
    return { owed, lift, lift, !lift };
}
// P640 (3): which Auto `continue`s an owed cap lift skips: only P501 (bypassHeld) and both failed-upgrade blocks (bypassFailed). Every
// other wait (disarm, same graph, lateral, graph age 10 s / cost change 20 s, predicted > 0.95 budget) still holds it. Known limit:
// the 0.95-budget wait can mean "never" (a plan at k in the 0.95-1.0 band stays at k/2 after a transient load); the later
// headroom-gated up-step round owns it
inline bool LadderAutoWaits(const LadderLift& l, bool p501Held, bool failedBlock, bool otherWait)
{
    return otherWait || (p501Held && !l.bypassHeld) || (failedBlock && !l.bypassFailed);
}
// Left c: the P461 VSR clamp (filter ~7031) as a pure function: while the keep is armed and the graph is the same but the VSR level,
// no raise
inline int CapKeepSrClamp(bool keepArmed, bool sameButSr, int nextSrQ, int curSrQ) { return keepArmed && sameButSr && nextSrQ > curSrQ ? curSrQ : nextSrQ; }
// swap rungs (VSR level down, anime upscaler -> RTX VSR) run only behind an active live rung that has held >= 10 s, never during
// a swap and never within 3 s of a retire (P450 guard b). msSinceRetire < 0 = no retire yet
inline constexpr double kSwapBehindLiveMs = 10000.0, kSwapAfterRetireMs = 3000.0;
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
// P501/P756: no Auto upgrade while the ladder is off full (rung 2 carries the load, the half-step, level > 0: 2X or no generated
// frames): the upgrade waits (re-decided on a later tick) instead of counting as "not an upgrade" (which would skip the budget check
// and the 5-minute block). An input that is ONLY the delivery cap's change (a ladder cap lift) does not bypass it while level > 0;
// any other input (settings, display, frame rate, the cost ask) and every step-down apply. true = hold the upgrade now
inline bool AutoUpgradeHeldLadder(bool up, bool inputs, bool capOnlyInput, const LadderPos& p)
{
    return up && (inputs ? (capOnlyInput && p.level > 0) : (p.rung2On || p.halfOn || p.level > 0));
}
// P640 (4): the Auto tick's realSwap for a latched ladder cap: a trial choice (delivery cap only) is no swap when it applies live (the
// same graph at the running multiplier, multiplier up to built: the ~7080 rule pushcore applySettings enforces) or when the upgrade
// hold keeps it (S3e: ONE upgrade check for both: the hold's own verdict, isUpgrade = the filter's IsUpgrade; dropping the cap is a
// cap-only input, so the hold keeps an upgrade only off full groups): then the merged cap stays and the cost step stays offered.
// sameGraph = the filter's SameGraph (it compares the multiplier first, hence the substitution); built 0 (unknown) = not live
template <class S, class SameG, class Up>
inline bool LadderTrialIsSwap(const S& cur, const S& trial, int builtMult, SameG sameGraph, Up isUpgrade, const LadderPos& p)
{
    S t = trial; t.multiplier = cur.multiplier;
    return !((sameGraph(t, cur) && trial.multiplier <= builtMult) || AutoUpgradeHeldLadder(isUpgrade(cur, trial), true, true, p));   // an input: only offFull counts
}
// P504 TEST ONLY: PUSHMPC_TEST_LATE_LOAD="<startS>:<durS>:<pct>[:persist]" counts pct % of a window's generated frames late
// from +start s for dur s after the first delivered frame, so a test row can show the ladder (rung 2) without a real load.
// Unset or invalid = off (identity). Not on rung 2 unless persist (models a load the fast model absorbs).
// P591 (F): ":persist=rung2" = the load persists on rung 2 (the fast model) and the half-step absorbs it; ":persist=half" = it
// persists on rung 2 and the half-step too (the 2X step absorbs it); ":persist" = everywhere (as before). No persist = the first
// live rung (rung 2 or the half-step) absorbs it.
struct LateLoadCfg { bool on = false; double startMs = 0, durMs = 0; int pct = 0; bool persist = false, persistRung2 = false, persistHalf = false; };
inline LateLoadCfg LateLoadFromEnv(const char* e)
{
    LateLoadCfg c; int v[3] = {}; int i = 0;
    if (!e) return c;
    for (; i < 3; ++i) {
        if (*e < '0' || *e > '9') return c;
        while (*e >= '0' && *e <= '9') { if (v[i] > 100000) return c; v[i] = v[i] * 10 + (*e++ - '0'); }
        if (i < 2 && *e++ != ':') return c;
    }
    const std::string_view tail = *e == ':' ? std::string_view(e + 1) : std::string_view();
    const bool persist = tail == "persist", pRung2 = tail == "persist=rung2", pHalf = tail == "persist=half";
    if ((*e && !persist && !pRung2 && !pHalf) || v[1] <= 0 || v[2] <= 0 || v[2] > 100) return c;
    c.on = true; c.startMs = 1000.0 * v[0]; c.durMs = 1000.0 * v[1]; c.pct = v[2]; c.persist = persist;
    c.persistRung2 = persist || pRung2 || pHalf; c.persistHalf = persist || pHalf;
    return c;
}
// late' for one window: gen = the window's generated frames (pres + late); msSinceFirst < 0 = no frame delivered yet
inline uint64_t TestLateInject(uint64_t late, uint64_t gen, double msSinceFirst, const LateLoadCfg& c, bool onRung2, bool onHalf = false)
{
    if (!c.on || msSinceFirst < c.startMs || msSinceFirst >= c.startMs + c.durMs || (onRung2 && !c.persistRung2) || (onHalf && !c.persistHalf)) return late;
    const uint64_t want = gen * uint64_t(c.pct) / 100;   // P508: rounded down, so a small window never exceeds pct
    return want > late ? want : late;
}
// P498 (d): the level sent from a consistent (level, rung 2) pair. Writers order their stores so no transition passes
// through (level 0, rung 2 off): down from rung 2 stores the level first, up into rung 2 stores rung 2 first; the reader
// reads rung 2, the level, rung 2 again and retries when rung 2 changed in between
template <class AtomicBool, class AtomicInt>
inline int LadderSentConsistent(const AtomicBool& rung2On, const AtomicInt& level, const AtomicBool& rung2Avail)
{
    for (;;) {
        const bool r1 = rung2On.load();
        const int l = level.load();
        if (rung2On.load() == r1) return LadderLevelSent(LadderWanted(l, r1), rung2Avail.load());
    }
}
// P659 (review p653 finding 1): the ladder's published state is ONE atomic word {graph epoch, cap, level, half, rung 2}, so a
// step judged on an old graph's windows can never land on a new graph (the copier's new graph bumps the epoch, the tick's store
// compare-exchanges the whole word it read) and rung 2 / the level / the half / the cap are never published apart
// P681 (B2a): + the per-frame-cost rung's ask (costAsk, 0..7 in bits 2-4; codes <= kLadderUpCapMax) and whether it is pending (bit 5);
// those bits were free, so a word with no cost packs to the same value as before
struct LadderWord { uint32_t epoch = 0; LadderPos pos; int cap = 0; int costAsk = 0; bool costPending = false; };
inline uint64_t LadderPack(const LadderWord& w)
{
    return (uint64_t(w.epoch) << 32) | (uint64_t(uint16_t(w.cap)) << 16) | (uint64_t(uint8_t(w.pos.level)) << 8) | (w.costPending ? 0x20u : 0u)
         | (uint64_t(w.costAsk & 7) << 2) | (w.pos.halfOn ? 2u : 0u) | (w.pos.rung2On ? 1u : 0u);
}
inline LadderWord LadderUnpack(uint64_t v)
{
    LadderWord w; w.epoch = uint32_t(v >> 32); w.cap = int(uint16_t(v >> 16)); w.pos.level = int(uint8_t(v >> 8));
    w.costAsk = int((v >> 2) & 7u); w.costPending = (v & 0x20u) != 0;
    w.pos.halfOn = (v & 2u) != 0; w.pos.rung2On = (v & 1u) != 0; return w;
}
// the tick's store: succeeds only if the word is still exactly the one the tick read (same epoch, same values); seen is advanced
// on success so a later store in the same tick chains from it; false = a new graph came in between: nothing is published
template <class AtomicU64>
inline bool LadderWordStore(AtomicU64& word, uint64_t& seen, const LadderPos& pos, int cap, int costAsk = 0, bool costPending = false)
{
    LadderWord w = LadderUnpack(seen); w.pos = pos; w.cap = cap; w.costAsk = costAsk; w.costPending = costPending;
    uint64_t expect = seen; const uint64_t next = LadderPack(w);
    if (!word.compare_exchange_strong(expect, next)) return false;
    seen = next; return true;
}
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
// P699 (orchestrator 12-06): the live landing of the per-frame-cost step keeps the FG graph (a live VSR-level / upscaler apply does not
// change it): the EPOCH ONLY moves (the ask can land), every other field stays (rung 2, the half, the cap, the cost ask). The marker
// (epochOnlyTo = the new epoch) is stored BEFORE each exchange; readers read the word first, then the marker
template <class AtomicU64, class AtomicU32>
inline uint64_t LadderWordEpochOnly(AtomicU64& word, AtomicU32& epochOnlyTo)
{
    uint64_t cur = word.load();
    for (;;) {
        LadderWord n = LadderUnpack(cur); n.epoch += 1;
        epochOnlyTo = n.epoch;
        const uint64_t next = LadderPack(n);
        if (word.compare_exchange_weak(cur, next)) return next;
    }
}
// the word moved by exactly one epoch-only bump since seen (every other bit equal, the marker names the new epoch)
inline bool LadderEpochOnlyMove(uint64_t seen, uint64_t now, uint32_t epochOnlyTo)
{
    const uint32_t es = uint32_t(seen >> 32), en = uint32_t(now >> 32);
    return en == es + 1 && en == epochOnlyTo && uint32_t(seen) == uint32_t(now);
}
// the admission tick top's reset: the copier's request, or the epoch moved by anything but one epoch-only bump (the ctl keeps halfDead,
// the cost fields and the re-trip counts across an epoch-only bump; rung 2 / the half / the cap are re-read from the word, which kept them)
inline bool LadderTickTopReset(bool resetRaised, uint64_t seen, uint64_t now, uint32_t epochOnlyTo)
{
    if (resetRaised) return true;
    return uint32_t(seen >> 32) != uint32_t(now >> 32) && !LadderEpochOnlyMove(seen, now, epochOnlyTo);
}
// P721 (B2b-2b part 1b): the whole admission tick top as one pure step: reset (new graph), clear (source change), re-seed (the cost
// memory), pos + cap from the word just read, the cost signal from Auto's seen, the tick, the cap sweep, and the publish signal
// (anything differs from the ctl or the word just read). The filter keeps the reads (word, marker, reset, source clear) in P659 order
// P787: costSame = the tick's cost signal said same graph (with a landing in the tick: a lowering that had nothing dearer to build)
struct LadderTickTopOut { LadderCtl was; LadderCtl nc; LadderCostMem mem; bool reset = false; bool publish = false; bool costSame = false; bool costHeld = false; };
inline LadderTickTopOut LadderTickTop(LadderCtl ctl, const LadderCostMem& mem, bool resetRaised, uint64_t seen, uint64_t now, uint32_t epochOnlyTo,
                                      bool srcChanged, const LadderCostSeen& costSeen, bool swapOpen, int appliedMult, double dtMs)
{
    LadderTickTopOut o;
    o.reset = LadderTickTopReset(resetRaised, seen, now, epochOnlyTo);
    if (o.reset) ctl = LadderCtlNewGraph();
    o.mem = LadderCostMemFor(mem, srcChanged);
    ctl = LadderCtlReseed(ctl, o.mem);
    const LadderWord w = LadderUnpack(now);
    ctl.pos = w.pos; ctl.cap = w.cap;
    o.was = ctl;
    const LadderCostSig sig = LadderCostSigFrom(o.mem, w.epoch, costSeen, swapOpen);
    o.costSame = sig.sameGraph; o.costHeld = sig.held;
    LadderCtl nc = LadderCtlTick(ctl, appliedMult, dtMs, sig);
    if (LadderCapSweep(nc.pos, nc.pending, nc.cap)) nc.cap = 0;
    o.nc = nc;
    o.publish = !(nc.pos == ctl.pos) || nc.cap != ctl.cap || nc.pending != ctl.pending || nc.costPending != w.costPending || nc.costAsk != w.costAsk;
    return o;
}
// the level sent from one read of the word (replaces LadderSentConsistent's re-read loop)
inline int LadderSentWord(uint64_t v, bool rung2Avail) { const LadderWord w = LadderUnpack(v); return LadderLevelSent(LadderWanted(w.pos.level, w.pos.rung2On), rung2Avail); }
inline bool AdmissionBad(const AdmWin* hist, int n, int level, bool probing)
{
    auto lateFrac = [](const AdmWin& w) { return (w.pres + w.late) ? double(w.late) / double(w.pres + w.late) : 0.0; };
    bool bad = false;
    if (n >= 2) {
        const AdmWin& a = hist[0]; const AdmWin& b = hist[1];
        bad = a.pres + a.late >= 3 && b.pres + b.late >= 3 && lateFrac(a) > 0.25 && lateFrac(b) > 0.25;
    }
    if (!bad && probing && n >= 1) {
        const AdmWin& a = hist[0];
        bad = a.pres + a.late >= 3 && lateFrac(a) > 0.25;
    }
    if (!bad && n >= 4 && level == 0) {
        uint32_t p = 0, l = 0;
        for (int i = 0; i < 4; ++i) { p += hist[i].pres; l += hist[i].late; }
        bad = p + l >= 8 && double(l) > 0.12 * double(p + l);
    }
    return bad;
}

// A grace window (after activation, a handover, Run, a seek: the first GPU batches run cold) is left out of the history
// unless it is severe: at least 6 generated frames late and more than half of them (moved here from AdmissionTick, P71).
inline bool GraceSevere(uint64_t pres, uint64_t late) { return late >= 6 && late * 2 > pres + late; }
// P71: the grace windows a seek gets (armed at the first submit after the flush; Run gives the same two)
constexpr int kSeekGraceWindows = 2;

class HoldExcuse {
public:
    // One admission window. wholeHolds: PushCoreStats.holdFlashes now (pairs held whole, cumulative for the running
    // graph; < 0 = not reported). costFits: the measured full groups (with the route's work) fit the budget. true = this
    // window's late frames do not count for the admission: a whole-pair hold in it, or in the window before.
    bool Window(int64_t wholeHolds, bool costFits)
    {
        bool held = false;
        if (wholeHolds >= 0) {
            if (m_seen >= 0 && wholeHolds > m_seen) held = true;
            m_seen = wholeHolds;   // a smaller value: a new graph (its count starts again), the new baseline
        }
        const bool excused = costFits && (held || m_after);
        m_after = held;   // the window after the hold, at most; never further
        return excused;
    }
    void Reset() { m_seen = -1; m_after = false; }

private:
    int64_t m_seen = -1;
    bool m_after = false;
};

// Round 14 (F3-mixed delivery, W11 run 20261130-235759 and W10 run 20261130-205440): the admission stepped down to the 2X
// midpoints on the graph that ran before an Auto reload (in the reload's drain, or before it), and the level stayed on
// the graph the reload built: the new graph (Auto's new decision, with the route's measured cost in it) ran 2X midpoints
// until four clean windows and the hold time had passed, 1.4-1.6 s after 'settings reloaded' (the frame log: 21 ms steps,
// one generated frame per source frame, inside the judged stretch). The level is a verdict on the graph whose windows it
// read: a graph that a reload builds starts at full groups and its own windows decide, with the two grace windows every
// reload gives (a severe window still steps down at once; the step-down rules are unchanged). A live apply ('settings
// applied live') keeps the graph, and the level with it, unless it changed the multiplier (round 15a: the multiplier
// changes on the running graph; its pairs are then other pairs, as a new graph's); a flush and a rate change keep their
// own rules.
struct AdmNewGraph { int level; int grace; int histN; int good; };
inline AdmNewGraph AdmissionNewGraph(int /*levelOfTheOldGraph*/) { return { 0, 2, 0, 0 }; }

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
constexpr double kSwapExcuseBeforeHandoverMs = 3500.0;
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

// P282: swap admission TRACE (shadow only: nothing here changes a decision). While a seamless swap is open (and 2 s past
// its end) AdmissionTick logs one "FG admission trace:" line per window with two counterfactuals of the normal rules
// (two-window 25 %, four-window 12 % at full groups, grace windows, severe) WITHOUT the swap excuse: "as built" is fed
// only the windows the real tick judged (a try-lock skip loses its window, as the build before P278 did); "as designed"
// is fed every window (none lost). Both start from the real history, grace and level at the swap's first traced window
// and take the new graph's reset (AdmissionNewGraph) at the retire. Not modelled: a step up, the probing one-window rule,
// a flush or rate change inside the span (the history reset only).
enum class AdmCf { Keep, GraceLeftOut, StepDown, AtLowest };
struct AdmShadow {
    AdmWin hist[4] = {};
    int n = 0, grace = 0, level = 0;
    void Seed(const AdmWin* h, int hn, int g, int lv) { for (int i = 0; i < 4; ++i) hist[i] = h[i]; n = hn; grace = g; level = lv; }
    void NewGraph() { const AdmNewGraph ng = AdmissionNewGraph(level); level = ng.level; grace = ng.grace; n = ng.histN; }
    void ResetHistory() { n = 0; }
    // one window under the normal rules (AdmissionTick's order: grace, history, AdmissionBad without probing)
    AdmCf Window(uint32_t pres, uint32_t late)
    {
        if (grace > 0) {
            --grace;
            if (!GraceSevere(pres, late)) { n = 0; return AdmCf::GraceLeftOut; }
        }
        for (int i = 3; i > 0; --i) hist[i] = hist[i - 1];
        hist[0] = { pres, late };
        n = n < 4 ? n + 1 : 4;
        if (!AdmissionBad(hist, n, level, false)) return AdmCf::Keep;
        if (level >= 2) return AdmCf::AtLowest;
        ++level; n = 0; grace = 2;
        return AdmCf::StepDown;
    }
};
// plain words for one counterfactual verdict (levelAfter: the shadow's level after the window)
inline const char* AdmCfText(AdmCf c, int levelAfter)
{
    switch (c) {
    case AdmCf::StepDown: return levelAfter == 1 ? "step down to 2X" : "step down to no generated frames";
    case AdmCf::GraceLeftOut: return "grace window, left out";
    case AdmCf::AtLowest: return "bad, already at no generated frames";
    default: return levelAfter == 0 ? "keep (full groups)" : levelAfter == 1 ? "keep (2X)" : "keep (no generated frames)";
    }
}
// P282 (A4): the true late share of a window. pres = every generated frame delivered (on time or late), late = delivered
// late + dropped, so the rules' late / (pres + late) counts the late-delivered frames twice in the denominator; the true
// share is late / (delivered on time + late) = late / (pres + dropped). -1 = empty window.
inline double TrueLateShare(uint64_t pres, uint64_t late, uint64_t dropped) { return pres + dropped ? double(late) / double(pres + dropped) : -1.0; }
inline double RulesLateShare(uint64_t pres, uint64_t late) { return pres + late ? double(late) / double(pres + late) : -1.0; }
// P282 (A2): the trace span: the swap open, or at most kSwapTraceAfterMs after it ended (retire or abandon); at most
// kSwapTraceLines lines per swap
constexpr double kSwapTraceAfterMs = 2000.0;
constexpr int kSwapTraceLines = 24;
inline bool SwapTraceSpan(bool swapOpen, double msSinceSwapEnd) { return swapOpen || (msSinceSwapEnd >= 0.0 && msSinceSwapEnd <= kSwapTraceAfterMs); }
// P282: one trace line (AdmissionTick's trace; stable prefix "FG admission trace:" for a checker)
struct SwapTraceIn {
    double msSinceStart; const char* phase; const char* exitWhy;
    uint64_t pres, late, dropped; int level, grace; bool swapExcused;
    const char* built; const char* designed;
};
inline std::string SwapTraceLine(const SwapTraceIn& t)
{
    const double rs = RulesLateShare(t.pres, t.late), ts = TrueLateShare(t.pres, t.late, t.dropped);
    return std::format("FG admission trace: +{:.0f} ms {}: {}; {} delivered, {} late ({} dropped): {:.1f} % as the rules count (late of delivered + late), true late share {:.1f} % ({} of {}); level {}, grace {} left; swap excuse {}; old rules as built: {}; as designed: {}",
        t.msSinceStart, t.phase, t.exitWhy, t.pres, t.late, t.dropped, rs < 0 ? 0.0 : rs * 100.0, ts < 0 ? 0.0 : ts * 100.0, t.late, t.pres + t.dropped, t.level, t.grace,
        t.swapExcused ? "applied" : "no", t.built, t.designed);
}
// P282 (item 2): the level the new graph's first submit carries at a swap's handover (TrySwapHandover; the decision moved
// here unchanged): admission on -> the new graph's own level (AdmissionNewGraph: full groups); changed = it differs from
// the old graph's level (then m_fgLevel is set and this one line is logged); admission off -> the submit's level is left
// as it was (submitLevel -1) and nothing changes.
struct AdmHandover { int submitLevel; bool changed; const char* line; };
inline AdmHandover AdmissionAtHandover(bool admission, int levelWas)
{
    if (!admission) return { -1, false, nullptr };
    const AdmNewGraph ng = AdmissionNewGraph(levelWas);
    if (levelWas == ng.level) return { ng.level, false, nullptr };
    return { ng.level, true,
             levelWas == 1 ? "FG admission: the new graph starts at full groups at handover (the old graph ran 2X midpoints only)"
                           : "FG admission: the new graph starts at full groups at handover (the old graph ran no generated frames)" };
}
// P289 (P285 runs 1/2/6: a step down just before or after the quick handover kept the full graph at 2X for 3.1-4.4 s): the
// quick graph's retire resets the level for the full graph as the swap's retire does (AdmissionNewGraph: full groups,
// history and clean count reset); the quick start's own grace (8 windows) stays. admission off -> nothing changes.
// changed = the level differs from the quick graph's (then one line is logged).
struct AdmQuickRetire { int level; int histN; int good; bool changed; const char* line; };
inline AdmQuickRetire AdmissionAtQuickRetire(bool admission, int levelWas, int histN, int good)
{
    if (!admission) return { levelWas, histN, good, false, nullptr };
    const AdmNewGraph ng = AdmissionNewGraph(levelWas);
    if (levelWas == ng.level) return { ng.level, ng.histN, ng.good, false, nullptr };
    return { ng.level, ng.histN, ng.good, true,
             levelWas == 1 ? "FG admission: the full graph starts at full groups at the quick graph's retire (the quick graph's windows had stepped down to 2X midpoints only)"
                           : "FG admission: the full graph starts at full groups at the quick graph's retire (the quick graph's windows had stepped down to no generated frames)" };
}

// P302 (P299 review 6a): the Deliver-stall line's span tag: "quick start +N ms" in a quick start's overlap (timed from
// the quick handover), "swap +N ms" in a seamless swap (from the swap's start); the on-screen checker counts them apart
inline std::string SwapSpanTag(bool quickStart, double msSinceSpanStart)
{
    return std::format(", {} +{:.0f} ms", quickStart ? "quick start" : "swap", msSinceSpanStart);
}

// P291: the idle quick graph parked through a seamless swap (a second retired slot beside the swap's old graph). Nothing
// is closed at the swap's start any more: that close stalled MPC-VR's Deliver 8-13 ms in 6 of 6 on-screen runs (P288,
// onset A). The parked graph is released once, after the swap's retire, or together with the retired slot (pause, seek,
// flush, the file closes, video memory short, device lost); an abandoned swap puts it back into the retired slot (the
// state before the swap). Take empties the slot: one owner, one release. Used under the filter's core lock.
template <class T> struct ParkedGraph {
    T* core = nullptr;
    // P302 (P299 review 7): quiet release mode keeps the graph parked from the previous swap until the next quiet moment;
    // when the next swap starts first, it moves here (not closed at the swap's start, the stall P291 removed) and goes at
    // that swap's retire (TakeAtRetire) or with the next quiet moment (Take)
    T* older = nullptr;
    // swap start: the retired slot's graph moves here and the retired slot is empty. A graph already parked: keepOlder
    // (quiet mode) moves it to 'older' (released at the retire); otherwise (not expected: retire mode releases it at the
    // retire) it comes back for release, as does an 'older' one already there
    T* Park(T*& retired, bool keepOlder = false)
    {
        if (!retired) return nullptr;
        T* prev = core; core = retired; retired = nullptr;
        if (prev && keepOlder && !older) { older = prev; return nullptr; }
        return prev;
    }
    // one graph per call (loop until nullptr): the newest parked first, then the older one
    T* Take() { if (T* c = core) { core = nullptr; return c; } T* o = older; older = nullptr; return o; }
    // P293: the swap's retire. 'retire' mode releases the parked graphs here; 'quiet' mode keeps the newest for the next
    // quiet moment (pause, seek / flush, the file closes, video memory short, device lost: all of them Take) and releases
    // only an older one (P302). One graph per call (loop until nullptr)
    T* TakeAtRetire(bool quietMode) { if (T* o = older) { older = nullptr; return o; } return quietMode ? nullptr : Take(); }
    // an abandoned swap: the newest back into an empty retired slot (nothing to release); a full slot hands it back for
    // release; an older one is released too. One graph per call (loop until nullptr)
    T* Unpark(T*& retired)
    {
        if (core && !retired) { retired = core; core = nullptr; }
        if (T* o = older) { older = nullptr; return o; }
        return Take();
    }
    bool Has() const { return core != nullptr || older != nullptr; }
    bool HasOlder() const { return older != nullptr; }
};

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
        if (n >= kScrWins && Missing(kScrWins, 0.30, false) >= kScrWins) return ScrWhy::SevereScreen;
        if (!suspicion) return ScrWhy::No;
        if (probing) return ScrMissFrac(h[0]) > 0.10 ? ScrWhy::CostAndScreen : ScrWhy::NoScreenMiss;
        // sustained overload the GPU timings see: > 10 % missing in 4 of the last 6 windows, cost over budget in 3 of the
        // last 4 windows that had cost figures
        int known = 0, over = 0;
        for (int i = 0; i < (n < 4 ? n : 4); ++i) if (h[i].costKnown) { ++known; over += h[i].costOver; }
        if (Missing(6, 0.10, false) >= 4 && known >= 3 && over >= 3) return ScrWhy::CostAndScreen;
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
        if (g.Missing(6, 0.10, false) >= 4) ++confirmed;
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
// P455 (P454 section 3): one compact CSV line per admission window (every tick past the 250 ms check, judged or not):
// every input of the decision, the suspicion, the gate's verdict and the action, so a replay can re-run each decision.
// -1 = not known in this window. action: keep / down / up / left out / reset (and the exit's reason in the last column)
struct AdmCsvRow {
    double qpcMs = 0, winMs = 0; int level = 0; uint32_t mult = 0; double srcStepMs = 0, refreshHz = 0;
    uint64_t pres = 0, late = 0, dropped = 0, lateRaw = 0, held = 0;
    int qpState = -1; ScrWin scr; int statsOk = -1, busyRun = 0;
    double fullRecentMs = -1; int fullRecentN = 0; double reducedRecentMs = -1; int reducedRecentN = 0;
    double ratio = -1, routeMs = 0, predictedFull = -1, budget = -1, costAgeMs = -1;
    int swapOpen = 0, oldAttached = 0, quickPhase = 0, trOpen = 0;
    double msSinceSwapStart = -1, msSinceHandover = -1, msSinceTeardown = -1;
    int holdExcused = 0, heldNetOn = 0, grace = 0, histN = 0, probing = 0, goodRun = 0; double backoffS = 0, holdUntilLeftMs = 0;
    int suspicion = -1; ScrWhy gate = ScrWhy::No;
};
constexpr const char* kAdmCsvHeader =
    "qpc_ms,win_ms,level,mult,src_step_ms,refresh_hz,pres,late,dropped,late_raw,held_on_time,qp_state,qp_ok,expected,drawn,rdrop,miss_pct,"
    "stats_ok,busy_run,full_recent_ms,full_recent_n,reduced_recent_ms,reduced_recent_n,ratio,route_ms,predicted_full,budget,cost_known,cost_over,cost_age_ms,"
    "swap_open,old_attached,quick_phase,tr_open,ms_since_swap_start,ms_since_handover,ms_since_teardown,transition,hold_excused,held_net_on,grace,hist_n,"
    "probing,good_run,backoff_s,hold_until_left_ms,suspicion,gate,action,why,scr_unknown";
// S2a: the record tail (log-only, nothing in the product reads it), appended after scr_unknown: the inputs the 51 columns lack,
// so a replay can feed the stepper every fact of both Auto loops (ev win = an admission window, plan = a 1 s Auto tick)
enum AdmRecFlag : int { kRecAdmOn = 1, kRecReloading = 2, kRecActive = 4, kRecRunning = 8, kRecFlushed = 16, kRecRateChanged = 32,
                        kRecLadReset = 64, kRecNewGraph = 128, kRecCtl = 256, kRecQuick = 512 };   // kRecCtl: the whole ctl, else from the word
struct AdmRec {
    const char* ev = "win"; int flags = 0; double swapAgeMs = -1; int lock = -1;   // swap age: the core's m_swapQpc clock; lock -1 not reached, 0 busy, 1 taken
    int graceIn = -1, histIn = -1, goodIn = -1;   // at the tick's entry: a between-window change = the previous row's after vs these
    uint64_t ladWord = 0; LadderCtl lad; double sinceUpMs = -1, sinceDownMs = -1, sinceProbeMs = -1; int changes = 0, rung2Retrips = 0, costLowerRetrips = 0;
    ScreenGate scr;
    const double* dec = nullptr;   // S2a-2: a plan row's Decide inputs (kDecIn values, AutoTag::dec), written after scr_hist
};
// S2a-2: Decide's inputs as the tick's real Decide call saw them (-1 = not reached this tick: an early exit)
inline constexpr int kDecIn = 17;
// P324: from this many admission windows in a row with the core lock busy, a window is judged from the delivery counts
// with the last locked window's swap state (the filter's delivery thread and the replay classifier read this one value)
inline constexpr int kAdmBusyJudgeAfter = 3;
constexpr const char* kAdmRecTail =
    "ev,flags,swap_age_ms,lock,grace_in,hist_n_in,good_in,lad_word,lad_level,rung2_on,half_on,cap,pending,pending_ms,half_dead,half_retrips,ms_since_half_up,"
    "lifted_cap,cost_pending,cost_pending_ms,cost_ask,cost_taken,cost_dead,lower_dead,lower_fails,lower_retry_ms,dead_fails,dead_retry_ms,cost_held,"
    "cost_withdrawn,since_up_ms,since_down_ms,since_probe_ms,changes,rung2_retrips,cost_lower_retrips,scr_n,scr_hist,"
    "set_serial,cap,src_w,src_h,src_fps,src_hdr,src_class,disp_hz,disp_w,disp_h,disp_hdr,disp_vrr,learn_session,cost_ms,budget_ms,out_mult,out_graph";
inline int AdmRecTail(char* buf, size_t cap, const AdmRec& r)
{
    LadderCtl l = r.lad;
    if (!(r.flags & kRecCtl)) { const LadderWord w = LadderUnpack(r.ladWord); l = {}; l.pos = w.pos; l.cap = w.cap; l.costAsk = w.costAsk; l.costPending = w.costPending; }
    int n = std::snprintf(buf, cap, ",%s,%d,%.1f,%d,%d,%d,%d,%llu,%d,%d,%d,%d,%d,%.1f,%d,%d,%.1f,%d,%d,%.1f,%d,%d,%d,%d,%d,%.1f,%d,%.1f,%d,%d,%.1f,%.1f,%.1f,%d,%d,%d,%d,",
        r.ev, r.flags, r.swapAgeMs, r.lock, r.graceIn, r.histIn, r.goodIn, (unsigned long long)r.ladWord, l.pos.level, int(l.pos.rung2On), int(l.pos.halfOn), l.cap,
        int(l.pending), l.pendingMs, int(l.halfDead), l.halfRetrips, l.msSinceHalfUp, l.liftedCap, int(l.costPending), l.costPendingMs, l.costAsk, l.costTaken,
        int(l.costDead), int(l.lowerDead), l.lowerFails, l.lowerRetryMs, l.deadFails, l.deadRetryMs, int(l.costHeld), int(l.costWithdrawn),
        r.sinceUpMs, r.sinceDownMs, r.sinceProbeMs, r.changes, r.rung2Retrips, r.costLowerRetrips, r.scr.n);
    for (int i = 0; i < r.scr.n && n > 0 && size_t(n) < cap; ++i) {   // h[0] newest; bits qpOk 1, costKnown 2, costOver 4, transition 8, unknown << 4
        const ScrWin& w = r.scr.h[i];
        n += std::snprintf(buf + n, cap - size_t(n), "%s%u/%u/%u/%d", i ? ";" : "", w.expected, w.drawn, w.rdrop,
                           int(w.qpOk) | int(w.costKnown) << 1 | int(w.costOver) << 2 | int(w.transition) << 3 | int(w.unknown) << 4);
    }
    for (int i = 0; r.dec && i < kDecIn && n > 0 && size_t(n) < cap; ++i) n += std::snprintf(buf + n, cap - size_t(n), ",%.3f", r.dec[i]);
    return n > 0 && size_t(n) + 1 < cap ? n + std::snprintf(buf + n, cap - size_t(n), "\n") : -1;
}
inline int AdmCsvLine(char* buf, size_t cap, const AdmCsvRow& r, const char* action, const char* why, const AdmRec* rec = nullptr);
// S2a: one record line (the 51 columns + the tail) to the admission file; both Auto loops write through it (fwrite locks the stream)
inline void AdmRecWrite(FILE* f, const AdmCsvRow& row, const AdmRec& rec, const char* action, const char* why)
{
    char buf[2048];
    const int len = f ? AdmCsvLine(buf, sizeof buf, row, action, why, &rec) : -1;
    if (len > 0) std::fwrite(buf, 1, size_t(len) < sizeof buf ? size_t(len) : sizeof buf - 1, f);
}
template <class F> struct AtExit { F f; ~AtExit() { f(); } };   // S2a: the Auto tick's record row at every exit of the tick
// S2a-2: the 1 s Auto loop's actions, one bit per kind. Every action site in AutoLoop tags its tick (recTag(kAct...)), and the
// tick's plan row carries the kinds ('|'-joined in the action column, "hold" = none), apply's reason as the why, and Decide's inputs
enum AutoAct : uint32_t { kActApply = 1, kActCapSet = 2, kActCapLift = 4, kActNoCap = 8, kActSettle = 16, kActLatchSet = 32, kActLatchClear = 64,
                          kActRoute = 128, kActRouteDwell = 256, kActReCost = 512, kActUpgradeFailed = 1024, kActKept = 2048, kActMultHold = 4096, kActNrHold = 8192 };
inline constexpr const char* kAutoActNames[] = { "apply", "cap set", "cap lift", "no cap", "settle", "latch set", "latch clear", "route", "route dwell",
                                                 "re-cost", "failed upgrade", "kept", "mult hold", "nr hold" };
struct AutoTag {
    uint32_t acts = 0; std::string why; double dec[kDecIn];
    static constexpr size_t kWhyMax = 240;   // the apply reason's cap in the record line (a bounded field for the reader)
    AutoTag() { std::fill(dec, dec + kDecIn, -1.0); }
    void operator()(uint32_t a, std::string_view w = {}) {   // why: apply's reason (no quote: the reader splits on it), at most 240 chars
        acts |= a;
        if (!w.empty()) { why.assign(w.substr(0, kWhyMax)); std::replace(why.begin(), why.end(), '"', '\''); }
    }
    template <class S, class Src, class D, class C> void In(uint32_t serial, const S& s, const Src& src, const D& d, uint32_t learn, const C& c) {
        const double v[kDecIn] = { double(serial), double(s.autoCap), double(src.w), double(src.h), src.fps, double(src.hdr), double(src.contentClass), d.refreshHz,
                                   double(d.width), double(d.height), double(d.hdr), double(d.vrr), double(learn), c.predictedMs, c.budgetMs, double(c.multiplier), double(GraphMultOf(c)) };   // CAD-18: + the graph k (part B: its built k)
        std::copy(v, v + kDecIn, dec);
    }
    std::string Action() const {
        std::string a;
        for (size_t i = 0; i < std::size(kAutoActNames); ++i) if (acts >> i & 1) a += (a.empty() ? "" : "|") + std::string(kAutoActNames[i]);
        return a.empty() ? "hold" : a;
    }
};
inline int AdmCsvLine(char* buf, size_t cap, const AdmCsvRow& r, const char* action, const char* why, const AdmRec* rec)
{
    const int n = std::snprintf(buf, cap,
        "%.3f,%.1f,%d,%u,%.3f,%.3f,%llu,%llu,%llu,%llu,%llu,%d,%d,%u,%u,%u,%.1f,"
        "%d,%d,%.2f,%d,%.2f,%d,%.2f,%.2f,%.2f,%.2f,%d,%d,%.0f,"
        "%d,%d,%d,%d,%.0f,%.0f,%.0f,%d,%d,%d,%d,%d,"
        "%d,%d,%.1f,%.0f,%d,%s,%s,\"%s\",%d\n",
        r.qpcMs, r.winMs, r.level, r.mult, r.srcStepMs, r.refreshHz, (unsigned long long)r.pres, (unsigned long long)r.late, (unsigned long long)r.dropped,
        (unsigned long long)r.lateRaw, (unsigned long long)r.held, r.qpState, int(r.scr.qpOk), r.scr.expected, r.scr.drawn, r.scr.rdrop, ScrMissFrac(r.scr) * 100.0,
        r.statsOk, r.busyRun, r.fullRecentMs, r.fullRecentN, r.reducedRecentMs, r.reducedRecentN, r.ratio, r.routeMs, r.predictedFull, r.budget,
        int(r.scr.costKnown), int(r.scr.costOver), r.costAgeMs,
        r.swapOpen, r.oldAttached, r.quickPhase, r.trOpen, r.msSinceSwapStart, r.msSinceHandover, r.msSinceTeardown, int(r.scr.transition), r.holdExcused, r.heldNetOn,
        r.grace, r.histN, r.probing, r.goodRun, r.backoffS, r.holdUntilLeftMs, r.suspicion, ScrWhyText(r.gate), action, why ? why : "", int(r.scr.unknown));
    if (!rec || n <= 0 || size_t(n) >= cap) return n;
    const int t = AdmRecTail(buf + n - 1, cap - size_t(n) + 1, *rec);   // over the base line's '\n'
    return t > 0 ? n - 1 + t : -1;
}
// The frames the clock expects on screen in a window: output rate at the level (0 = the full multiplier, 1 = 2X midpoints,
// 2 = source frames only), capped at the display's refresh when known
inline uint32_t ScrExpected(double srcStepMs, uint32_t mult, int level, double refreshHz, double windowMs)
{
    if (srcStepMs <= 0.0 || windowMs <= 0.0) return 0;
    const double k = level <= 0 ? double(mult) : level == 1 ? (mult >= 2 ? 2.0 : 1.0) : 1.0;
    double fps = 1000.0 / srcStepMs * k;
    if (refreshHz > 1.0 && fps > refreshHz) fps = refreshHz;
    return uint32_t(fps * windowMs / 1000.0 + 0.5);
}

}  // namespace pm
