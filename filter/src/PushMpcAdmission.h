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
#include "../../logic/auto/step/move.h"   // the moves (Plan, Commit) and, through it, the ladder and the window evidence with its pure step

namespace pm {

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
