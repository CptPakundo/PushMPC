// egress_contract_test: the boundary contracts of the egress (engine/src/stages/egress.h) and the outflow (outflow.h) against a
// fake graph view and recording Calls, a device of its own only where a row needs one (WARP, no GPU): one row per promise a unit makes the
// core, fresh units per row. One module (egress) of the one test runner (tests/contract/logic_test.h), one check per row; exit 2
// ("standin FAIL") when the software device is not there.
#include "engine/src/stages/outflow.h"
#include "../contract/logic_test.h"
#include "../../routes/vlc/display/tests/seen_apart.h"
#include "engine/tools/warp_adapter.h"   // the one WARP pick (as pushcore_gpu_harness --adapter warp)
#include "veyra/Log.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>

using namespace pushmpc::core;
PushCoreTestOptions pushmpc::core::gTestOptions{};   // the core's, which is not linked here

namespace {
// the software device stand-in, one per row that needs one: D3D11 and D3D12 on Windows' WARP adapter (warp_adapter.h), D3D12 by
// its LUID, with the graph queue (ring, as PushCore.cpp makes it) and fence12 a flush signals; no D3D11 fences (no row draws). It
// goes with its row: D3D12 keeps one device per adapter while any reference lives, so a row that removes its device leaves the
// next row a fresh one (the rows hold in any order: reverse_order). idle() = the queue's last signal reached (before the row ends)
struct Warp final : GpuWork {
    Warp() {
        ComPtr<ID3D11Device> dev; const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_1;
        veyra::gfx::DeviceContextDesc dd; dd.commandSlotCount = 1; veyra::Status st = veyra::Status::Ok;
        uint64_t luid = 0; const auto a = WarpAdapter(&luid);
        const bool up = a && SUCCEEDED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &dev, nullptr, nullptr)) &&
            SUCCEEDED(dev.As(&d11_1)) && (dd.requiredLuid = luid, ctx.initialize(dd, st)) &&
            ring.initialize(ctx.device(), ctx.directQueue(), ctx.fence(), ctx.fenceEvent(), 6, st) &&
            SUCCEEDED(ctx.device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence12)));
        if (!up) { std::printf("standin FAIL (no WARP D3D11 + D3D12 pair with a queue and fence)\n"); std::exit(2); }
    }
    bool idle() { return SUCCEEDED(fence12->SetEventOnCompletion(value12, nullptr)); }
    // a graph frame in the graph's size and format (the copy's source). The stand-in holds its picture as the graph's pool does (frame leases let go of it while the copy still reads:
    // Egress::flushCopies): until the device goes, behind idle()
    std::vector<ComPtr<ID3D12Resource>> pool;
    std::shared_ptr<veyra::pipeline::FrameLease> frame(const GraphView& g) {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = g.width(); td.Height = g.height();
        td.DepthOrArraySize = 1; td.MipLevels = 1; td.Format = g.format(); td.SampleDesc.Count = 1;
        auto l = std::make_shared<veyra::pipeline::FrameLease>();
        if (FAILED(ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&l->texture))))
            { std::printf("standin FAIL (no WARP graph frame)\n"); std::exit(2); }
        pool.push_back(l->texture);
        return l;
    }
};

struct FakeGraph final : GraphView {
    DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM; uint32_t w = 64;
    bool on() const override { return true; }
    uint32_t width() const override { return w; }
    uint32_t height() const override { return 32; }
    DXGI_FORMAT format() const override { return fmt; }
    bool hdr10() const override { return false; }
    void pool(std::vector<ID3D12Resource*>& r) const override { r.clear(); }
    void presented(uint32_t, ID3D12Fence*, uint64_t) const override {}
    bool resolve(veyra::pipeline::EnhanceGraph::FrameOutputs&, uint32_t) const override { return true; }
    ID3D12Resource* motion(uint32_t) const override { return nullptr; }
    bool motionFrom(uint32_t, uint64_t) const override { return false; }
};
struct Record final : Egress::Calls {
    int released = 0, passOff = 0; bool drawn = true;
    void egressReleased(const Lease&, bool d) override { ++released; drawn = d; }
    void egressPassOff() override { ++passOff; }
    uint64_t egressCuts() const override { return 0; }
    pm::grain::Back back; std::vector<int64_t> asked; pm::grain::Back egressGrain(int64_t film) override { asked.push_back(film); return back; }   // of every film picture
};
// DIRECT without a device: every graph frame stands opened in D3D11 (no texture: no row draws it)
struct NoDevice final : GpuWork {
    int forgot = 0;   // the egress drops the opened frames through the seam, never the map itself
    bool direct(ID3D12Resource*, ID3D11Texture2D*& t) override { t = nullptr; return true; }
    void forget() override { ++forgot; }
};
struct Rig {
    FakeGraph view; Record calls; NoDevice own; GpuWork* gpu; PlaybackShape shape; PushCoreStats stats{}; uint64_t after11 = 0;
    Egress e;
    explicit Rig(GpuWork* g = nullptr) : gpu(g ? g : &own) { e.reads({&calls, gpu, &view, &shape, &stats, nullptr, nullptr, &after11}); }
    int out(Lease l, const pushmpc::hdrcurve::Constants* k = nullptr, ID3D12Resource* src = nullptr,
            std::shared_ptr<veyra::pipeline::FrameLease>* graph = nullptr) {
        uint32_t n = 0; PushCoreFrame o{};
        const Finish f{k ? *k : pushmpc::hdrcurve::Constants{}}; const int rc = e.handOut(frames, n, o, std::move(l), graph, k ? &f : nullptr, src);
        last = frames[0].lease;
        return rc;
    }
    PushCoreFrame frames[4]{};
    uint64_t last = 0;
};
// Intel VPL as the outflow reads it: off unless a row turns it on; its start or its finish fails with words (fails = where)
struct FakeVpl final : Outflow::Vpl {
    bool on = false; enum { None, Start, Finish } fails = None; int starts = 0;
    bool vplLive() const override { return on; }
    bool vplStart(ID3D12Resource*, uint64_t, bool, const veyra::pipeline::CutGuard::Pair&, std::string& why) override { ++starts; if (fails == Start) why = "start broke"; return fails != Start; }
    bool vplBusy() const override { return false; }
    bool vplWait(uint32_t) override { return true; }
    bool vplFinish(uint64_t&, std::vector<pushmpc::VplEgress::Gen>&, std::string& why) override { why = "finish broke"; return fails != Finish; }
    void vplReleased(int, uint64_t) override {}
    uint32_t vplMultiplier() const override { return 2; }
    double vplLastMs() const override { return -1; }
};
struct FlowRecord final : Outflow::Calls {
    std::vector<std::pair<const CommunityState::CommunityTest*, std::string>> tests;
    std::vector<std::string> vplFailed; FakeVpl* vpl = nullptr;
    int outflowCompose(Batch&, bool& ready) override { ready = true; return PUSHCORE_OK; }
    void outflowVplFailed(const std::string& why) override { vplFailed.push_back(why); vpl->on = false; }   // as the core: VPL off
    void outflowSelfTest(CommunityState::CommunityTest& t, const std::string& why) override { tests.emplace_back(&t, why); }
    void outflowGenerated(const Batch&, const PushCoreFrame&, bool) override {}
};
// the outflow on a rig's egress and graph view; one() = a batch of one valid frame of kind k, its fence already passed
struct Flow {
    FlowRecord calls; FakeVpl vpl; StreamCounters counters; CommunityState community; Outflow o;
    explicit Flow(Rig& r) { calls.vpl = &vpl; o.reads({&calls, r.gpu, &r.view, &r.e, &vpl, &counters, &community}); }
    static Batch one(veyra::pipeline::FrameKind k) {
        Batch b; b.out.batch.count = 1; auto& f = b.out.batch.frames[0];
        f.kind = k; f.validity = veyra::pipeline::GenerationValidity::Valid; f.lease = std::make_shared<veyra::pipeline::FrameLease>();
        return b;
    }
};

