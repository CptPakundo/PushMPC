// core_lifecycle.cpp: the graph's life after the open: hold set-up, planner start, teardown, live settings and multiplier, reload, warm-up and close. Out-of-line members of struct PushCore (core.h).cpp).
#include "engine/src/core.h"
#include "../../base/env.h"   // the one environment reader
#include "veyra/pipeline/LmxxfNrBackend.h"   // the parked session goes with the stream
    void PushCore::initHold() {
        hold.off();
        if (!hold.wanted() || !heldEligible || !haveSettings || settings.heldFrames == 0 || !fg || multiplier < 2 || !hold.open(*this)) return;
        startPlanner(false);
    }

    auto PushCore::planReady(uint64_t seq, bool final, bool deadline) -> bool {
        return planner.planReady(seq, { final, deadline, repairMode() && repair.cascadeOn(), repair.isAhead(seq), drainGate.On() });
    }
    void PushCore::startPlanner(bool repairs) {
        planner.start(hold.sides(), repairs, { (gTestOptions.flags & PUSHCORE_TEST_NO_VETOES) != 0, (gTestOptions.flags & PUSHCORE_TEST_NO_LAY_IN) != 0 });
    }

    void PushCore::teardownGraph() {
        // a self-test graph that closes cleanly before its result is not a failure: the next open tests again
        testEnd(portTest);
        routeGraphEnded();
        testEnd(helixFgTest); helixFgGraph = false;
        testEnd(dmlVfgTest); dmlVfgGraph = false;
        testEnd(hlxFsrTest); hlxGraph = false;
        if (zludaSr) zludaSr->shutdown();   // before the drain: the queue does not wait for a worker that hangs on its last frame
        setPhase("teardown: draining the graph queue (GPU work of the old graph)");
        if (ring.initialized()) ring.drainQueue();
        dropQueued();
        const auto said = own.closing([this](veyra::engine::FailedBackend piece) { return runsOwn(piece); });   // while all of it is there
        if (xroute.on()) {   // XeFG presents on the graph's queue: stop it before the graph goes
            setPhase("teardown: XeFG shutdown");
            cutBase += xroute.stop();
            if (ring.initialized()) ring.drainQueue();
        }
        setPhase("teardown: source repair planner");
        planner.stop();
        pump.logClose();
        planner.logClose();
        repair.logClose(repeatCad.Repeats());
        if (hold.sides().on) { hold.logClose(planner, signsOn); }
        hold.close();
        gateFeed.logClose(routeArmed(routeReads()));
        if (haveSettings && settings.heldFrames != 0)   // P181 evidence (this instance so far)
            veyra::log::info("pushcore", std::format("route disarms by pump (this instance so far): canSubmit {}, poll {}, submit tail {}, drain {}, other {}; canSubmit's own pump switched the queue off {} time(s), the slot rule refused {} of them ({} the answer before the fix let in); direct-path slot guard BUSY {}",
                disarmsBy[kSiteCanSubmit], disarmsBy[kSitePoll], disarmsBy[kSiteSubmitTail], disarmsBy[kSiteDrain], disarmsBy[kSiteOther], canSubmitQueueOff, canSubmitQueueOffRefused, canSubmitQueueOffOldYes, directSlotBusy));
        if (gmHeldEntered)   // P671g: the hold's closed totals at the end of the stream (entered = merged + unmerged + dropped + held now)
            veyra::log::info("pushcore", std::format("grain merge totals (this instance): entered {} = merged {} + unmerged {} + dropped {} + held now {} ({}); route-switch merged {} cut {}; BUSY by site 1..5: {} {} {} {} {} (sum {}, st.busy {}); canSubmit refusals by the queue-held frame {}",
                gmHeldEntered, gmHeldMerged, gmHeldPlain, gmHeldDropped, gmHeld.on ? 1 : 0, gmHeldEntered == gmHeldMerged + gmHeldPlain + gmHeldDropped + (gmHeld.on ? 1u : 0u) ? "closed" : "OPEN: count mismatch",
                gmSwitchMerged, gmSwitchCut, gmBusySite[1], gmBusySite[2], gmBusySite[3], gmBusySite[4], gmBusySite[5], gmBusySite[1] + gmBusySite[2] + gmBusySite[3] + gmBusySite[4] + gmBusySite[5], uint64_t(st.busy), gmQHeldRefused));
        if (submittedCount) stageLog("graph closed");   // the stage block of this graph (measured only); the next graph starts empty
        stage.clear(); stageLogNext = {}; parkedCosts.clear();
        testReads.logGraph(deadlineFlushes - deadlineGraphBase, planner.deadlineGone()); deadlineGraphBase = deadlineFlushes;
        lateDiagGraphBase = lateDiagLines; lateDiagSeen = 0; leadHist.clear(); ingestWallOf.clear();   // P343: per graph
        clearHandout(); planner.clearCounts();   // P361: per graph
        testReads.logTotals(tPairs != 0);
        setPhase("teardown: span streams (VFG Low / flow / midpoint)");
        repair.close();
        egress.reset();
        setPhase("teardown: Intel VPL / VSR");
        vpl.shutdown(); vplOn = false; ivsr.reset(); ivsrOn = false;
        if (graph) setPhase("teardown: graph shutdown (NGX features, VFG, RTX VSR, CUDA frees)");
        if (graph) { graph->shutdown(); cutBase += graph->cutGuardCuts(); cutsSeen.store(cutBase, std::memory_order_relaxed); graph.reset(); }
        said();
    }

    // M2c: PushFPS's live path (EngineController: requiresGraphRebuild() false and the same node order ->
    // EnhanceGraph::applySettings, no drain, no history reset). Anything else needs reload().
    auto PushCore::applySettingsLive() -> int {
        using namespace veyra;
        if (!graph) return fail("not open");
        const auto t = Clock::now();
        if (haveSettings && (settings.fgBackend != builtFg || settings.srMethod != builtSr || settings.fgTier != builtTier || (settings.cutGuard != 0) != builtGuard || (settings.subtitleHold != 0) != builtSubtitles || (settings.heldFrames != 0) != builtHeld || settings.animationMode != builtAnimMode || settings.holdFlags != builtHoldFlags || settings.animeSrModel != builtAnimeSr || (settings.hudLock != 0) != builtHud || implOf(settings) != builtImpl || areasAsked(settings) != builtAreas)) {
            // round 15a: the log names what changed (the user's log said only the list; the holds were it)
            std::string what;
            auto add = [&](bool changed, std::string n) { if (changed) what += (what.empty() ? "" : ", ") + n; };
            add(settings.fgBackend != builtFg, "frame generation method"); add(settings.srMethod != builtSr, "upscaler");
            add(settings.fgTier != builtTier, "frame generation tier"); add((settings.cutGuard != 0) != builtGuard, "cut guard");
            add((settings.subtitleHold != 0) != builtSubtitles, "Subtitle Hold"); add((settings.heldFrames != 0) != builtHeld, "held-frame re-timing");
            add(settings.animationMode != builtAnimMode, "animation mode"); add(settings.animeSrModel != builtAnimeSr, "anime upscaler");
            add((settings.hudLock != 0) != builtHud, "HUD Lock"); add(implOf(settings) != builtImpl, "engine source pick"); add(areasAsked(settings) != builtAreas, "areas left alone");
            add(settings.holdFlags != builtHoldFlags, std::format("holds 0x{:X} -> 0x{:X} (1 flash / impact, 2 line art, 4 sign hold, 8 on every video, 32 strict sign gate, 64 pop-in)", builtHoldFlags, settings.holdFlags));
            veyra::log::info("pushcore", "frame generation method, upscaler, cut guard, Subtitle Hold, HUD Lock or held-frame re-timing changed: graph rebuild (changed: " + what + ")");
            return PUSHCORE_NEEDS_REBUILD;
        }
        // the stages outside the graph (Intel VSR, Intel VPL) are sized at build time: a change of what they do rebuilds
        if ((ivsrOn || vplOn) && haveSettings && ((settings.sr != 0) != builtIntelSr || settings.srTarget != builtIntelTarget || settings.multiplier != builtIntelMult)) {
            veyra::log::info("pushcore", "Intel VSR / VPL settings changed: graph rebuild");
            return PUSHCORE_NEEDS_REBUILD;
        }
        if (losses.bits != losses.built) { veyra::log::info("pushcore", "this graph lost its upscaler: graph rebuild"); return PUSHCORE_NEEDS_REBUILD; }
        engine::EnhancementSettings s;
        std::optional<engine::ChainRuntimeOrder> order;
        const uint32_t retimeWas = retimeK;   // the probe's loadSettings recomputes it (only a build uses it)
        settingsProbe = true;
        const bool loaded = loadSettings(s, order);
        settingsProbe = false;
        // round 15a: the multiplier per source frame the new settings ask for (loadSettings builds it up for re-timed spans
        // when the graph would be built larger for them; retimeK then holds the asked one)
        const uint32_t askK = s.multiplier >= 2 ? (retimeK >= 2 ? retimeK : s.multiplier) : 1u;
        retimeK = retimeWas;
        if (!loaded) return PUSHCORE_NEEDS_REBUILD;
        // a new multiplier no higher than the graph's own runs on this graph (liveMultiplierOk): for the rest of the checks
        // the settings keep the graph's built multiplier. So does the multiplier running now when it is below the built one
        // (a live change before it): another live change (deband, sharpening) must not read as a multiplier change
        const bool liveK = askK != multiplier && liveMultiplierOk(askK);
        if (liveK || (fg && askK >= 2 && askK == multiplier)) s.multiplier = loadedSettings.multiplier;
        if (engine::requiresGraphRebuild(loadedSettings, s) || !(order == loadedOrder)) {
            veyra::log::info("pushcore", "settings change needs a graph rebuild");
            return PUSHCORE_NEEDS_REBUILD;
        }
        auto next = engine::PlayerOptions::from(s, order);
        if (cfgSr >= 0) next.sr = cfgSr != 0;
        if (cfgFg >= 0) next.fg = cfgFg != 0;
        if (cfgMultiplier >= 2) next.fgMultiplier = uint32_t(std::clamp(cfgMultiplier, 2, int(PUSHCORE_MAX_MULTIPLIER)));
        if (next.sr != options.sr || next.fg != options.fg || next.nr != options.nr || (next.fg && next.fgMultiplier != options.fgMultiplier) ||
            next.settings.useHdrPreview(gd.hdrInput, stream.displayHdr != 0) != gd.hdrOutput || egress.sdrAsked(hdrInfo.k()) != egress.sdrBuilt()) {
            veyra::log::info("pushcore", "settings change needs a graph rebuild (stages or HDR output)");
            return PUSHCORE_NEEDS_REBUILD;
        }
        if (cfgVfgQuality >= 0) s.vfgQuality = pushmpc::dmlvfg::ClampQuality(dmlVfgGraph, uint32_t(cfgVfgQuality));   // P639: the running graph's route
        const bool videoChanged = !s.sameActiveVideoParameters(loadedSettings);
        if (videoChanged && !graph->applySettings(s)) {
            veyra::log::info("pushcore", "EnhanceGraph::applySettings refused the change: graph rebuild");
            return PUSHCORE_NEEDS_REBUILD;
        }
        loadedSettings = s;
        options = next;
        const uint32_t kWas = multiplier;
        if (liveK) setLiveMultiplier(askK);
        hold.areas(boxes);   // a moved box: from the next pair on
        resolveHdrHint();   // after the multiplier: a host that sees the new generation reads the new multiplier too
        veyra::log::info("pushcore", std::format("settings {} in {:.1f} ms (no rebuild){}", videoChanged || liveK ? "applied live" : "stored, nothing on the GPU changed", msSince(t),
            liveK ? std::format(": frame generation {}x per source frame (was {}x) on the graph built for {}x; the upscaler, the NGX core, the sign hold and HUD Lock stay as they are", multiplier, kWas, graphMultiplier) : std::string()));
        // round 15a: a host that drained for this change (mpv's re-decide: pushcore_drain before it) gets no reload now,
        // and the reload was what ended the drain: it ends here, so source frames are taken again
        if (drainGate.On()) { veyra::log::info("pushcore", std::format("drain: ended by the live apply after {:.0f} ms (no reload; source frames are taken again)", msSince(drainStart))); drainGate.End(); }
        return PUSHCORE_OK;
    }
    // Round 15a (the user's 29.97 anime: six rebuilds in 80 s, each ~2.5 s of source frames at 1x between stretches of
    // 180-240 fps; 1.4 s of each was the RTX VSR model load): a new frame generation multiplier no higher than the one the
    // graph was built for runs on the graph as it is. EnhanceGraph::process takes the multiplier per pair (previewMultiplier:
    // PushFPS's own adaptive frame generation switches it per pair; the held-frame re-timing's span calls use it), so a
    // step down, and back up to the built one, needs no rebuild: no drain, no source frames shown meanwhile. The graph's
    // own multiplier stays its ceiling (a higher one rebuilds). Only for the graph's own multi-frame methods that take any
    // multiplier per pair here (VFG, PushFlow); the stages outside the graph (Intel VPL, XeFG, Intel VSR) and DLSS-G
    // (its multi-frame counts) rebuild as before, as does a multiplier a host forces (cfgMultiplier).
    auto PushCore::liveMultiplierOk(uint32_t k) const -> bool {
        if (!graph || !fg || vplOn || xroute.on() || ivsrOn || cfgMultiplier >= 2 || k < 2 || k > graphMultiplier) return false;
        // VFG: every multiplier per pair (the held-frame re-timing's span calls ran VFG at per-pair multipliers up to 16);
        // PushFlow: within the range PushFPS's own adaptive frame generation switches it per pair on real hardware
        // (veyra/engine/DisplayFgBudget.h displayFgMultiplierSelectable: 2..4); above it, a rebuild as before
        if (runFg == PUSHCORE_FG_VFG && !pm::NvidiaRuntimes(family)) return false;   // P633: off NVIDIA VFG rebuilds; NVIDIA's DirectML VFG (P832: RTX 20 / GTX) runs in place (C3c harness case)
        return runFg == PUSHCORE_FG_VFG || (runFg == PUSHCORE_FG_PUSHFLOW && graphMultiplier <= 4);
    }
    void PushCore::setLiveMultiplier(uint32_t k) {
        const uint32_t was = multiplier;
        // the stage block and the graph cost windows were measured at the old multiplier: logged and parked under it, the new
        // multiplier's taken back (CAD-4a: kept per k, never reset by a live change; Auto reads them per multiplier)
        if (submittedCount) stageLog("frame generation multiplier changed live");
        stageLogNext = {};
        parkedCosts.Flip(was, k, Now100(), [this](pushmpc::stagecost::Parked& p) {   // the hand-off history is parked with k too
            std::swap(static_cast<pushmpc::stagecost::GroupCosts&>(*this), p.costs);
            std::swap(stage, p.stage);
            std::swap(handoutHist, p.handout);
            handoutP95 = handoutPct95();
            leadLogged = leadCapLogged = false;
        });
        liveTimingsUpTo = sequence;   // the pairs given to the graph so far: their timings are dropped (collectTimings)
        multiplier = k;
        pump.setK(k);
        // CAD-4a: the calls the re-timer queued already keep the multiplier they were queued with (not relabelled)
        // the description the hosts show (status, logs): the multiplier per source frame first, the graph's own after it
        const std::string from = std::format(" {} (quality/tier", descMult), to = multText();
        if (const size_t at = description.find(from); at != std::string::npos) description.replace(at + 1, descMult.size(), to);
        descMult = to;
        veyra::log::info("pushcore", std::format("frame generation: {}x per source frame from the next frame given to the graph (was {}x; the graph's own {}x)", k, was, graphMultiplier));
    }
    auto PushCore::multText() const -> std::string { return multiplier == graphMultiplier ? std::format("{}X", multiplier) : std::format("{}X (graph {}X)", multiplier, graphMultiplier); }

    auto PushCore::reload() -> int {
        if (egress.leasesOpen()) return PUSHCORE_BUSY;
        gmHeldDrop("reload without a drain first (pushcore_drain hands it on; the graph is torn down here)");   // P423 TEST ONLY
        // a host that drained first (pushcore_drain) has nothing inside any more; without it the rest is dropped, as before
        if (const uint64_t left = pendingOut(); left)
            veyra::log::info("pushcore", std::format("reload: {} frame(s) still inside are dropped ({} source frame(s) queued){}", left, queuedFrames(), drainGate.On() ? " (the drain was cut short)" : ""));
        drainGate.End();     // warm-up submits, then the caller's
        const auto t = Clock::now();
        int r = PUSHCORE_ERROR;
        {
            GraphHold lk(this, "reload: waiting for the graph lock (another instance builds or closes)", "reload: graph lock taken");
            if (!lk) return PUSHCORE_ERROR;   // what ran is still there
            teardownGraph();
            haveReal = false; needReset = true;
            setPhase("reload: build (NGX core, VFG, RTX VSR init)");
            r = buildGraph();
        }
        if (r == PUSHCORE_OK && !(flags & PUSHCORE_FLAG_NO_WARMUP)) { setPhase("reload: warm-up (first frames through the new graph)"); warmUp(); }
        veyra::log::info("pushcore", std::format("reload {} in {:.0f} ms", r == PUSHCORE_OK ? "done" : "failed", msSince(t)));
        setPhase("idle");
        return r;
    }

    // Runs a few synthetic frames through the new graph so its first-use stalls (RTX VSR's first evaluate,
    // ~65 ms, and VFG's first pair) happen here, on the opening thread, and not on the first real frames.
    void PushCore::warmUp() {
        const auto t = Clock::now();
        const bool gpuOnly = (flags & PUSHCORE_FLAG_WARMUP_GPU_ONLY) != 0;
        gpuOnlyInput = gpuOnly;
        struct Reset { bool& b; ~Reset() { b = false; } } resetGpuOnly{gpuOnlyInput};
        warming = true;   // the synthetic frames are all the same picture: straight to the graph
        ComPtr<ID3D11Texture2D> tex;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = (stream.width + 1) & ~1u; d.Height = (stream.height + 1) & ~1u; d.MipLevels = 1; d.ArraySize = 1;
        const bool p010 = stream.format == PUSHCORE_INPUT_P010;
        d.Format = p010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        // limited-range black: Y 16, UV 128 (P010 keeps the value in the top 10 bits)
        const size_t bpp = p010 ? 2 : 1;
        const size_t ySize = size_t(d.Width) * d.Height * bpp;
        std::vector<uint8_t> init(ySize + ySize / 2);   // 4:2:0: the interleaved chroma plane is half the luma plane
        if (p010) {
            auto* p = reinterpret_cast<uint16_t*>(init.data());
            for (size_t i = 0; i < ySize / 2; ++i) p[i] = uint16_t(16 << 8);
            for (size_t i = ySize / 2; i < init.size() / 2; ++i) p[i] = uint16_t(128 << 8);
        } else {
            std::memset(init.data(), 16, ySize);
            std::memset(init.data() + ySize, 128, init.size() - ySize);
        }
        D3D11_SUBRESOURCE_DATA sd{init.data(), UINT(d.Width * bpp), 0};
        if (FAILED(d11->CreateTexture2D(&d, &sd, &tex))) { warming = false; veyra::log::info("pushcore", "warm-up skipped: no texture"); return; }
        // P290: a seamless swap's graph warms up next to the playing graph; its frame-generation groups (24-39 ms) and
        // the playing graph's (~30 ms) cannot both fit a source interval, so the playing graph's frames went late before
        // the handover. The handover re-seeds "after a reset" anyway. PUSHMPC_SWAP_WARMUP: light (default, a1) = the seed
        // group only; reduced (a2) = the 3 frames, frame-generation groups midpoint only; full = as a cold start.
        constexpr auto kWarmFrames = 3;   // NO SOURCE yet (no measurement behind it): a named workaround, owed a measured value or policy data
        int warmFrames = kWarmFrames;
        warmReduced = false;
        if (swapOpen) {
            const char* e = pm_env("PUSHMPC_SWAP_WARMUP");
            const std::string mode = e && *e ? std::string(e) : std::string("light");
            if (mode == "full") veyra::log::info("pushcore", "warm-up: full (swap, PUSHMPC_SWAP_WARMUP=full): seed + frame-generation groups before the handover");
            else if (mode == "reduced") {
                warmReduced = true;
                veyra::log::info("pushcore", std::format("warm-up: reduced (swap, PUSHMPC_SWAP_WARMUP=reduced): seed + frame-generation groups {} before the handover",
                                                         multiplier > 2 ? "midpoint only" : "(2X: the midpoint is the whole group)"));
            } else {
                warmFrames = 1;
                veyra::log::info("pushcore", "warm-up: light (swap): seed group only, the frame-generation groups run after the handover");
            }
        }
        const int64_t step = stream.fpsNum > 0 && stream.fpsDen > 0 ? int64_t(10000000.0 * stream.fpsDen / stream.fpsNum) : 417083;
        uint32_t frames = 0, outputs = 0;
        bool ok = true;
        auto drainSome = [&](uint32_t timeoutMs) {
            PushCoreFrame f[16]; uint32_t n = 0;
            if (poll(f, 16, &n, timeoutMs) != PUSHCORE_OK) return false;
            for (uint32_t k = 0; k < n; ++k) { egress.presented(f[k].lease, !gpuOnly); ++outputs; }
            return true;
        };
        for (int i = 0; i < warmFrames && ok; ++i) {
            // return what the graph produced so its two real-frame slots free up
            constexpr auto kWarmSpins = 400, kWarmSpinMs = 5;   // NO SOURCE yet (a 2 s wait in 5 ms polls, no measurement): a named workaround, owed a measured value or policy data
            for (int spin = 0; !canSubmit() && spin < kWarmSpins && ok; ++spin) ok = drainSome(kWarmSpinMs);
            if (!ok || submit(tex.Get(), 0, i * step, i == 0 ? PUSHCORE_SUBMIT_DISCONTINUITY : 0) != PUSHCORE_OK) { ok = false; break; }
            ++frames;
        }
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        while (ok && !outflow.empty() && Clock::now() < deadline) ok = drainSome(10);
        egress.presentAll();
        if (!gpuOnly) flush11(player.held());
        if (ring.initialized()) ring.drainQueue();
        dropQueued();
        haveReal = false; needReset = true;
        st = {}; timings.clear(); openTimings.clear(); submittedCount = 0; clearHeldQueues(); routeWarmed(); costRepair.clear(); repair.warmed();
        stage.clear(); stageLogNext = {}; parkedCosts.clear(); spans.clear(); calibratedAt = 0;
        costCompose.clear(); costTest.clear(); graphMarks.clear(); routeTimer.reset(); ingressTimer.reset();   // the warm-up's frames are not the stream's route cost
        eachCost([](auto& w) { w.clear(); });
        clearHandout(); given.clear(); inflight.clear(); coldGroups = {}; coldGroupsKept = 0; guardSpansLogged = 0;
        if (graph) (void)graph->takeGpuTimings();
        veyra::log::info("pushcore", std::format("warm-up {}: {} frames in, {} out, {:.0f} ms", ok ? "done" : "incomplete", frames, outputs, msSince(t)));
        error.clear();
    }

    bool PushCore::close() {
        egress.dropLeases();
        gmHeldDrop("close without a drain first (pushcore_drain hands it on; nothing is polled after close)");   // P423 TEST ONLY
        {
            GraphHold lk(this, "close: waiting for the graph lock (another instance builds or closes)", "close: graph lock taken");
            if (!lk) return false;
            testFault(player);
            teardownGraph();
            veyra::pipeline::LmxxfNrBackend::releaseParked("stream closed");   // it holds the queue and device that go below (as Veyra's PreviewGpuSession::shutdown); a reload keeps it
            setPhase("close: NGX core cache (keep warm or shut down)");
            checkDeviceLost();
            // P25: teardownGraph gave its VideoSuperRes back; a lost device's kept models go now
            if (deviceLost && ctx.initialized()) warm::purgeVfx(ctx.device(), "device removed");
            if (sharedCache) {
                warm::returnCache(deviceLost);   // the NGX core stays warm for the next file, unless the device is gone
                sharedCache = false;
            } else {
                ownCache.close("pushcore-close");
            }
            cache = nullptr;
        }
        setPhase("close: driver RTX VSR (D3D11 video processor)");
        qvsr.reset();
        setPhase("close: buffers, command ring, D3D11-on-12 bridge, D3D12 context");
        for (auto& s : inSlots) s = {};
        deband.close();
        gmHeldDrop("close"); grain.close();
        clearHeldQueues(); held = pushmpc::HeldDetector{}; held2 = pushmpc::HeldDetector{}; heldEligible = held2Ok = false;
        egress.shutdown();
        if (ring.initialized()) ring.shutdown();
        vpl.shutdown(); ivsr.reset();
        fence11inBridge.Reset(); fence12inBridge.Reset();
        bridge.reset();
        fence11in12.Reset(); fence12.Reset();
        if (ctx.initialized()) ctx.shutdown();
        if (frame) { frame->data[0] = nullptr; av_frame_free(&frame); }
        if (waitEvent) { CloseHandle(waitEvent); waitEvent = nullptr; }
        if (event11) { CloseHandle(event11); event11 = nullptr; }
        fence12in11.Reset(); fence11.Reset();
        player.close(); d11_5.Reset(); d11_1.Reset(); d11.Reset();
        setPhase("closed");
        return true;
    }
