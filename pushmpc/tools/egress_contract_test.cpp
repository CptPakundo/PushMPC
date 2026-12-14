// egress_contract_test: the egress's boundary contract (engine/src/stages/egress.h) against a fake graph view and a recording
// Calls, a device only where a row needs one (WARP, no GPU): one row per promise the egress makes the core, a fresh Egress per
// row. Prints "<row> PASS|FAIL"; exit 1 on a FAIL, exit 2 ("standin FAIL") when the software device is not there.
#include "engine/src/stages/egress.h"
#include "veyra/Log.h"
#include <cstdio>
#include <cstdlib>
#include <dxgi1_4.h>
#include <functional>

using namespace pushmpc::core;

namespace {
// the software device stand-in, made once: D3D11 and D3D12 on Windows' WARP adapter, D3D12 by its LUID under the engine's
// PUSHMPC_TEST_WARP=1 (as pushcore_gpu_harness --adapter warp); no fences or ring (no row signals or flushes)
GpuWork& warp() {
    static GpuWork* g = nullptr;
    if (g) return *g;
    g = new GpuWork;   // kept to the end of the process (no teardown order against the engine's statics)
    ComPtr<IDXGIFactory4> f; ComPtr<IDXGIAdapter1> a; DXGI_ADAPTER_DESC1 d{}; ComPtr<ID3D11Device> d11;
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_1;
    veyra::gfx::DeviceContextDesc dd; dd.commandSlotCount = 1; veyra::Status st = veyra::Status::Ok;
    SetEnvironmentVariableW(L"PUSHMPC_TEST_WARP", L"1");
    const bool up = SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) && SUCCEEDED(f->EnumWarpAdapter(IID_PPV_ARGS(&a))) && SUCCEEDED(a->GetDesc1(&d)) &&
        SUCCEEDED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &d11, nullptr, nullptr)) && SUCCEEDED(d11.As(&g->d11_1)) &&
        (dd.requiredLuid = (uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart, g->ctx.initialize(dd, st));
    if (!up) { std::printf("standin FAIL (no WARP D3D11 + D3D12 pair)\n"); std::exit(2); }
    return *g;
}

struct FakeGraph final : GraphView {
    DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM; uint32_t w = 64;
    bool on() const override { return true; }
    uint32_t width() const override { return w; }
    uint32_t height() const override { return 32; }
    DXGI_FORMAT format() const override { return fmt; }
    void pool(std::vector<ID3D12Resource*>& r) const override { r.clear(); }
    void presented(uint32_t, ID3D12Fence*, uint64_t) const override {}
};
struct Record final : Egress::Calls {
    int released = 0, curveOff = 0; bool drawn = true;
    void egressReleased(const Lease&, bool d) override { ++released; drawn = d; }
    void egressCurveOff() override { ++curveOff; }
};
struct Rig {
    FakeGraph view; Record calls; GpuWork own; GpuWork* gpu; PlaybackShape shape; PushCoreStats stats{};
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
         Rig r(&warp());
         r.gpu->error.clear();
         r.view.w = 0; r.view.fmt = DXGI_FORMAT_R16G16B16A16_FLOAT; r.shape.hdrOut = true;
         pushmpc::hdrcurve::Constants k{}; k.on = true;
         auto* src = reinterpret_cast<ID3D12Resource*>(&k);   // never touched: the failed curve hands out without a copy
         const bool ok = r.out(Lease{.xefgSlot = 0}, &k, src) == PUSHCORE_OK && r.out(Lease{.xefgSlot = 1}, &k, src) == PUSHCORE_OK;
         return ok && r.calls.curveOff == 1 && r.e.curveMode(&k) == -1 && r.e.leaseCount() == 2 &&
                r.gpu->error.find("egress ring texture") != std::string::npos;
     }},
    // a seek in COPY mode drops the graph frames the queued copies hold (between handOut and the flush); the host's output
    // stays out until presented, which frees its ring slot
    {"copy_seek", [] {
         Rig r(&warp());
         if (r.e.build(false, false) != PUSHCORE_OK) { std::printf("standin FAIL (COPY ring not made on WARP: %s)\n", r.gpu->error.c_str()); std::exit(2); }
         auto g = std::make_shared<veyra::pipeline::FrameLease>();
         const std::weak_ptr<veyra::pipeline::FrameLease> held = g;
         if (r.out(Lease{}, nullptr, nullptr, &g) != PUSHCORE_OK || held.expired()) return false;
         r.e.dropPending();
         return held.expired() && r.e.leaseCount() == 1 && r.e.presented(r.last, nullptr) == PUSHCORE_OK && r.e.leaseCount() == 0;
     }},
};
}  // namespace

int main() {
    veyra::Logger::instance().setConsoleEnabled(false);
    int failed = 0;
    for (const auto& row : kRows) {
        const bool ok = row.run();
        std::printf("%s %s\n", row.name, ok ? "PASS" : "FAIL");
        failed += !ok;
    }
    std::printf("egress contract: %d of %zu rows failed\n", failed, std::size(kRows));
    return failed ? 1 : 0;
}