// a graph frame that D3D11 writes (put: the samples, and they are there for D3D12), and what D3D11 reads of a frame that came out
struct Shared {
    std::shared_ptr<veyra::pipeline::FrameLease> g = std::make_shared<veyra::pipeline::FrameLease>(); ComPtr<ID3D11Texture2D> src; ComPtr<ID3D11DeviceContext> ctx; Warp& dev; uint32_t w, h;
    Shared(Warp& d, const GraphView& v) : dev(d), w(v.width()), h(v.height()) {
        dev.d11_1->GetImmediateContext(&ctx); D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = w; td.Height = h; td.DepthOrArraySize = td.MipLevels = 1;
        td.Format = v.format(); td.SampleDesc.Count = 1; td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS; HANDLE share = nullptr;
        const bool up = SUCCEEDED(dev.ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &td, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g->texture))) &&
            SUCCEEDED(dev.ctx.device()->CreateSharedHandle(g->texture.Get(), nullptr, GENERIC_ALL, nullptr, &share)) && SUCCEEDED(dev.d11_1->OpenSharedResource1(share, IID_PPV_ARGS(&src)));
        if (share) CloseHandle(share);
        if (!up) { std::printf("standin FAIL (no shared frame on WARP)\n"); std::exit(2); }
    }
    bool put(const void* px) {
        ctx->UpdateSubresource(src.Get(), 0, nullptr, px, w * 4, 0); D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0}; ComPtr<ID3D11Query> q; BOOL done = FALSE;
        if (FAILED(dev.d11_1->CreateQuery(&qd, &q))) return false;
        ctx->End(q.Get()); ctx->Flush(); while (ctx->GetData(q.Get(), &done, sizeof done, 0) == S_FALSE) Sleep(0);
        return true;
    }
    std::vector<uint32_t> read(ID3D11Texture2D* t) {
        std::vector<uint32_t> px(size_t(w) * h); D3D11_TEXTURE2D_DESC d{}; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> back; D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(dev.d11_1->CreateTexture2D(&d, nullptr, &back))) return {};
        ctx->CopyResource(back.Get(), t); if (FAILED(ctx->Map(back.Get(), 0, D3D11_MAP_READ, 0, &m))) return {};
        for (uint32_t y = 0; y < h; ++y) std::memcpy(px.data() + size_t(y) * w, static_cast<const char*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 4);
        ctx->Unmap(back.Get(), 0); return px;
    }
};

// Grain put back by the core's stage: every picture as logic/picture/grain_back.h says it, and what must stay does. A sloping grey, SDR in 8 bits and HDR10
bool GrainBackMatches() {
    for (const bool hdr : {false, true}) for (const uint32_t film : {64u, 32u}) {   // at the film's width, and at twice that
        Warp dev; Rig r(&dev); pushmpc::stagecost::Set costs; FrameSpans spans; r.e.reads({&r.calls, r.gpu, &r.view, &r.shape, &r.stats, &costs, &spans, &r.after11});
        r.shape.hdrOut = hdr; r.view.fmt = hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM; const uint32_t most = hdr ? 1023 : 255; const int bits = hdr ? 10 : 8;
        Shared g(dev, r.view); if (r.e.build(false, false) != PUSHCORE_OK) return false;
        const uint32_t w = g.w, h = g.h; std::vector<uint32_t> px(size_t(w) * h); for (uint32_t i = 0; i < px.size(); ++i) { const uint32_t v = i % w * most / (w - 1); px[i] = v | v << bits | v << 2 * bits | (hdr ? 3u << 30 : 255u << 24); }
        if (!g.put(px.data())) return false;
        r.calls.back = {{5, 5, 5, 8, 8, 8}, 0.4, 0.2, film, film / 2, hdr ? pm::grain::Light::Pq : pm::grain::Light::Sdr}; const pm::grain::Back full = r.calls.back;
        const auto out = [&](bool grain, uint32_t kind, int64_t before, int64_t at, int64_t shown) {
            uint32_t n = 0; PushCoreFrame o{}; o.kind = kind; o.pts100ns = shown; Finish f; f.grain = grain; f.before = before; f.at = at; auto lease = g.g;
            if (r.e.handOut(r.frames, n, o, Lease{}, &lease, &f) != PUSHCORE_OK || r.e.flushCopies(r.frames) != PUSHCORE_OK || !dev.idle()) return std::vector<uint32_t>{};
            auto got = g.read(r.frames[0].texture); return r.e.presented(r.frames[0].lease, false) == PUSHCORE_OK ? got : std::vector<uint32_t>{}; };
        constexpr int64_t kAt = 417083; const auto shown = out(true, PUSHCORE_FRAME_REAL, 0, kAt, kAt);
        const pm::grain::Grid grid = pm::grain::GridOf(full, w, h); const auto tile = pm::grain::GrainTile(grid); const pm::grain::LayConsts c = pm::grain::MakeLayConsts(full, grid, kAt, hdr ? pm::grain::Light::Pq : pm::grain::Light::Sdr, most, w, h); int worst = 0; size_t moved = 0;
        for (size_t i = 0; i < px.size() && shown.size() == px.size(); ++i) { const float v = float(px[i] & most) / float(most), is = float(shown[i] & most), g_ = pm::grain::GrainAt(c, tile.data(), int(i % w), int(i / w), 64 + 876 * v);
            worst = std::max(worst, int(std::abs(is - std::clamp(std::round((v + g_ / 876) * float(most)), 0.0f, float(most))))); moved += shown[i] != px[i]; }
        const auto beside = out(true, PUSHCORE_FRAME_GENERATED, kAt, 2 * kAt, kAt + kAt / 4), next = out(true, PUSHCORE_FRAME_REAL, kAt, 2 * kAt, 2 * kAt), again = out(true, PUSHCORE_FRAME_REAL, 0, kAt, kAt), off = out(false, PUSHCORE_FRAME_REAL, 0, kAt, kAt);
        gTestOptions.flags = PUSHCORE_TEST_GRAIN_EACH; const auto each = out(true, PUSHCORE_FRAME_GENERATED, kAt, 2 * kAt, kAt + kAt / 4); gTestOptions.flags = 0;   // the control: the made picture's own time
        r.calls.back = {}; const auto none = out(true, PUSHCORE_FRAME_REAL, 0, kAt, kAt);
        const bool right = shown.size() == px.size() && worst <= 1 && moved > px.size() / 2, film_ = beside == shown && again == shown && next != shown && each != shown, kept = off == px && none == px, asks = r.calls.asked == std::vector<int64_t>{kAt, kAt, 2 * kAt, kAt, kAt, kAt};
        std::printf("grain_back %s film %u: largest difference %d, %zu of %zu samples moved; one film picture one pattern %d, nothing taken nothing laid %d, asked for the film picture %d\n", hdr ? "HDR10" : "SDR", film, worst, moved, px.size(), film_, kept, asks);
        if (!(right && film_ && kept && asks)) return false;
        if (hdr) {   // an SDR film whose picture became HDR10 before: the grain is that of the code its light had in the film (2.2, white at 203 cd/m2), to what a step of PQ is there
            r.calls.back = full; r.calls.back.light = pm::grain::Light::Sdr; const auto lit = out(true, PUSHCORE_FRAME_REAL, 0, kAt, kAt); const pm::grain::LayConsts s = pm::grain::MakeLayConsts(r.calls.back, grid, kAt, pm::grain::Light::Pq, most, w, h);
            const auto code = [](double v) { const double p = std::pow(std::clamp(v / 1023, 0.0, 1.0), 1 / 78.84375), l = std::pow(std::max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125); return 64 + 876 * std::pow(l * 10000 / 203, 1 / 2.2); };
            size_t wrong = 0, tried = 0; for (size_t i = 0; i < px.size() && lit.size() == px.size(); ++i) { const double v = px[i] & 1023, is = lit[i] & 1023; if (code(v) < 120 || code(v) > 920) continue;
                const double g_ = pm::grain::GrainAt(s, tile.data(), int(i % w), int(i / w), float(code(v))); ++tried; wrong += std::abs(code(is) - code(v) - g_) > code(is + 1) - code(is - 1); }
            std::printf("grain_back SDR film in an HDR10 picture: %zu of %zu samples off\n", wrong, tried); if (!tried || wrong) return false;
            continue; }
        // shown as HDR: the grain first, then the curve, which is the curve over the picture with its grain
        std::vector<uint32_t> curved[2]; for (const bool first : {true, false}) {
            Rig c(&dev); c.e.reads({&c.calls, c.gpu, &c.view, &c.shape, &c.stats, &costs, &spans, &c.after11}); c.calls.back = full; Finish f; f.curve.sdrOn = true; f.curve.sdr = pm::hdr::SdrCurveFor(5, 1000, 0, false); f.curve.sdr.average = 0; f.curve.sdr.dither = false; f.grain = first; f.before = 0; f.at = kAt;
            if (c.e.build(false, false, f.curve) != PUSHCORE_OK || !g.put(first ? px.data() : shown.data())) return false;
            uint32_t n = 0; PushCoreFrame o{}; o.kind = PUSHCORE_FRAME_REAL; o.pts100ns = kAt; auto lease = g.g; if (c.e.handOut(c.frames, n, o, Lease{}, &lease, &f) != PUSHCORE_OK || c.e.flushCopies(c.frames) != PUSHCORE_OK || !dev.idle()) return false;
            curved[first] = g.read(c.frames[0].texture); if (c.e.presented(c.frames[0].lease, false) != PUSHCORE_OK) return false; }
        std::printf("grain_back shown as HDR: %s\n", curved[0] == curved[1] ? "the curve over the picture with its grain" : "ANOTHER PICTURE");
        if (curved[0].empty() || curved[0] != curved[1]) return false;
    }
    return true;
}

