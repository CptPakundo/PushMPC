// core_egress.cpp: the core's side of the poll (the pass itself: engine/src/stages/outflow.h, the egress: stages/egress.h): the held
// frames' pump before the pass, the poll, a seek's drop and the outflow's VPL-failed override. Out-of-line members of struct PushCore (core.h).
#include "engine/src/core.h"
    // Intel VPL failing mid-stream: the real frames go on alone (never a black frame); the next reload tries the chain again
    void PushCore::outflowVplFailed(const std::string& why) {
        veyra::log::error("pushcore", "Intel VPL frame interpolation failed: " + why + "; real frames only from now on");
        vplOn = false; runFg = PUSHCORE_FG_NONE; multiplier = 1; fgFellBack = true; cutGuardOn = false;
        fgNote = "Intel VPL failed mid-stream (" + why.substr(0, 100) + "): none";
        vpl.dropJobs();
    }

    void PushCore::dropQueued() {
        vpl.dropJobs();
        outflow.drop();
        hold.holdSnapRing.Release();   // their deferred composes never come (the read values stay for the next copies)
        egress.dropPending();
        xroute.flush();
        clearHeldQueues();
        needReset = true;
    }

    auto PushCore::flush() -> int {
        drainGate.End();     // a seek ends a drain: the reload it was for drops nothing of the new position
        gmHeldDrop("seek (flush)");   // P418 TEST ONLY
        clearHeldQueues();   // source frames from before the seek
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
        if (animeSr) animeSr->reset();   // AnimeSR's carry starts again after a seek
#endif
        if (egress.leasesOpen()) return PUSHCORE_BUSY;
        dropQueued();
        return PUSHCORE_OK;
    }

    auto PushCore::poll(PushCoreFrame* frames, uint32_t capacity, uint32_t* countOut, uint32_t timeoutMs) -> int {
        if (!graph) return fail("not open");
        uint32_t count = 0;
        const auto p0 = Clock::now(); double tPump = 0, tOnce = 0, tTim = 0; outflow.passMs(true); egress.openDirectMs(true);   // P419
        // the queue: every poll moves it on as far as the test results and plans allow (a caller that polls until the
        // outputs of what it submitted are out, the VapourSynth route, needs no further submit for that); final = the
        // frames waiting for look-ahead go as they are: the queue switched off, the presentation deadline reached
        // (HeldFrames.h DeadlineLeftMs, with the caller's clock), or no source frame for 250 ms (end of stream, pause)
        const bool noIdle = (gTestOptions.flags & PUSHCORE_TEST_NO_IDLE) != 0;   // TEST ONLY: no gap counts as a pause
        if (gmHeld.on && !noIdle && msSince(lastIngest) > kIngestIdleMs && graph && (gmHeld.q || graph->nextFrameSlotAvailable())) {   // P686g: the q held frame goes into the queue (no slot needed)   // P418 (TEST ONLY): end of stream / pause: the held frame goes out as it is (P423: slot free only)
            veyra::log::info("pushcore", std::format("grain merge: no submit for 250 ms, the held frame (pts {}) goes out unmerged (end/pause flush); merged {} unmerged {} so far", gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            if (gmHeldOut(false, gmHeld.copyValue, Clock::now()) != PUSHCORE_OK) return PUSHCORE_ERROR;
        }
        bool fin = false;
        if (queuedFrames()) {
            // P351: the deadline alone (not off, draining or idle) is told apart: its armed reads never wait
            const bool off = !queueOn(routeReads()) || drainGate.On();   // draining: nothing new will come
            const bool dl = !off && pumpFinal();
            const bool idle = !noIdle && msSince(lastIngest) > kIngestIdleMs;
            fin = off || dl || idle;
            PumpSiteScope site(pumpSite, kSitePoll);
            const auto tp = Clock::now(); const int rp = pump.pump(fin, dl && !idle); tPump = msSince(tp);
            if (rp != PUSHCORE_OK) return PUSHCORE_ERROR;
        }
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
        if (xroute.on()) {
            // XeFG's outputs arrive from its own threads (the shim's captures): poll until one is there or the time is up
            for (;;) {
                if (xroute.poll(frames, capacity, count) != PUSHCORE_OK) return PUSHCORE_ERROR;
                collectTimings();
                if (count || !timeoutMs || Clock::now() >= deadline) break;
                Sleep(1);
            }
            *countOut = count;
            return PUSHCORE_OK;
        }
        for (;;) {
            const auto t1 = Clock::now(); const int ro = outflow.pass(frames, capacity, count); tOnce += msSince(t1);
            if (ro != PUSHCORE_OK) return PUSHCORE_ERROR;
            const auto t2 = Clock::now(); collectTimings(); tTim += msSince(t2);
            if (count || !timeoutMs || Clock::now() >= deadline) break;
            const auto w = outflow.wait(deadline);
            if (w == Outflow::Wait::Lost) return fail("poll: the device was removed");
            if (w == Outflow::Wait::Stop) break;
        }
        if (const double ms = msSince(p0); ms > kP419SlowMs + timeoutMs && msSince(p419Last) >= kP419LogGapMs) {
            p419Last = Clock::now();
            const auto [compose, resolve] = outflow.passMs(false);
            veyra::log::info("pushcore", std::format("P419 slow poll {:.1f} ms (timeout {} ms): pumpHeld {:.1f} (final {}), pollOnce {:.1f} (compose {:.1f}, resolveFrame {:.1f}, openDirect {:.1f}), collectTimings {:.1f}; handed out {}",
                ms, timeoutMs, tPump, fin, tOnce, compose, resolve, egress.openDirectMs(false), tTim, count));
        }
        *countOut = count;
        return PUSHCORE_OK;
    }

    // what a reload would drop: the outputs not handed out yet (PushCoreStats.pendingFrames)
    auto PushCore::pendingOut() const -> uint64_t {
        uint64_t pending = outflow.pending();
        pending += xroute.pending();   // G10: what XeFG still owes (presented by its own thread)
        return pending + queuedFrames() + (gmHeld.on ? 1u : 0u);   // + the source frames pushcore holds for re-timing (+ P418's held test frame)
    }
