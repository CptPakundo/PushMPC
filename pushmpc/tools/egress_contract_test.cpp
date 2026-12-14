// egress_contract_test: the egress's boundary contract (engine/src/stages/egress.h) against a fake graph view and a recording
// Calls, no device: one row per promise the egress makes the core, a fresh Egress per row. Prints "<row> PASS|FAIL"; exit 1 on a FAIL.
#include "engine/src/stages/egress.h"
#include "veyra/Log.h"
#include <cstdio>
#include <cstdlib>
#include <functional>

using namespace pushmpc::core;

namespace {
struct FakeGraph final : GraphView {
    DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    bool on() const override { return true; }
    uint32_t width() const override { return 64; }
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
    FakeGraph view; Record calls; GpuWork gpu; PlaybackShape shape; PushCoreStats stats{};
    Egress e;
    Rig() { e.reads({&calls, &gpu, &view, &shape, &stats, nullptr, nullptr, nullptr}); }
    int out(Lease l, const pushmpc::hdrcurve::Constants* k = nullptr, ID3D12Resource* src = nullptr) {
        uint32_t n = 0; PushCoreFrame o{};
        const int rc = e.handOut(frames, n, o, std::move(l), nullptr, k, src);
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
    // a curve ring that cannot be made asks the core to re-read the HDR info exactly once, the frames still go out, the curve stays off
    {"curve_fail", [] {
         Rig r;
         _putenv_s("PUSHMPC_TEST_CURVE_FAIL", "1");
         r.view.fmt = DXGI_FORMAT_R16G16B16A16_FLOAT; r.shape.hdrOut = true;
         pushmpc::hdrcurve::Constants k{}; k.on = true;
         auto* src = reinterpret_cast<ID3D12Resource*>(&k);   // never touched: the failed curve hands out without a copy
         const bool ok = r.out(Lease{.xefgSlot = 0}, &k, src) == PUSHCORE_OK && r.out(Lease{.xefgSlot = 1}, &k, src) == PUSHCORE_OK;
         _putenv_s("PUSHMPC_TEST_CURVE_FAIL", "");
         return ok && r.calls.curveOff == 1 && r.e.curveMode(&k) == -1 && r.e.leaseCount() == 2;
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
