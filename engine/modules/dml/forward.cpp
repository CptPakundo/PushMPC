// core-dml, the base's side: veyra::pipeline::VfgAmdDmlBackend and veyra::gfx::RifeDmlBackend as the engine's graph and the core know them,
// on the part (method_host.h). Not here: the folder and file searches only Veyra's own settings pages ask (find*, runtimeDirectory,
// downloadRoot) and RIFE's slot calls, which nobody makes.
#include "base/env.h"
#include "engine/src/part_methods.h"
#include "pushmpc/method_host.h"
#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/gfx/RifeDmlBackend.h"
#include "veyra/pipeline/VfgAmdDmlBackend.h"
#include <exception>

using namespace pushmpc::parts;

namespace {
constexpr char kPart[] = "core-dml", kVfg[] = "nvidia.vfg", kRife[] = "veyra.rife";
PmProbe probed(const char* id, const PmOpen& what) { return pushmpc::parts::probed(method(kPart, id), what); }
bool vfgHas(uint32_t flag, const std::wstring& runtimeRoot = {}, uint32_t quality = 2) {
    PmOpen o = openOf(nullptr, nullptr);
    o.runtimeDir = runtimeRoot.c_str(); o.quality = quality;
    return probed(kVfg, o).flags & flag;
}
bool rifeHas(uint32_t flag) { return probed(kRife, openOf(nullptr, nullptr)).flags & flag; }
PmStep made(unsigned sub, unsigned multiplier) { PmStep s = stepOf(); s.sub = sub; s.multiplier = multiplier; return s; }
}  // namespace

// ---- NVIDIA's frame generation network through DirectML
namespace veyra::pipeline {
struct VfgAmdDmlBackend::Impl { Open open{kPart, kVfg}; };
VfgAmdDmlBackend::VfgAmdDmlBackend() : impl_(std::make_unique<Impl>()) {}
VfgAmdDmlBackend::~VfgAmdDmlBackend() = default;
void VfgAmdDmlBackend::shutdown() { impl_->open.close(); }
bool VfgAmdDmlBackend::compiledIn() { return vfgHas(PM_PROBE_BUILT); }
bool VfgAmdDmlBackend::dmlRuntimeAvailable() { return vfgHas(PM_PROBE_RUNTIME); }
bool VfgAmdDmlBackend::dmlRuntimeAvailable(const std::wstring& runtimeRoot) { return vfgHas(PM_PROBE_RUNTIME, runtimeRoot); }
bool VfgAmdDmlBackend::modelDllAvailable(const std::wstring& runtimeRoot) { return vfgHas(PM_PROBE_MODEL, runtimeRoot); }
bool VfgAmdDmlBackend::shadersAvailable() { return vfgHas(PM_PROBE_SHADERS); }
bool VfgAmdDmlBackend::mediumShadersAvailable() { return vfgHas(PM_PROBE_SHADERS, {}, 1); }
bool VfgAmdDmlBackend::runtimeAvailable(const std::wstring& runtimeRoot) { return vfgHas(PM_PROBE_RUNS, runtimeRoot); }
bool VfgAmdDmlBackend::mediumRuntimeAvailable(const std::wstring& runtimeRoot) { return vfgHas(PM_PROBE_MEDIUM, runtimeRoot); }
pushmpc_dmlvfg::Knobs VfgAmdDmlBackend::dmlVfgKnobs() {   // the part reads the same two (its VfgAmdDmlBackend.cpp)
    return {gScore.method == known(kPart, kVfg), pm_env_wstr(L"PUSHMPC_TEST_WARP") == L"1"};
}
uint64_t VfgAmdDmlBackend::estimatedVramBytes(uint32_t width, uint32_t height, uint32_t flowResolution, uint32_t quality) {
    PmOpen o = openOf(nullptr, nullptr);
    o.width = width; o.height = height; o.flowHigh = flowResolution; o.quality = quality;
    return probed(kVfg, o).videoBytes;
}
bool VfgAmdDmlBackend::initialize(gfx::D3D12DeviceContext& context, ID3D12CommandQueue* queue, const std::wstring& runtimeRoot, unsigned width, unsigned height,
                                  DXGI_FORMAT format, unsigned multiplier, unsigned flowResolution, unsigned quality) {
    PmOpen o = openOf(context.device(), queue);
    o.runtimeDir = runtimeRoot.c_str(); o.vendorId = context.adapter().vendorId; o.deviceId = context.adapter().deviceId;
    o.width = width; o.height = height; o.format = format; o.multiplier = multiplier; o.flowHigh = flowResolution; o.quality = quality;
    o.flags = pushMpcNoNativeVfg_ ? PM_OPEN_NO_NATIVE : 0;
    return impl_->open.open(o) == PM_DONE;
}
bool VfgAmdDmlBackend::created() const { return impl_->open.state().flags & PM_STATE_READY; }
bool VfgAmdDmlBackend::hasPair() const { return impl_->open.state().flags & PM_STATE_HAS_PAIR; }
bool VfgAmdDmlBackend::failed() const { return impl_->open.state().flags & PM_STATE_FAILED; }
ID3D12Resource* VfgAmdDmlBackend::shotChangeResults() const { return impl_->open.state().pairResult; }
void VfgAmdDmlBackend::setNativeCutTest(bool on) { impl_->open.set(PM_SET_PAIR_TEST, on); }
void VfgAmdDmlBackend::reset() { impl_->open.reset(); }
bool VfgAmdDmlBackend::capture(ID3D12GraphicsCommandList* list, ID3D12Resource* texture, unsigned parity, CaptureMode mode) {
    PmStep s = stepOf(list);
    s.in[PM_IN_CURRENT] = texture; s.parity = parity;
    s.flags = mode == CaptureMode::HistoryOnly ? PM_STEP_HISTORY_ONLY : mode == CaptureMode::ResetPair ? PM_STEP_RESET : 0;
    return impl_->open.recordIn(s) == PM_DONE;
}
bool VfgAmdDmlBackend::refreshInputRegion(ID3D12GraphicsCommandList* list, ID3D12Resource* texture, unsigned parity, const D3D12_BOX& box) {
    return impl_->open.recordBox(boxOf(list, texture, parity, box)) == PM_DONE;
}
bool VfgAmdDmlBackend::generate(unsigned parity, unsigned subframe, unsigned multiplier, bool reset, const std::function<void()>& checkpoint) {
    struct Call { const std::function<void()>& f; std::exception_ptr thrown; } call{checkpoint, {}};   // an exception waits here: none may cross the part
    PmStep s = made(subframe, multiplier);
    s.parity = parity; s.flags = reset ? PM_STEP_RESET : 0;
    if (checkpoint) {
        s.checkpointUser = &call;
        s.checkpoint = [](void* user) {
            auto& c = *static_cast<Call*>(user);
            try { if (!c.thrown) c.f(); } catch (...) { c.thrown = std::current_exception(); }
        };
    }
    const bool ran = impl_->open.run(s) == PM_DONE;
    if (call.thrown) std::rethrow_exception(call.thrown);
    return ran;
}
bool VfgAmdDmlBackend::copyOutput(ID3D12GraphicsCommandList* list, ID3D12Resource* outputTexture, unsigned parity, bool reset, ID3D12Resource* hudLayout) {
    PmStep s = stepOf(list);
    s.out = outputTexture; s.in[PM_IN_HUD_LAYOUT] = hudLayout; s.parity = parity; s.flags = reset ? PM_STEP_RESET : 0;
    return impl_->open.recordOut(s) == PM_DONE;
}
}  // namespace veyra::pipeline

