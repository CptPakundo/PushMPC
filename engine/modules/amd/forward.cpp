// core-amd, the base's side: AMD's five backend classes as the engine's graph knows them, on the part (method_host.h), and the choice of
// who runs in the graph's FSR slot (upscaler.h).
#include "engine/modules/amd/upscaler.h"
#include "engine/src/part_methods.h"
#include "veyra/RuntimePaths.h"
#include "veyra/gfx/AmfFrcBackend.h"
#include "veyra/gfx/AmfVideoSrBackend.h"
#include "veyra/gfx/Fsr4SrBackend.h"
#include "veyra/gfx/FsrFgPresenter.h"
#include "veyra/gfx/FsrSrBackend.h"
#include <optional>
#include <string>
#include <utility>

using namespace pushmpc::parts;

namespace { constexpr char kPart[] = "core-amd"; }
namespace pushmpc::amd {
namespace { thread_local const Upscaler* named = nullptr; }
UseUpscaler::UseUpscaler(Upscaler u) : mine_(std::move(u)), before_(named) { named = &mine_; }
UseUpscaler::~UseUpscaler() { named = before_; }
std::filesystem::path fidelityFxFolder() { return veyra::runtime::localDataDirectory() / L"amd" / L"fidelityfx"; }
}  // namespace pushmpc::amd

namespace veyra::gfx {
namespace {
PmStep stepTo(ID3D12GraphicsCommandList* list, ID3D12Resource* current, ID3D12Resource* motion, ID3D12Resource* depth, ID3D12Resource* out, bool reset, float frameMs) {
    PmStep s = stepOf(list);
    s.in[PM_IN_CURRENT] = current; s.in[PM_IN_MOTION] = motion; s.in[PM_IN_DEPTH] = depth; s.out = out;
    s.flags = reset ? PM_STEP_RESET : 0; s.frameMs = frameMs;
    return s;
}

// a temporal upscaler as the graph counts it
struct Slot {
    std::optional<Open> open;
    uint64_t done = 0, failed = 0;
    std::string version;