// Colour vision assist by the core's pass: every picture, real and made, is the truth's (seen_apart.h), greys to the bit; after the grain, after the curve; Off: no pass, the picture
// itself, the same settings record as before there was one. Colours of every kind and a row of greys, SDR in 8 bits and HDR10
bool VisionMatches() {
    using pm::vision::Kind; using pm::vision::Wish;
    for (const bool hdr : {false, true}) {
        Warp dev; Rig r(&dev); pushmpc::stagecost::Set costs; FrameSpans spans; r.e.reads({&r.calls, r.gpu, &r.view, &r.shape, &r.stats, &costs, &spans, &r.after11});
        r.shape.hdrOut = hdr; r.view.fmt = hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM; const uint32_t most = hdr ? 1023 : 255; const int bits = hdr ? 10 : 8;
        Shared g(dev, r.view); if (r.e.build(false, false) != PUSHCORE_OK) return false;
        const uint32_t w = g.w, h = g.h; std::vector<uint32_t> px(size_t(w) * h); uint32_t seed = 1;
        for (uint32_t i = 0; i < px.size(); ++i) { const auto any = [&] { seed = pm::grain::lay::Mix(seed + i); return seed % (most + 1); }; const uint32_t v = i % w * most / (w - 1);
            const uint32_t c[3] = {any(), any(), any()}; const bool grey = i < w; px[i] = (grey ? v : c[0]) | (grey ? v : c[1]) << bits | (grey ? v : c[2]) << 2 * bits | (hdr ? 3u << 30 : 255u << 24); }
        if (!g.put(px.data())) return false;
        const pm::grain::Back full = {{5, 5, 5, 8, 8, 8}, 0.4, 0.2, w, h, hdr ? pm::grain::Light::Pq : pm::grain::Light::Sdr}; constexpr int64_t kAt = 417083;
        const auto out = [&](Egress& e, const Wish& wish, uint32_t kind, bool grain, const pm::hdr::SdrCurve* curve) {
            uint32_t n = 0; PushCoreFrame o{}; o.kind = kind; o.pts100ns = kAt; Finish f; f.grain = grain; f.at = kAt; f.before = 0; f.curve.vision = wish; if (curve) { f.curve.sdrOn = true; f.curve.sdr = *curve; } auto lease = g.g; PushCoreFrame got[16];
            if (e.handOut(got, n, o, Lease{}, &lease, &f) != PUSHCORE_OK || e.flushCopies(got) != PUSHCORE_OK || !dev.idle()) return std::vector<uint32_t>{};
            auto is = g.read(got[0].texture); return e.presented(got[0].lease, false) == PUSHCORE_OK ? is : std::vector<uint32_t>{}; };
        // the largest difference of any channel from the truth over `from`, 9999 where a grey moved
        const auto off = [](const std::vector<uint32_t>& is, const std::vector<uint32_t>& from, const Wish& wish, int bits_, pm::Light how) {
            const uint32_t top = (1u << bits_) - 1; int worst = is.size() == from.size() ? 0 : 9999;
            for (size_t i = 0; i < from.size() && i < is.size(); ++i) { pm::test::Rgb v; for (int c = 0; c < 3; ++c) v[c] = double(from[i] >> c * bits_ & top) / top; const bool grey = v[0] == v[1] && v[1] == v[2]; v = pm::test::SeenApart(v, wish, how);
                for (int c = 0; c < 3; ++c) { const int d = std::abs(int(is[i] >> c * bits_ & top) - int(std::lround(std::clamp(v[c], 0.0, 1.0) * top))); worst = std::max(worst, grey && d ? 9999 : d); } }
            return worst; };
        int worst = 0; const pm::Light how = hdr ? pm::Light::Pq : pm::Light::Sdr; size_t moved = 0;
        for (const Kind kind : {Kind::Red, Kind::Green, Kind::Blue}) for (const uint32_t percent : {25u, 100u}) { const auto is = out(r.e, {kind, percent}, percent == 100 ? PUSHCORE_FRAME_REAL : PUSHCORE_FRAME_GENERATED, false, nullptr); worst = std::max(worst, off(is, px, {kind, percent}, bits, how));
            for (size_t i = 0; i < is.size(); ++i) moved += is[i] != px[i]; }
        r.calls.back = full; const Wish green{Kind::Green, 100}; const auto grained = out(r.e, {}, PUSHCORE_FRAME_REAL, true, nullptr), both = out(r.e, green, PUSHCORE_FRAME_REAL, true, nullptr); const int after = off(both, grained, green, bits, how);
        const bool kept = out(r.e, {}, PUSHCORE_FRAME_REAL, false, nullptr) == px;
        int curved = 0; if (!hdr) { Rig c(&dev); c.e.reads({&c.calls, c.gpu, &c.view, &c.shape, &c.stats, &costs, &spans, &c.after11}); pushmpc::hdrcurve::Constants k; k.sdrOn = true; k.sdr = pm::hdr::SdrCurveFor(5, 1000, 0, false); k.sdr.average = 0; k.sdr.dither = false;
            if (c.e.build(false, false, k) != PUSHCORE_OK) return false; const auto lit = out(c.e, {}, PUSHCORE_FRAME_REAL, false, &k.sdr), seen = out(c.e, green, PUSHCORE_FRAME_REAL, false, &k.sdr); curved = off(seen, lit, green, 10, pm::Light::Pq); }
        // never asked for: the picture goes out as it came
        Rig quiet(&dev); quiet.shape.hdrOut = hdr; quiet.view.fmt = r.view.fmt; quiet.e.reads({&quiet.calls, quiet.gpu, &quiet.view, &quiet.shape, &quiet.stats, &costs, &spans, &quiet.after11}); if (quiet.e.build(false, false) != PUSHCORE_OK) return false;
        const bool idle = out(quiet.e, {}, PUSHCORE_FRAME_REAL, false, nullptr) == px;
        // its ring cannot be made (a 0-wide graph output, as in curve_fail): the picture goes out as it came, the core's word says so, once, and is true again with the next build
        Rig broken(&dev); broken.shape.hdrOut = hdr; broken.view.fmt = r.view.fmt; broken.e.reads({&broken.calls, broken.gpu, &broken.view, &broken.shape, &broken.stats, &costs, &spans, &broken.after11}); if (broken.e.build(true, false) != PUSHCORE_OK) return false;
        pushmpc::hdrcurve::Constants asks; asks.vision = green; const bool said = broken.e.recolours(asks); broken.view.w = 0;
        const bool bare = out(broken.e, green, PUSHCORE_FRAME_REAL, false, nullptr) == px && out(broken.e, green, PUSHCORE_FRAME_REAL, false, nullptr) == px, told = !broken.e.recolours(asks) && broken.calls.passOff == 1; broken.view.w = w;
        const bool anew = broken.e.build(true, false) == PUSHCORE_OK && broken.e.recolours(asks) && !broken.e.recolours({}) && !out(broken.e, green, PUSHCORE_FRAME_REAL, false, nullptr).empty() && broken.e.recolours(asks);
        if (!bare || !told) std::printf("  the pass that could not be made: %d told, still said %d, %s\n", broken.calls.passOff, broken.e.recolours(asks), dev.error.c_str());
        std::printf("vision %s: largest difference %d, %zu samples moved; over the grain %d, over the curve %d; Off keeps the picture %d, %d; not made: as it came %d, told once %d (before %d), again with the next build %d\n", hdr ? "HDR10" : "SDR", worst, moved, after, curved, kept, idle, bare, told, said, anew);
        if (worst > 1 || after > 1 || curved > 1 || !moved || !kept || !idle || !bare || !told || !said || !anew) return false;
    }
    return true;
}

