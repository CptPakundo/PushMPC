// core-dml, the part's side: veyra::pipeline::VfgAmdDmlBackend and veyra::gfx::RifeDmlBackend (the engine tree's own sources) behind
// method_abi.h. A handle is the backend object itself.
#include "engine/modules/common/device_context.h"
#include "engine/modules/common/part.h"
#include "veyra/gfx/RifeDmlBackend.h"
#include "veyra/pipeline/VfgAmdDmlBackend.h"
#include <memory>

using namespace pushmpc::part;
using Vfg = veyra::pipeline::VfgAmdDmlBackend;
using Rife = veyra::gfx::RifeDmlBackend;

namespace {
constexpr char kNotBuilt[] = "built without the DirectML headers";
// No device named: the files are enough for RUNS. Whether DirectML takes a card and a size only an open shows, so with a device the answer
// never promises it: a refused open is a normal state of the card, not a fault of the part (the host would refuse the part's files for good).
constexpr char kAskOpen[] = "only an open shows whether DirectML takes this card (its own reason is in the log)";
template <class B> B& at(void* h) { return *static_cast<B*>(h); }
template <class B> void close(void* h, int32_t) { guarded([&] { delete &at<B>(h); return PM_DONE; }); }
template <class B> int32_t reset(void* h) { return guarded([&] { at<B>(h).reset(); return PM_DONE; }); }
template <class B> int32_t set(void* h, uint32_t what, double value) {
    return guarded([&] {
        if (what != PM_SET_PAIR_TEST) return PM_FAILED;
        at<B>(h).setNativeCutTest(value != 0);
        return PM_DONE;
    });
}

// ---- NVIDIA's frame generation network through DirectML
std::wstring folder(const PmOpen& o) { return o.runtimeDir ? o.runtimeDir : L""; }
int32_t vfgProbe(const PmOpen* from, PmProbe* out) {   // RUNS and SHADERS speak of the asked quality (1 = Medium, else High)
    return guarded([&] {
        const PmOpen o = taken(from);
        const std::wstring root = folder(o);
        const bool medium = o.quality == 1, built = Vfg::compiledIn(), runtime = Vfg::dmlRuntimeAvailable(root), model = Vfg::modelDllAvailable(root);
        const bool shaders = medium ? Vfg::mediumShadersAvailable() : Vfg::shadersAvailable(), mediumRuns = Vfg::mediumRuntimeAvailable(root);
        const bool files = medium ? mediumRuns : Vfg::runtimeAvailable(root);
        PmProbe p{};
        p.flags = (files && !o.device ? PM_PROBE_RUNS : 0) | (built ? PM_PROBE_BUILT : 0) | (runtime ? PM_PROBE_RUNTIME : 0) | (model ? PM_PROBE_MODEL : 0) |
                  (shaders ? PM_PROBE_SHADERS : 0) | (mediumRuns ? PM_PROBE_MEDIUM : 0);
        if (o.width && o.height) p.videoBytes = Vfg::estimatedVramBytes(o.width, o.height, o.flowHigh, o.quality);
        put(p.why, files ? (o.device ? kAskOpen : "") : !built ? kNotBuilt : !runtime ? "DirectML and ONNX Runtime are not installed"
                   : !model ? "NVIDIA's frame generation model is not installed" : "the part's compiled shaders are missing");
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}
int32_t vfgOpen(const PmOpen* from, void** handle) {
    *handle = nullptr;
    return guarded([&] {
        const PmOpen o = taken(from);
        veyra::gfx::D3D12DeviceContext context;   // read while it opens, not kept
        auto b = std::make_unique<Vfg>();
        b->setNoNativeVfg((o.flags & PM_OPEN_NO_NATIVE) != 0);
        if (!adopt(context, o) || !b->initialize(context, o.queue, folder(o), o.width, o.height, o.format, o.multiplier, o.flowHigh, o.quality)) return PM_FAILED;
        *handle = b.release();
        return PM_DONE;
    });
}
int32_t vfgIn(void* h, const PmStep* from) {
    return guarded([&] {
        const PmStep s = taken(from);
        using Mode = Vfg::CaptureMode;
        return done(at<Vfg>(h).capture(s.list, s.in[PM_IN_CURRENT], s.parity,
                                       s.flags & PM_STEP_HISTORY_ONLY ? Mode::HistoryOnly : s.flags & PM_STEP_RESET ? Mode::ResetPair : Mode::ComparePair));
    });
}
int32_t vfgBox(void* h, const PmStep* from) {
    return guarded([&] { const PmStep s = taken(from); return done(at<Vfg>(h).refreshInputRegion(s.list, s.in[PM_IN_CURRENT], s.parity, s.box)); });
}
int32_t vfgRun(void* h, const PmStep* from, uint64_t* ticket) {
    if (ticket) *ticket = 0;   // the network runs on the caller's queue: nothing to join
    return guarded([&] {
        const PmStep s = taken(from);
        std::function<void()> checkpoint;
        if (s.checkpoint) checkpoint = [&s] { s.checkpoint(s.checkpointUser); };
        return done(at<Vfg>(h).generate(s.parity, s.sub, s.multiplier, (s.flags & PM_STEP_RESET) != 0, checkpoint));
    });
}
int32_t vfgOut(void* h, const PmStep* from) {
    return guarded([&] {
        const PmStep s = taken(from);
        return done(at<Vfg>(h).copyOutput(s.list, s.out, s.parity, (s.flags & PM_STEP_RESET) != 0, s.in[PM_IN_HUD_LAYOUT]));
    });
}
int32_t vfgState(void* h, PmState* out) {
    return guarded([&] {
        const Vfg& b = at<Vfg>(h);
        PmState p{};
        p.flags = (b.created() ? PM_STATE_READY : 0) | (b.failed() ? PM_STATE_FAILED : 0) | (b.hasPair() ? PM_STATE_HAS_PAIR : 0);
        p.pairResult = b.shotChangeResults();
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}

// ---- RIFE
int32_t rifeProbe(const PmOpen* from, PmProbe* out) {
    return guarded([&] {
        const PmOpen o = taken(from);
        const bool built = Rife::compiledIn(), files = built && Rife::runtimeInstalled();
        PmProbe p{};
        p.flags = (built ? PM_PROBE_BUILT : 0) | (files ? PM_PROBE_RUNTIME | PM_PROBE_MODEL : 0) | (files && !o.device ? PM_PROBE_RUNS : 0);
        if (o.width && o.height) p.videoBytes = Rife::estimatedVramBytes(o.width, o.height, o.multiplier);   // opens the model file
        put(p.why, files ? (o.device ? kAskOpen : "") : built ? "the RIFE files are not installed" : kNotBuilt);
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}
int32_t rifeOpen(const PmOpen* from, void** handle) {
    *handle = nullptr;
    return guarded([&] {
        const PmOpen o = taken(from);
        auto b = std::make_unique<Rife>();
        if (!o.device || !o.queue || !b->initialize(o.device, o.queue, o.width, o.height, o.format, o.multiplier)) return PM_FAILED;
        *handle = b.release();
        return PM_DONE;
    });
}
int32_t rifeIn(void* h, const PmStep* from) {
    return guarded([&] { const PmStep s = taken(from); return done(at<Rife>(h).capture(s.list, s.in[PM_IN_CURRENT])); });
}
int32_t rifeRun(void* h, const PmStep* from, uint64_t* ticket) {
    if (ticket) *ticket = 0;   // as above
    return guarded([&] { const PmStep s = taken(from); return done(at<Rife>(h).generate(s.sub, s.multiplier)); });
}
int32_t rifeOut(void* h, const PmStep* from) {
    return guarded([&] { const PmStep s = taken(from); return done(at<Rife>(h).copyOutput(s.list, s.out, s.sub, s.multiplier)); });
}
int32_t rifeState(void* h, PmState* out) {
    return guarded([&] {
        const Rife& b = at<Rife>(h);
        PmState p{};
        p.flags = (b.ready() ? PM_STATE_READY : 0) | (b.hasPair() ? PM_STATE_HAS_PAIR : 0);
        put(p.version, b.modelName());
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}

// both copy the picture in and draw the frame with a compute shader
constexpr auto kIn = D3D12_RESOURCE_STATE_COPY_SOURCE, kOut = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
const PmMethod kVfg = {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, "nvidia.vfg", kIn, kOut,
    vfgProbe, vfgOpen, close<Vfg>, nullptr, nullptr, set<Vfg>, vfgIn, vfgRun, nullptr, nullptr, vfgOut, nullptr, reset<Vfg>, vfgState, nullptr, vfgBox};
const PmMethod kRife = {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, "veyra.rife", kIn, kOut,
    rifeProbe, rifeOpen, close<Rife>, nullptr, nullptr, set<Rife>, rifeIn, rifeRun, nullptr, nullptr, rifeOut, nullptr, reset<Rife>, rifeState, nullptr};
}  // namespace
PM_PART("core-dml", PM_PART_SHADERS, &kVfg, &kRife)
