// core_egress.inl: the core's side of the egress (its rings: pushmpc/src/PushCoreEgress.h): the one handout, the poll's one pass,
// the poll, the host's release of a handed-out frame and a seek's drop. Included INSIDE struct PushCore (moved verbatim from PushCoreGpu.cpp).
    // The ONE handout (HDRC-2d): every output producer (the graph's DIRECT and COPY egress, Intel VPL, XeFG) hands a
    // finished frame to the host here. o = the frame as its producer made it (ready fence + value, kind, pts, source,
    // subframe; texture = its D3D11 texture); graphLease = a graph pool frame, which goes out zero-copy (DIRECT: the opened
    // D3D11 texture) or into the copy ring (COPY: a job for flushCopies, its readyValue set there). Nothing is touched
    // before the two early returns: kHandoutFull = the caller holds the whole copy ring (return frames first).
    // HDRC-6/8/9: the ONE answer "the curve pass runs on this output" (handOut, the poll's ring wait), no side effects: every
    // route's outputs (graph, XeFG, Intel VPL FI), HDR in FP16/R10, ring + pass not failed. -1 = none. handOut makes the ring
    int curveMode(const pushmpc::hdrcurve::Constants* k) const {
        return curveFailed ? -1 : pushmpc::hdrcurve::Mode(k, hdrOut, graph->outputFormat());
    }
    uint32_t curveRingSize() const { return 2 * std::max(graphMultiplier, multiplier) + 2; }   // outputs per source frame (VPL/XeFG: theirs)
    // HDRC-2d2b/8: curve = the source frame's record; src = the D3D12 frame the pass reads (graph lease, XeFG capture, VPL slot)
    int handOut(PushCoreFrame* frames, uint32_t& count, PushCoreFrame o, Lease l, std::shared_ptr<veyra::pipeline::FrameLease>* graphLease = nullptr,
                const pushmpc::hdrcurve::Constants* curve = nullptr, ID3D12Resource* src = nullptr) {
        if (graphLease) src = (*graphLease)->texture.Get();
        int mode = src ? curveMode(curve) : -1;
        if (mode >= 0 && !curveReady(curveRingSize())) mode = -1;   // not made: logged once, frames go out without the curve
        if (mode >= 0 || (graphLease && egressMode == PUSHCORE_EGRESS_COPY)) {
            auto& r = mode >= 0 ? curveSlots : outSlots;
            auto& next = mode >= 0 ? curveNext : outNext;
            auto& slot = r[next % r.size()];
            if (slot.held) return kHandoutFull;
            (mode >= 0 ? l.curveSlot : l.outSlot) = int(next++ % r.size());
            slot.held = true;
            o.texture = slot.tex.Get();
            o.readyFence = fence12in11.Get();   // the flush's signal (a DIRECT hold compose is waited there: composeAfter11)
            copyJobs.push_back({src, &slot, mode, mode >= 0 ? *curve : pushmpc::hdrcurve::Constants{}, o.sourceIndex});
            copyWaiting.push_back(count);
            if (graphLease) pendingCopyLeases.push_back(std::move(*graphLease));   // may go once the copy is queued (same queue, in order)
        } else if (graphLease) {
            ID3D12Resource* src = (*graphLease)->texture.Get();
            auto it = opened.find(src);
            if (it == opened.end()) {
                const auto to = Clock::now(); const bool od = openDirect(src); p419Open += p419Ms(to);
                if (!od) return PUSHCORE_ERROR;   // e.g. an exclusion texture
                it = opened.find(src);
            }
            o.texture = it->second.Get();
            l.graphLease = std::move(*graphLease);
        }
        o.width = graph->workWidth(); o.height = graph->workHeight();
        l.kind = o.kind;
        o.lease = nextLease++;
        leases.emplace(o.lease, std::move(l));
        frames[count++] = o;
        ++st.outputs;
        if (o.kind == PUSHCORE_FRAME_REAL) ++st.real; else ++st.generated;
        return PUSHCORE_OK;
    }

    int pollOnce(PushCoreFrame* frames, uint32_t capacity, uint32_t& count) {
        using namespace veyra::pipeline;
        copyJobs.clear();
        copyWaiting.clear();
        while (count < capacity && !batches.empty()) {
            auto& b = batches.front();
            if (b.next >= b.out.batch.count) { batches.pop_front(); continue; }
            const uint32_t i = b.next;
            if (b.hold.pending) {   // round 6b: the deferred hold compose first (issued only once the GPU has the batch; no wait)
                bool ok = true;
                const auto tc = Clock::now(); const int rc = hold.composeDeferred(*this, *graph, b, ok); p419Compose += p419Ms(tc);
                if (rc != PUSHCORE_OK) return PUSHCORE_ERROR;
                if (!ok) break;
            }
            const auto tr = Clock::now(); const bool rf = graph->resolveFrame(b.out, i); p419Resolve += p419Ms(tr);
            if (!rf) break;
            auto& f = b.out.batch.frames[i];
            if (vplOn && f.kind == FrameKind::Real && f.lease) {
                // Intel VPL: the frames between the previous real frame and this one first (VplEgress job on the bridge)
                if (!b.vplDone) {
                    std::string why;
                    if (!b.vplStarted) {
                        if (vpl.start(f.lease->texture.Get(), b.readyValue, b.vplReset, why)) b.vplStarted = true;
                        else if (why.empty()) break;   // busy: the caller holds the generated textures; return frames first
                        else vplFailed(why);
                    }
                    if (vplOn && b.vplStarted) {
                        if (vpl.busy()) break;         // poll() waits for the job
                        if (vpl.finish(value12, b.vplGen, why)) {
                            b.vplReady = value12;
                            if (vpl.lastMs() > 0 && vplMs.size() < 64) vplMs.push_back(vpl.lastMs());
                            // the renderer's level: 1 = the 2X midpoint only, 2 = none (VPL's history is kept either way)
                            const uint32_t m = vpl.multiplier();
                            for (uint32_t k = 0; k < b.vplGen.size(); ++k) b.vplGen[k].slot |= int((k + 1) << 16);   // + the subframe
                            if (b.fgLevel >= 1 && !b.vplGen.empty()) {
                                std::vector<pushmpc::VplEgress::Gen> keep;
                                for (uint32_t k = 0; k < b.vplGen.size(); ++k) {
                                    const bool mid = b.fgLevel == 1 && k == (m % 2 == 0 ? m / 2 - 1 : 0);
                                    if (mid) keep.push_back(b.vplGen[k]); else { vpl.released(b.vplGen[k].slot & 0xFFFF, 0); ++st.skippedGenerated; }
                                }
                                b.vplGen.swap(keep);
                            }
                        } else vplFailed(why);
                    }
                    b.vplDone = true;
                }
                while (count < capacity && b.vplNext < b.vplGen.size()) {
                    const auto& g = b.vplGen[b.vplNext++];
                    const uint32_t sub = uint32_t(g.slot >> 16), m = std::max(2u, vpl.multiplier());
                    const PushCoreFrame o{.texture = g.texture, .readyFence = fence12in11.Get(), .readyValue = b.vplReady,
                        .pts100ns = b.prevPts + (b.realPts - b.prevPts) * int64_t(sub) / int64_t(m), .sourceIndex = b.sourceIndex,
                        .kind = PUSHCORE_FRAME_GENERATED, .subframe = sub};
                    const int rv = handOut(frames, count, o, Lease{.vplSlot = g.slot & 0xFFFF}, nullptr, &b.curve, g.res);
                    if (rv == kHandoutFull) { --b.vplNext; break; }   // the host holds the curve ring: this frame next poll
                    if (rv != PUSHCORE_OK) return PUSHCORE_ERROR;
                }
                if (b.vplNext < b.vplGen.size() || count >= capacity) break;   // the caller's array is full: the real frame next time
            }
            if (f.kind == FrameKind::Generated && f.validity != GenerationValidity::Valid) {
                ++st.skippedGenerated; f.lease.reset(); ++b.next; continue;
            }
            if (helixFgGraph && f.kind == FrameKind::Generated && !helixFgTest.recorded && ++helixFgTest.count == kPortSelfTestFrames)
                testRecord(helixFgTest, true, std::format("HelixSR frame generation ran: {} valid generated frames", kPortSelfTestFrames));
            if (dmlVfgGraph && f.kind == FrameKind::Generated && !dmlVfgTest.recorded && ++dmlVfgTest.count == kPortSelfTestFrames)
                testRecord(dmlVfgTest, true, std::format("DirectML VFG ran: {} valid generated frames", kPortSelfTestFrames));
            if (portGraph && f.kind == FrameKind::Generated && !portTest.recorded && ++portTest.count == kPortSelfTestFrames)
                testRecord(portTest, true, std::format("DLSS-G ran on the community port: {} valid generated frames", kPortSelfTestFrames));
            // a deferred hold compose: its own D3D11 fence value (the GPU had the batch before it was issued); a copied
            // frame's value is the copy's (flushCopies)
            const bool composed = egressMode == PUSHCORE_EGRESS_DIRECT && b.hold.done11;
            const bool real = f.kind == FrameKind::Real;
            const PushCoreFrame o{.readyFence = composed ? fence11.Get() : fence12in11.Get(),
                .readyValue = composed ? b.hold.done11 : b.readyValue, .pts100ns = real ? b.realPts : f.pts100ns,
                .sourceIndex = b.sourceIndex, .kind = uint32_t(real ? PUSHCORE_FRAME_REAL : PUSHCORE_FRAME_GENERATED), .subframe = f.subframe};
            const int rh = handOut(frames, count, o, Lease{.parity = uint32_t(f.lease->slot)}, &f.lease, &b.curve);
            if (rh == kHandoutFull) break;   // caller holds the whole ring: return frames first
            if (rh != PUSHCORE_OK) return PUSHCORE_ERROR;
            ++b.next;
            if (!real) {
                if (!b.handoutSampled) { b.handoutSampled = true; noteHandout(b.handoff); }
                lateDiag(b.sourceIndex, b.toGraphMs, b.handoff, o.subframe, o.pts100ns);
            }
        }
        if (flushCopies(frames) != PUSHCORE_OK) return PUSHCORE_ERROR;
        while (!batches.empty() && batches.front().next >= batches.front().out.batch.count) batches.pop_front();
        return PUSHCORE_OK;
    }
    // Intel VPL failing mid-stream: the real frames go on alone (never a black frame); the next reload tries the chain again
    void vplFailed(const std::string& why) {
        veyra::log::error("pushcore", "Intel VPL frame interpolation failed: " + why + "; real frames only from now on");
        vplOn = false; runFg = PUSHCORE_FG_NONE; multiplier = 1; fgFellBack = true; cutGuardOn = false;
        fgNote = "Intel VPL failed mid-stream (" + why.substr(0, 100) + "): none";
        vpl.dropJobs();
    }

    int presented(uint64_t token, ID3D11DeviceContext* c) {
        auto it = leases.find(token);
        if (it == leases.end()) return fail("unknown lease");
        if (c) {
            if (c != lastPresentCtx) {
                lastPresentCtx4.Reset();
                if (FAILED(c->QueryInterface(IID_PPV_ARGS(&lastPresentCtx4)))) return fail("context lacks ID3D11DeviceContext4");
                lastPresentCtx = c;
            }
            if (hrFail(lastPresentCtx4->Signal(fence11.Get(), ++value11), "D3D11 Signal(presented)")) return PUSHCORE_ERROR;
        }
        // HDRC-9: ONE release: the producer's slot (XeFG capture / VPL frame: reusable once the caller's draw, signalled above,
        // is done) AND the ring slot the frame went out in (curve or copy ring)
        auto& l = it->second;
        if (l.xefgSlot >= 0 && xefg) xefg->release(uint32_t(l.xefgSlot), c ? fence11in12.Get() : nullptr, c ? value11 : 0);
        if (l.vplSlot >= 0) vpl.released(l.vplSlot, c ? value11 : 0);
        if (l.curveSlot >= 0 || l.outSlot >= 0) release(l.curveSlot, l.outSlot, value11);
        else if (egressMode == PUSHCORE_EGRESS_DIRECT && l.graphLease) {
            // The real frame comes last in its batch, so its value also covers the batch's generated reads.
            if (l.kind == PUSHCORE_FRAME_REAL && value11) graph->presentationSubmitted(l.parity, fence11in12.Get(), value11);
        }
        leases.erase(it);
        return PUSHCORE_OK;
    }

    void dropQueued() {
        vpl.dropJobs();
        batches.clear();
        hold.holdSnapRing.Release();   // their deferred composes never come (the read values stay for the next copies)
        pendingCopyLeases.clear();
        if (xefg) { xefg->flush(); xlastPts = INT64_MIN; }
        clearHeldQueues();
        needReset = true;
    }

    int flush() {
        drainGate.End();     // a seek ends a drain: the reload it was for drops nothing of the new position
        gmHeldDrop("seek (flush)");   // P418 TEST ONLY
        clearHeldQueues();   // source frames from before the seek
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
        if (animeSr) animeSr->reset();   // AnimeSR's carry starts again after a seek
#endif
        if (!leases.empty()) return PUSHCORE_BUSY;
        dropQueued();
        return PUSHCORE_OK;
    }

    int poll(PushCoreFrame* frames, uint32_t capacity, uint32_t* countOut, uint32_t timeoutMs) {
        if (!graph) return fail("not open");
        uint32_t count = 0;
        const auto p0 = Clock::now(); double tPump = 0, tOnce = 0, tTim = 0; p419Compose = p419Resolve = p419Open = 0;   // P419
        // the queue: every poll moves it on as far as the test results and plans allow (a caller that polls until the
        // outputs of what it submitted are out, the VapourSynth route, needs no further submit for that); final = the
        // frames waiting for look-ahead go as they are: the queue switched off, the presentation deadline reached
        // (HeldFrames.h PastDeadline, with the caller's clock), or no source frame for 250 ms (end of stream, pause)
        if (gmHeld.on && msSince(lastIngest) > kIngestIdleMs && graph && (gmHeld.q || graph->nextFrameSlotAvailable())) {   // P686g: the q held frame goes into the queue (no slot needed)   // P418 (TEST ONLY): end of stream / pause: the held frame goes out as it is (P423: slot free only)
            veyra::log::info("pushcore", std::format("grain merge: no submit for 250 ms, the held frame (pts {}) goes out unmerged (end/pause flush); merged {} unmerged {} so far", gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            if (gmHeldOut(false, gmHeld.copyValue, Clock::now()) != PUSHCORE_OK) return PUSHCORE_ERROR;
        }
        bool fin = false;
        if (queuedFrames()) {
            // P351: the deadline alone (not off, draining or idle) is told apart: its armed reads never wait
            const bool off = !queueOn(routeReads()) || drainGate.On();   // draining: nothing new will come
            const bool dl = !off && pumpFinal();
            static const bool noIdle = testOff("idle");   // TEST ONLY
            const bool idle = !noIdle && msSince(lastIngest) > kIngestIdleMs;
            fin = off || dl || idle;
            PumpSiteScope site(pumpSite, kSitePoll);
            const auto tp = Clock::now(); const int rp = pump.pump(fin, false, dl && !idle); tPump = p419Ms(tp);
            if (rp != PUSHCORE_OK) return PUSHCORE_ERROR;
        }
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
        if (xefg) {
            // XeFG's outputs arrive from its own threads (the shim's captures): poll until one is there or the time is up
            for (;;) {
                if (pollXefg(frames, capacity, count) != PUSHCORE_OK) return PUSHCORE_ERROR;
                collectTimings();
                if (count || !timeoutMs || Clock::now() >= deadline) break;
                Sleep(1);
            }
            *countOut = count;
            return PUSHCORE_OK;
        }
        for (;;) {
            const auto t1 = Clock::now(); const int ro = pollOnce(frames, capacity, count); tOnce += p419Ms(t1);
            if (ro != PUSHCORE_OK) return PUSHCORE_ERROR;
            const auto t2 = Clock::now(); collectTimings(); tTim += p419Ms(t2);
            if (count || !timeoutMs || Clock::now() >= deadline) break;
            if (batches.empty()) break;
            // Wait for the GPU (fence event), or yield while the async VFG verdict lands.
            auto& b = batches.front();
            const auto& f = b.out.batch.frames[b.next];
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            // the poll's own waits (CPU) end at the deadline (a timeout is normal here); a lost device fails the poll
            if (b.hold.pending && fence12->GetCompletedValue() < b.readyValue) {
                // the batch's deferred hold compose comes next
                if (waitFence(fence12.Get(), b.readyValue, DWORD(std::max<long long>(1, left))) == pushmpc::fence::Wait::Lost) return fail("poll: the device was removed");
            } else if (vplOn && vpl.busy()) {
                vpl.waitDone(uint32_t(std::max<long long>(1, left)));
            } else if (f.lease && !f.lease->ready() && f.lease->readyFenceObject) {
                if (waitFence(f.lease->readyFenceObject.Get(), f.lease->readyFence, DWORD(std::max<long long>(1, left))) == pushmpc::fence::Wait::Lost) return fail("poll: the device was removed");
            } else if (ringFull(curveMode(&b.curve), egressMode == PUSHCORE_EGRESS_COPY)) {
                break;   // nothing will change until the caller returns frames
            } else {
                Sleep(0);
            }
        }
        if (const double ms = p419Ms(p0), thr = p419Threshold(); ms > (thr <= 0.0 ? thr : thr + timeoutMs) && (thr <= 0.0 || p419Ms(p419Last) >= kP419LogGapMs)) {
            p419Last = Clock::now();
            veyra::log::info("pushcore", std::format("P419 slow poll {:.1f} ms (timeout {} ms): pumpHeld {:.1f} (final {}), pollOnce {:.1f} (compose {:.1f}, resolveFrame {:.1f}, openDirect {:.1f}), collectTimings {:.1f}; handed out {}",
                ms, timeoutMs, tPump, fin, tOnce, p419Compose, p419Resolve, p419Open, tTim, count));
        }
        *countOut = count;
        return PUSHCORE_OK;
    }

    int buildEgress() {
        opened.clear(); clearRings();
        egressMode = gd.shareableOutputs ? PUSHCORE_EGRESS_DIRECT : PUSHCORE_EGRESS_COPY;
        if (xessSrOn) description += std::format("; upscaler {} (Intel XeSS SR)", graph->fsrSrProviderVersion());
        if (xefg) {   // XeFG route: XefgStage's captured outputs are the egress (shared textures, one copy each)
            cutGuardOn = xguard != nullptr;
            description += std::format("; {} on a headless swap chain, cut guard {}", xefg->description(), xguard ? "on (hold on cuts)" : "off");
            veyra::log::info("pushcore", std::format("egress: XeFG's {} captured output textures; {}", xefg->slotCount(), description));
            return PUSHCORE_OK;
        }
        if (egressMode == PUSHCORE_EGRESS_DIRECT) {
            // Open the whole pool now so the hot path never creates handles.
            std::vector<ID3D12Resource*> pool{graph->videoFrameResource(0), graph->videoFrameResource(1)};
            for (uint32_t i = 0; i < veyra::pipeline::kGeneratedPoolSlots; ++i) pool.push_back(graph->generatedFrameResource(i));
            for (auto* r : pool)
                if (r && r->GetDesc().Width == graph->workWidth() && r->GetDesc().Height == graph->workHeight() && !openDirect(r))
                    return PUSHCORE_ERROR;
            veyra::log::info("pushcore", std::format("egress direct: {} graph output textures opened in D3D11", opened.size()));
            return PUSHCORE_OK;
        }
        const uint32_t count = 2 * graphMultiplier + 2;
        if (!makeRing(outSlots, count, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return PUSHCORE_ERROR;   // D3D11 refuses to open it otherwise
        veyra::log::info("pushcore", std::format("egress copy ring: {} shared textures", count));
        return PUSHCORE_OK;
    }
    // what a reload would drop: the outputs not handed out yet (PushCoreStats.pendingFrames)
    uint64_t pendingOut() const {
        uint64_t pending = 0;
        for (const auto& b : batches) pending += b.out.batch.count - b.next;
        if (xefg) pending += xefg->pending();   // G10: what XeFG still owes (presented by its own thread)
        return pending + queuedFrames() + (gmHeld.on ? 1u : 0u);   // + the source frames pushcore still holds for re-timing (+ P418's held test frame)
    }