// Colour vision assist in the DirectShow filter's own drawing: the core's HDR10 picture (CS_RGB2Y410) and the film's own (CS_P0102Y410: warm-up, reload, fallback) of the same colours, a field each. Both
// are the truth's, so none stands out in the film; greys to the bit; without its numbers (all 0) each is what it was
bool FilterVisionMatches() {
    using pm::vision::Kind; Warp dev; ID3D11Device* const d = dev.d11_1.Get(); ComPtr<ID3D11DeviceContext> ctx; d->GetImmediateContext(&ctx);
    constexpr UINT kFields = 8, kEdge = 16, w = kFields * kEdge, h = kEdge; constexpr uint32_t kCodes[kFields][3] = {{64, 512, 512}, {500, 512, 512}, {940, 512, 512}, {470, 480, 560}, {430, 470, 440}, {380, 600, 500}, {520, 430, 530}, {600, 500, 540}};   // Y, Cb, Cr of BT.2020 in PQ, limited
    const auto rgbOf = [&](const uint32_t* c) { const double y = (c[0] - 64.0) / 876, b = y + 1.8814 * (c[1] - 512.0) / 896, r = y + 1.4746 * (c[2] - 512.0) / 896; return pm::test::Rgb{r, (y - 0.2627 * r - 0.0593 * b) / 0.6780, b}; };
    const auto codesOf = [](const pm::test::Rgb& v) { const double y = 0.2627 * v[0] + 0.6780 * v[1] + 0.0593 * v[2]; return std::array<double, 3>{64 + 876 * y, 512 + 896 * (v[2] - y) / 1.8814, 512 + 896 * (v[0] - y) / 1.4746}; };
    std::vector<uint16_t> film(size_t(w) * h * 3 / 2); std::vector<uint32_t> px(size_t(w) * h); std::array<pm::test::Rgb, kFields> shown;
    for (UINT i = 0; i < kFields; ++i) for (int c = 0; c < 3; ++c) shown[i][c] = std::round(std::clamp(rgbOf(kCodes[i])[c], 0.0, 1.0) * 1023) / 1023;
    for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x) { const UINT i = x / kEdge; const auto q = [&](int c) { return uint32_t(std::lround(shown[i][c] * 1023)); }; px[size_t(y) * w + x] = q(0) | q(1) << 10 | q(2) << 20 | 3u << 30;
        film[size_t(y) * w + x] = uint16_t(kCodes[i][0] << 6); if (y < h / 2) film[size_t(w) * (h + y) + x] = uint16_t(kCodes[i][1 + (x & 1)] << 6); }
    struct S { uint32_t w, h; float codeScale, sdrIn, srcSdr, dvP5, dvNorm, itmOn, itm0[4], itm1[4], itm2[4], film[4]; } s{w, h, 65535.0f / 64, 0, 0, 0, 1, 0, {}, {}, {}, {64, 876, 512, 896}}; const uint32_t size[4] = {w, h, 0, 0}; const float p[12] = {};
    const auto buffer = [&](const void* at, UINT bytes) { ComPtr<ID3D11Buffer> b; const D3D11_BUFFER_DESC bd{bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER}; const D3D11_SUBRESOURCE_DATA in{at}; d->CreateBuffer(&bd, &in, &b); return b; };
    const auto picture = [&](DXGI_FORMAT f, const void* at, UINT pitch) { ComPtr<ID3D11Texture2D> t; const D3D11_TEXTURE2D_DESC td{w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE}; const D3D11_SUBRESOURCE_DATA in{at, pitch}; d->CreateTexture2D(&td, &in, &t); return t; };
    const auto view = [&](ID3D11Texture2D* t, DXGI_FORMAT f) { ComPtr<ID3D11ShaderResourceView> v; const CD3D11_SHADER_RESOURCE_VIEW_DESC vd(D3D11_SRV_DIMENSION_TEXTURE2D, f, 0, 1); d->CreateShaderResourceView(t, &vd, &v); return v; };
    const auto cores = picture(DXGI_FORMAT_R10G10B10A2_UNORM, px.data(), w * 4), own = picture(DXGI_FORMAT_P010, film.data(), w * 2); const auto rgb = view(cores.Get(), DXGI_FORMAT_R10G10B10A2_UNORM), luma = view(own.Get(), DXGI_FORMAT_R16_UNORM), chroma = view(own.Get(), DXGI_FORMAT_R16G16_UNORM);
    ComPtr<ID3D11SamplerState> smp; const CD3D11_SAMPLER_DESC sd(D3D11_DEFAULT); d->CreateSamplerState(&sd, &smp); ComPtr<ID3D11Texture2D> out, back; ComPtr<ID3D11UnorderedAccessView> uav;
    D3D11_TEXTURE2D_DESC od{w, h, 1, 1, DXGI_FORMAT_R32_UINT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS}; d->CreateTexture2D(&od, nullptr, &out); d->CreateUnorderedAccessView(out.Get(), nullptr, &uav); od.Usage = D3D11_USAGE_STAGING; od.BindFlags = 0; od.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d->CreateTexture2D(&od, nullptr, &back);
    if (!rgb || !luma || !chroma || !uav || !back) { std::printf("standin FAIL (no pictures for the filter's conversion on WARP)\n"); std::exit(2); }
    const auto draw = [&](bool core, const pm::vision::Numbers& n) {   // the fields' middles: Y, Cb, Cr
        const auto& code = core ? pushmpc::shaders::built::CS_RGB2Y410 : pushmpc::shaders::built::CS_P0102Y410; ComPtr<ID3D11ComputeShader> cs; d->CreateComputeShader(code.code, code.size, nullptr, &cs); std::array<std::array<int, 3>, kFields> got{};
        const auto b0 = buffer(p, sizeof p), b1 = buffer(size, sizeof size), b2 = buffer(&s, sizeof s), b6 = buffer(&n, sizeof n); ID3D11Buffer* const cb[7] = {b0.Get(), b1.Get(), b2.Get(), nullptr, nullptr, nullptr, b6.Get()}; ID3D11ShaderResourceView* const srv[2] = {core ? rgb.Get() : luma.Get(), core ? nullptr : chroma.Get()};
        ctx->CSSetShader(cs.Get(), nullptr, 0); ctx->CSSetConstantBuffers(0, 7, cb); ctx->CSSetShaderResources(0, 2, srv); ctx->CSSetSamplers(0, 1, smp.GetAddressOf()); ctx->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr); ctx->Dispatch((w + 7) / 8, (h + 7) / 8, 1); ctx->CopyResource(back.Get(), out.Get());
        D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(ctx->Map(back.Get(), 0, D3D11_MAP_READ, 0, &m))) return got;
        for (UINT i = 0; i < kFields; ++i) { const uint32_t v = *(reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + size_t(h / 2) * m.RowPitch) + i * kEdge + kEdge / 2); got[i] = {int(v >> 10 & 1023), int(v & 1023), int(v >> 20 & 1023)}; } ctx->Unmap(back.Get(), 0); return got; };
    const auto apart = [](const auto& a, const auto& b) { int worst = 0; for (UINT i = 0; i < kFields; ++i) for (int c = 0; c < 3; ++c) worst = std::max(worst, std::abs(a[i][c] - b[i][c])); return worst; };
    const pm::vision::Numbers none{}; const auto coreWas = draw(true, none), ownWas = draw(false, none); int worst = 0, between = 0, moved = 0; bool grey = true;
    for (const Kind kind : {Kind::Red, Kind::Green, Kind::Blue}) {
        const pm::vision::Wish wish{kind, 100}; const auto n = pm::vision::NumbersOf(wish, pm::Light::Pq); const auto a = draw(true, n), b = draw(false, n); std::array<std::array<int, 3>, kFields> want;
        for (UINT i = 0; i < kFields; ++i) { const auto c = codesOf(pm::test::SeenApart(shown[i], wish, pm::Light::Pq)); for (int k = 0; k < 3; ++k) want[i][k] = int(std::lround(c[k])); }
        worst = std::max(worst, apart(a, want)); between = std::max(between, apart(a, b)); moved = std::max(moved, apart(a, coreWas)); for (UINT i = 0; i < 3; ++i) grey &= a[i] == coreWas[i] && b[i] == ownWas[i];
    }
    std::printf("the filter's drawing with Colour vision assist: %d codes from the truth, the film's own pictures %d from the core's (without it %d), moved up to %d, greys kept %d\n", worst, between, apart(coreWas, ownWas), moved, grey);
    return worst <= 2 && between <= 4 && apart(coreWas, ownWas) <= 1 && moved > 20 && grey;
}

