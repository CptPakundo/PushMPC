// egress.cpp: the egress's pass (egress.h): the one handout, the copy and finish rings and the list that fills them, the release
#include "engine/src/stages/egress.h"
#include <algorithm>
#include <format>
#include <utility>

namespace pushmpc::core {

int Egress::curveMode(const pushmpc::hdrcurve::Constants* k) const {
    return state[kCurvePass].failed || !on_.graph->on() ? -1 : sdrWanted ? pushmpc::hdrcurve::kSdrToPq : pushmpc::hdrcurve::Mode(k, on_.shape->hdrOut, on_.graph->format());
}

// The ring the next graph frame (as handOut sees it) goes into is held by the host: the finish ring for a frame with a finishing
// pass, else the copy ring in COPY mode (a ring not made yet is not full). Nothing changes until frames return
bool Egress::ringFull(const Finish& f) const {
    bool pass = false; for (int p = 0; p < kPasses; ++p) pass |= goes(p, &f);
    const auto& r = pass ? finishSlots : outSlots;
    return (pass || egressMode == PUSHCORE_EGRESS_COPY) && !r.empty() && r[(pass ? finishNext : outNext) % r.size()].held;
}

uint32_t Egress::room() const {
    if (finishSlots.empty()) return finishRingSize();
    uint32_t n = 0;
    while (n < finishSlots.size() && !finishSlots[(finishNext + n) % finishSlots.size()].held) ++n;
    return n;
}

int Egress::handOut(PushCoreFrame* frames, uint32_t& count, PushCoreFrame o, Lease l, std::shared_ptr<veyra::pipeline::FrameLease>* graphLease,
                    const Finish* finish, ID3D12Resource* src) {
    GpuWork& w = *on_.gpu;
    if (graphLease) src = (*graphLease)->texture.Get();
    const pushmpc::hdrcurve::Constants* curve = finish ? &finish->curve : nullptr;
    bool go[kPasses], pass = false;
    for (int p = 0; p < kPasses; ++p) pass |= go[p] = src && goes(p, finish) && ready(p);   // not made: logged once, frames go out without it
    const int mode = go[kCurvePass] ? curveMode(curve) : -1; const bool grain = go[kGrainPass];
    if (pass || (graphLease && egressMode == PUSHCORE_EGRESS_COPY)) {
        auto& r = pass ? finishSlots : outSlots;
        auto& next = pass ? finishNext : outNext;
        auto& slot = r[next % r.size()];
        if (slot.held) return kHandoutFull;
        (pass ? l.finishSlot : l.outSlot) = int(next++ % r.size());
        slot.held = true;
        o.texture = slot.tex.Get();
        o.readyFence = w.fence12in11.Get();   // the flush's signal (a DIRECT hold compose is waited there: composeAfter11)
        const bool real = o.kind == PUSHCORE_FRAME_REAL; const int64_t film = !grain ? 0 : real ? finish->at : pm::grain::FilmOf(finish->before, finish->at, o.pts100ns);
        copyJobs.push_back({src, &slot, mode, mode >= 0 && curve ? *curve : pushmpc::hdrcurve::Constants{}, o.sourceIndex, real, o.pts100ns, grain ? on_.calls->egressGrain(film) : pm::grain::Back{}, film, go[kVisionPass] ? curve->vision : pm::vision::Wish{}});
        copyWaiting.push_back(count);
        if (graphLease) pendingCopyLeases.push_back(std::move(*graphLease));   // may go once the copy is queued (same queue, in order)
    } else if (graphLease) {
        ID3D11Texture2D* t = nullptr;
        if (!w.direct(src, t)) return PUSHCORE_ERROR;   // e.g. an exclusion texture
        o.texture = t;
        l.graphLease = std::move(*graphLease);
    }
    o.width = on_.graph->width(); o.height = on_.graph->height();
    l.kind = o.kind;
    o.lease = nextLease++;
    leases.emplace(o.lease, std::move(l));
    frames[count++] = o;
    PushCoreStats& st = *on_.stats;
    ++st.outputs;
    if (o.kind == PUSHCORE_FRAME_REAL) ++st.real; else ++st.generated;
    return PUSHCORE_OK;
}

int Egress::presented(uint64_t token, bool drawn) {
    GpuWork& w = *on_.gpu;
    auto it = leases.find(token);
    if (it == leases.end()) return w.fail("unknown lease");
    if (drawn && w.hrFail(w.player.held()->Signal(w.fence11.Get(), ++w.value11), "D3D11 Signal(presented)")) return PUSHCORE_ERROR;
    // HDRC-9: ONE release: the producer's slot (XeFG capture / VPL frame: reusable once the caller's draw, signalled above,
    // is done) AND the ring slot the frame went out in (finish or copy ring)
    auto& l = it->second;
    on_.calls->egressReleased(l, drawn);
    if (l.finishSlot >= 0 || l.outSlot >= 0) {
        // A lease never outlives its ring: no egress rebuild while a lease is out (reload returns BUSY with leases out, close clears them)
        OutSlot& s = l.finishSlot >= 0 ? finishSlots[size_t(l.finishSlot)] : outSlots[size_t(l.outSlot)];
        s.releaseValue = w.value11;
        s.held = false;
    } else if (egressMode == PUSHCORE_EGRESS_DIRECT && l.graphLease) {
        // The real frame comes last in its batch, so its value also covers the batch's generated reads.
        if (l.kind == PUSHCORE_FRAME_REAL && w.value11) on_.graph->presented(l.parity, w.fence11in12.Get(), w.value11);
    }
    leases.erase(it);
    return PUSHCORE_OK;
}

void Egress::presentAll() {
    std::vector<uint64_t> left;
    for (auto& kv : leases) left.push_back(kv.first);
    for (auto l : left) presented(l, false);
}

void Egress::reset() {
    on_.gpu->forget();
    outSlots.clear();
    outNext = 0;
    finishSlots.clear();
    finishNext = 0;
    for (int p = 0; p < kPasses; ++p) { kPass[p].drop(*this); state[p].made = false; state[p].failed = false; state[p].timer.reset(); between[p].Reset(); }
    sdrWanted = false;
    limiter.Restart();
}

int Egress::build(bool shareable, bool xefg, const pushmpc::hdrcurve::Constants& curve) {
    reset();
    if ((sdrWanted = sdrAsked(curve))) { sdrLast = curve.sdr; ready(kCurvePass); }   // (its ring is made before any other pass's, in the curve's format)
    egressMode = shareable ? PUSHCORE_EGRESS_DIRECT : PUSHCORE_EGRESS_COPY;
    if (xefg) return PUSHCORE_OK;   // XeFG route: XefgStage's captured outputs are the egress (shared textures, one copy each)
    const GraphView& graph = *on_.graph;
    if (egressMode == PUSHCORE_EGRESS_DIRECT) {
        // Open the whole pool now so the hot path never creates handles.
        std::vector<ID3D12Resource*> pool;
        graph.pool(pool);
        size_t n = 0; ID3D11Texture2D* t = nullptr;
        for (auto* r : pool)
            if (r && r->GetDesc().Width == graph.width() && r->GetDesc().Height == graph.height() && ++n && !on_.gpu->direct(r, t))
                return PUSHCORE_ERROR;
        veyra::log::info("pushcore", std::format("egress direct: {} graph output textures opened in D3D11", n));
        return PUSHCORE_OK;
    }
    const uint32_t count = 2 * on_.shape->graphMultiplier + 2;
    if (!makeRing(outSlots, count, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, graph.format())) return PUSHCORE_ERROR;   // D3D11 refuses to open it otherwise
    veyra::log::info("pushcore", std::format("egress copy ring: {} shared textures", count));
    return PUSHCORE_OK;
}

void Egress::collectTimes() {
    using namespace pushmpc::stagecost;
    for (int p = 0; p < kPasses; ++p) if (GpuTimer12& t = state[p].timer; t.ready())
        t.collect(on_.gpu->fence12->GetCompletedValue(), [&](const TickSpan& s) { on_.stage->time(kPass[p].stage, s.ms(), s.seen); on_.spans->add(kPass[p].stage, s); });
}

// The ring of the finishing passes, made on the first use of one
bool Egress::finishRing(uint32_t count) {
    if (!finishSlots.empty()) return true;
    GpuWork& w = *on_.gpu;
    if (!makeRing(finishSlots, count, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS |
            D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS, format())) { finishSlots.clear(); return false; }
    for (PassState& s : state)
        if (s.timer.slots() != count * kCopyLists && !s.timer.init(w.ctx.device(), w.ring.queue(), count * kCopyLists)) veyra::log::warn("pushcore", "finishing passes: no GPU timestamps (their cost is not measured)");
    return true;
}

// A finishing pass and the ring they share, made on first use. false = not made (logged once): the caller hands the frame out without it, and the output info says so (hosts re-read it)
bool Egress::ready(int pass) {
    PassState& s = state[pass]; const Pass& p = kPass[pass];
    if (s.made || s.failed) return s.made;
    const uint32_t count = finishRingSize();
    if (finishRing(count) && p.make(*this, count * kCopyLists)) return s.made = true;
    p.drop(*this); s.failed = true;
    if (std::none_of(std::begin(state), std::end(state), [](const PassState& o) { return o.made; })) finishSlots.clear();
    on_.calls->egressPassOff();
    veyra::log::error("pushcore", std::format("{}: ring or pass not made: {} until the next egress build", p.name, p.without));
    return false;
}

// One shared D3D12 ring the host opens in D3D11 (the copy egress and the finishing passes), plus the list that fills it
bool Egress::makeRing(std::vector<OutSlot>& r, uint32_t count, D3D12_RESOURCE_FLAGS flags, DXGI_FORMAT format) {
    GpuWork& w = *on_.gpu;
    const GraphView& graph = *on_.graph;
    r.resize(count);
    for (auto& slot : r) {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = graph.width(); td.Height = graph.height(); td.DepthOrArraySize = 1; td.MipLevels = 1;
        td.Format = format; td.SampleDesc.Count = 1; td.Flags = flags;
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

// PushMPC's SDR to HDR curve on one frame; a real frame moves the limiter first (the sums that are back), then gives its own
// The sums are of the picture without its grain (j.src), the curve draws src
void Egress::recordSdr(const CopyJob& j, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst) {
    GpuWork& w = *on_.gpu;
    const GraphView& g = *on_.graph;
    if (j.k.sdrOn) sdrLast = j.k.sdr;
    const bool limit = sdrLast.average > 0 && sdrLast.gain > 0;
    if (j.real) sdrPass.collect(w.fence12->GetCompletedValue(), [&](const uint32_t* sums, double seconds) { if (limit) limiter.Take(sums, seconds, on_.calls->egressCuts(), sdrLast); });
    if (!limit) limiter.Restart();
    sdrPass.record(w.ctx.device(), copyList.Get(), pair, src, g.format(), dst, g.width(), g.height(), sdrLast, limiter.Gain(sdrLast));
    if (j.real && limit) sdrPass.recordSums(w.ctx.device(), copyList.Get(), j.src, g.format(), g.width(), g.height(), sdrLast, double(j.pts) / 1e7);
}

void Egress::recordCurve(const CopyJob& j, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst) {
    const GraphView& g = *on_.graph;
    if (j.mode == pushmpc::hdrcurve::kSdrToPq) recordSdr(j, pair, src, dst);
    else curvePass.record(on_.gpu->ctx.device(), copyList.Get(), pair, src, dst, g.format(), g.width(), g.height(), j.mode, j.k);
}

void Egress::recordGrain(const CopyJob& j, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst) {
    const GraphView& g = *on_.graph; const DXGI_FORMAT f = g.format();
    const uint32_t most = f == DXGI_FORMAT_R16G16B16A16_FLOAT ? 0 : f == DXGI_FORMAT_R10G10B10A2_UNORM ? 1023 : 255;
    const int64_t film = gTestOptions.flags & PUSHCORE_TEST_GRAIN_EACH ? j.pts : j.film;   // TEST ONLY: another pattern for each shown picture
    grainPass.record(on_.gpu->ctx.device(), copyList.Get(), pair, src, dst, f, g.width(), g.height(), j.grain, film, shown(), most, on_.gpu->fence12->GetCompletedValue());
}

// what leaves is the graph's picture, or after our curve HDR10
void Egress::recordVision(const CopyJob& j, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst) {
    const GraphView& g = *on_.graph;
    visionPass.record(on_.gpu->ctx.device(), copyList.Get(), pair, src, format(), dst, g.width(), g.height(), j.vision, j.mode == pushmpc::hdrcurve::kSdrToPq ? pm::Light::Pq : shown());
}

const Egress::Pass Egress::kPass[kPasses] = {
    { "grain back", "no grain is put back", pushmpc::stagecost::GrainBack, true, [](Egress& e, uint32_t n) { return e.grainPass.make(e.on_.gpu->ctx.device(), n); }, [](Egress& e) { e.grainPass = {}; }, &Egress::recordGrain },
    { "HDR curve", "the curve is off", pushmpc::stagecost::Curve, false, [](Egress& e, uint32_t n) { return e.sdrWanted ? e.sdrPass.make(e.on_.gpu->ctx.device(), n) : e.curvePass.make(e.on_.gpu->ctx.device(), n); },
      [](Egress& e) { e.curvePass = {}; e.sdrPass = {}; }, &Egress::recordCurve },
    { "Colour vision assist", "the pictures keep their own colours", pushmpc::stagecost::Vision, false, [](Egress& e, uint32_t n) { return e.visionPass.make(e.on_.gpu->ctx.device(), n); }, [](Egress& e) { e.visionPass = {}; }, &Egress::recordVision } };

int Egress::flushCopies(PushCoreFrame* frames) {
    GpuWork& w = *on_.gpu;
    const GraphView& graph = *on_.graph;
    if (copyJobs.empty()) return PUSHCORE_OK;
    const uint32_t a = copyNext++ % kCopyLists;
    if (!w.allocatorFree(copyAllocValue[a], "copy egress list")) return w.fail("copy egress: the copy list's last copies did not finish");
    if (w.hrFail(copyAlloc[a]->Reset(), "copy allocator reset")) return PUSHCORE_ERROR;
    if (w.hrFail(copyList->Reset(copyAlloc[a].Get(), nullptr), "copy list reset")) return PUSHCORE_ERROR;
    collectTimes();   // list a's last use among them
    std::vector<std::pair<GpuTimer12*, uint32_t>> timed;
    const auto run = [&](GpuTimer12& t, uint32_t pair, uint64_t frame, auto&& record) {
        if (!t.ready()) { record(); return; }
        t.begin(copyList.Get(), pair, frame); record(); t.end(copyList.Get(), pair); timed.push_back({&t, pair}); };
    for (const auto& j : copyJobs) {
        auto* dst = j.dst->res.Get();
        int run_[kPasses], n = 0;   // the picture's passes, in their order
        for (int p = kPasses - 1; p >= 0; --p) {   // from the last one: where another follows, there is a texture between them, or the picture goes without (logged there)
            if (!runs(p, j) || (n && !between[p] && !(between[p] = veyra::pipeline::makeTexture(w.ctx.device(), graph.width(), graph.height(), kPass[p].graphs ? graph.format() : format(), true)))) continue;
            run_[n++] = p;
        }
        std::reverse(run_, run_ + n); const bool pass = n > 0;
        D3D12_RESOURCE_BARRIER b[2]{};
        b[0].Type = b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[0].Transition = {j.src, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, pass ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_SOURCE};
        b[1].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, pass ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COPY_DEST};
        copyList->ResourceBarrier(2, b);
        const uint32_t pair = pass ? a * uint32_t(finishSlots.size()) + uint32_t(j.dst - finishSlots.data()) : 0;   // (list, slot): free once list a is
        ID3D12Resource* src = j.src;
        for (int i = 0; i < n; ++i) {
            const Pass& p = kPass[run_[i]]; ID3D12Resource* const to = i + 1 < n ? between[run_[i]].Get() : dst;
            if (to != dst) w.barrier(copyList.Get(), to, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            run(state[run_[i]].timer, pair, j.frame, [&] { (this->*p.record)(j, pair, src, to); });
            if (to != dst) w.barrier(copyList.Get(), to, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (src != j.src) w.barrier(copyList.Get(), src, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
            src = to;
        }
        if (!pass) copyList->CopyResource(dst, j.src);
        std::swap(b[0].Transition.StateBefore, b[0].Transition.StateAfter);
        std::swap(b[1].Transition.StateBefore, b[1].Transition.StateAfter);
        copyList->ResourceBarrier(2, b);
    }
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
    for (const auto& [t, pair] : timed) t->submitted(pair, w.value12);
    sdrPass.submitted(w.value12); grainPass.submitted(w.value12);
    for (auto k : copyWaiting) frames[k].readyValue = w.value12;
    copyJobs.clear();
    copyWaiting.clear();
    pendingCopyLeases.clear();
    return PUSHCORE_OK;
}

}  // namespace pushmpc::core