// ---- RIFE
namespace veyra::gfx {
struct RifeDmlBackend::Impl {
    Open open{kPart, kRife};
    std::string model;
};
RifeDmlBackend::RifeDmlBackend() : p_(std::make_unique<Impl>()) {}
RifeDmlBackend::~RifeDmlBackend() = default;
void RifeDmlBackend::shutdown() { p_->open.close(); p_->model.clear(); }
bool RifeDmlBackend::compiledIn() { return rifeHas(PM_PROBE_BUILT); }
bool RifeDmlBackend::runtimeInstalled() { return rifeHas(PM_PROBE_RUNTIME); }
uint64_t RifeDmlBackend::estimatedVramBytes(uint32_t width, uint32_t height, unsigned multiplier) {
    PmOpen o = openOf(nullptr, nullptr);
    o.width = width; o.height = height; o.multiplier = multiplier;
    return probed(kRife, o).videoBytes;
}
bool RifeDmlBackend::initialize(ID3D12Device* device, ID3D12CommandQueue* queue, uint32_t width, uint32_t height, DXGI_FORMAT format, unsigned multiplier) {
    PmOpen o = openOf(device, queue);
    o.width = width; o.height = height; o.format = format; o.multiplier = multiplier;
    const bool opened = p_->open.open(o) == PM_DONE;
    p_->model = p_->open.state().version;
    return opened;
}
bool RifeDmlBackend::ready() const { return p_->open.state().flags & PM_STATE_READY; }
bool RifeDmlBackend::hasPair() const { return p_->open.state().flags & PM_STATE_HAS_PAIR; }
const std::string& RifeDmlBackend::modelName() const { return p_->model; }
void RifeDmlBackend::setNativeCutTest(bool on) { p_->open.set(PM_SET_PAIR_TEST, on); }
void RifeDmlBackend::reset() { p_->open.reset(); }
bool RifeDmlBackend::capture(ID3D12GraphicsCommandList* list, ID3D12Resource* color) {
    PmStep s = stepOf(list);
    s.in[PM_IN_CURRENT] = color;
    return p_->open.recordIn(s) == PM_DONE;
}
bool RifeDmlBackend::generate(unsigned sub, unsigned of) { return p_->open.run(made(sub, of)) == PM_DONE; }
bool RifeDmlBackend::copyOutput(ID3D12GraphicsCommandList* list, ID3D12Resource* output, unsigned sub, unsigned of) {
    PmStep s = made(sub, of);
    s.list = list; s.out = output;
    return p_->open.recordOut(s) == PM_DONE;
}
}  // namespace veyra::gfx
