// xefg_route.cpp: the XeFG route's pass (xefg_route.h): its cut guard, its copy and hold lists, a source frame in, the outputs out
#include "engine/src/stages/xefg_route.h"
#include "engine/src/stages/cut_guard.h"
#include "veyra/Log.h"
#include <algorithm>
#include <format>
#include <vector>

namespace pushmpc::core {

bool XefgRoute::start(uint32_t multiplier, std::string& why) {
    GpuWork& w = *on_.gpu; const GraphView& graph = *on_.graph;
    pushmpc::xess::XefgConfig xc;
    xc.device = w.ctx.device(); xc.queue = w.ring.queue(); xc.d3d11 = w.d11_1.Get();
    xc.width = graph.width(); xc.height = graph.height(); xc.format = graph.format(); xc.hdr10 = graph.hdr10();
    xc.multiplier = multiplier;
    xefg = std::make_unique<pushmpc::xess::XefgStage>();
    if (!xefg->init(xc, why)) { xefg.reset(); return false; }
    if (!initGuard()) veyra::log::warn("pushcore", "XeFG: the cut guard did not start (no hold on cuts; XeFG's own scene-change detection stays)");
    return true;
}

// G10: pushcore's own cut guard for the XeFG route (the graph's guard does not run in present-sink mode): every real
// frame handed to XeFG is copied (xreal ring) and tested against the one before; a cut pair's generated frames are then
// replaced on the GPU by the pair's real frames (predicated copies), as the guard does for every other method.
bool XefgRoute::initGuard() {
    GpuWork& w = *on_.gpu; const OpenConfig& config = *on_.config; const GraphView& graph = *on_.graph;
    xguard.reset();
    for (auto& r : xreal) r.Reset();
    for (auto& s : xrealSeq) s = 0;
    xguardSeq[0] = xguardSeq[1] = 0;
    const bool wanted = !config.haveSettings || config.settings.cutGuard != 0, areas = on_.areas && on_.areas->asked();
    if (!wanted && !areas) return true;   // switched off: no guard, nothing to warn about
    auto g = wanted ? MakeGuard(w, config, graph.width(), graph.height(), graph.format(), "xefg") : nullptr;
    if (!g && !areas) return false;
    for (auto& a : xalloc) if (!a && FAILED(w.ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) return false;
    if (!xlist) {
        if (FAILED(w.ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, xalloc[0].Get(), nullptr, IID_PPV_ARGS(&xlist)))) return false;
        xlist->Close();
    }
    for (auto& r : xreal) {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = graph.width(); td.Height = graph.height();
        td.DepthOrArraySize = 1; td.MipLevels = 1; td.Format = graph.format(); td.SampleDesc.Count = 1;
        if (areas) td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;   // D3D11 opens shared textures only with it
        if (FAILED(w.ctx.device()->CreateCommittedResource(&hp, areas ? D3D12_HEAP_FLAG_SHARED : D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)))) {
            for (auto& made : xreal) made.Reset();
            return false;
        }
    }
    xguard = std::move(g);
    return !wanted || xguard;
}
// nullptr: the allocator's last list may still run (allocatorFree) or the reset failed; the caller fails the call
ID3D12GraphicsCommandList* XefgRoute::begin() {
    const uint32_t a = xnext++ % kXLists;
    if (!on_.gpu->allocatorFree(xallocValue[a], "XeFG route list")) return nullptr;
    if (FAILED(xalloc[a]->Reset()) || FAILED(xlist->Reset(xalloc[a].Get(), nullptr))) return nullptr;
    return xlist.Get();
}
void XefgRoute::end() {
    GpuWork& w = *on_.gpu;
    xlist->Close();
    ID3D12CommandList* lists[] = {xlist.Get()};
    w.ring.queue()->ExecuteCommandLists(1, lists);
    w.ring.queue()->Signal(w.fence12.Get(), ++w.value12);
    xallocValue[(xnext - 1) % kXLists] = w.value12;
}

