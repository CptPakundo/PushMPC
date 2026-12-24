// core-nvidia-vfx, the part's side: veyra::pipeline::VfgBackend and VfxSrBackend (the engine tree's own sources) behind method_abi.h.
#include "engine/modules/common/device_context.h"
#include "engine/modules/common/part.h"
#include "veyra/pipeline/PushMpcCutGuard.h"
#include "veyra/pipeline/VfgBackend.h"
#include "veyra/pipeline/VfxSrBackend.h"
#include <memory>

using namespace pushmpc::part;
using veyra::pipeline::CutGuard;
using veyra::pipeline::VfgBackend;
using veyra::pipeline::VfxSrBackend;

// VFG's pair test stays in the base, which the cores, the graph and the other methods share: VFG hands its two buffers back at one place
namespace veyra::pipeline {
bool CutGuard::initialize(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, bool, const char* who) {
    shutdown();
    const PmHost& h = host();
    if (h.pairOpen) hostTest_ = h.pairOpen(h.user, device, width, height, format, who);
    if (hostTest_) results_ = h.pairResult(h.user, hostTest_);
    return ready();
}
void CutGuard::record(ID3D12GraphicsCommandList* list, ID3D12Resource* previous, ID3D12Resource* current, uint32_t rowPitch, unsigned parity, bool compare) {
    if (hostTest_) host().pairRecord(host().user, hostTest_, list, previous, current, rowPitch, parity, compare);
}
void CutGuard::shutdown() {
    results_.Reset();
    if (hostTest_) host().pairClose(host().user, hostTest_);
    hostTest_ = nullptr;
}
}  // namespace veyra::pipeline

