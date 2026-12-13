// held_route.inl: the core's side of held-frame re-timing (its state: held_state.h; its queue: held_queue.h): the test reads, the
// route's gate feed and log lines, the pump of the queue into the graph. Included INSIDE struct PushCore (moved verbatim from PushCoreGpu.cpp).
    bool readAheadOn() {
        if (readAheadCached < 0) {
            int v = 1;
            if (const char* e = std::getenv("PUSHMPC_TRANSIENT_READ_AHEAD")) v = std::atoi(e) != 0 ? 1 : 0;
            else {
                DWORD dw = 1, sz = sizeof(dw);
                if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"ReadAhead", RRF_RT_REG_DWORD, nullptr, &dw, &sz) == ERROR_SUCCESS) v = dw != 0 ? 1 : 0;
            }
            readAheadCached = v;
            veyra::log::info("pushcore", v ? std::string("test reads: the flash test's reads wait from one source interval before the presentation deadline")
                                           : std::string("test reads: TEST ONLY (PUSHMPC_TRANSIENT_READ_AHEAD 0 / Test ReadAhead 0): the flash test's reads wait only at the presentation deadline itself"));
        }
        return readAheadCached != 0;
    }
    bool readFenceOn() {
        if (readFenceCached < 0) {
            int v = 1;
            if (const char* e = std::getenv("PUSHMPC_READ_FENCE")) v = std::atoi(e) != 0 ? 1 : 0;
            else {
                DWORD dw = 1, sz = sizeof(dw);
                if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"ReadFence", RRF_RT_REG_DWORD, nullptr, &dw, &sz) == ERROR_SUCCESS) v = dw != 0 ? 1 : 0;
            }
            readFenceCached = v;
            veyra::log::info("pushcore", v ? std::string("test reads: a read that waits for the GPU waits on the CPU (fence), outside the D3D11 device's lock")
                                           : std::string("test reads: TEST ONLY (PUSHMPC_READ_FENCE 0 / Test ReadFence 0): a read that waits for the GPU waits inside Map, under the D3D11 device's lock"));
        }
        return readFenceCached != 0;
    }
    void deadlineReadSkipped(uint64_t seq, int64_t pts, bool released) {
        ++(released ? armedDeadlineSkips : armedDeadlineDeferred);
        const auto t = Clock::now();
        if (deadlineSkipLines - deadlineSkipLinesBase >= kDeadlineSkipLogFirst && std::chrono::duration<double, std::milli>(t - deadlineSkipLast).count() < kDeadlineSkipLogGapMs) return;
        ++deadlineSkipLines; deadlineSkipLast = t;
        veyra::log::info("pushcore", std::format("armed test read skipped in the deadline state: source frame {} (pts {:.3f} s) {}; no wait on the GPU under the host lock ({} released without the result, {} deferred this graph)",
            seq, double(pts) / 1e7, released ? "goes without its result (not comparable): it is the oldest queued frame" : "result not in, not waited for: the frame stays at the head while older frames feed the graph",
            armedDeadlineSkips, armedDeadlineDeferred));
    }
    bool testRead(pushmpc::HeldDetector& det, uint64_t seq, uint64_t test11, pushmpc::held::DiffStats& out, bool wait, pushmpc::held::CellGrid* grid = nullptr) {
        if (!wait) return det.read(imm.Get(), seq, out, false, grid);
        const auto t0 = Clock::now();
        if (readFenceOn() && test11 && readEvent && fence11->GetCompletedValue() < test11)
            (void)pushmpc::fence::WaitFor(fence11.Get(), readEvent, test11, kReadFenceWaitMs, pushmpc::fence::AliveOf(d11.Get()));   // Map waits for the rest
        const bool r = det.read(imm.Get(), seq, out, true, grid);
        const double ms = msSince(t0);
        ++readCalls;
        if (ms > 0.5) { ++readWaited; readWaitMs += ms; readWaitMax = std::max(readWaitMax, ms); }
        return r;
    }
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
                if (!testRead(held, d.seq, d.test11, s, wait)) { if (!wait) break; s = {}; }
                const bool isHeld = pushmpc::held::IsHeld(s, heldTolerant());
                const bool repeat = repeatOf(s.valid, s);
                heldRatio.Push(isHeld);
                if (isHeld || repeat) ++st.heldFrames;
                seqFeedSite = 1; routeFeed(s.valid, pushmpc::held::IsHeld(s) || repeat, d.seq, d.pts);
            } else { repeatCad.Reset(); seqFeedSite = 1; routeFeed(false, false, d.seq, d.pts); }
            detPending.pop_front();
        }
    }
    void routeLogArmed(uint64_t seq, int64_t pts, const char* how) {
        const int look = repair.runs() && repair.cascadeOn() ? pushmpc::held::kCascadeLookahead : pushmpc::held::kLookahead;
        veyra::log::info("pushcore", std::format("held-frame route armed at source frame {} (pts {:.3f} s): held drawings in {:.1f} % of the last {} frames; re-timing queue{}{} on, "
            "the source runs up to {} frames further ahead from here (latency only, timestamps unchanged)", seq, double(pts) / 1e7, 100.0 * routeGate.Ratio(), routeGate.Size(),
            repair.runs() ? ", source repair" : "", hold.sides().on ? ", hold compose" : "", look + 1) + how
            + (routeGate.Locked() ? std::string(" (round 16: a locked cadence, the held / distinct pattern repeats exactly)") : std::string()));
    }
    std::string quickWaitNote() const {
        return quickGraph ? std::string("; on this quick-start graph the gate only measures: the route arms on the full graph (from its first frame when the evidence is in by the handover)") : std::string();
    }
    void routeCarryFrom(const PushCore& q) {
        if (gateCarry(q.routeGate, arming(), repair.busy(), planner.seekBook(), repair.seekKeys())) routeProofLogged = false;   // the route arms through the queue (HeldQueue)
        gateMirror();
        carryPending = true;
        carriedArmed = routeGate.Armed();
        veyra::log::info("pushcore", std::format("held-frame route: the quick graph's gate handed to this graph: held drawings in {:.1f} % of the last {} frames, {}",
            100.0 * routeGate.Ratio(), routeGate.Size(), carriedArmed ? "the evidence says armed: re-timing from this graph's first frame" : "not armed (the gate goes on measuring from there)"));
    }
    bool routeAdopt(const uint8_t* p, size_t n) {
        const std::optional<bool> armed = gateAdopt(p, n, arming(), repair.busy(), planner.seekBook(), repair.seekKeys());
        if (!armed) { veyra::log::info("pushcore", "held-frame route: the gate state handed in was not understood (version, window or size): this graph measures afresh"); return false; }
        adoptPending = true;
        gateMirror();
        carriedArmed = routeGate.Armed();
        if (*armed) routeProofLogged = false;
        veyra::log::info("pushcore", std::format("held-frame route: the gate of the graph before (closed, the same file) handed in: held drawings in {:.1f} % of the last {} frames, {}",
            100.0 * routeGate.Ratio(), routeGate.Size(), carriedArmed ? (quickGraph ? "evidence open (this quick graph still does not arm)" : "the evidence says armed") : "not armed"));
        return true;
    }
    // round 8b, pushcore_routeReset: a new file on this (warm, flushed) instance: its route measurements start from zero
    void routeResetForNewFile() {
        const bool was = routeGate.Armed();
        routeGate.Reset(); evidence.Reset(); partialEvidence.Reset(); heldRatio.Reset(); repeatCad.Reset(); gateMirror();
        carryPending = armLogPending = adoptPending = false; carriedArmed = false;
        veyra::log::info("pushcore", std::format("held-frame route: a new file: the gate starts from zero (it was {}; a seek keeps it)", was ? "armed" : "not armed"));
    }
    // round 8, pushcore_routeHandover(quick, NULL): no full graph comes; this quick graph is the graph from here
    void quickStays() {
        if (!quickGraph) return;
        quickGraph = false;
        const bool armed = gateRearm(arming(), repair.busy(), planner.seekBook(), repair.seekKeys());
        armLogPending = armed && settings.heldFrames < 2;
        if (armed) routeProofLogged = false;
        veyra::log::info("pushcore", std::format("held-frame route: no full graph follows: this quick graph is the graph from here, its route arms by its own evidence ({}; held drawings in {:.1f} % of the last {} frames; the source repair stays off until a rebuild)",
            armed ? "armed from the next frame" : "not armed", 100.0 * routeGate.Ratio(), routeGate.Size()));
    }
    // one frame's strict whole-frame result to the route's gate (both paths, source order); logs and starts / ends the route
    void routeFeed(bool compared, bool isHeld, uint64_t seq, int64_t pts) {
        if (flashOnly()) return;   // P40: Animation Off measures no held drawings (the gate stays empty, nothing to hand over)
        const Arming a = arming(); const bool changed = fed(compared, isHeld, a, repair.busy(), planner.seekBook(), repair.seekKeys());
        if (seqLogTest())   // P675g TEST ONLY (PUSHMPC_TEST_SEQ_LOG=1): the per-seq detection record (G3); site 1 pump/direct, 2 queue
            veyra::log::info("pushcore", std::format("TEST ONLY seq: seq {} pts {} compared {} held {} gate-armed {} site {}", seq, pts, compared ? 1 : 0, isHeld ? 1 : 0, routeGate.Armed() ? 1 : 0, seqFeedSite));
        if (compared && isHeld && routeGate.Locked()) { cadenceLockedSeq.insert(seq); while (cadenceLockedSeq.size() > 64) cadenceLockedSeq.erase(cadenceLockedSeq.begin()); }
        gateMirror();
        if (carryPending) {
            // the full graph's first frame (the handover frame): where it starts, and the arm the handover made
            carryPending = false;
            veyra::log::info("pushcore", std::format("held-frame route: the full graph starts with the quick graph's evidence at source frame {} (pts {:.3f} s): {}",
                seq, double(pts) / 1e7, carriedArmed ? "armed" : "not armed"));
            if (carriedArmed && haveSettings && settings.heldFrames < 2) routeLogArmed(seq, pts, " (from the handover: the quick graph's evidence)");
        }
        if (armLogPending) { armLogPending = false; routeLogArmed(seq, pts, " (the quick graph stays: no full graph)"); }
        if (adoptPending) {
            // round 8b: the first frame after the gate came in from the graph before (the same file)
            adoptPending = false;
            veyra::log::info("pushcore", std::format("held-frame route: this graph goes on with the evidence of the graph before it at source frame {} (pts {:.3f} s): {}",
                seq, double(pts) / 1e7, carriedArmed ? "armed" : "not armed"));
            if (carriedArmed && !quickGraph && haveSettings && settings.heldFrames < 2) routeLogArmed(seq, pts, " (the gate of the graph before it)");
        }
        if (!changed || !a.autoArms()) return;   // the arm's own read (HeldQueue::Arming)
        if (a.quickGraph) {
            // the quick graph never arms (HeldFrames.h RouteArmed): what its gate found, for the log and the handover
            veyra::log::info("pushcore", std::format("held-frame route (quick graph): held drawings {} at source frame {} (pts {:.3f} s): {:.1f} % of the last {} frames; {}",
                routeGate.Armed() ? "found" : "gone", seq, double(pts) / 1e7, 100.0 * routeGate.Ratio(), routeGate.Size(),
                routeGate.Armed() ? "not armed on the quick graph (the full graph arms from the handover)" : "the full graph starts not armed"));
            return;
        }
        if (routeGate.Armed()) {   // fed started the queue over (HeldQueue::arm)
            routeProofLogged = false;
            routeLogArmed(seq, pts, "");
        } else {
            ++disarmsBy[pumpSite < kSiteCount ? pumpSite : kSiteOther];
            veyra::log::info("pushcore", std::format("held-frame route disarmed at source frame {} (pts {:.3f} s): held drawings in {:.1f} % of the last {} frames; the queued frames go to the graph as they are, "
                "then every frame as with Animation Off", seq, double(pts) / 1e7, 100.0 * routeGate.Ratio(), routeGate.Size()));
        }
    }
    // P40: the still gate's part of the summaries
    std::string stillNote() const {
        return std::format("; still gate: {} marked frame(s), {} released (the shot before was not near-still){}", tMarked, tReleased,
                           tArmedReleased ? std::format(", {} armed-route pair(s) released (content not drawn)", tArmedReleased) : std::string());
    }
    void routeLogClose() {
        if (!haveSettings || settings.heldFrames == 0 || !heldEligible) return;
        if (flashOnly()) {
            veyra::log::info("pushcore", std::format("flash / impact test (Animation Off: no held-frame route): {} pairs through it, {} held whole ({} flash, {} inserted frame); presentation deadline reached {} time(s)",
                tPairs, tHeldPairs, tFlashPairs, tInsertPairs, deadlineFlushes) + stillNote());
            return;
        }
        if (quickGraph) {
            // round 8: the quick graph's own summary (never armed here; what its gate found), apart from the graphs' lines
            veyra::log::info("pushcore", std::format("held-frame route ({}, quick graph): never armed here; held drawings found {} time(s), gone {} time(s), found for {} of {} tested frames; held drawings now {:.1f} % of the last {} frames, at most {:.1f} %",
                settings.heldFrames >= 2 ? "Animation On" : "Animation Auto", routeGate.Arms(), routeGate.Disarms(), routeGate.ArmedFrames(), routeGate.Frames(),
                100.0 * routeGate.Ratio(), routeGate.Size(), 100.0 * routeGate.MaxRatio())
                + (hold.transientsWanted() ? std::format("; {} pairs through the flash test, {} held whole ({} flash, {} inserted frame); presentation deadline reached {} time(s)",
                                                    tPairs, tHeldPairs, tFlashPairs, tInsertPairs, deadlineFlushes) + stillNote()
                                      : std::format("; presentation deadline reached {} time(s)", deadlineFlushes)));
            return;
        }
        veyra::log::info("pushcore", std::format("held-frame route ({}): {}; armed {} time(s), disarmed {} time(s), armed for {} of {} tested frames; held drawings now {:.1f} % of the last {} frames, at most {:.1f} %",
            settings.heldFrames >= 2 ? "Animation On: always armed" : "Animation Auto", routeArmed(routeReads()) ? "armed" : "not armed",
            routeGate.Arms(), routeGate.Disarms(), routeGate.ArmedFrames(), routeGate.Frames(), 100.0 * routeGate.Ratio(), routeGate.Size(), 100.0 * routeGate.MaxRatio())
            + (hold.transientsWanted() ? std::format("; while not armed: {} pairs through the flash test, {} held whole ({} flash, {} inserted frame); presentation deadline reached {} time(s)",
                                                tPairs, tHeldPairs, tFlashPairs, tInsertPairs, deadlineFlushes) + stillNote()
                                  : std::format("; presentation deadline reached {} time(s)", deadlineFlushes)));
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
                // (readAheadOn: the reads then wait at the deadline itself, final)
                const bool ahead = !final && readAheadOn() && pastDeadline(sourceIntervalMs());
                const bool wait = TransientReadMustWait(final, ahead, pendingIn.size() + gmQHeldN(), pushmpc::HeldDetector::kResults);
                readAheadWaits += ahead && !TransientReadMustWait(final, false, pendingIn.size() + gmQHeldN(), pushmpc::HeldDetector::kResults);
                auto r1 = [&](DiffStats& x, bool w) { return testRead(held, p.seq, p.test11, x, w); };
                auto r2 = [&](DiffStats& x, bool w) { return testRead(held2, p.seq, p.test11, x, w); };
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
                else if (!held.pending(p.seq)) { d = {}; ++armedAbsent; }
                else {
                    const uint64_t waitedBefore = readWaited;
                    if (!testRead(held, p.seq, p.test11, d, wait, wantGrid ? &grid : nullptr)) {
                        if (mode == ArmedReadMode::Later) {
                            if (armedLaterSeq != p.seq) { armedLaterSeq = p.seq; ++armedReadsLater; if (final && deadlineOnly) deadlineReadSkipped(p.seq, p.pts, false); }
                            break;
                        }
                        d = {};
                        if (mode == ArmedReadMode::NotKnown) deadlineReadSkipped(p.seq, p.pts, true);
                    }
                    if (readWaited != waitedBefore) ++(final ? armedWaitFinal : armedWaitRing);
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
                else if (f.valid && p.compared2 && testRead(held2, p.seq, p.test11, d2, !(final && deadlineOnly)) && d2.valid) f.skip = float(d2.meanCodes());   // P351: no wait in the deadline state
                transientPush(p.seq, f);
            }
            seqFeedSite = 2; routeFeed(p.compared && d.valid, p.compared && (IsHeld(d) || repeat), p.seq, p.pts);   // may disarm: the rest goes as it is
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
