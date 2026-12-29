// core-nvidia-vfx, the base's side: veyra::pipeline::VfgBackend and VfxSrBackend as the engine's graph and the core know them, on the part
// (method_host.h).
#include "pushmpc/method_host.h"
#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/pipeline/PushMpcCutGuard.h"
#include "veyra/pipeline/VfgBackend.h"
#include "veyra/pipeline/VfxSrBackend.h"

using namespace pushmpc::parts;

namespace veyra::pipeline {
namespace {
constexpr char kPart[] = "core-nvidia-vfx", kVfg[] = "nvidia.vfg", kSr[] = "nvidia.vsr";
constexpr int kNoStrength = -999;   // what setStrength answers when the maker's files have no strength, or nothing is open
bool probed(const char* id, const std::wstring& runtimeRoot, uint32_t flag) {
    PmOpen o = openOf(nullptr, nullptr);
    o.runtimeDir = runtimeRoot.c_str();
    return pushmpc::parts::probed(method(kPart, id), o).flags & flag;
}
PmOpen asked(gfx::D3D12DeviceContext& context, const std::wstring& runtimeRoot, unsigned width, unsigned height, DXGI_FORMAT format, unsigned quality) {
    PmOpen o = openOf(context.device(), context.directQueue());
    o.runtimeDir = runtimeRoot.c_str(); o.vendorId = context.adapter().vendorId; o.deviceId = context.adapter().deviceId;
    o.width = width; o.height = height; o.format = format; o.quality = quality;
    return o;
}
PmStep made(unsigned parity, unsigned sub, unsigned multiplier, uint32_t flags) {
    PmStep s = stepOf();
    s.parity = parity; s.sub = sub; s.multiplier = multiplier; s.flags = flags;
    return s;
}
uint32_t how(bool reset, bool fast, bool mixed) { return (reset ? PM_STEP_RESET : 0) | (fast ? PM_STEP_SECOND_MODEL : 0) | (mixed ? PM_STEP_MIXED : 0); }
}  // namespace

// ---- Video Frame Generation
struct VfgBackend::Impl { Open open{kPart, kVfg}; };
VfgBackend::VfgBackend() : impl_(std::make_unique<Impl>()) {}
VfgBackend::~VfgBackend() = default;
void VfgBackend::shutdown() { impl_->open.close(); }
bool VfgBackend::runtimeAvailable(const std::wstring& runtimeRoot) { return probed(kVfg, runtimeRoot, PM_PROBE_RUNS); }
bool VfgBackend::cudaProcessPoisoned() { return probed(kVfg, {}, PM_PROBE_POISONED); }
bool VfgBackend::initialize(gfx::D3D12DeviceContext& context, const std::wstring& runtimeRoot, unsigned width, unsigned height, DXGI_FORMAT format, unsigned multiplier,
                            unsigned quality, bool asynchronousSubmission, bool fastFallback, unsigned mediumFlowResolution, unsigned highFlowResolution) {
    PmOpen o = asked(context, runtimeRoot, width, height, format, quality);
    o.multiplier = multiplier; o.flowMedium = mediumFlowResolution; o.flowHigh = highFlowResolution;
    o.flags = (asynchronousSubmission ? PM_OPEN_ASYNC : 0) | (fastFallback ? PM_OPEN_SECOND_MODEL : 0);
    return impl_->open.open(o) == PM_DONE;
}
bool VfgBackend::capture(ID3D12GraphicsCommandList* list, ID3D12Resource* texture, unsigned parity, CaptureMode mode, ID3D12Resource* testTexture) {
    PmStep s = stepOf(list);
    s.in[PM_IN_CURRENT] = texture; s.in[PM_IN_TEST] = testTexture; s.parity = parity;
    s.flags = mode == CaptureMode::HistoryOnly ? PM_STEP_HISTORY_ONLY : mode == CaptureMode::ResetPair ? PM_STEP_RESET : 0;
    return impl_->open.recordIn(s) == PM_DONE;
}
bool VfgBackend::refreshInputRegion(ID3D12GraphicsCommandList* list, ID3D12Resource* texture, unsigned parity, const D3D12_BOX& box) {
    return impl_->open.recordBox(boxOf(list, texture, parity, box)) == PM_DONE;
}
bool VfgBackend::generate(unsigned parity, unsigned subframe, unsigned multiplier, bool reset, bool fast, bool mixedFallback) {
    return impl_->open.run(made(parity, subframe, multiplier, how(reset, fast, mixedFallback))) == PM_DONE;
}
bool VfgBackend::enqueueGenerate(unsigned parity, unsigned subframe, unsigned multiplier, bool reset, bool fast, uint64_t& token, bool mixedFallback) {
    return impl_->open.run(made(parity, subframe, multiplier, how(reset, fast, mixedFallback)), &token) == PM_DONE;
}
bool VfgBackend::generateAt(unsigned parity, float t, unsigned subframe) {
    PmStep s = made(parity, subframe, 0, PM_STEP_ANY_TIME);
    s.t = t;
    return impl_->open.run(s) == PM_DONE;
}
bool VfgBackend::waitCompletion(uint64_t token) { return impl_->open.join(token) == PM_DONE; }
VfgBackend::SubmissionState VfgBackend::submissionState(unsigned slot) const {
    const int32_t s = impl_->open.slotState(slot);
    return s == PM_DONE ? SubmissionState::Succeeded : s == PM_PENDING ? SubmissionState::Pending : SubmissionState::Failed;
}
bool VfgBackend::copyOutput(ID3D12GraphicsCommandList* list, ID3D12Resource* texture, unsigned slot) {
    PmStep s = stepOf(list);
    s.out = texture; s.slot = slot;
    return impl_->open.recordOut(s) == PM_DONE;
}
bool VfgBackend::created() const { return impl_->open.state().flags & PM_STATE_READY; }
bool VfgBackend::fastReady() const { return impl_->open.state().flags & PM_STATE_SECOND_MODEL; }
bool VfgBackend::adaMediumMemoryFault() const { return impl_->open.state().flags & PM_STATE_MEMORY_FAULT; }
int64_t VfgBackend::cudaRunStartHost100ns() const { return impl_->open.state().runStart100ns; }
unsigned VfgBackend::maxMultiplier() const { return impl_->open.state().multiplier; }
ID3D12Resource* VfgBackend::shotChangeResults() const { return impl_->open.state().pairResult; }
CutGuard* VfgBackend::cutGuard() { return static_cast<CutGuard*>(impl_->open.state().pairTest); }   // the base's own, opened through pairOpen

// ---- the Video Effects upscaler
struct VfxSrBackend::Impl { Open open{kPart, kSr}; };
VfxSrBackend::VfxSrBackend() : impl_(std::make_unique<Impl>()) {}
VfxSrBackend::~VfxSrBackend() = default;
void VfxSrBackend::shutdown() { impl_->open.close(); }
bool VfxSrBackend::runtimeAvailable(const std::wstring& runtimeRoot) { return probed(kSr, runtimeRoot, PM_PROBE_RUNS); }
bool VfxSrBackend::initialize(gfx::D3D12DeviceContext& context, const std::wstring& runtimeRoot, unsigned inputWidth, unsigned inputHeight, unsigned outputWidth,
                              unsigned outputHeight, unsigned qualityLevel, bool tenBit) {
    PmOpen o = asked(context, runtimeRoot, inputWidth, inputHeight, tenBit ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM, qualityLevel);
    o.outWidth = outputWidth; o.outHeight = outputHeight;
    return impl_->open.open(o) == PM_DONE;
}
bool VfxSrBackend::created() const { return impl_->open.state().flags & PM_STATE_READY; }
int VfxSrBackend::setStrength(float strength) {
    if (!impl_->open) return kNoStrength;
    impl_->open.set(PM_SET_STRENGTH, strength);
    return impl_->open.state().code;
}
bool VfxSrBackend::copyIn(ID3D12GraphicsCommandList* list, ID3D12Resource* texture) {
    PmStep s = stepOf(list);
    s.in[PM_IN_CURRENT] = texture;
    return impl_->open.recordIn(s) == PM_DONE;
}
bool VfxSrBackend::run(ID3D12CommandQueue* queue) {
    PmStep s = stepOf();
    s.queue = queue;   // a model kept from the last graph runs on the next one's queue
    return queue && impl_->open.run(s) == PM_DONE;
}
bool VfxSrBackend::copyOut(ID3D12GraphicsCommandList* list, ID3D12Resource* texture) {
    PmStep s = stepOf(list);
    s.out = texture;
    return impl_->open.recordOut(s) == PM_DONE;
}

}  // namespace veyra::pipeline