// ... and its drawing of an ordinary picture on an ordinary screen: the core's (PS_RGB) and the film's own (PS_YUV), the same fields against the same truth
bool FilterVisionMatchesSdr() {
    using pm::vision::Kind; Warp dev; ID3D11Device* const d = dev.d11_1.Get(); ComPtr<ID3D11DeviceContext> ctx; d->GetImmediateContext(&ctx);
    constexpr UINT kFields = 8, kEdge = 16, w = kFields * kEdge, h = kEdge; constexpr int kCodes[kFields][3] = {{16, 128, 128}, {120, 128, 128}, {235, 128, 128}, {120, 110, 150}, {100, 115, 100}, {90, 150, 120}, {140, 100, 135}, {150, 120, 145}};   // Y, Cb, Cr of BT.709, limited
    std::vector<uint8_t> film(size_t(w) * h * 3 / 2), px(size_t(w) * h * 4, 255); std::array<pm::test::Rgb, kFields> shown;
    for (UINT i = 0; i < kFields; ++i) { const double y = (kCodes[i][0] - 16) / 219.0, r = y + 1.5748 * (kCodes[i][2] - 128) / 224.0, b = y + 1.8556 * (kCodes[i][1] - 128) / 224.0; const pm::test::Rgb v{r, (y - 0.2126 * r - 0.0722 * b) / 0.7152, b}; for (int c = 0; c < 3; ++c) shown[i][c] = std::round(std::clamp(v[c], 0.0, 1.0) * 255) / 255; }
    for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x) { const UINT i = x / kEdge; for (int c = 0; c < 3; ++c) px[(size_t(y) * w + x) * 4 + c] = uint8_t(std::lround(shown[i][c] * 255)); film[size_t(y) * w + x] = uint8_t(kCodes[i][0]); if (y < h / 2) film[size_t(w) * (h + y) + x] = uint8_t(kCodes[i][1 + (x & 1)]); }
    struct P { float yuv[4], mtx[4], flags[4]; } const p{{16 / 255.f, 255 / 219.f, 128 / 255.f, 255 / 224.f}, {1.5748f, 0.1873f, 0.4681f, 1.8556f}, {}};
    const auto buffer = [&](const void* at, UINT bytes) { ComPtr<ID3D11Buffer> b; const D3D11_BUFFER_DESC bd{bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER}; const D3D11_SUBRESOURCE_DATA in{at}; d->CreateBuffer(&bd, &in, &b); return b; };
    const auto picture = [&](DXGI_FORMAT f, const void* at, UINT pitch) { ComPtr<ID3D11Texture2D> t; const D3D11_TEXTURE2D_DESC td{w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE}; const D3D11_SUBRESOURCE_DATA in{at, pitch}; d->CreateTexture2D(&td, &in, &t); return t; };
    const auto view = [&](ID3D11Texture2D* t, DXGI_FORMAT f) { ComPtr<ID3D11ShaderResourceView> v; const CD3D11_SHADER_RESOURCE_VIEW_DESC vd(D3D11_SRV_DIMENSION_TEXTURE2D, f, 0, 1); d->CreateShaderResourceView(t, &vd, &v); return v; };
    const auto cores = picture(DXGI_FORMAT_R8G8B8A8_UNORM, px.data(), w * 4), own = picture(DXGI_FORMAT_NV12, film.data(), w); const auto rgb = view(cores.Get(), DXGI_FORMAT_R8G8B8A8_UNORM), luma = view(own.Get(), DXGI_FORMAT_R8_UNORM), chroma = view(own.Get(), DXGI_FORMAT_R8G8_UNORM);
    ComPtr<ID3D11SamplerState> smp; const CD3D11_SAMPLER_DESC sd(D3D11_DEFAULT); d->CreateSamplerState(&sd, &smp); ComPtr<ID3D11Texture2D> out, back; ComPtr<ID3D11RenderTargetView> rtv; ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps[2]; using namespace pushmpc::shaders::built;
    D3D11_TEXTURE2D_DESC od{w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET}; d->CreateTexture2D(&od, nullptr, &out); d->CreateRenderTargetView(out.Get(), nullptr, &rtv); od.Usage = D3D11_USAGE_STAGING; od.BindFlags = 0; od.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d->CreateTexture2D(&od, nullptr, &back);
    d->CreateVertexShader(VS.code, VS.size, nullptr, &vs); d->CreatePixelShader(PS_RGB.code, PS_RGB.size, nullptr, &ps[0]); d->CreatePixelShader(PS_YUV.code, PS_YUV.size, nullptr, &ps[1]);
    if (!rgb || !luma || !chroma || !rtv || !back || !vs || !ps[0] || !ps[1]) { std::printf("standin FAIL (no pictures for the filter's drawing on WARP)\n"); std::exit(2); }
    const auto draw = [&](bool film_, const pm::vision::Numbers& n) {   // the fields' middles: R, G, B
        const float zero[8] = {}; const auto b0 = buffer(&p, sizeof p), b5 = buffer(zero, sizeof zero), b6 = buffer(&n, sizeof n); ID3D11Buffer* const cb[7] = {b0.Get(), nullptr, nullptr, nullptr, nullptr, b5.Get(), b6.Get()}; ID3D11ShaderResourceView* const srv[2] = {film_ ? luma.Get() : rgb.Get(), film_ ? chroma.Get() : nullptr};
        const D3D11_VIEWPORT vp{0, 0, float(w), float(h), 0, 1}; ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr); ctx->RSSetViewports(1, &vp); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->PSSetShader(ps[film_].Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 7, cb); ctx->PSSetShaderResources(0, 2, srv); ctx->PSSetSamplers(0, 1, smp.GetAddressOf()); ctx->Draw(3, 0); ctx->CopyResource(back.Get(), out.Get()); std::array<std::array<int, 3>, kFields> got{}; D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(ctx->Map(back.Get(), 0, D3D11_MAP_READ, 0, &m))) return got;
        for (UINT i = 0; i < kFields; ++i) { const uint8_t* const v = static_cast<const uint8_t*>(m.pData) + size_t(h / 2) * m.RowPitch + (i * kEdge + kEdge / 2) * 4; got[i] = {v[2], v[1], v[0]}; } ctx->Unmap(back.Get(), 0); return got; };
    const auto apart = [](const auto& a, const auto& b) { int worst = 0; for (UINT i = 0; i < kFields; ++i) for (int c = 0; c < 3; ++c) worst = std::max(worst, std::abs(a[i][c] - b[i][c])); return worst; };
    const pm::vision::Numbers none{}; const auto coreWas = draw(false, none), ownWas = draw(true, none); int worst = 0, own_ = 0, moved = 0; bool grey = true;
    for (const Kind kind : {Kind::Red, Kind::Green, Kind::Blue}) {
        const pm::vision::Wish wish{kind, 100}; const auto n = pm::vision::NumbersOf(wish, pm::Light::Sdr); const auto a = draw(false, n), b = draw(true, n); std::array<std::array<int, 3>, kFields> want;
        for (UINT i = 0; i < kFields; ++i) { const auto c = pm::test::SeenApart(shown[i], wish, pm::Light::Sdr); for (int k = 0; k < 3; ++k) want[i][k] = int(std::lround(std::clamp(c[k], 0.0, 1.0) * 255)); }
        worst = std::max(worst, apart(a, want)); own_ = std::max(own_, apart(b, want)); moved = std::max(moved, apart(a, coreWas)); for (UINT i = 0; i < 3; ++i) grey &= a[i] == coreWas[i] && b[i] == ownWas[i];
    }
    std::printf("the filter's ordinary drawing with Colour vision assist: %d codes from the truth, the film's own pictures %d (without it %d apart), moved up to %d, greys kept %d\n", worst, own_, apart(coreWas, ownWas), moved, grey);
    return worst <= 1 && own_ <= 2 && apart(coreWas, ownWas) <= 1 && moved > 10 && grey;
}