// G10: one source frame on the XeFG route: the graph's real frame (and its motion) to XeFG; the graph lease goes as soon
// as the copies are queued (same queue, in order)
int XefgRoute::submit(Batch& b, bool reset) {
    using namespace veyra::pipeline;
    GpuWork& w = *on_.gpu; const GraphView& graph = *on_.graph; const auto xBarrier = &GpuWork::barrier;
    if (b.out.batch.count < 1) return w.fail("XeFG route: the graph made no real frame");
    constexpr int kResolveYields = 2000;   // Sleep(0) yields while the graph resolves the real frame; G10's value, never measured
    for (int spin = 0; !graph.resolve(b.out, 0) && spin < kResolveYields; ++spin) Sleep(0);
    auto& f = b.out.batch.frames[0];
    if (!f.lease || !f.lease->texture) return w.fail("XeFG route: no real frame texture");
    ID3D12Resource* real = f.lease->texture.Get();
    const uint32_t parity = f.lease->slot;
    const uint64_t seq = ++xseq;
    // the motion PushFPS's XeSS presenter gives XeFG, with its reset rule (no valid motion, or not from the frame before)
    const bool motionOk = graph.motionFrom(parity, xlastGraphSource);
    xlastGraphSource = f.identity.sourceFrameId ? f.identity.sourceFrameId : xlastGraphSource;
    const bool xreset = reset || !motionOk || xlastPts == INT64_MIN;
    if (xreal[0]) {
        auto* l = begin();
        if (!l) return w.fail("XeFG route: the copy list could not be reset");
        ID3D12Resource* copy = xreal[seq % kXReal].Get();
        xBarrier(l, real, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        xBarrier(l, copy, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyResource(copy, real);
        xBarrier(l, real, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        xBarrier(l, copy, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (xguard) xguard->captureAndTest(l, copy, unsigned(seq & 1), !xreset);
        xBarrier(l, copy, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        end();
        if (xguard) xguard->submitted(w.fence12.Get(), w.value12);
        xrealSeq[seq % kXReal] = seq; xguardSeq[seq & 1] = seq;
    }
    const float frameMs = xlastPts != INT64_MIN && b.realPts > xlastPts ? float(double(b.realPts - xlastPts) / 10000.0) : 0.0f;
    std::string why;
    if (!xefg->submit(real, graph.motion(parity), xreset, xreset ? 0.0f : frameMs, b.realPts, seq, why)) return w.fail("XeFG: " + why);
    xlastPts = b.realPts;
    xsource[seq % kXSource] = {b.sourceIndex, b.finish};
    f.lease.reset();   // the copies into XeFG's back buffer and the guard's ring are queued before any later graph work
    return PUSHCORE_OK;
}

// G10: the XeFG route's outputs: what XeFG presented (captured by the shim), with the guard's hold on cut pairs, made
// ready for D3D11 on fence12 (one Wait + Signal on the graph queue per poll)
int XefgRoute::poll(PushCoreFrame* frames, uint32_t capacity, uint32_t& count) {
    GpuWork& w = *on_.gpu; Calls& core = *on_.calls; const auto xBarrier = &GpuWork::barrier;
    std::vector<pushmpc::xess::XefgStage::Output> outs;
    pushmpc::xess::XefgStage::Output o;
    const uint32_t room = std::min(capacity - count, core.xefgRoom());   // a taken output cannot go back
    while (outs.size() < room && xefg->take(o)) {
        if (o.dropped) { core.xefgDropped(); continue; }
        outs.push_back(o);
    }
    if (outs.empty()) return PUSHCORE_OK;
    uint64_t waitV = 0; ID3D12Fence* waitF = nullptr;
    for (const auto& x : outs) if (x.fenceValue > waitV) { waitV = x.fenceValue; waitF = x.fence; }
    if (waitF) w.ring.queue()->Wait(waitF, waitV);
    bool any = false;
    ID3D12GraphicsCommandList* l = nullptr;
    std::vector<AreaFill> fills;   // after the holds: the areas left alone
    for (const auto& x : outs) {
        if (!x.generated || !xreal[0]) continue;
        const uint64_t k = x.sourceIndex;   // the pair (k-1, k)
        ID3D12Resource* a = xreal[(k - 1) % kXReal].Get();
        ID3D12Resource* bb = xreal[k % kXReal].Get();
        const bool before = k >= 2 && xrealSeq[(k - 1) % kXReal] == k - 1;
        fills.push_back({ x.texture, before ? a : nullptr });
        if (!xguard) continue;
        if (!before || xrealSeq[k % kXReal] != k || xguardSeq[k & 1] != k) { ++xholdsSkipped; continue; }
        if (!l && !(l = begin())) return w.fail("XeFG route: the hold list could not be reset");
        xBarrier(l, x.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        xBarrier(l, a, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        xBarrier(l, bb, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        xguard->holdOnCut(l, x.resource, a, unsigned(k & 1), bb, 2 * x.subframe > x.groupSize);
        xBarrier(l, x.resource, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        xBarrier(l, a, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        xBarrier(l, bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        ++xholds; any = true;
    }
    if (any) end();
    else if (w.hrFail(w.ring.queue()->Signal(w.fence12.Get(), ++w.value12), "D3D12 Signal(XeFG outputs)")) return PUSHCORE_ERROR;
    if (on_.areas && on_.areas->fill(w, fills) != PUSHCORE_OK) return PUSHCORE_ERROR;
    for (const auto& x : outs) {
        const PushCoreFrame f{.texture = x.texture, .readyFence = w.fence12in11.Get(), .readyValue = w.value12, .pts100ns = x.pts100ns,
            .sourceIndex = xsource[x.sourceIndex % kXSource].sourceIndex, .kind = uint32_t(x.generated ? PUSHCORE_FRAME_GENERATED : PUSHCORE_FRAME_REAL),
            .subframe = x.subframe};
        if (core.xefgHandOut(frames, count, f, x.slot, xsource[x.sourceIndex % kXSource].finish, x.resource) != PUSHCORE_OK)
            return w.fail("XeFG route: an output was not handed out");   // kHandoutFull cannot happen here (room above)
    }
    return core.xefgFlush(frames);   // the finishing passes on the graph queue after the holds (readyValue = their signal)
}

uint64_t XefgRoute::stop() {
    const auto c = xefg->counters();
    veyra::log::info("pushcore", std::format("XeFG: {} presents, {} captured ({} real, {} generated, {} dropped), {} status errors, holds {} (skipped {}), "
        "XeLL sleep {:.1f} ms and Present {:.1f} ms per frame", c.presents, c.captures, c.real, c.generated, c.dropped, c.statusErrors, xholds, xholdsSkipped,
        c.presents ? c.sleepMsTotal / c.presents : 0.0, c.presents ? c.presentMsTotal / c.presents : 0.0));
    xefg->shutdown(); xefg.reset();
    uint64_t cuts = 0;
    if (xguard) { cuts = xguard->cuts(); xguard.reset(); }
    for (auto& r : xreal) r.Reset();
    xlastPts = INT64_MIN; xlastGraphSource = 0;
    return cuts;
}

std::string XefgRoute::describe() const {
    return std::format("{} on a headless swap chain, cut guard {}", xefg->description(), xguard ? "on (hold on cuts)" : "off");
}

}  // namespace pushmpc::core
