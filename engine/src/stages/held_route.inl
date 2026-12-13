// held_route.inl: the core's side of held-frame re-timing (its state: held_state.h): the disarmed route's test reads and the drain
// (the queue and its pump: the unit held_pump.h; the reads themselves: held_reads.h; the route's gate feed and log lines: route_feed.h). Included INSIDE struct PushCore (moved verbatim from PushCoreGpu.cpp).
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
        if (queuedFrames()) { PumpSiteScope site(pumpSite, kSiteDrain); const int r = pump.pump(true); if (r != PUSHCORE_OK) return r; }
        const A a = drainGate.Step(pendingOut());
        if (a == A::Done && drainFrom) { veyra::log::info("pushcore", std::format("drain: done in {:.0f} ms ({} frame(s) out)", msSince(drainStart), drainFrom)); drainFrom = 0; }
        return a == A::Busy ? PUSHCORE_BUSY : PUSHCORE_OK;
    }
