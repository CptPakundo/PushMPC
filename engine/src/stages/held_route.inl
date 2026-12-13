// held_route.inl: the core's side of held-frame re-timing (its state: held_state.h; its queue: held_queue.h): the test reads, the
// pump of the queue into the graph (the reads themselves: the unit held_reads.h; the route's gate feed and log lines: route_feed.h). Included INSIDE struct PushCore (moved verbatim from PushCoreGpu.cpp).
    // The disarmed route's test results, in source order: a result is read once the GPU has it (no wait), or with a wait
    // when it is half the detector's ring old (it would be overwritten), or every one once the route armed (the queue's
    // own reads take over from the next frame on)
    void detectorRead(uint64_t upTo = UINT64_MAX) {
        while (!detPending.empty()) {
            const DetPending d = detPending.front();
            if (d.seq > upTo) break;   // P664g: the grain-merge hold's frame still waits; its result is read when it leaves
            if (d.compared) {
                pushmpc::held::DiffStats s;
                const bool wait = routeArmed(routeReads()) || detPending.size() > pushmpc::HeldDetector::kResults / 2;
                if (!testReads.read(*this, held, d.seq, d.test11, s, wait)) { if (!wait) break; s = {}; }
                const bool isHeld = pushmpc::held::IsHeld(s, heldTolerant());
                const bool repeat = repeatOf(s.valid, s);
                heldRatio.Push(isHeld);
                if (isHeld || repeat) ++st.heldFrames;
                gateFeed.feed(RouteFeed::kSiteDirect, s.valid, pushmpc::held::IsHeld(s) || repeat, d.seq, d.pts);
            } else { repeatCad.Reset(); gateFeed.feed(RouteFeed::kSiteDirect, false, false, d.seq, d.pts); }
            detPending.pop_front();
        }
    }
    // Held-frame re-timing: reads the test results of the queued frames in order (waiting only when a second frame is
    // queued behind the first, or at the end), hands each to the Retimer, and gives the graph what it decided while the
    // graph has a slot. final: the stream paused or ended (no frame for 250 ms) or re-timing went off: frames waiting for
    // the next distinct one go as they are.
    // P351: deadlineOnly = final only because the presentation deadline is reached (pumpFinal), not the idle rule, the
    // queue switching off or a drain: the armed reads then never wait (HeldFrames.h ArmedReadModeOf)
    int pumpHeld(bool final, bool noRead = false, bool deadlineOnly = false) {
        using namespace pushmpc::held;
        while (!pendingIn.empty()) {
            if (noRead) break;   // TEST ONLY (PUSHMPC_TEST_ARMED_READ_DEFER, submit's tail pump): no result read here; the graph feed below runs

            Pending& p = pendingIn.front();
            DiffStats d, d2;
            bool isHeld = false, have2 = false, repeat = false;
            // the route not armed (the flash test only): both reads without a CPU wait unless one is due (HeldFrames.h
            // TransientReadMustWait); the same numbers in the same order, so the hold decision is unchanged
            const bool lazy = transientOnly(routeReads());
            if (lazy) {
                // round 9: the rule one source interval ahead of the deadline, unless the test-only switch takes it out
                // (HeldReads::aheadOn: the reads then wait at the deadline itself, final)
                const bool ahead = !final && testReads.aheadOn() && pastDeadline(sourceIntervalMs());
                const bool wait = TransientReadMustWait(final, ahead, pendingIn.size() + gmQHeldN(), pushmpc::HeldDetector::kResults);
                testReads.aheadWait(ahead && !TransientReadMustWait(final, false, pendingIn.size() + gmQHeldN(), pushmpc::HeldDetector::kResults));
                auto r1 = [&](DiffStats& x, bool w) { return testReads.read(*this, held, p.seq, p.test11, x, w); };
                auto r2 = [&](DiffStats& x, bool w) { return testReads.read(*this, held2, p.seq, p.test11, x, w); };
                if (!ReadTransientPair(p.tread, p.compared, p.compared2, wait, r1, r2, d, d2, have2)) break;
                repeat = repeatOf(p.compared && d.valid, d);
                if (p.compared) {
                    isHeld = IsHeld(d, heldTolerant());
                    heldRatio.Push(isHeld);
                    isHeld = isHeld || repeat;
                    if (isHeld) ++st.heldFrames;
                }
            } else if (p.compared) {
                // round 12: no CPU wait while the GPU has not answered, unless it has to (HeldFrames.h ArmedReadMustWait):
                // the frame stays at the head and the next poll or submit reads it. A result that is not there at all
                // (never recorded, overwritten) is answered at once as "not comparable", with no read and no wait (a wait
                // would not bring it; the read that waited answered the same)
                // P351 (HeldFrames.h ArmedReadModeOf): in the deadline state (deadlineOnly) no read waits: a result not in
                // yet keeps the frame at the head while older frames are queued, else the frame goes as not comparable
                const bool oldestQueued = waiting.empty() && !repair.busy();
                const ArmedReadMode mode = ArmedReadModeOf(final, deadlineOnly, oldestQueued, pendingIn.size() + gmQHeldN(), pushmpc::HeldDetector::kResults);
                const bool wait = mode == ArmedReadMode::Wait;
                CellGrid grid;
                const bool wantGrid = (repair.runs() || hold.sides().on) && retimingOn(routeReads());
                if (p.tread.have1) d = p.tread.d1;   // read while the route was not armed (it armed since): kept, no grid (as a discontinuity)
                else if (!held.pending(p.seq)) { d = {}; testReads.absent(); }
                else {
                    const uint64_t waitedBefore = testReads.waited();
                    if (!testReads.read(*this, held, p.seq, p.test11, d, wait, wantGrid ? &grid : nullptr)) {
                        if (mode == ArmedReadMode::Later) {
                            if (testReads.later(p.seq) && final && deadlineOnly) testReads.deadlineSkipped(p.seq, p.pts, false);
                            break;
                        }
                        d = {};
                        if (mode == ArmedReadMode::NotKnown) testReads.deadlineSkipped(p.seq, p.pts, true);
                    }
                    if (testReads.waited() != waitedBefore) testReads.waitedAt(final);
                }
                // a partly changed frame stays with the graph (where the source repair runs its held parts are repaired)
                isHeld = IsHeld(d, heldTolerant());
                repeat = repeatOf(d.valid, d);
                if (wantGrid) { planner.queueClassify(p.seq, std::move(grid), IsHeld(d) || repeat, p.pts, repeat); }
                heldRatio.Push(isHeld);   // a repeat is no drawing hold (round 16: no anime-only processing from it)
                isHeld = isHeld || repeat;
                if (isHeld) ++st.heldFrames;
            } else repeatCad.Reset();   // no result: the repeat's phase lock starts over
            if (hold.transientsWanted()) {
                // the whole-frame numbers of the live transient test (kept in both modes: a switch keeps its history)
                FrameStat f;
                if (p.compared && d.valid) { f.valid = true; f.mean = float(d.meanLuma()); f.diff = float(d.meanCodes()); f.share = d.share8(); f.moved = d.movedShare(); }
                if (lazy) { if (f.valid && have2 && d2.valid) f.skip = float(d2.meanCodes()); }
                else if (f.valid && p.compared2 && testReads.read(*this, held2, p.seq, p.test11, d2, !(final && deadlineOnly)) && d2.valid) f.skip = float(d2.meanCodes());   // P351: no wait in the deadline state
                transientPush(p.seq, f);
            }
            gateFeed.feed(RouteFeed::kSiteQueue, p.compared && d.valid, p.compared && (IsHeld(d) || repeat), p.seq, p.pts);   // may disarm: the rest goes as it is
            const uint64_t seq = p.seq;
            repair.ingested(seq, p.slot);
            // repair mode: a held frame is repaired, not dropped (its parts get their in-betweens at the source rate)
            // round 17: without a span stream the re-timer drops a held frame (its slot then shows the span's generated
            // frame) only where the repair gate would let a whole-frame lay-in through: the drawn evidence, a phase-locked
            // repeat or a held frame inside a locked cadence. MEASURED: on a game capture with irregular dropped frames this
            // path dropped 264 frames and changed 9 real slots (frames whose small real change the strict test calls held).
            // Round 18: Animation On no longer opens it (ContentGate), as for the lay-ins
            const bool dropOk = RepairGate(haveSettings && animationGate(settings.heldFrames), true, repeat, cadenceLockedSeq.count(seq) != 0) != RepairGateWhy::Closed;
            for (const auto& [gone, pts] : tested(isHeld && retimingOn(routeReads()) && !repairMode() && holdRetimeWanted() && dropOk, multiplier)) {
                ++st.heldDropped;
                if (!pts) continue;
                routeProof(gone, *pts, "a wholly held frame, its span re-timed whole");
                if (planner.trace()) veyra::log::info("pushcore", std::format("repair trace: re-timer drop of source frame {} (pts {:.3f} s)", gone, double(*pts) / 1e7));
            }
        }
        if (final) releaseHeld(multiplier);
        st.heldSpans = retimer.Spans();
        int heldBy = kHeadFree;   // round 14 (log only): what kept the queue's head from the graph at the end of this pump
        for (;;) {
            if (!(graph && graph->nextFrameSlotAvailable())) { heldBy = kHeadSlot; break; }
            if (repair.busy()) {
                // round 7 (RepairSequence.h): the frame taken for the graph while its repair runs; its steps all run here
                // (each lay-in right after the D3D11 context's GPU wait for its span work), then it goes to the graph
                bool done = false;
                if (const int rr = repair.repairAdvance(done); rr != PUSHCORE_OK) return rr;
                if (!done) { heldBy = kHeadRepair; break; }
                auto [p, r] = repair.take();
                holdAnimNow = retimingOn(routeReads()) && animationGate(settings.heldFrames);   // round 17: no whole-frame share alone (DrawnEvidence)
                const int rc = processFrame(p.slot, p.copyValue, p.pts, p.flags, p.haveTiming ? &p.timing : nullptr, r.multiplier, r.gap, r.k, p.seq, Clock::now());
                if (rc != PUSHCORE_OK) return rc;
                continue;
            }
            if (readyGraph.empty()) { heldBy = pendingIn.empty() ? kHeadAhead : kHeadRead; break; }
            const ReadyGraph r = readyGraph.front();
            // source repair: a frame goes to the graph once the frames its parts' next drawings could be in are classified
            // P437 (HeldFrames.h PlanGateDeadline): in a drain the plan gate takes the presentation deadline too (the armed
            // reads keep their drain mode); pastDeadline() is asked only while draining
            if (repairMode() || holdActive(routeReads())) {
                const bool draining = drainGate.On();
                const bool planDeadline = PlanGateDeadline(final, deadlineOnly, draining, draining && pastDeadline());
                const uint64_t goneBefore = planner.deadlineGone();
                if (!planReady(r.seq, final, planDeadline)) {
                    heldBy = kHeadPlan;
                    if (draining && p437Seq != r.seq) { p437Seq = r.seq; p437Since = Clock::now(); }
                    break;
                }
                if (draining && p437Seq == r.seq && msSince(p437Since) > kP437LogMs)
                    veyra::log::info("pushcore", std::format("P437 drain: source frame {} waited {:.1f} ms for its plan ({}; {} frame(s) still queued)",
                        r.seq, msSince(p437Since), planner.deadlineGone() != goneBefore ? "released at its deadline without it" : "its plan came", queuedFrames()));
                p437Seq = UINT64_MAX;
            }
            else if (transientOnly(routeReads()) && !TransientReady(r.seq, final, tAnyStat, tLastStat)) break;   // the live flash test's look-ahead
            std::optional<Pending> got = take();
            if (!got) continue;
            Pending& p = *got;
            // every frame in repair mode (a01e74f repaired only frames whose pair spanned one source frame and only after
            // a 96-frame gate on wholly held frames: 3 of 300 frames on TV anime, where an offline replay finds 400 of 900).
            // Round 7: the repair runs as a sequence (SourceRepairStage::begin, then repairAdvance at the top of this loop); the frame
            // goes to the graph once every step's lay-in was issued (on the old path in the same pass)
            if (repairMode() && r.gap == 1) { repair.begin(std::move(p), r); continue; }
            else if (holdActive(routeReads())) {   // the hold plans only (no repair)
                PlanResult hp;
                // P44: Camera only runs no source repair, so the drawn evidence (the only input of the content gate, holdAnimNow
                // below) is pushed here, once per frame with a plan as repairWith does. Scoped to Camera only: a Full graph
                // without the repair (no span stream) keeps its behaviour
                if (hold.takePlan(planner, *this, *this, settings.heldFrames, p.seq, hp) && !repairMode() && cameraOnlyEvidence()) pushDrawnEvidence(hp, p.seq, p.pts, planner.trace());
            }
            else if (transientOnly(routeReads())) {
                const HoldPlan tp = transientPlan(p.seq, hold.sides().mode[0], hold.sides().flags[0]);
                ++tPairs;
                if (tp.whole) {
                    ++tHeldPairs; tFlashPairs += (tp.kinds & HoldPlan::Flash) != 0; tInsertPairs += (tp.kinds & HoldPlan::Insert) != 0;
                    if (tHeldPairs <= kTransientHoldLogFirst)
                        veyra::log::info("pushcore", std::format("transient hold (route not armed): the pair ending at source frame {} (pts {:.3f} s) is held whole, not blended (a near-still shot): {}",
                            p.seq, double(p.pts) / 1e7, (tp.kinds & HoldPlan::Flash) && (tp.kinds & HoldPlan::Insert) ? "a flash and an inserted frame" : (tp.kinds & HoldPlan::Flash) ? "a flash" : "an inserted frame"));
                }
                hold.taken(p.seq, tp, tp);
            }
            holdAnimNow = retimingOn(routeReads()) && animationGate(settings.heldFrames);
            const int rc = processFrame(p.slot, p.copyValue, p.pts, p.flags, p.haveTiming ? &p.timing : nullptr, r.multiplier, r.gap, r.k, p.seq, Clock::now());
            if (rc != PUSHCORE_OK) return rc;
        }
        headHeldAccount(queuedFrames() ? heldBy : kHeadFree);
        // P437 (log only): in a drain, the head held > 20 ms for any reason, once per frame (plan vs graph slot told apart)
        if (drainGate.On() && heldBy > 0 && queuedFrames()) {
            const uint64_t hs = !readyGraph.empty() ? readyGraph.front().seq : repair.busy() ? repair.frame().seq : !pendingIn.empty() ? pendingIn.front().seq : UINT64_MAX;
            if (hs != p437HeadSeq || heldBy != p437HeadWhy) { p437HeadSeq = hs; p437HeadWhy = heldBy; p437HeadSince = Clock::now(); p437HeadLogged = false; }
            else if (!p437HeadLogged && msSince(p437HeadSince) > kP437LogMs) {
                p437HeadLogged = true;
                static constexpr const char* kWhy[kHeadWhyCount] = { "", "graph slot", "repair", "look-ahead", "test read", "plan" };
                veyra::log::info("pushcore", std::format("P437 drain head: source frame {} held {:.1f} ms by {} ({} frame(s) queued)", hs, msSince(p437HeadSince), kWhy[heldBy], queuedFrames()));
            }
        } else p437HeadSeq = UINT64_MAX;
        return PUSHCORE_OK;
    }
    void headHeldAccount(int why) {
        if (!retimingOn(routeReads())) { headWhy = -1; return; }
        const auto now = Clock::now();
        if (headWhy >= 0) headMs[headWhy] += std::chrono::duration<double, std::milli>(now - headSince).count();
        headWhy = why; headSince = now; ++headN[why];
    }

    int drain(bool on) {
        using A = pushmpc::held::DrainGate::Answer;
        if (!graph) return fail("not open");
        if (!on) {
            if (drainGate.On()) veyra::log::info("pushcore", std::format("drain: ended without a reload after {:.0f} ms (source frames are taken again)", msSince(drainStart)));
            drainGate.End();
            return PUSHCORE_OK;
        }
        if (!drainGate.On()) {
            drainGate.Start(); drainStart = Clock::now(); drainFrom = pendingOut();
            veyra::log::info("pushcore", std::format("drain: {} source frame(s) queued and {} output(s) to hand out go out first; no new source frame until the reload",
                queuedFrames(), drainFrom - std::min<uint64_t>(drainFrom, queuedFrames())));
        }
        (void)gmHeldHandOn("drain", false);   // P423 TEST ONLY: the seamless swap's drain takes the held frame along (pendingOut counts it)
        // the queued frames go to the graph as they are (the graph takes them as its slots free; the polls go on with it)
        if (queuedFrames()) { PumpSiteScope site(pumpSite, kSiteDrain); const int r = pumpHeld(true); if (r != PUSHCORE_OK) return r; }
        const A a = drainGate.Step(pendingOut());
        if (a == A::Done && drainFrom) { veyra::log::info("pushcore", std::format("drain: done in {:.0f} ms ({} frame(s) out)", msSince(drainStart), drainFrom)); drainFrom = 0; }
        return a == A::Busy ? PUSHCORE_BUSY : PUSHCORE_OK;
    }
