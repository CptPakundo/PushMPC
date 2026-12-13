// xefg_route.inl: the XeFG route behind the graph (fgBackend XEFG): its cut guard, its copy and hold lists, a source frame in, the
// outputs out. Included INSIDE struct PushCore: it hands frames on; its state is XefgState (xefg_state.h).
    // G10: pushcore's own cut guard for the XeFG route (the graph's guard does not run in present-sink mode): every real
    // frame handed to XeFG is copied (xreal ring) and tested against the one before; a cut pair's generated frames are then
    // replaced on the GPU by the pair's real frames (predicated copies), as the guard does for every other method.
    bool initXefgGuard() {
        xguard.reset();
        for (auto& r : xreal) r.Reset();
        for (auto& s : xrealSeq) s = 0;
        xguardSeq[0] = xguardSeq[1] = 0;
        if (haveSettings && settings.cutGuard == 0) return true;   // switched off: no guard, nothing to warn about
        auto g = MakeGuard(*this, *this, graph->workWidth(), graph->workHeight(), graph->outputFormat(), "xefg");
        if (!g) return false;
        for (auto& r : xreal) {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = graph->workWidth(); td.Height = graph->workHeight();
            td.DepthOrArraySize = 1; td.MipLevels = 1; td.Format = graph->outputFormat(); td.SampleDesc.Count = 1;
            if (FAILED(ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)))) return false;
        }
        for (auto& a : xalloc) if (!a && FAILED(ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) return false;
        if (!xlist) {
            if (FAILED(ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, xalloc[0].Get(), nullptr, IID_PPV_ARGS(&xlist)))) return false;
            xlist->Close();
        }
        xguard = std::move(g);
        return true;
    }
    // nullptr: the allocator's last list may still run (allocatorFree) or the reset failed; the caller fails the call
    ID3D12GraphicsCommandList* xBegin() {
        const uint32_t a = xnext++ % kXLists;
        if (!allocatorFree(xallocValue[a], "XeFG route list")) return nullptr;
        if (FAILED(xalloc[a]->Reset()) || FAILED(xlist->Reset(xalloc[a].Get(), nullptr))) return nullptr;
        return xlist.Get();
    }
    void xEnd() {
        xlist->Close();
        ID3D12CommandList* lists[] = {xlist.Get()};
        ring.queue()->ExecuteCommandLists(1, lists);
        ring.queue()->Signal(fence12.Get(), ++value12);
        xallocValue[(xnext - 1) % kXLists] = value12;
    }
    static void xBarrier(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER br{}; br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; br.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
        l->ResourceBarrier(1, &br);
    }

    // G10: one source frame on the XeFG route: the graph's real frame (and its motion) to XeFG; the graph lease goes as soon
    // as the copies are queued (same queue, in order)
    int submitXefg(Batch& b, bool reset) {
        using namespace veyra::pipeline;
        if (b.out.batch.count < 1) return fail("XeFG route: the graph made no real frame");
        constexpr int kResolveYields = 2000;   // Sleep(0) yields while the graph resolves the real frame; G10's value, never measured
        for (int spin = 0; !graph->resolveFrame(b.out, 0) && spin < kResolveYields; ++spin) Sleep(0);
        auto& f = b.out.batch.frames[0];
        if (!f.lease || !f.lease->texture) return fail("XeFG route: no real frame texture");
        ID3D12Resource* real = f.lease->texture.Get();
        const uint32_t parity = f.lease->slot;
        const uint64_t seq = ++xseq;
        // the motion PushFPS's XeSS presenter gives XeFG, with its reset rule (no valid motion, or not from the frame before)
        const bool motionOk = graph->presentMotionValid(parity) && graph->motionPreviousSource(parity) == xlastGraphSource;
        xlastGraphSource = f.identity.sourceFrameId ? f.identity.sourceFrameId : xlastGraphSource;
        const bool xreset = reset || !motionOk || xlastPts == INT64_MIN;
        if (xguard) {
            auto* l = xBegin();
            if (!l) return fail("XeFG route: the copy list could not be reset");
            ID3D12Resource* copy = xreal[seq % kXReal].Get();
            xBarrier(l, real, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xBarrier(l, copy, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyResource(copy, real);
            xBarrier(l, real, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            xBarrier(l, copy, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xguard->captureAndTest(l, copy, unsigned(seq & 1), !xreset);
            xBarrier(l, copy, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            xEnd();
            xguard->submitted(fence12.Get(), value12);
            xrealSeq[seq % kXReal] = seq; xguardSeq[seq & 1] = seq;
        }
        const float frameMs = xlastPts != INT64_MIN && b.realPts > xlastPts ? float(double(b.realPts - xlastPts) / 10000.0) : 0.0f;
        std::string why;
        if (!xefg->submit(real, graph->presentMotion(parity), xreset, xreset ? 0.0f : frameMs, b.realPts, seq, why)) return fail("XeFG: " + why);
        xlastPts = b.realPts;
        xsource[seq % kXSource] = {b.sourceIndex, b.curve};
        f.lease.reset();   // the copies into XeFG's back buffer and the guard's ring are queued before any later graph work
        return PUSHCORE_OK;
    }

    // G10: the XeFG route's outputs: what XeFG presented (captured by the shim), with the guard's hold on cut pairs, made
    // ready for D3D11 on fence12 (one Wait + Signal on the graph queue per poll)
    int pollXefg(PushCoreFrame* frames, uint32_t capacity, uint32_t& count) {
        std::vector<pushmpc::xess::XefgStage::Output> outs;
        pushmpc::xess::XefgStage::Output o;
        const uint32_t room = std::min(capacity - count, curveRoom(curveRingSize()));   // a taken output cannot go back
        while (outs.size() < room && xefg->take(o)) {
            if (o.dropped) { ++st.skippedGenerated; continue; }
            outs.push_back(o);
        }
        if (outs.empty()) return PUSHCORE_OK;
        uint64_t waitV = 0; ID3D12Fence* waitF = nullptr;
        for (const auto& x : outs) if (x.fenceValue > waitV) { waitV = x.fenceValue; waitF = x.fence; }
        if (waitF) ring.queue()->Wait(waitF, waitV);
        bool any = false;
        ID3D12GraphicsCommandList* l = nullptr;
        for (const auto& x : outs) {
            if (!x.generated || !xguard) continue;
            const uint64_t k = x.sourceIndex;   // the pair (k-1, k)
            ID3D12Resource* a = xreal[(k - 1) % kXReal].Get();
            ID3D12Resource* bb = xreal[k % kXReal].Get();
            if (k < 2 || xrealSeq[(k - 1) % kXReal] != k - 1 || xrealSeq[k % kXReal] != k || xguardSeq[k & 1] != k) { ++xholdsSkipped; continue; }
            if (!l && !(l = xBegin())) return fail("XeFG route: the hold list could not be reset");
            xBarrier(l, x.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            xBarrier(l, a, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xBarrier(l, bb, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xguard->holdOnCut(l, x.resource, a, unsigned(k & 1), bb, 2 * x.subframe > x.groupSize);
            xBarrier(l, x.resource, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            xBarrier(l, a, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            xBarrier(l, bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            ++xholds; any = true;
        }
        if (any) xEnd();
        else if (hrFail(ring.queue()->Signal(fence12.Get(), ++value12), "D3D12 Signal(XeFG outputs)")) return PUSHCORE_ERROR;
        for (const auto& x : outs) {
            const PushCoreFrame f{.texture = x.texture, .readyFence = fence12in11.Get(), .readyValue = value12, .pts100ns = x.pts100ns,
                .sourceIndex = xsource[x.sourceIndex % kXSource].sourceIndex, .kind = uint32_t(x.generated ? PUSHCORE_FRAME_GENERATED : PUSHCORE_FRAME_REAL),
                .subframe = x.subframe};
            if (handOut(frames, count, f, Lease{.xefgSlot = int(x.slot)}, nullptr, &xsource[x.sourceIndex % kXSource].curve, x.resource) != PUSHCORE_OK)
                return fail("XeFG route: an output was not handed out");   // kHandoutFull cannot happen here (room above)
        }
        return flushCopies(frames);   // the curve pass on the graph queue after the holds (readyValue = the pass's signal)
    }