// PushMPC's SDR to HDR curve, the core's stage against the DirectShow filter's fused conversion: the same five real frames through both, compared
// as the 10-bit Y'CbCr codes the filter's own shader writes (CS_RGB2Y410; the stage's R10G10B10A2 goes through it unconverted), dither off. The
// limiter's gain per frame is computed here from the pixels, so a stage that loses a frame's sums or their order shows in the picture too
bool SdrCurveMatches() {
    Warp dev; Rig r(&dev); pushmpc::stagecost::Set costs; FrameSpans spans;   // the pass is timed: its figures need a home
    r.e.reads({&r.calls, r.gpu, &r.view, &r.shape, &r.stats, &costs, &spans, &r.after11});
    pushmpc::hdrcurve::Constants k{}; k.sdrOn = true; k.sdr = pm::hdr::SdrCurveFor(5, 1000, 0, false); k.sdr.average = 90; k.sdr.dither = false;
    if (r.e.build(false, false, k) != PUSHCORE_OK || !r.e.sdrCurve() || r.e.format() != DXGI_FORMAT_R10G10B10A2_UNORM) return false;
    const uint32_t w = r.view.width(), h = r.view.height();
    Shared frame(dev, r.view); const auto& ctx = frame.ctx; const auto& src = frame.src; bool up = true;   // the graph's frame, written from D3D11
    // the filter's conversion: cbuffer C (b1) and S (b2) of filter_output.hlsl, no on-screen status
    struct S { uint32_t w, h; float codeScale, sdrIn, srcSdr, dvP5, dvNorm, itmOn, itm0[4], itm1[4], itm2[4]; };
    const uint32_t size[4] = {w, h, 0, 0};
    ComPtr<ID3D11ComputeShader> cs; ComPtr<ID3D11Buffer> cbC, cbS; ComPtr<ID3D11Texture2D> out, back; ComPtr<ID3D11UnorderedAccessView> uav; ComPtr<ID3D11SamplerState> smp;
    D3D11_BUFFER_DESC bd{sizeof size, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER}; const D3D11_SUBRESOURCE_DATA sizeData{size};
    D3D11_TEXTURE2D_DESC od{w, h, 1, 1, DXGI_FORMAT_R32_UINT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS}; const CD3D11_SAMPLER_DESC sd(D3D11_DEFAULT);
    const auto& code = pushmpc::shaders::built::CS_RGB2Y410;
    up = up && SUCCEEDED(dev.d11_1->CreateComputeShader(code.code, code.size, nullptr, &cs)) && SUCCEEDED(dev.d11_1->CreateBuffer(&bd, &sizeData, &cbC)) &&
        (bd.ByteWidth = sizeof(S), SUCCEEDED(dev.d11_1->CreateBuffer(&bd, nullptr, &cbS))) && SUCCEEDED(dev.d11_1->CreateTexture2D(&od, nullptr, &out)) &&
        SUCCEEDED(dev.d11_1->CreateUnorderedAccessView(out.Get(), nullptr, &uav)) && SUCCEEDED(dev.d11_1->CreateSamplerState(&sd, &smp)) &&
        (od.Usage = D3D11_USAGE_STAGING, od.BindFlags = 0, od.CPUAccessFlags = D3D11_CPU_ACCESS_READ, SUCCEEDED(dev.d11_1->CreateTexture2D(&od, nullptr, &back)));
    if (!up) { std::printf("standin FAIL (no shared frame or D3D11 conversion on WARP)\n"); std::exit(2); }
    const auto convert = [&](ID3D11Texture2D* t, const S& s) {
        std::vector<uint32_t> px(size_t(w) * h); ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(dev.d11_1->CreateShaderResourceView(t, nullptr, &srv))) return px;
        ctx->UpdateSubresource(cbS.Get(), 0, nullptr, &s, 0, 0);
        ID3D11Buffer* cb[2] = {cbC.Get(), cbS.Get()};
        ctx->CSSetShader(cs.Get(), nullptr, 0); ctx->CSSetConstantBuffers(1, 2, cb); ctx->CSSetShaderResources(0, 1, srv.GetAddressOf());
        ctx->CSSetSamplers(0, 1, smp.GetAddressOf()); ctx->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
        ctx->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        ctx->CopyResource(back.Get(), out.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(back.Get(), 0, D3D11_MAP_READ, 0, &m))) {
            for (uint32_t y = 0; y < h; ++y) std::memcpy(px.data() + size_t(y) * w, static_cast<const char*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 4);
            ctx->Unmap(back.Get(), 0);
        }
        return px; };
    pm::hdr::CurveLimiter limiter; int worst = 0; float first = 0, gain = 0;
    for (int n = 0; n < 5; ++n) {   // a ramp in three colours, darker each frame: the limiter starts low and lets go slowly
        std::vector<uint8_t> px(size_t(w) * h * 4);
        uint32_t sums[4]{};
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
            uint8_t* p = &px[(size_t(y) * w + x) * 4]; const double fade = 1.0 - 0.02 * n;
            p[0] = uint8_t(x * 255 / (w - 1) * fade); p[1] = uint8_t(y * 255 / (h - 1) * fade); p[2] = uint8_t((x + y) * 255 / (w + h - 2) * fade); p[3] = 255;
            if (x % 8 != 4 || y % 8 != 4) continue;
            const double c[3] = {p[0] / 255.0, p[1] / 255.0, p[2] / 255.0}, l[3] = {std::pow(c[0], 2.2), std::pow(c[1], 2.2), std::pow(c[2], 2.2)};
            const auto luma = [](const double* v) { return 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2]; };
            const double Y = luma(l), s = std::max({l[0], l[1], l[2]}) / 3 + Y * 2 / 3, e = s > 1e-6 ? Y * std::pow(std::clamp((s - 0.3) / 0.7, 0.0, 1.0), 2.2) / s : 0;
            sums[0] += uint32_t(e * 1024 + 0.5); sums[1] += uint32_t(Y * 1024 + 0.5); sums[2] += uint32_t(luma(c) * 1024 + 0.5); ++sums[3];
        }
        if (!frame.put(px.data())) return false;
        uint32_t count = 0; PushCoreFrame o{}; o.kind = PUSHCORE_FRAME_REAL; o.pts100ns = int64_t(n) * 417083; auto lease = frame.g; const Finish f{k};
        if (r.e.handOut(r.frames, count, o, Lease{}, &lease, &f) != PUSHCORE_OK || r.e.flushCopies(r.frames) != PUSHCORE_OK || !dev.idle()) return false;
        gain = limiter.Gain(k.sdr); if (n == 1) first = gain;
        const auto want = convert(src.Get(), {w, h, 1, 1, 0, 0, 1, 1, {k.sdr.gamma, k.sdr.white, gain, k.sdr.t}, {k.sdr.p, k.sdr.mix, 0, 0}, {}});
        const auto got = convert(r.frames[0].texture, {w, h, 1, 0, 0, 0, 1, 0, {}, {}, {}});
        for (size_t i = 0; i < want.size(); ++i) for (int s = 0; s < 30; s += 10) worst = std::max(worst, std::abs(int(want[i] >> s & 1023) - int(got[i] >> s & 1023)));
        limiter.Take(sums, double(o.pts100ns) / 1e7, 0, k.sdr);
        if (r.e.presented(r.frames[0].lease, false) != PUSHCORE_OK) return false;
    }
    std::printf("sdr_curve: largest difference %d of 1023, limiter %.3f of %.3f, then %.3f\n", worst, first, k.sdr.gain, gain);
    return worst <= 2 && first < k.sdr.gain && gain > first;
}

