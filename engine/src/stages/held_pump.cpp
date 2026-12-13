#include "engine/src/stages/held_pump.h"
#include "engine/src/core_state.h"
#include "engine/src/stages/grain_hold_state.h"
#include "engine/src/stages/held_reads.h"
#include "engine/src/stages/route_feed.h"
#include "engine/src/stages/source_repair.h"
#include "veyra/Log.h"
#include <format>

namespace pushmpc::core {

// The disarmed route's test results, in source order: a result is read once the GPU has it (no wait), or with a wait when it is
// half the detector's ring old (it would be overwritten), or every one once the route armed (the queue's own reads take over)
void HeldPump::detectorRead(uint64_t upTo) {
    HeldRoute& route = *on_.route; RouteFeed& feed = *on_.feed;
    while (!route.detPending.empty()) {
        const HeldRoute::DetPending d = route.detPending.front();
        if (d.seq > upTo) break;   // P664g: the grain-merge hold's frame still waits; its result is read when it leaves
        if (d.compared) {
            pushmpc::held::DiffStats s;
            const bool wait = route.routeArmed(routeReads()) || route.detPending.size() > pushmpc::HeldDetector::kResults / 2;
            if (!on_.reads->read(route.held, d.seq, d.test11, s, wait)) { if (!wait) break; s = {}; }
            const bool isHeld = pushmpc::held::IsHeld(s, route.heldTolerant());
            const bool repeat = on_.calls->repeatOf(s.valid, s);
            route.heldRatio.Push(isHeld);
            if (isHeld || repeat) ++route.heldCounts.frames;
            feed.feed(RouteFeed::kSiteDirect, s.valid, pushmpc::held::IsHeld(s) || repeat, d.seq, d.pts);
        } else { route.repeatCad.Reset(); feed.feed(RouteFeed::kSiteDirect, false, false, d.seq, d.pts); }
        route.detPending.pop_front();
    }
}

// Held-frame re-timing: reads the test results of the queued frames in order (waiting only when a second frame is
// queued behind the first, or at the end), hands each to the Retimer, and gives the graph what it decided while the
// graph has a slot. final: the stream paused or ended (no frame for 250 ms) or re-timing went off: frames waiting for
// the next distinct one go as they are.
// P351: deadlineOnly = final only because the presentation deadline is reached (pumpFinal), not the idle rule, the
// queue switching off or a drain: the armed reads then never wait (HeldFrames.h ArmedReadModeOf)
int HeldPump::pump(bool final, bool noRead, bool deadlineOnly) {
    using namespace pushmpc::held;
    HeldReads& testReads = *on_.reads; HeldRoute& route = *on_.route; TransientState& marks = *on_.marks;
    SourceRepairStage& repair = *on_.repair; FramePlanner& planner = *on_.planner; HoldComposeStage& hold = on_.hold->hold; RouteFeed& gateFeed = *on_.feed;
    const bool& haveSettings = on_.config->haveSettings; const auto& settings = on_.config->settings;
    const uint32_t& multiplier = on_.shape->multiplier; Calls& core = *on_.calls;
    while (!pendingIn.empty()) {
        if (noRead) break;   // TEST ONLY (PUSHMPC_TEST_ARMED_READ_DEFER, submit's tail pump): no result read here; the graph feed below runs

        Pending& p = pendingIn.front();
        DiffStats d, d2;
        bool isHeld = false, have2 = false, repeat = false;
        const bool lazy = route.transientOnly(routeReads());
        if (lazy) {
            const bool ahead = !final && testReads.aheadOn() && core.deadlineDue(true);
            const bool wait = TransientReadMustWait(final, ahead, pendingIn.size() + core.grainHeld(), pushmpc::HeldDetector::kResults);
            testReads.aheadWait(ahead && !TransientReadMustWait(final, false, pendingIn.size() + core.grainHeld(), pushmpc::HeldDetector::kResults));
            auto r1 = [&](DiffStats& x, bool w) { return testReads.read(route.held, p.seq, p.test11, x, w); };
            auto r2 = [&](DiffStats& x, bool w) { return testReads.read(route.held2, p.seq, p.test11, x, w); };
            if (!ReadTransientPair(p.tread, p.compared, p.compared2, wait, r1, r2, d, d2, have2)) break;
            repeat = core.repeatOf(p.compared && d.valid, d);
            if (p.compared) {
                isHeld = IsHeld(d, route.heldTolerant());
                route.heldRatio.Push(isHeld);
                isHeld = isHeld || repeat;
                if (isHeld) ++route.heldCounts.frames;
            }
        } else if (p.compared) {
            const bool oldestQueued = waiting.empty() && !repair.busy();
            const ArmedReadMode mode = ArmedReadModeOf(final, deadlineOnly, oldestQueued, pendingIn.size() + core.grainHeld(), pushmpc::HeldDetector::kResults);
            const bool wait = mode == ArmedReadMode::Wait;
            CellGrid grid;
            const bool wantGrid = (repair.runs() || hold.sides().on) && route.retimingOn(routeReads());
            if (p.tread.have1) d = p.tread.d1;   // read while the route was not armed (it armed since): kept, no grid (as a discontinuity)
            else if (!route.held.pending(p.seq)) { d = {}; testReads.absent(); }
            else {
                const uint64_t waitedBefore = testReads.waited();
                if (!testReads.read(route.held, p.seq, p.test11, d, wait, wantGrid ? &grid : nullptr)) {
                    if (mode == ArmedReadMode::Later) {
                        if (testReads.later(p.seq) && final && deadlineOnly) testReads.deadlineSkipped(p.seq, p.pts, false);
                        break;
                    }
                    d = {};
                    if (mode == ArmedReadMode::NotKnown) testReads.deadlineSkipped(p.seq, p.pts, true);
                }
                if (testReads.waited() != waitedBefore) testReads.waitedAt(final);
            }
            isHeld = IsHeld(d, route.heldTolerant());
            repeat = core.repeatOf(d.valid, d);
            if (wantGrid) { planner.queueClassify(p.seq, std::move(grid), IsHeld(d) || repeat, p.pts, repeat); }
            route.heldRatio.Push(isHeld);   // a repeat is no drawing hold (round 16: no anime-only processing from it)
            isHeld = isHeld || repeat;
            if (isHeld) ++route.heldCounts.frames;
        } else route.repeatCad.Reset();   // no result: the repeat's phase lock starts over
        if (hold.transientsWanted()) {
            // the whole-frame numbers of the live transient test (kept in both modes: a switch keeps its history)
            FrameStat f;
            if (p.compared && d.valid) { f.valid = true; f.mean = float(d.meanLuma()); f.diff = float(d.meanCodes()); f.share = d.share8(); f.moved = d.movedShare(); }
            if (lazy) { if (f.valid && have2 && d2.valid) f.skip = float(d2.meanCodes()); }
            else if (f.valid && p.compared2 && testReads.read(route.held2, p.seq, p.test11, d2, !(final && deadlineOnly)) && d2.valid) f.skip = float(d2.meanCodes());   // P351: no wait in the deadline state
            marks.transientPush(p.seq, f);
        }
        gateFeed.feed(RouteFeed::kSiteQueue, p.compared && d.valid, p.compared && (IsHeld(d) || repeat), p.seq, p.pts);   // may disarm: the rest goes as it is
        const uint64_t seq = p.seq;
        repair.ingested(seq, p.slot);
        // round 17: without a span stream the re-timer drops a held frame (its slot then shows the span's generated
        // frame) only where the repair gate would let a whole-frame lay-in through: the drawn evidence, a phase-locked
        // repeat or a held frame inside a locked cadence. MEASURED: on a game capture with irregular dropped frames this
        // path dropped 264 frames and changed 9 real slots (frames whose small real change the strict test calls held).
        const bool dropOk = RepairGate(haveSettings && route.animationGate(settings.heldFrames), true, repeat, route.cadenceLockedSeq.count(seq) != 0) != RepairGateWhy::Closed;
        for (const auto& [gone, pts] : tested(isHeld && route.retimingOn(routeReads()) && !repairMode() && holdRetimeWanted() && dropOk, multiplier)) {
            ++route.heldCounts.dropped;
            if (!pts) continue;
            route.routeProof(gone, *pts, "a wholly held frame, its span re-timed whole");
            if (planner.trace()) veyra::log::info("pushcore", std::format("repair trace: re-timer drop of source frame {} (pts {:.3f} s)", gone, double(*pts) / 1e7));
        }
    }
    if (final) releaseHeld(multiplier);
    route.heldCounts.spans = retimer.Spans();
    int heldBy = kHeadFree;   // round 14 (log only): what kept the queue's head from the graph at the end of this pump
    for (;;) {
        if (!core.graphSlotFree()) { heldBy = kHeadSlot; break; }
        if (repair.busy()) {
            bool done = false;
            if (const int rr = repair.repairAdvance(done); rr != PUSHCORE_OK) return rr;
            if (!done) { heldBy = kHeadRepair; break; }
            auto [p, r] = repair.take();
            on_.hold->holdAnimNow = route.retimingOn(routeReads()) && route.animationGate(settings.heldFrames);   // round 17: no whole-frame share alone (DrawnEvidence)
            const int rc = core.toGraph(p, r);
            if (rc != PUSHCORE_OK) return rc;
            continue;
        }
        if (readyGraph.empty()) { heldBy = pendingIn.empty() ? kHeadAhead : kHeadRead; break; }
        const ReadyGraph r = readyGraph.front();
        // pastDeadline() is asked only while draining (HeldFrames.h PlanGateDeadline)
        if (repairMode() || route.holdActive(routeReads())) {
            const bool draining = core.drainOn();
            const bool planDeadline = PlanGateDeadline(final, deadlineOnly, draining, draining && core.deadlineDue(false));
            const uint64_t goneBefore = planner.deadlineGone();
            if (!core.planReady(r.seq, final, planDeadline)) {
                heldBy = kHeadPlan;
                if (draining && p437Seq != r.seq) { p437Seq = r.seq; p437Since = Clock::now(); }
                break;
            }
            if (draining && p437Seq == r.seq && msSince(p437Since) > kP437LogMs)
                veyra::log::info("pushcore", std::format("P437 drain: source frame {} waited {:.1f} ms for its plan ({}; {} frame(s) still queued)",
                    r.seq, msSince(p437Since), planner.deadlineGone() != goneBefore ? "released at its deadline without it" : "its plan came", queued(repair.busy())));
            p437Seq = UINT64_MAX;
        }
        else if (route.transientOnly(routeReads()) && !TransientReady(r.seq, final, marks.tAnyStat, marks.tLastStat)) break;   // the live flash test's look-ahead
        std::optional<Pending> got = take();
        if (!got) continue;
        Pending& p = *got;
        // every frame in repair mode (a01e74f repaired only frames whose pair spanned one source frame and only after
        // a 96-frame gate on wholly held frames: 3 of 300 frames on TV anime, where an offline replay finds 400 of 900).
        if (repairMode() && r.gap == 1) { repair.begin(std::move(p), r); continue; }
        else if (route.holdActive(routeReads())) {   // the hold plans only (no repair)
            PlanResult hp;
            // P44 (HoldPlan.h CameraOnlyEvidence): Camera only pushes the drawn evidence here, once per frame with a plan
            if (hold.takePlan(planner, route, marks, settings.heldFrames, p.seq, hp) && !repairMode() && cameraOnlyEvidence()) route.pushDrawnEvidence(hp, p.seq, p.pts, planner.trace());
        }
        else if (route.transientOnly(routeReads())) {
            const HoldPlan tp = marks.transientPlan(p.seq, hold.sides().mode[0], hold.sides().flags[0]);
            ++marks.tPairs;
            if (tp.whole) {
                ++marks.tHeldPairs; marks.tFlashPairs += (tp.kinds & HoldPlan::Flash) != 0; marks.tInsertPairs += (tp.kinds & HoldPlan::Insert) != 0;
                if (marks.tHeldPairs <= TransientState::kTransientHoldLogFirst)
                    veyra::log::info("pushcore", std::format("transient hold (route not armed): the pair ending at source frame {} (pts {:.3f} s) is held whole, not blended (a near-still shot): {}",
                        p.seq, double(p.pts) / 1e7, (tp.kinds & HoldPlan::Flash) && (tp.kinds & HoldPlan::Insert) ? "a flash and an inserted frame" : (tp.kinds & HoldPlan::Flash) ? "a flash" : "an inserted frame"));
            }
            hold.taken(p.seq, tp, tp);
        }
        on_.hold->holdAnimNow = route.retimingOn(routeReads()) && route.animationGate(settings.heldFrames);
        const int rc = core.toGraph(p, r);
        if (rc != PUSHCORE_OK) return rc;
    }
    headHeldAccount(queued(repair.busy()) ? heldBy : kHeadFree);
    if (core.drainOn() && heldBy > 0 && queued(repair.busy())) {
        const uint64_t hs = !readyGraph.empty() ? readyGraph.front().seq : repair.busy() ? repair.frame().seq : !pendingIn.empty() ? pendingIn.front().seq : UINT64_MAX;
        if (hs != p437HeadSeq || heldBy != p437HeadWhy) { p437HeadSeq = hs; p437HeadWhy = heldBy; p437HeadSince = Clock::now(); p437HeadLogged = false; }
        else if (!p437HeadLogged && msSince(p437HeadSince) > kP437LogMs) {
            p437HeadLogged = true;
            static constexpr const char* kWhy[kHeadWhyCount] = { "", "graph slot", "repair", "look-ahead", "test read", "plan" };
            veyra::log::info("pushcore", std::format("P437 drain head: source frame {} held {:.1f} ms by {} ({} frame(s) queued)", hs, msSince(p437HeadSince), kWhy[heldBy], queued(repair.busy())));
        }
    } else p437HeadSeq = UINT64_MAX;
    return PUSHCORE_OK;
}
void HeldPump::headHeldAccount(int why) {
    if (!on_.route->retimingOn(routeReads())) { headWhy = -1; return; }
    const auto now = Clock::now();
    if (headWhy >= 0) headMs[headWhy] += std::chrono::duration<double, std::milli>(now - headSince).count();
    headWhy = why; headSince = now; ++headN[why];
}
void HeldPump::logClose() {
    if (headN[1] + headN[2] + headN[3] + headN[4] + headN[5])   // round 14 (log only)
        veyra::log::info("pushcore", std::format("queue head held (this graph, armed): by a graph slot {:.0f} ms, by its repair under way {:.0f} ms, by the re-timer's look-ahead {:.0f} ms, by its test read {:.0f} ms, by its plan {:.0f} ms; free {:.0f} ms ({} pumps)",
            headMs[1], headMs[2], headMs[3], headMs[4], headMs[5], headMs[0], headN[0] + headN[1] + headN[2] + headN[3] + headN[4] + headN[5]));
    for (auto& v : headMs) v = 0; for (auto& v : headN) v = 0; headWhy = -1; p437Seq = p437HeadSeq = UINT64_MAX;   // P437
}
HeldRoute::Reads HeldPump::routeReads() const {
    const OpenConfig& c = *on_.config;
    return { c.haveSettings, c.haveSettings ? uint32_t(c.settings.heldFrames) : 0u, on_.shape->fg && on_.shape->multiplier >= 2, on_.hold->hold.sides().on,
             on_.hold->hold.transientsWanted(), routeGate.Armed() };
}
bool HeldPump::repairMode() const { return on_.route->retimingOn(routeReads()) && on_.repair->runs(); }
bool HeldPump::cameraOnlyEvidence() const { const auto& s = on_.hold->hold.sides(); return pushmpc::held::CameraOnlyEvidence(s.on, s.mode[0], s.mode[1]); }
bool HeldPump::holdRetimeWanted() const { const auto& s = on_.hold->hold.sides(); return !s.on || (s.mode[0] == pushmpc::held::AnimMode::Full && s.mode[1] == pushmpc::held::AnimMode::Full); }
HeldPump::Snapshot HeldPump::snapshot(uint64_t headSeq) const {
    bool inPending = false; for (const auto& p : pendingIn) inPending |= p.seq == headSeq;
    return { pendingIn.size(), waiting.size(), readyGraph.size(), inPending, !readyGraph.empty() && readyGraph.front().seq == headSeq };
}

}  // namespace pushmpc::core