namespace {
std::wstring folder(const PmOpen& o) { return o.runtimeDir ? o.runtimeDir : L""; }
template <class Backend> struct Opened {
    veyra::gfx::D3D12DeviceContext context;   // after the backend, which names it
    Backend backend;
    int32_t code = 0;
};
template <class Backend> Opened<Backend>& at(void* h) { return *static_cast<Opened<Backend>*>(h); }
template <class Backend> void close(void* h, int32_t) { guarded([&] { delete &at<Backend>(h); return PM_DONE; }); }
template <class Backend, class Start> int32_t open(const PmOpen* from, void** handle, Start&& start) {
    *handle = nullptr;
    return guarded([&] {
        const PmOpen o = taken(from);
        auto b = std::make_unique<Opened<Backend>>();
        if (!adopt(b->context, o) || !start(*b, o)) return PM_FAILED;
        *handle = b.release();
        return PM_DONE;
    });
}
template <class Backend, bool (*fits)(uint32_t family)> int32_t probe(const PmOpen* from, PmProbe* out) {
    return guarded([&] {
        const PmOpen o = taken(from);
        pm::GpuAdapter g;
        const bool card = !o.device || (cardOf(o, g) && fits(g.family));   // no device named: the files alone
        PmProbe p{};
#ifdef VEYRA_HAVE_CUDA_DRIVER_HEADERS
        p.flags = PM_PROBE_BUILT;
#endif
        if (VfgBackend::cudaProcessPoisoned()) p.flags |= PM_PROBE_POISONED;
        if (Backend::runtimeAvailable(folder(o))) p.flags |= PM_PROBE_RUNTIME | (card ? PM_PROBE_RUNS : 0);
        put(p.why, !(p.flags & PM_PROBE_BUILT) ? "built without the CUDA driver headers" : !(p.flags & PM_PROBE_RUNTIME) ? "the NVIDIA Video Effects files are not installed"
                   : !card                     ? "it does not run on this graphics card" : "");
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}

// ---- Video Frame Generation
VfgBackend& vfg(void* h) { return at<VfgBackend>(h).backend; }
int32_t vfgOpen(const PmOpen* from, void** handle) {
    return open<VfgBackend>(from, handle, [](Opened<VfgBackend>& b, const PmOpen& o) {
        return b.backend.initialize(b.context, folder(o), o.width, o.height, o.format, o.multiplier, o.quality, (o.flags & PM_OPEN_ASYNC) != 0,
                                    (o.flags & PM_OPEN_SECOND_MODEL) != 0, o.flowMedium, o.flowHigh);
    });
}
int32_t vfgIn(void* h, const PmStep* from) {
    return guarded([&] {
        const PmStep s = taken(from);
        using Mode = VfgBackend::CaptureMode;
        return done(vfg(h).capture(s.list, s.in[PM_IN_CURRENT], s.parity, s.flags & PM_STEP_HISTORY_ONLY ? Mode::HistoryOnly : s.flags & PM_STEP_RESET ? Mode::ResetPair : Mode::ComparePair,
                                   s.in[PM_IN_TEST]));
    });
}
int32_t vfgBox(void* h, const PmStep* from) {
    return guarded([&] { const PmStep s = taken(from); return done(vfg(h).refreshInputRegion(s.list, s.in[PM_IN_CURRENT], s.parity, s.box)); });
}
int32_t vfgRun(void* h, const PmStep* from, uint64_t* ticket) {
    return guarded([&] {
        const PmStep s = taken(from);
        const bool reset = (s.flags & PM_STEP_RESET) != 0, fast = (s.flags & PM_STEP_SECOND_MODEL) != 0, mixed = (s.flags & PM_STEP_MIXED) != 0;
        return done(s.flags & PM_STEP_ANY_TIME ? vfg(h).generateAt(s.parity, s.t, s.sub)
                    : ticket                   ? vfg(h).enqueueGenerate(s.parity, s.sub, s.multiplier, reset, fast, *ticket, mixed)
                                               : vfg(h).generate(s.parity, s.sub, s.multiplier, reset, fast, mixed));
    });
}
int32_t vfgJoin(void* h, uint64_t ticket) { return guarded([&] { return done(vfg(h).waitCompletion(ticket)); }); }
int32_t vfgSlot(void* h, uint32_t slot) {
    return guarded([&] {
        using S = VfgBackend::SubmissionState;
        const S s = vfg(h).submissionState(slot);
        return s == S::Succeeded ? PM_DONE : s == S::Pending ? PM_PENDING : PM_FAILED;
    });
}
int32_t vfgOut(void* h, const PmStep* from) {
    return guarded([&] { const PmStep s = taken(from); return done(vfg(h).copyOutput(s.list, s.out, s.slot)); });
}
int32_t vfgState(void* h, PmState* out) {
    return guarded([&] {
        VfgBackend& b = vfg(h);
        PmState p{};
        p.flags = (b.created() ? PM_STATE_READY : 0) | (b.fastReady() ? PM_STATE_SECOND_MODEL : 0) | (b.adaMediumMemoryFault() ? PM_STATE_MEMORY_FAULT : 0);
        p.multiplier = b.maxMultiplier();
        p.runStart100ns = b.cudaRunStartHost100ns();
        p.pairResult = b.shotChangeResults();
        if (const CutGuard* g = b.cutGuard()) p.pairTest = g->hostTest();
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}

// ---- the Video Effects upscaler
VfxSrBackend& sr(void* h) { return at<VfxSrBackend>(h).backend; }
int32_t srOpen(const PmOpen* from, void** handle) {
    return open<VfxSrBackend>(from, handle, [](Opened<VfxSrBackend>& b, const PmOpen& o) {
        return b.backend.initialize(b.context, folder(o), o.width, o.height, o.outWidth, o.outHeight, o.quality, o.format == DXGI_FORMAT_R10G10B10A2_UNORM);
    });
}
int32_t srSet(void* h, uint32_t what, double value) {
    return guarded([&] { return done(what == PM_SET_STRENGTH && (at<VfxSrBackend>(h).code = sr(h).setStrength(float(value))) == 0); });
}
int32_t srIn(void* h, const PmStep* from) {
    return guarded([&] { const PmStep s = taken(from); return done(sr(h).copyIn(s.list, s.in[PM_IN_CURRENT])); });
}
int32_t srRun(void* h, const PmStep* from, uint64_t* ticket) {
    if (ticket) *ticket = 0;   // the queue waits by itself: nothing to join
    return guarded([&] { const PmStep s = taken(from); return done(sr(h).run(s.queue ? s.queue : at<VfxSrBackend>(h).context.directQueue())); });
}
int32_t srOut(void* h, const PmStep* from) {
    return guarded([&] { const PmStep s = taken(from); return done(sr(h).copyOut(s.list, s.out)); });
}
int32_t srState(void* h, PmState* out) {
    return guarded([&] {
        PmState p{};
        p.flags = PM_STATE_IDLE | (sr(h).created() ? PM_STATE_READY : 0);   // run() leaves nothing of its own under way
        p.code = at<VfxSrBackend>(h).code;
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}

const PmMethod kVfg = {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, "nvidia.vfg", D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST,
    probe<VfgBackend, pm::NativeVfg>, vfgOpen, close<VfgBackend>, nullptr, nullptr, nullptr, vfgIn, vfgRun, vfgJoin, vfgSlot, vfgOut, nullptr, nullptr, vfgState, nullptr, vfgBox};
const PmMethod kSr = {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, "nvidia.vsr", D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST,
    probe<VfxSrBackend, pm::Rtx>, srOpen, close<VfxSrBackend>, nullptr, nullptr, srSet, srIn, srRun, nullptr, nullptr, srOut, nullptr, nullptr, srState, nullptr};
}  // namespace
PM_PART("core-nvidia-vfx", 0, &kVfg, &kSr)