// rows: name, what it checks (true = the promise holds)
struct Row { const char* name; std::function<bool()> run; };
const Row kRows[] = {
    // a read-back waits for a signal the context still has in its buffer: the wait sends it (a held frame merged at a route switch is signalled and nothing follows)
    {"sent_before_waited", [] {
         Warp dev; ComPtr<ID3D11Device5> d5; constexpr DWORD kMostMs = 2000;
         if (FAILED(dev.d11_1.As(&dev.d11)) || FAILED(dev.d11_1.As(&d5)) || !dev.player.open(dev.d11.Get()) || FAILED(d5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&dev.fence11)))) return false;
         { const auto c = dev.player.held(); if (FAILED(c->Signal(dev.fence11.Get(), ++dev.value11))) return false; }
         const bool there = dev.reached11(dev.value11, kMostMs); CloseHandle(dev.event11);
         return there && dev.sent11 == dev.value11;
     }},
    // an XeFG output handed out without a graph frame goes back to its producer exactly once on presented, undrawn when no context
    {"xefg_release", [] {
         Rig r;
         if (r.out(Lease{.xefgSlot = 0}) != PUSHCORE_OK || r.e.leaseCount() != 1) return false;
         return r.e.presented(r.last, false) == PUSHCORE_OK && r.calls.released == 1 && !r.calls.drawn && r.e.leaseCount() == 0;
     }},
    // a curve ring that cannot be made (here a 0-wide graph output the device refuses) asks the core to re-read the HDR info
    // exactly once, the frames still go out, the curve stays off
    {"curve_fail", [] {
         Warp dev; Rig r(&dev);
         r.view.w = 0; r.view.fmt = DXGI_FORMAT_R16G16B16A16_FLOAT; r.shape.hdrOut = true;
         pushmpc::hdrcurve::Constants k{}; k.on = true;
         auto* src = reinterpret_cast<ID3D12Resource*>(&k);   // never touched: the failed curve hands out without a copy
         const bool ok = r.out(Lease{.xefgSlot = 0}, &k, src) == PUSHCORE_OK && r.out(Lease{.xefgSlot = 1}, &k, src) == PUSHCORE_OK;
         return ok && r.calls.passOff == 1 && r.e.curveMode(&k) == -1 && r.e.leaseCount() == 2 &&
                r.gpu->error.find("egress ring texture") != std::string::npos;
     }},
    {"sdr_curve", SdrCurveMatches},
    {"grain_back", GrainBackMatches},
    {"vision", VisionMatches},
    {"filter_vision", FilterVisionMatches}, {"filter_vision_sdr", FilterVisionMatchesSdr},
    // a DIRECT egress build drops the graph frames opened before through the D3D11 open seam (one owner of the open map)
    {"direct_build", [] { Rig r; return r.e.build(true, false) == PUSHCORE_OK && r.own.forgot == 1; }},
    // a seek in COPY mode drops the graph frames the queued copies hold (between handOut and the flush); the host's output
    // stays out until presented, which frees its ring slot
    {"copy_seek", [] {
         Warp dev; Rig r(&dev);
         if (r.e.build(false, false) != PUSHCORE_OK) { std::printf("standin FAIL (COPY ring not made on WARP: %s)\n", r.gpu->error.c_str()); std::exit(2); }
         auto g = std::make_shared<veyra::pipeline::FrameLease>();
         const std::weak_ptr<veyra::pipeline::FrameLease> held = g;
         if (r.out(Lease{}, nullptr, nullptr, &g) != PUSHCORE_OK || held.expired()) return false;
         r.e.dropPending();
         return held.expired() && r.e.leaseCount() == 1 && r.e.presented(r.last, false) == PUSHCORE_OK && r.e.leaseCount() == 0;
     }},
    // the outflow's pass counts each valid generated frame it hands out toward the community self-tests: each graph flag alone,
    // 480 such frames through Outflow::pass record exactly its own test once (Calls), with its own words; the others count nothing
    {"selftest", [] {
         using C = CommunityState; using T = C::CommunityTest;
         const struct { bool C::* graph; T C::* test; const char* why; } kEach[] = {
             {&C::helixFgGraph, &C::helixFgTest, "HelixSR frame generation ran: 240 valid generated frames"},
             {&C::dmlVfgGraph, &C::dmlVfgTest, "DirectML VFG ran: 240 valid generated frames"},
             {&C::portGraph, &C::portTest, "DLSS-G ran on the community port: 240 valid generated frames"}};
         for (const auto& e : kEach) {
             Rig r;
             Flow f(r); auto& c = f.community; c.*e.graph = true;
             for (uint64_t i = 0; i < 2 * C::kPortSelfTestFrames; ++i) {
                 f.o.push(Flow::one(veyra::pipeline::FrameKind::Generated)); uint32_t n = 0;
                 if (f.o.pass(r.frames, 4, n) != PUSHCORE_OK || n != 1) return false;
             }
             const auto& got = f.calls.tests;
             const uint64_t others = c.helixFgTest.count + c.dmlVfgTest.count + c.portTest.count - (c.*e.test).count;
             if (got.size() != 1 || got[0].first != &(c.*e.test) || got[0].second != e.why || others != 0) return false;
         }
         return true;
     }},
    // the outflow's wait polls on (Again) while the COPY ring has room and stops (Stop) once the host holds the ring the next
    // frame goes into; its pass then hands out nothing, keeps the frame, and counts toward a self-test only frames handed out.
    // Once the host returns that slot, the next pass hands the same frame out (copied, flushed) and it counts exactly once
    {"outflow_ring_full", [] {
         Warp dev; Rig r(&dev);
         if (r.e.build(false, false) != PUSHCORE_OK) { std::printf("standin FAIL (COPY ring not made on WARP: %s)\n", r.gpu->error.c_str()); std::exit(2); }
         Flow f(r); f.community.portGraph = true;
         Batch b = Flow::one(veyra::pipeline::FrameKind::Generated); b.out.batch.frames[0].lease = dev.frame(r.view); f.o.push(std::move(b));
         if (f.o.wait(Clock::now()) != Outflow::Wait::Again) return false;
         uint64_t first = 0;   // the fill holding the slot the frame goes into
         for (int i = 0; i < 64; ++i) {
             auto g = std::make_shared<veyra::pipeline::FrameLease>();
             if (r.out(Lease{}, nullptr, nullptr, &g) == Egress::kHandoutFull) break;
             if (!first) first = r.last;
         }
         if (f.o.wait(Clock::now()) != Outflow::Wait::Stop) return false;
         for (int i = 0; i < 2; ++i) { uint32_t n = 0; if (f.o.pass(r.frames, 4, n) != PUSHCORE_OK || n != 0) return false; }
         if (f.o.pending() != 1 || f.community.portTest.count != r.stats.generated) return false;
         uint32_t n = 0, again = 0;
         const bool out = r.e.presented(first, false) == PUSHCORE_OK && f.o.pass(r.frames, 4, n) == PUSHCORE_OK && n == 1 &&
             r.frames[0].kind == PUSHCORE_FRAME_GENERATED && f.o.pass(r.frames, 4, again) == PUSHCORE_OK && again == 0;
         return dev.idle() && out && f.o.pending() == 0 && f.community.portTest.count == 1 && r.stats.generated == 1;
     }},
    // Intel VPL failing mid-stream (its start or its finish, with words): the core is told once with VPL's words, each real frame
    // still goes out, and VPL is not asked again once the core turned it off
    {"outflow_vpl_fail", [] {
         for (const auto where : {FakeVpl::Start, FakeVpl::Finish}) {
             Rig r;
             Flow f(r); f.vpl.on = true; f.vpl.fails = where;
             for (int i = 0; i < 2; ++i) {
                 f.o.push(Flow::one(veyra::pipeline::FrameKind::Real)); uint32_t n = 0;
                 if (f.o.pass(r.frames, 4, n) != PUSHCORE_OK || n != 1 || r.frames[0].kind != PUSHCORE_FRAME_REAL) return false;
             }
             const std::vector<std::string> want{where == FakeVpl::Start ? "start broke" : "finish broke"};
             if (f.calls.vplFailed != want || f.vpl.starts != 1) return false;
         }
         return true;
     }},
    // a frame whose fence belongs to a removed device: the outflow's wait reports the device lost
    {"outflow_lost", [] {
         ComPtr<ID3D12Device> d; ComPtr<ID3D12Device5> d5; ComPtr<ID3D12Fence> fence;
         const auto a = WarpAdapter();
         if (!a || FAILED(D3D12CreateDevice(a.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d))) || FAILED(d.As(&d5)) ||
             FAILED(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) { std::printf("standin FAIL (no WARP D3D12 device)\n"); std::exit(2); }
         d5->RemoveDevice();
         Rig r; Flow f(r);
         Batch b = Flow::one(veyra::pipeline::FrameKind::Real);
         b.out.batch.frames[0].lease->readyFenceObject = fence; b.out.batch.frames[0].lease->readyFence = 1;
         f.o.push(std::move(b));
         return f.o.wait(Clock::now()) == Outflow::Wait::Lost;
     }},
};
}  // namespace

LOGIC_MODULE(egress) {
    veyra::Logger::instance().setConsoleEnabled(false);
    for (const auto& row : kRows) CHECK_MSG(row.run(), "%s", row.name);
    bool all = true;   // the rows again, last first: each row owns its device and units, so no order matters
    for (auto r = std::rbegin(kRows); r != std::rend(kRows); ++r) all = r->run() && all;
    CHECK_MSG(all, "reverse_order");
}
