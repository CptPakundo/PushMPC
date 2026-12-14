// egress_contract_test: the boundary contracts of the egress (engine/src/stages/egress.h) and the outflow (outflow.h) against a
// fake graph view and recording Calls, a device of its own only where a row needs one (WARP, no GPU): one row per promise a unit makes the
// core, fresh units per row. Prints "<row> PASS|FAIL"; exit 1 on a FAIL, exit 2 ("standin FAIL") when the software device is not there.
#include "engine/src/stages/outflow.h"
#include "pushmpc/tools/warp_adapter.h"   // the one WARP pick (as pushcore_gpu_harness --adapter warp)
#include "veyra/Log.h"
#include <cstdio>
#include <cstdlib>
#include <functional>

using namespace pushmpc::core;

namespace {
// the software device stand-in, one per row that needs one: D3D11 and D3D12 on Windows' WARP adapter (warp_adapter.h), D3D12 by
// its LUID; no fences or ring (no row signals or flushes). It goes with its row: D3D12 keeps one device per adapter while any
// reference lives, so a row that removes its device leaves the next row a fresh one (the rows hold in any order: reverse_order)
struct Warp final : GpuWork {
    Warp() {
        ComPtr<ID3D11Device> dev; const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_1;
        veyra::gfx::DeviceContextDesc dd; dd.commandSlotCount = 1; veyra::Status st = veyra::Status::Ok;
        uint64_t luid = 0; const auto a = WarpAdapter(&luid);
        const bool up = a && SUCCEEDED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &dev, nullptr, nullptr)) &&
            SUCCEEDED(dev.As(&d11_1)) && (dd.requiredLuid = luid, ctx.initialize(dd, st));
        if (!up) { std::printf("standin FAIL (no WARP D3D11 + D3D12 pair)\n"); std::exit(2); }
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
    int released = 0, curveOff = 0; bool drawn = true;
    void egressReleased(const Lease&, bool d) override { ++released; drawn = d; }
    void egressCurveOff() override { ++curveOff; }
};
// DIRECT without a device: every graph frame stands opened in D3D11 (no texture: no row draws it)
struct NoDevice final : GpuWork {
    int forgot = 0;   // the egress drops the opened frames through the seam, never the map itself
    bool direct(ID3D12Resource*, ID3D11Texture2D*& t) override { t = nullptr; return true; }
    void forget() override { ++forgot; }
};
struct Rig {
    FakeGraph view; Record calls; NoDevice own; GpuWork* gpu; PlaybackShape shape; PushCoreStats stats{};
    Egress e;
    explicit Rig(GpuWork* g = nullptr) : gpu(g ? g : &own) { e.reads({&calls, gpu, &view, &shape, &stats, nullptr, nullptr, nullptr}); }
    int out(Lease l, const pushmpc::hdrcurve::Constants* k = nullptr, ID3D12Resource* src = nullptr,
            std::shared_ptr<veyra::pipeline::FrameLease>* graph = nullptr) {
        uint32_t n = 0; PushCoreFrame o{};
        const int rc = e.handOut(frames, n, o, std::move(l), graph, k, src);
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
    bool vplStart(ID3D12Resource*, uint64_t, bool, std::string& why) override { ++starts; if (fails == Start) why = "start broke"; return fails != Start; }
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

// rows: name, what it checks (true = the promise holds)
struct Row { const char* name; std::function<bool()> run; };
const Row kRows[] = {
    // an XeFG output handed out without a graph frame goes back to its producer exactly once on presented, undrawn when no context
    {"xefg_release", [] {
         Rig r;
         if (r.out(Lease{.xefgSlot = 0}) != PUSHCORE_OK || r.e.leaseCount() != 1) return false;
         return r.e.presented(r.last, nullptr) == PUSHCORE_OK && r.calls.released == 1 && !r.calls.drawn && r.e.leaseCount() == 0;
     }},
    // a curve ring that cannot be made (here a 0-wide graph output the device refuses) asks the core to re-read the HDR info
    // exactly once, the frames still go out, the curve stays off
    {"curve_fail", [] {
         Warp dev; Rig r(&dev);
         r.view.w = 0; r.view.fmt = DXGI_FORMAT_R16G16B16A16_FLOAT; r.shape.hdrOut = true;
         pushmpc::hdrcurve::Constants k{}; k.on = true;
         auto* src = reinterpret_cast<ID3D12Resource*>(&k);   // never touched: the failed curve hands out without a copy
         const bool ok = r.out(Lease{.xefgSlot = 0}, &k, src) == PUSHCORE_OK && r.out(Lease{.xefgSlot = 1}, &k, src) == PUSHCORE_OK;
         return ok && r.calls.curveOff == 1 && r.e.curveMode(&k) == -1 && r.e.leaseCount() == 2 &&
                r.gpu->error.find("egress ring texture") != std::string::npos;
     }},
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
         return held.expired() && r.e.leaseCount() == 1 && r.e.presented(r.last, nullptr) == PUSHCORE_OK && r.e.leaseCount() == 0;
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
    // frame goes into; its pass then hands out nothing, keeps the frame, and counts toward a self-test only frames handed out
    {"outflow_ring_full", [] {
         Warp dev; Rig r(&dev);
         if (r.e.build(false, false) != PUSHCORE_OK) { std::printf("standin FAIL (COPY ring not made on WARP: %s)\n", r.gpu->error.c_str()); std::exit(2); }
         Flow f(r); f.community.portGraph = true; f.o.push(Flow::one(veyra::pipeline::FrameKind::Generated));
         if (f.o.wait(Clock::now()) != Outflow::Wait::Again) return false;
         for (int i = 0; i < 64; ++i) {
             auto g = std::make_shared<veyra::pipeline::FrameLease>();
             if (r.out(Lease{}, nullptr, nullptr, &g) == Egress::kHandoutFull) break;
         }
         if (f.o.wait(Clock::now()) != Outflow::Wait::Stop) return false;
         for (int i = 0; i < 2; ++i) { uint32_t n = 0; if (f.o.pass(r.frames, 4, n) != PUSHCORE_OK || n != 0) return false; }
         return f.o.pending() == 1 && f.community.portTest.count == r.stats.generated;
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

int main() {
    veyra::Logger::instance().setConsoleEnabled(false);
    int failed = 0;
    const auto report = [&](const char* name, bool ok) { std::printf("%s %s\n", name, ok ? "PASS" : "FAIL"); failed += !ok; };
    for (const auto& row : kRows) report(row.name, row.run());
    bool all = true;   // the rows again, last first: each row owns its device and units, so no order matters
    for (auto r = std::rbegin(kRows); r != std::rend(kRows); ++r) all = r->run() && all;
    report("reverse_order", all);
    std::printf("egress contract: %d of %zu rows failed\n", failed, std::size(kRows) + 1);
    return failed ? 1 : 0;
}
