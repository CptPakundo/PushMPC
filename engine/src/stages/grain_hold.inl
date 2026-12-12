// grain_hold.inl: the core's side of the grain stage (engine/src/stages/grain.h): which source frame waits for the merge and how it goes on,
// into the graph, into the queue of held frames, or away. Included INSIDE struct PushCore: it hands frames on; its state is GrainHoldState.
    void gmHeldDrop(const char* why) {
        if (!gmHeld.on) return;
        veyra::log::info("pushcore", std::format("grain merge: held frame (pts {}) dropped: {}", gmHeld.pts, why));
        gmHeld = GmHeld{}; gmQPending = {}; gmSkipPts = INT64_MIN; ++gmHeldDropped;
    }
    size_t gmQHeldN() const { return gmHeld.on && gmHeld.q ? 1u : 0u; }   // P686g: the q held frame (its test result is unread, its slot is live)
    // P686g (route Q): the q held frame goes into the queue (pendingIn) behind the frames before it; merged or as it is
    int gmQOut(bool merged, uint64_t copyValue) {
        if (gmHeld.debandPending && gmDebandHeld()) { if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held deband)")) return PUSHCORE_ERROR; copyValue = value11; }
        const GmHeld h = gmHeld; Pending p = gmQPending; gmHeld = GmHeld{}; gmQPending = {};
        ++(merged ? gmHeldMerged : gmHeldPlain);
        if (!merged && grainMergeKnob())
            veyra::log::info("pushcore", std::format("grain merge: unmerged hold frame pts {} seq {} (its own discontinuity flag {}); unmerged {} so far (queue)", h.pts, h.seq, (h.flags & PUSHCORE_SUBMIT_DISCONTINUITY) ? 1 : 0, gmHeldPlain));
        p.copyValue = copyValue;
        pendingIn.push_back(p);
        return PUSHCORE_OK;
    }
    // P423: drain (seamless swap), reload, close: the held frame goes on unmerged when the graph slot is free, else it is dropped
    bool gmHeldHandOn(const char* why, bool dropIfBusy) {
        if (!gmHeld.on) return true;
        if (gmHeld.q) {   // P686g: into the queue, the drain pump takes it (no graph slot needed)
            veyra::log::info("pushcore", std::format("grain merge: {}: the held frame (pts {}) goes into the queue unmerged; merged {} unmerged {} so far", why, gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            return gmQOut(false, gmHeld.copyValue) == PUSHCORE_OK;
        }
        if (graph && graph->nextFrameSlotAvailable()) {
            veyra::log::info("pushcore", std::format("grain merge: {}: the held frame (pts {}) goes on unmerged; merged {} unmerged {} so far", why, gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            return gmHeldOut(false, gmHeld.copyValue, Clock::now()) == PUSHCORE_OK;
        }
        if (dropIfBusy) gmHeldDrop(std::format("{} (graph slot busy)", why).c_str());
        return false;
    }
    // P567 (N12): NV12 with the deband on and the hold: the held frame's slot holds the merged centre (or the raw frame) and the deband
    // has not run on it yet; it runs once now, on the slot, with the frame's pts, and the slot takes its output (merge first, then the deband).
    bool gmDebandHeld() {
        if (!gmHeld.on || !gmHeld.debandPending) return false;
        gmHeld.debandPending = false;
        if (!deband.ready()) return false;
        D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
        if (!deband.run(*this, *this, inSlots[gmHeld.slot].tex.Get(), 0, hd.Width, hd.Height, gmHeld.seq, gmHeld.pts)) return false;
        imm->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, deband.out(), 0, nullptr);
        ++gmDebandHeldRuns; return true;
    }
    D3D11_BOX gmShownToSlot() {   // the merged centre into the held frame's slot, then its deband when one is pending (N12); the box copied
        D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
        const D3D11_BOX box{0, 0, 0, std::min(hd.Width, grain.gmm.w) & ~1u, std::min(hd.Height, grain.gmm.h) & ~1u, 1};
        imm->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, grain.gmm.shown.Get(), 0, &box);
        gmDebandHeld();
        return box;
    }
    // a route switch: the held frame is merged now, with the frame that waits (its resubmit skips the merge) as its neighbour; false: the fence failed
    bool gmMergeHeldNow(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool& merged, uint64_t& cv) {
        const int64_t centre = grain.gmm.prevPts;
        grain.grainMergeRun(src, srcSub, sd, pts, submitFlags, true);
        gmSkipPts = pts;
        if (!grain.gmm.merged || centre != gmHeld.pts) return true;
        gmShownToSlot();
        if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held merge)")) return false;
        cv = value11; merged = true;
        return true;
    }
    int gmHeldOut(bool merged, uint64_t copyValue, Clock::time_point t0) {
        if (gmHeld.q) return gmQOut(merged, copyValue);   // P686g: a queue-entered held frame never goes straight to the graph
        if (gmHeld.debandPending && gmDebandHeld()) { if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held deband)")) return PUSHCORE_ERROR; copyValue = value11; }   // P567 (N12): flush paths
        const GmHeld h = gmHeld; gmHeld = GmHeld{};
        ++(merged ? gmHeldMerged : gmHeldPlain);
        if (!merged && grainMergeKnob())   // P675g TEST ONLY: which held frames went out unmerged
            veyra::log::info("pushcore", std::format("grain merge: unmerged hold frame pts {} seq {} (its own discontinuity flag {}); unmerged {} so far", h.pts, h.seq, (h.flags & PUSHCORE_SUBMIT_DISCONTINUITY) ? 1 : 0, gmHeldPlain));
        const int rc = processFrame(h.slot, copyValue, h.pts, h.flags, h.haveTiming ? &h.timing : nullptr, multiplier, 1, multiplier, h.seq, t0);
        if (rc == PUSHCORE_OK && heldDetecting(routeReads())) detectorRead(h.seq);   // P664g (route E): the held-frame results up to the frame that left
        return rc;
    }
