// held_state.h: the state of held-frame re-timing: the queue, the marks and their still gate, the ledgers its log lines are made from
#pragma once
#include "engine/src/core_types.h"
#include "veyra/Log.h"
#include <atomic>
#include <cmath>
#include <deque>
#include <format>
#include <map>
#include <set>

namespace pushmpc::core {

// held-frame re-timing: detection, the frames that wait, the route's gate
struct HeldRoute {
    // ---- held-frame re-timing (PushCoreSettings.heldFrames; HeldFrames.h, PushCoreHeld.h) ----
    pushmpc::HeldDetector held;
    bool heldEligible = false;             // the test pass initialised on this device
    bool warming = false;                  // warmUp(): synthetic frames go straight to the graph
    bool swapOpen = false;                 // P290: opened by a seamless swap (pushcore_swap_next_open), next to a playing graph
    bool warmReduced = false;              // P290 (a2): the swap's warm-up frame-generation groups run midpoint only
    bool fastAsked = false;                // P477: this graph asked the engine for the VFG fast model (it may still decline it)
    static constexpr uint32_t kRatioPairs = 240;   // the pairs the held ratio looks back over
    pushmpc::held::HeldRatio heldRatio{kRatioPairs};
    // round 16 (HeldFrames.h RepeatCadence): a repeat the strict test misses (a 24p-in-29.97 pulldown repeat coded with
    // noise) is held for the re-timing and the route gate, but no evidence of drawn animation (heldRatio, evidence)
    pushmpc::held::RepeatCadence repeatCad;
    pushmpc::HeldDetector held2;           // s against s - 2 (whole-frame numbers only)
    bool held2Ok = false;
    int prevIngestSlot2 = -1;              // the slot of the frame two before (-1: a discontinuity between)
    Pending gmQPending;                    // P686g TEST ONLY (route Q): the q held frame's queue entry, built at its own ingest
    int prevIngestSlot = -1;              // the ingress slot of the source frame before (the test's reference)
    int pumpError = PUSHCORE_OK;           // a graph failure while canSubmit fed the graph: the next submit returns it
    uint64_t ingestSeq = 0;
    Clock::time_point lastIngest{};
    static constexpr double kIngestIdleMs = 250.0;   // no source frame for 250 ms: the stream paused or ended (poll)
    bool heldLogged = false;
    // Animation Auto: until the route arms (held_queue.h routeGate) frames go to the graph as with Animation Off and only the held-frame
    // test runs (heldDetecting), its results read later without a wait. Animation On (heldFrames 2): armed from the first frame (not on
    // the quick-start graph: once the full setup takes over).
    // Round 8: the quick-start graph (PUSHCORE_FLAG_QUICK_GRAPH): the gate measures, the route never arms (HeldFrames.h
    // RouteArmed); pushcore_routeHandover hands the gate to the full graph (carryPending: the full graph's first frame logs
    // where it starts) or ends the quick role when no full graph comes (armLogPending: an arm then is logged at the next frame)
    bool quickGraph = false;
    bool carryPending = false, armLogPending = false;
    // round 12b: what a full graph's open sees of this instance's gate before the handover (the live quick graphs,
    // gQuickLive below; HeldFrames.h QuickGateArmedFor): the host's device and whether the gate is armed now
    const void* hostDevice = nullptr;
    std::atomic<bool> gateArmedNow{false};
    struct DetPending { uint64_t seq = 0; bool compared = false; int64_t pts = 0; uint64_t test11 = 0; };
    std::deque<DetPending> detPending;     // disarmed: tested frames whose result is not read yet (source order)
    bool routeWaitLogged = false;
    bool routeProofLogged = false;         // "first held frame re-timed" once per arming (a live proof; the totals come at teardown)
    static constexpr uint32_t kEvidencePairs = 240;            // the pairs the evidence looks back over
    pushmpc::held::CadenceEvidence evidence{kEvidencePairs};              // the live-action gate for partly held frames
    pushmpc::held::CadenceEvidence partialEvidence{kEvidencePairs};       // round 17: exact partial holds only (DrawnEvidence)
    // round 17: held frames whose held / distinct pattern is locked (HeldFrames.h CadenceLock: a regular cadence, e.g. a 24p
    // pan pulled to 29.97 whose repeat the strict test already holds): repaired whole without the drawn evidence, as a
    // phase-locked repeat is (submit thread)
    std::set<uint64_t> cadenceLockedSeq;
    // The live-action gate for PARTLY held frames (a wholly held frame is always repaired): animation repeats its drawings
    // to the noise floor, live action never does (HeldFrames.h CadenceEvidence). Round 18: Animation On (heldFrames 2) arms
    // the route but no longer opens this gate (HeldFrames.h ContentGate): the content decides as in Auto.
    // Round 17 (HeldFrames.h DrawnEvidence): the held drawings must include exact PARTIAL holds (a part held between two
    // of its own drawing steps while the rest of the picture changes: layers). Wholly held frames alone are no proof of
    // drawn animation (MEASURED: a game capture with irregular dropped frames gave 289 wholly held frames and 0 exact
    // partial holds in 518; TV anime 20 of 230 frames; a 24p-in-29.97 anime pan 0 of 480: its repeats keep their own rule;
    // round 19, a part's cells counted as they are: the game 3 of 515, that anime 52 of 314)
    bool animationGate(uint32_t heldFrames) { const bool e = evidence.Animation(); return pushmpc::held::ContentGate(heldFrames, e, partialEvidence.Size(), partialEvidence.Ratio()); }
    // the drawn evidence of one planned frame (the content gate, animationGate): wholly held frames and exact partial holds
    void pushDrawnEvidence(const PlanResult& plan, uint64_t seq, int64_t pts, bool trace) {
        using namespace pushmpc::held;
        bool exact = false;
        for (const auto& g : plan.groups) exact |= IsExactRepeat(g);
        // round 16: a phase-locked repeat (a pulldown) is repaired as a wholly held frame, but it says nothing about drawings
        const DrawnPush d = DrawnEvidencePush(plan.repeat, plan.wholly, exact);
        evidence.Push(d.evidence);
        partialEvidence.Push(d.partial);
        if (trace) veyra::log::info("pushcore", std::format("repair trace: evidence at source frame {} (pts {:.3f} s): {}", seq, double(pts) / 1e7,
            plan.repeat ? "a repeat (none)" : plan.wholly ? "wholly held" : exact ? "an exact partial hold" : "none"));
    }
    // the route's gates, asked with what they read of the core: Animation (heldFrames; 0 without settings), FG running at 2x or more, the
    // hold stage's sides on and its live transient test wanting the queue (HoldComposeStage::transientsWanted)
    struct Reads { bool haveSettings = false; uint32_t heldFrames = 0; bool fgRunning = false, holdOn = false, transientsWanted = false, gateArmed = false; };
    bool heldDetecting(const Reads& r) const { return heldEligible && r.haveSettings && r.heldFrames != 0 && r.fgRunning && !warming; }
    bool routeArmed(const Reads& r) const { return pushmpc::held::RouteArmed(r.haveSettings, r.heldFrames, r.gateArmed, quickGraph); }
    bool retimingOn(const Reads& r) const { return heldDetecting(r) && routeArmed(r); }
    bool holdActive(const Reads& r) const { return r.holdOn && retimingOn(r); }   // the planner's hold plans (the armed route)
    bool queueOn(const Reads& r) const { return heldDetecting(r) && (routeArmed(r) || r.transientsWanted); }   // the armed route or the live flash / impact hold
    bool transientOnly(const Reads& r) const { return queueOn(r) && !routeArmed(r); }
    bool composeOn(const Reads& r) const { return r.holdOn && queueOn(r); }
    void routeProof(uint64_t seq, int64_t pts, const char* how) {
        if (routeProofLogged) return;
        routeProofLogged = true;
        veyra::log::info("pushcore", std::format("held-frame route: first held frame re-timed since it armed: source frame {} (pts {:.3f} s), {}", seq, double(pts) / 1e7, how));
    }
};

// flash and insert marks and their still gate, for the round 6 hold without re-timing and the armed route where the content is not drawn
struct TransientState {
    std::map<uint64_t, pushmpc::held::FrameStat> tStat;          // per frame: the whole-frame numbers (pumpHeld, source order)
    std::map<uint64_t, pushmpc::held::TransientMarks> tMarks;    // per frame: its transient marks (needs s+1, s+2)
    // P40 (HoldPlan.h StillBefore): the marks that pass the still gate (what is held) and the gate's verdict per frame (the
    // armed route asks it too where the content is not drawn); tMarks stay ungated (the gate leaves their steps out)
    std::map<uint64_t, pushmpc::held::TransientMarks> tGated;
    std::map<uint64_t, bool> tStill;
    static constexpr size_t kTransientKeep = size_t(pushmpc::held::kStillLookback) + 8;
    uint64_t tLastStat = 0; bool tAnyStat = false;
    uint64_t tHeldPairs = 0, tFlashPairs = 0, tInsertPairs = 0, tPairs = 0;
    static constexpr uint64_t kTransientHoldLogFirst = 20;   // the whole holds (route not armed) logged one by one
    uint64_t tMarked = 0, tReleased = 0, tArmedReleased = 0;   // P40: marked frames, of them released by the still gate; armed route pairs released
    bool markedAt(uint64_t q) const {
        if (auto a = tMarks.find(q); a != tMarks.end() && (a->second.flash || a->second.insert)) return true;
        if (q == 0) return false;
        auto b = tMarks.find(q - 1);
        return b != tMarks.end() && b->second.flash2;
    }
    void transientPush(uint64_t seq, const pushmpc::held::FrameStat& f) {
        using namespace pushmpc::held;
        tStat[seq] = f; tLastStat = seq; tAnyStat = true;
        if (seq >= 3) {   // the marks of seq - 2 (needs seq - 3 .. seq)
            FrameStat w[4];
            for (int k = 0; k < 4; ++k) { auto it = tStat.find(seq - 3 + uint64_t(k)); if (it != tStat.end()) w[k] = it->second; }
            const uint64_t s = seq - 2;
            const TransientMarks m = DetectTransientLite(w);
            tMarks[s] = m;
            // P40: the still gate on the shot before s (frames s-1, s-2, ... newest first; the one past the last for its mean)
            FrameStat back[kStillLookback + 1]; bool marked[kStillLookback + 1]; int n = 0;
            for (uint64_t q = s; q > 0 && n <= kStillLookback; ) {
                --q;
                auto it = tStat.find(q);
                if (it == tStat.end()) break;
                back[n] = it->second; marked[n] = markedAt(q); ++n;
            }
            const StillVerdict v = StillBefore(back, marked, n);
            tStill[s] = v.still;
            tGated[s] = v.still ? m : TransientMarks{};
            if (m.flash || m.flash2 || m.insert) {
                ++tMarked;
                if (!v.still && ++tReleased <= 10)
                    veyra::log::info("pushcore", std::format("transient released at source frame {} ({}): the shot before it was not near-still ({} clean pairs, median change {:.1f} codes, moved blocks {:.0f} %{}): interpolated, not held",
                        s, m.flash ? "a flash" : m.flash2 ? "a two-frame flash" : "an inserted frame", v.pairs, std::isnan(v.codes) ? 0.0 : double(v.codes),
                        std::isnan(v.blocks) ? 0.0 : 100.0 * v.blocks, v.pairs < kStillMinHistory ? ", too few since the last cut" : v.age > kStillStale ? ", too long since the last clean pair" : ""));
            }
        }
        while (tStat.size() > kTransientKeep) tStat.erase(tStat.begin());
        while (tMarks.size() > kTransientKeep) tMarks.erase(tMarks.begin());
        while (tGated.size() > 8) tGated.erase(tGated.begin());
        while (tStill.size() > 16) tStill.erase(tStill.begin());
    }
    // P40: the armed route, content not drawn (pulled-down live action): a whole-picture hold only where the still gate let
    // the pair's frames through (its plans come from the planner's own transient test; the gate's verdict is this one)
    void stillFilter(uint64_t seq, pushmpc::held::HoldPlan& p) {
        using namespace pushmpc::held;
        if (!p.whole || !(p.kinds & (HoldPlan::Flash | HoldPlan::Insert))) return;
        auto at = [&](uint64_t q) { auto it = tStill.find(q); return it != tStill.end() && it->second; };
        if ((seq >= 1 && at(seq - 1)) || at(seq)) return;
        p.whole = false; p.nearest = false; p.kinds = uint8_t(p.kinds & ~(HoldPlan::Flash | HoldPlan::Insert));
        ++tArmedReleased;
    }
    // the hold plan of the pair ending at seq (side 0's mode and flags), from the marks of seq - 2 .. seq (missing = none), as the still gate let them
    pushmpc::held::HoldPlan transientPlan(uint64_t seq, pushmpc::held::AnimMode mode, uint32_t flags) const {
        using namespace pushmpc::held;
        auto mk = [&](uint64_t q) { auto it = tGated.find(q); return it == tGated.end() ? TransientMarks{} : it->second; };
        HoldPlan p;
        TransientHold(mode, flags, false, seq >= 2 ? mk(seq - 2) : TransientMarks{}, seq >= 1 ? mk(seq - 1) : TransientMarks{}, mk(seq), p);
        return p;
    }
};

// who pumped, who disarmed the route and what held the queue's head
struct PumpLedger {
    uint64_t directSlotBusy = 0;   // P151: submits refused BUSY by the direct-path slot guard (must stay 0 after the canSubmit fix)
    // P181 evidence counters (this instance; counting only, no behaviour change): which pump the route's disarms landed in,
    // and how often canSubmit's own pump switched the queue off (the P147 window) and the slot rule then refused
    enum : uint8_t { kSiteOther = 0, kSiteCanSubmit, kSitePoll, kSiteSubmitTail, kSiteDrain, kSiteCount };
    struct PumpSiteScope {
        uint8_t& s; uint8_t prev;
        PumpSiteScope(uint8_t& site, uint8_t v) : s(site), prev(site) { s = v; }
        ~PumpSiteScope() { s = prev; }
    };
    uint8_t pumpSite = kSiteOther;
    uint64_t disarmsBy[kSiteCount] = {};
    uint64_t canSubmitQueueOff = 0, canSubmitQueueOffRefused = 0, canSubmitQueueOffOldYes = 0;
    // round 8, pushcore_routeHandover: this (the full graph) takes the quick graph's gate before its first frame
    bool carriedArmed = false;
    // round 8b, pushcore_routeAdopt: the gate of the instance before (closed already, the same file) from the host's blob
    bool adoptPending = false;
    int seqFeedSite = 0;   // P675g TEST ONLY: which routeFeed call site (for the per-seq record)
    // P437 (log only): the drained head waiting for its plan (p437*) and for any reason (p437Head*)
    uint64_t p437Seq = UINT64_MAX; Clock::time_point p437Since{};
    uint64_t p437HeadSeq = UINT64_MAX; int p437HeadWhy = 0; bool p437HeadLogged = false; Clock::time_point p437HeadSince{};
    static constexpr double kP437LogMs = 20.0;   // a drained head held longer than this is logged
    // round 14 (log only): the time the armed queue's head spent held, by what held it at each pump's end (a graph slot,
    // its repair under way, the re-timer's look-ahead, its test read, its plan), this graph; the per-graph close logs it
    enum : int { kHeadFree = 0, kHeadSlot, kHeadRepair, kHeadAhead, kHeadRead, kHeadPlan, kHeadWhyCount };
    double headMs[kHeadWhyCount] = {}; uint64_t headN[kHeadWhyCount] = {}; int headWhy = -1; Clock::time_point headSince{};
};

}  // namespace pushmpc::core
