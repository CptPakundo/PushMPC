// egress.cpp: the egress's pass (egress.h): the one handout, the copy and curve rings and the list that fills them, the release
#include "engine/src/stages/egress.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <utility>

namespace pushmpc::core {

int Egress::curveMode(const pushmpc::hdrcurve::Constants* k) const {
    const auto& graph = on_.graph->graph;
    return curveFailed || !graph ? -1 : pushmpc::hdrcurve::Mode(k, on_.shape->hdrOut, graph->outputFormat());
}

// The ring the next graph frame (mode = curveMode, as handOut's) goes into is held by the host: the curve ring for a curved
// frame, else the copy ring in COPY mode (a ring not made yet is not full). Nothing changes until frames return
bool Egress::ringFull(const pushmpc::hdrcurve::Constants* k) const {
    const int mode = curveMode(k);
    const auto& r = mode >= 0 ? curveSlots : outSlots;
    return (mode >= 0 || egressMode == PUSHCORE_EGRESS_COPY) && !r.empty() && r[(mode >= 0 ? curveNext : outNext) % r.size()].held;
}

uint32_t Egress::room() const {
    if (curveSlots.empty()) return curveRingSize();
    uint32_t n = 0;
    while (n < curveSlots.size() && !curveSlots[(curveNext + n) % curveSlots.size()].held) ++n;
    return n;
}

int Egress::handOut(PushCoreFrame* frames, uint32_t& count, PushCoreFrame o, Lease l, std::shared_ptr<veyra::pipeline::FrameLease>* graphLease,
                    const pushmpc::hdrcurve::Constants* curve, ID3D12Resource* src) {
    GpuWork& w = *on_.gpu;
    const auto& graph = on_.graph->graph;
    if (graphLease) src = (*graphLease)->texture.Get();
    int mode = src ? curveMode(curve) : -1;
    if (mode >= 0 && !curveReady(curveRingSize())) mode = -1;   // not made: logged once, frames go out without the curve
    if (mode >= 0 || (graphLease && egressMode == PUSHCORE_EGRESS_COPY)) {
        auto& r = mode >= 0 ? curveSlots : outSlots;
        auto& next = mode >= 0 ? curveNext : outNext;
        auto& slot = r[next % r.size()];
        if (slot.held) return EgressState::kHandoutFull;
        (mode >= 0 ? l.curveSlot : l.outSlot) = int(next++ % r.size());
        slot.held = true;
        o.texture = slot.tex.Get();
        o.readyFence = w.fence12in11.Get();   // the flush's signal (a DIRECT hold compose is waited there: composeAfter11)
        copyJobs.push_back({src, &slot, mode, mode >= 0 ? *curve : pushmpc::hdrcurve::Constants{}, o.sourceIndex});
        copyWaiting.push_back(count);
        if (graphLease) pendingCopyLeases.push_back(std::move(*graphLease));   // may go once the copy is queued (same queue, in order)
    } else if (graphLease) {
        ID3D12Resource* src = (*graphLease)->texture.Get();
        auto it = w.opened.find(src);
        if (it == w.opened.end()) {
            const auto to = Clock::now(); const bool od = w.openDirect(src);
            openMs += std::chrono::duration<double, std::milli>(Clock::now() - to).count();
            if (!od) return PUSHCORE_ERROR;   // e.g. an exclusion texture
            it = w.opened.find(src);
        }
        o.texture = it->second.Get();
        l.graphLease = std::move(*graphLease);
    }
    o.width = graph->workWidth(); o.height = graph->workHeight();
    l.kind = o.kind;
    o.lease = nextLease++;
    leases.emplace(o.lease, std::move(l));
    frames[count++] = o;
    PushCoreStats& st = *on_.stats;
    ++st.outputs;
    if (o.kind == PUSHCORE_FRAME_REAL) ++st.real; else ++st.generated;
    return PUSHCORE_OK;
}

int Egress::presented(uint64_t token, ID3D11DeviceContext* c) {
    GpuWork& w = *on_.gpu;
    auto it = leases.find(token);
    if (it == leases.end()) return w.fail("unknown lease");
    if (c) {
        if (c != w.lastPresentCtx) {
            w.lastPresentCtx4.Reset();
            if (FAILED(c->QueryInterface(IID_PPV_ARGS(&w.lastPresentCtx4)))) return w.fail("context lacks ID3D11DeviceContext4");
            w.lastPresentCtx = c;
        }
        if (w.hrFail(w.lastPresentCtx4->Signal(w.fence11.Get(), ++w.value11), "D3D11 Signal(presented)")) return PUSHCORE_ERROR;
    }
    // HDRC-9: ONE release: the producer's slot (XeFG capture / VPL frame: reusable once the caller's draw, signalled above,
    // is done) AND the ring slot the frame went out in (curve or copy ring)
    auto& l = it->second;
    on_.calls->egressReleased(l, c != nullptr);
    if (l.curveSlot >= 0 || l.outSlot >= 0) {
        // A lease never outlives its ring: no egress rebuild while a lease is out (reload returns BUSY with leases out, close clears them)
        OutSlot& s = l.curveSlot >= 0 ? curveSlots[size_t(l.curveSlot)] : outSlots[size_t(l.outSlot)];
        s.releaseValue = w.value11;
        s.held = false;
    } else if (egressMode == PUSHCORE_EGRESS_DIRECT && l.graphLease) {
        // The real frame comes last in its batch, so its value also covers the batch's generated reads.
        if (l.kind == PUSHCORE_FRAME_REAL && w.value11) on_.graph->graph->presentationSubmitted(l.parity, w.fence11in12.Get(), w.value11);
    }
    leases.erase(it);
    return PUSHCORE_OK;
}

void Egress::presentAll() {
    std::vector<uint64_t> left;
    for (auto& kv : leases) left.push_back(kv.first);
    for (auto l : left) presented(l, nullptr);
}

void Egress::reset() {
    on_.gpu->opened.clear();
    outSlots.clear();
    outNext = 0;
    curveSlots.clear();
    curveNext = 0;
    curvePass = {};
    curveFailed = false;
    curveTimer.reset();
}

int Egress::build(bool shareable, bool xefg) {
    reset();
    egressMode = shareable ? PUSHCORE_EGRESS_DIRECT : PUSHCORE_EGRESS_COPY;
    if (xefg) return PUSHCORE_OK;   // XeFG route: XefgStage's captured outputs are the egress (shared textures, one copy each)
    const auto& graph = on_.graph->graph;
    if (egressMode == PUSHCORE_EGRESS_DIRECT) {
        // Open the whole pool now so the hot path never creates handles.
        std::vector<ID3D12Resource*> pool{graph->videoFrameResource(0), graph->videoFrameResource(1)};
        for (uint32_t i = 0; i < veyra::pipeline::kGeneratedPoolSlots; ++i) pool.push_back(graph->generatedFrameResource(i));
        for (auto* r : pool)
            if (r && r->GetDesc().Width == graph->workWidth() && r->GetDesc().Height == graph->workHeight() && !on_.gpu->openDirect(r))
                return PUSHCORE_ERROR;
        veyra::log::info("pushcore", std::format("egress direct: {} graph output textures opened in D3D11", on_.gpu->opened.size()));
        return PUSHCORE_OK;
    }
    const uint32_t count = 2 * on_.shape->graphMultiplier + 2;
    if (!makeRing(outSlots, count, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return PUSHCORE_ERROR;   // D3D11 refuses to open it otherwise
    veyra::log::info("pushcore", std::format("egress copy ring: {} shared textures", count));
    return PUSHCORE_OK;
}

void Egress::collectTimes() {
    if (!curveTimer.ready()) return;
    curveTimer.collect(on_.gpu->fence12->GetCompletedValue(), [&](const TickSpan& s) { on_.stage->push(pushmpc::stagecost::Curve, s.ms() / s.tag); on_.spans->add(pushmpc::stagecost::Curve, s); });
}

// The curve ring + pass, made on first use. false = not made (logged once): the caller hands the frame out without the curve
bool Egress::curveReady(uint32_t count) {
    if (!curveSlots.empty()) return true;
    if (curveFailed) return false;
    GpuWork& w = *on_.gpu;
    const char* t = std::getenv("PUSHMPC_TEST_CURVE_FAIL");   // TEST ONLY: =1 forces this failure
    if (!(t && *t == '1') && makeRing(curveSlots, count, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS |
            D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) && curvePass.make(w.ctx.device(), count * kCopyLists)) {
        if (!curveTimer.ready() && !curveTimer.init(w.ctx.device(), w.ring.queue(), kCopyLists)) veyra::log::warn("pushcore", "HDR curve: no GPU timestamps (its cost is not measured)");
        return true;
    }
    curveSlots.clear();
    curvePass = {};
    curveFailed = true;
    on_.calls->egressCurveOff();   // the output info now says not rewritten + the source's values (hosts re-read it)
    veyra::log::error("pushcore", "HDR curve: ring or pass not made: the curve is off until the next egress build");
    return false;
}

// One shared D3D12 ring the host opens in D3D11 (the copy egress and the HDR curve), plus the list that fills it
bool Egress::makeRing(std::vector<OutSlot>& r, uint32_t count, D3D12_RESOURCE_FLAGS flags) {
    GpuWork& w = *on_.gpu;
    const auto& graph = on_.graph->graph;
    r.resize(count);
    for (auto& slot : r) {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = graph->workWidth(); td.Height = graph->workHeight(); td.DepthOrArraySize = 1; td.MipLevels = 1;
        td.Format = graph->outputFormat(); td.SampleDesc.Count = 1; td.Flags = flags;
        if (w.hrFail(w.ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &td, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                             IID_PPV_ARGS(&slot.res)), "egress ring texture")) return false;
        HANDLE h = nullptr;
        if (w.hrFail(w.ctx.device()->CreateSharedHandle(slot.res.Get(), nullptr, GENERIC_ALL, nullptr, &h), "egress ring handle")) return false;
        const HRESULT hr = w.d11_1->OpenSharedResource1(h, IID_PPV_ARGS(&slot.tex));
        CloseHandle(h);
        if (w.hrFail(hr, "D3D11 OpenSharedResource1(egress ring)")) return false;
    }
    if (!copyList) {
        for (auto& a : copyAlloc)
            if (w.hrFail(w.ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)), "copy allocator")) return false;
        if (w.hrFail(w.ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, copyAlloc[0].Get(), nullptr, IID_PPV_ARGS(&copyList)), "copy list"))
            return false;
        copyList->Close();
    }
    return true;
}