    bool start(const pushmpc::amd::Upscaler& who, ID3D12Device* device, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH, bool hdr, uint32_t variant) {
        if (open && *open) return true;
        const std::wstring folder = (who.folder.empty() ? pushmpc::amd::fidelityFxFolder() : who.folder).wstring();
        PmOpen o = openOf(device, nullptr);
        o.width = w; o.height = h; o.outWidth = outW; o.outHeight = outH; o.flags = hdr ? PM_OPEN_HDR : 0;
        o.variant = variant; o.quality = who.quality; o.runtimeDir = folder.c_str();
        if (who.part) open.emplace(*who.part, who.method); else open.emplace(kPart, who.method);
        if (open->open(o) != PM_DONE) { open.reset(); return false; }
        version = open->state().version;
        return true;
    }
    bool step(PmStep s, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH, float strength) {
        if (!open) return false;
        s.inWidth = w; s.inHeight = h; s.outWidth = outW; s.outHeight = outH; s.strength = strength;
        const bool ok = open->recordOut(s) == PM_DONE;
        ++(ok ? done : failed);
        return ok;
    }
    void stop() { open.reset(); version.clear(); }
};
}  // namespace

struct FsrSrBackend::Impl : Slot {};
FsrSrBackend::FsrSrBackend() : p_(std::make_unique<Impl>()) {}
FsrSrBackend::~FsrSrBackend() = default;
bool FsrSrBackend::initialize(ID3D12Device* device, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH, bool hdr, FsrSrVersionMode versionMode) {
    return p_->start(pushmpc::amd::named ? *pushmpc::amd::named : pushmpc::amd::Upscaler{}, device, w, h, outW, outH, hdr, uint32_t(versionMode));
}
bool FsrSrBackend::evaluate(ID3D12GraphicsCommandList* list, ID3D12Resource* color, ID3D12Resource* motion, ID3D12Resource* depth, ID3D12Resource* output, uint32_t w,
                            uint32_t h, uint32_t outW, uint32_t outH, bool reset, float frameMs, float sharpness) {
    return p_->step(stepTo(list, color, motion, depth, output, reset, frameMs), w, h, outW, outH, sharpness);
}
void FsrSrBackend::release() { p_->stop(); }
bool FsrSrBackend::created() const { return p_->open.has_value(); }
uint64_t FsrSrBackend::evaluateCount() const { return p_->done; }
uint64_t FsrSrBackend::failureCount() const { return p_->failed; }
const char* FsrSrBackend::providerVersion() const { return p_->version.c_str(); }

struct Fsr4SrBackend::Impl : Slot {};   // the graph's own name for FSR 4 on Intel Arc: the smallest network; AMD offers none there, so only a scoring run opens it
static constexpr uint32_t kLite = 3;    // fsr4_network.h
Fsr4SrBackend::Fsr4SrBackend() : p_(std::make_unique<Impl>()) {}
Fsr4SrBackend::~Fsr4SrBackend() = default;
bool Fsr4SrBackend::runtimeAvailable() { return runsOn(kPart, "amd.fsr4", 0, 0) && whyNot(method(kPart, "amd.fsr4"), pushmpc::amd::fidelityFxFolder()).empty(); }
bool Fsr4SrBackend::initialize(ID3D12Device* device, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH, bool hdr) {
    return runsOn(kPart, "amd.fsr4", 0, 0) && p_->start({nullptr, "amd.fsr4", kLite}, device, w, h, outW, outH, hdr, 0);
}
bool Fsr4SrBackend::evaluate(ID3D12GraphicsCommandList* list, ID3D12Resource* color, ID3D12Resource* motion, ID3D12Resource* depth, ID3D12Resource* output, uint32_t w,
                             uint32_t h, uint32_t outW, uint32_t outH, bool reset, float frameMs) {
    return p_->step(stepTo(list, color, motion, depth, output, reset, frameMs), w, h, outW, outH, 0);
}
void Fsr4SrBackend::release() { p_->stop(); }
bool Fsr4SrBackend::created() const { return p_->open.has_value(); }
uint64_t Fsr4SrBackend::evaluateCount() const { return p_->done; }
uint64_t Fsr4SrBackend::failureCount() const { return p_->failed; }
const char* Fsr4SrBackend::providerVersion() const { return p_->version.c_str(); }

struct FsrFgPresenter::Impl {
    Open open{kPart, "amd.fsrfg"};
    uint32_t frames = 0;
    bool failed = false;   // for good, as the backend's own: a runtime that refused once is not asked again by this object
    std::string version;
    bool step(const PmStep& s) {
        if (failed || !open) return false;
        if (open.recordOut(s) == PM_DONE) return true;
        failed = (open.state().flags & PM_STATE_FAILED) != 0;
        return false;
    }
};
FsrFgPresenter::FsrFgPresenter() : p_(std::make_unique<Impl>()) {}
FsrFgPresenter::~FsrFgPresenter() = default;
bool FsrFgPresenter::initializeIndependent(ID3D12Device* device, uint32_t w, uint32_t h, DXGI_FORMAT format, bool requireMl) {
    auto& p = *p_;
    if (!device || !w || !h || p.open) return false;
    const std::wstring folder = pushmpc::amd::fidelityFxFolder().wstring();
    PmOpen o = openOf(device, nullptr);
    o.width = w; o.height = h; o.format = format; o.flags = requireMl ? PM_OPEN_NEEDS_ML : 0; o.runtimeDir = folder.c_str();
    if (p.open.open(o) != PM_DONE) { p.failed = true; return false; }
    const PmState s = p.open.state();
    p.version = s.version; p.frames = s.multiplier ? s.multiplier - 1 : 0;
    return true;
}
bool FsrFgPresenter::generate(ID3D12GraphicsCommandList* list, ID3D12Resource* color, ID3D12Resource* motion, ID3D12Resource* depth, ID3D12Resource* output, bool reset,
                              float elapsedMs) {
    return p_->step(stepTo(list, color, motion, depth, output, reset, elapsedMs));
}
bool FsrFgPresenter::generatePair(ID3D12GraphicsCommandList* list, ID3D12Resource* a, ID3D12Resource* b, ID3D12Resource* motion, ID3D12Resource* depth,
                                  ID3D12Resource* output, bool continues, float elapsedMs) {
    if (!a) return false;   // the table reads "no PREVIOUS" as the other call
    PmStep s = stepTo(list, b, motion, depth, output, false, elapsedMs);
    s.in[PM_IN_PREVIOUS] = a; s.flags = continues ? PM_STEP_CONTINUES : 0;
    return p_->step(s);
}
uint32_t FsrFgPresenter::maxGeneratedFrames() const { return p_->open ? p_->frames : 0; }
bool FsrFgPresenter::available() const { return bool(p_->open); }
bool FsrFgPresenter::failed() const { return p_->failed; }
const char* FsrFgPresenter::providerVersion() const { return p_->version.c_str(); }
void FsrFgPresenter::shutdown() { p_->open.close(); }

struct AmfFrcBackend::Impl { Open open{kPart, "amd.frc"}; std::string version; };
AmfFrcBackend::AmfFrcBackend() : p_(std::make_unique<Impl>()) {}
AmfFrcBackend::~AmfFrcBackend() = default;
bool AmfFrcBackend::runtimeInstalled() { return whyNot(method(kPart, "amd.frc"), pushmpc::amd::fidelityFxFolder()).empty(); }
bool AmfFrcBackend::initialize(ID3D12Device* device, ID3D12CommandQueue* queue, uint32_t w, uint32_t h, DXGI_FORMAT format, bool lowPower) {
    PmOpen o = openOf(device, queue);
    o.width = w; o.height = h; o.format = format; o.flags = lowPower ? PM_OPEN_LOW_POWER : 0;
    if (p_->open.open(o) != PM_DONE) return false;   // closes what was open first
    p_->version = p_->open.state().version;
    return true;
}
bool AmfFrcBackend::capture(ID3D12GraphicsCommandList* list, ID3D12Resource* color) { return p_->open.recordIn(stepTo(list, color, nullptr, nullptr, nullptr, false, 0)) == PM_DONE; }
bool AmfFrcBackend::generate(int64_t pts100ns, bool reset) {
    PmStep s = stepTo(nullptr, nullptr, nullptr, nullptr, nullptr, reset, 0);
    s.pts100ns = pts100ns;
    return p_->open.run(s) == PM_DONE;
}
bool AmfFrcBackend::copyOutput(ID3D12GraphicsCommandList* list, ID3D12Resource* output) { return p_->open.recordOut(stepTo(list, nullptr, nullptr, nullptr, output, false, 0)) == PM_DONE; }
void AmfFrcBackend::submitted() { p_->open.submitted(); }
bool AmfFrcBackend::warmingUp() const { return !p_->open || (p_->open.state().flags & PM_STATE_WARMING_UP); }
bool AmfFrcBackend::ready() const { return bool(p_->open); }
const std::string& AmfFrcBackend::runtimeVersion() const { return p_->version; }
void AmfFrcBackend::shutdown() { p_->open.close(); }

struct AmfVideoSrBackend::Impl { Open open{kPart, "amd.videosr"}; };
AmfVideoSrBackend::AmfVideoSrBackend() : p_(std::make_unique<Impl>()) {}
AmfVideoSrBackend::~AmfVideoSrBackend() = default;
bool AmfVideoSrBackend::available() { return whyNot(method(kPart, "amd.videosr"), pushmpc::amd::fidelityFxFolder()).empty(); }
bool AmfVideoSrBackend::initialize(ID3D12Device* device, ID3D12CommandQueue* queue, unsigned w, unsigned h, unsigned outW, unsigned outH, bool version11, bool fromLinearToSrgb,
                                   DXGI_FORMAT format) {
    PmOpen o = openOf(device, queue);
    o.width = w; o.height = h; o.outWidth = outW; o.outHeight = outH; o.format = format; o.variant = version11; o.flags = fromLinearToSrgb ? PM_OPEN_LINEAR_TO_SRGB : 0;
    return p_->open.open(o) == PM_DONE;
}
bool AmfVideoSrBackend::copyIn(ID3D12GraphicsCommandList* list, ID3D12Resource* input) { return p_->open.recordIn(stepTo(list, input, nullptr, nullptr, nullptr, false, 0)) == PM_DONE; }
bool AmfVideoSrBackend::evaluate() { return p_->open.run(stepOf()) == PM_DONE; }
bool AmfVideoSrBackend::copyOut(ID3D12GraphicsCommandList* list, ID3D12Resource* output) { return p_->open.recordOut(stepTo(list, nullptr, nullptr, nullptr, output, false, 0)) == PM_DONE; }
bool AmfVideoSrBackend::retireSubmitted() { return !p_->open || p_->open.submitted() == PM_DONE; }

}  // namespace veyra::gfx