int Egress::flushCopies(PushCoreFrame* frames) {
    GpuWork& w = *on_.gpu;
    const auto& graph = on_.graph->graph;
    if (copyJobs.empty()) return PUSHCORE_OK;
    const uint32_t a = copyNext++ % kCopyLists;
    if (!w.allocatorFree(copyAllocValue[a], "copy egress list")) return w.fail("copy egress: the copy list's last copies did not finish");
    if (w.hrFail(copyAlloc[a]->Reset(), "copy allocator reset")) return PUSHCORE_ERROR;
    if (w.hrFail(copyList->Reset(copyAlloc[a].Get(), nullptr), "copy list reset")) return PUSHCORE_ERROR;
    collectTimes();   // list a's last use among them
    const bool timed = curveTimer.ready() && std::all_of(copyJobs.begin(), copyJobs.end(), [](const CopyJob& j) { return j.mode >= 0; });
    if (timed) curveTimer.begin(copyList.Get(), a, copyJobs.front().frame);
    for (const auto& j : copyJobs) {
        auto* dst = j.dst->res.Get();
        const bool pass = j.mode >= 0;
        D3D12_RESOURCE_BARRIER b[2]{};
        b[0].Type = b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[0].Transition = {j.src, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, pass ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_SOURCE};
        b[1].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, pass ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COPY_DEST};
        copyList->ResourceBarrier(2, b);
        if (pass) curvePass.record(w.ctx.device(), copyList.Get(), a * uint32_t(curveSlots.size()) + uint32_t(j.dst - curveSlots.data()), j.src, dst,
                                   graph->outputFormat(), graph->workWidth(), graph->workHeight(), j.mode, j.k);   // pair (list, slot): free once list a is
        else copyList->CopyResource(dst, j.src);
        std::swap(b[0].Transition.StateBefore, b[0].Transition.StateAfter);
        std::swap(b[1].Transition.StateBefore, b[1].Transition.StateAfter);
        copyList->ResourceBarrier(2, b);
    }
    if (timed) curveTimer.end(copyList.Get(), a, uint32_t(copyJobs.size()));
    if (w.hrFail(copyList->Close(), "copy list close")) return PUSHCORE_ERROR;
    // The D3D11 side must be done with every destination before the copy overwrites it.
    uint64_t release = 0;
    for (const auto& j : copyJobs) release = std::max(release, j.dst->releaseValue);
    release = std::max(release, *on_.composeAfter11);   // round 6b: outputs composed on the D3D11 context (a deferred hold compose)
    if (release) w.ring.queue()->Wait(w.fence11in12.Get(), release);
    ID3D12CommandList* lists[] = {copyList.Get()};
    w.ring.queue()->ExecuteCommandLists(1, lists);
    if (w.hrFail(w.ring.queue()->Signal(w.fence12.Get(), ++w.value12), "D3D12 Signal(copy)")) return PUSHCORE_ERROR;
    copyAllocValue[a] = w.value12;
    if (timed) curveTimer.submitted(a, w.value12);
    for (auto k : copyWaiting) frames[k].readyValue = w.value12;
    copyJobs.clear();
    copyWaiting.clear();
    pendingCopyLeases.clear();
    return PUSHCORE_OK;
}

}  // namespace pushmpc::core
