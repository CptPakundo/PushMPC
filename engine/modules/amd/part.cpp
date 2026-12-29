// core-amd, the part's side: AMD's video methods (the engine tree's own sources) behind method_abi.h. One struct per backend says how its
// class starts, steps and reports; open, close, probe and the steps are the same templates for all five.
#include "engine/modules/amd/fsr4_network.h"
#include "engine/modules/common/part.h"
#include "veyra/gfx/AmfFrcBackend.h"
#include "veyra/Log.h"
#include "veyra/gfx/AmfVideoSrBackend.h"
#include "veyra/gfx/FsrFgPresenter.h"
#include "veyra/gfx/FsrSrBackend.h"
#include <filesystem>
#include <format>
#include <initializer_list>
#include <memory>
#include <wrl/client.h>

using namespace pushmpc::part;
using namespace veyra::gfx;
using Microsoft::WRL::ComPtr;

namespace {
// the folder of the FidelityFX files the host named, for the one open or probe under way on this thread
thread_local std::filesystem::path ffx;
struct FfxFolder {
    explicit FfxFolder(const PmOpen& o) { ffx = o.runtimeDir ? o.runtimeDir : L""; }
    ~FfxFolder() { ffx.clear(); }
};
bool ffxFiles(std::initializer_list<const wchar_t*> names) {
    std::error_code ec;
    for (const wchar_t* n : names) if (!std::filesystem::is_regular_file(ffx / n, ec)) return false;
    return true;
}
#ifdef VEYRA_HAS_FSR
constexpr bool kFsrBuilt = true;
#else
constexpr bool kFsrBuilt = false;
#endif
#ifdef VEYRA_HAS_AMF
constexpr bool kFrcBuilt = true;
#else
constexpr bool kFrcBuilt = false;
#endif
#ifdef VEYRA_HAS_AMF_HQ_SCALER
constexpr bool kScalerBuilt = true;
#else
constexpr bool kScalerBuilt = false;
#endif
constexpr char kNoFsrFiles[] = "the FidelityFX files are not installed", kNoAmf[] = "AMD's AMF runtime is not installed (it comes with AMD's driver)";
bool reset(const PmStep& s) { return (s.flags & PM_STEP_RESET) != 0; }

struct FsrUpscale {
    using Backend = FsrSrBackend;
    static constexpr bool built = kFsrBuilt;
    static constexpr const char* missing = kNoFsrFiles;
    static bool files() { return ffxFiles({L"amd_fidelityfx_loader_dx12.dll", L"amd_fidelityfx_upscaler_dx12.dll"}); }
    static bool start(Backend& b, const PmOpen& o) {
        return b.initialize(o.device, o.width, o.height, o.outWidth, o.outHeight, (o.flags & PM_OPEN_HDR) != 0, FsrSrVersionMode(o.variant));
    }
    static bool out(Backend& b, const PmStep& s) {
        return b.evaluate(s.list, s.in[PM_IN_CURRENT], s.in[PM_IN_MOTION], s.in[PM_IN_DEPTH], s.out, s.inWidth, s.inHeight, s.outWidth, s.outHeight, reset(s), s.frameMs, s.strength);
    }
    static void state(const Backend& b, PmState& p) { p.flags = b.created() ? PM_STATE_READY : PM_STATE_FAILED; put(p.version, b.providerVersion()); }
};
struct Fsr4Named : FsrUpscale {   // FSR 4 by one named network of the same file, on a card AMD's own choice leaves out; quality: kFsr4Networks from 1, another number = none
    struct Backend : FsrSrBackend { const char* network = "none"; };
    static bool start(Backend& b, const PmOpen& o) {
        const pushmpc::amd::Fsr4Network* n = o.quality && o.quality <= std::size(pushmpc::amd::kFsr4Networks) ? &pushmpc::amd::kFsr4Networks[o.quality - 1] : nullptr;
        if (n) b.network = n->name;
        const HMODULE file = LoadLibraryExW((ffx / L"amd_fidelityfx_upscaler_dx12.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        const pushmpc::amd::OnlyNetwork only(file, n ? n->table : "");
        const bool ok = only.ready() && FsrUpscale::start(b, [&] { PmOpen x = o; x.variant = uint32_t(FsrSrVersionMode::Fsr4); return x; }());
        veyra::log::info("fsr4", std::format("network {} {}", b.network, ok ? "runs" : only.ready() ? "is not offered by AMD's file" : "cannot be named: not the file this was written for"));
        return ok;
    }
    static void state(const Backend& b, PmState& p) { FsrUpscale::state(b, p); put(p.version, std::format("{} {}", b.providerVersion(), b.network)); }
};
struct FsrFrames {
    using Backend = FsrFgPresenter;
    static constexpr bool built = kFsrBuilt;
    static constexpr const char* missing = kNoFsrFiles;
    static bool files() { return ffxFiles({L"amd_fidelityfx_loader_dx12.dll", L"amd_fidelityfx_framegeneration_dx12.dll"}); }
    static bool start(Backend& b, const PmOpen& o) { return b.initializeIndependent(o.device, o.width, o.height, o.format, (o.flags & PM_OPEN_NEEDS_ML) != 0); }
    static bool out(Backend& b, const PmStep& s) {   // PREVIOUS given = the pair call: any two pictures
        ID3D12Resource *a = s.in[PM_IN_PREVIOUS], *c = s.in[PM_IN_CURRENT], *m = s.in[PM_IN_MOTION], *d = s.in[PM_IN_DEPTH];
        return a ? b.generatePair(s.list, a, c, m, d, s.out, (s.flags & PM_STEP_CONTINUES) != 0, s.frameMs) : b.generate(s.list, c, m, d, s.out, reset(s), s.frameMs);
    }
    static void state(const Backend& b, PmState& p) {
        p.flags = b.failed() ? PM_STATE_FAILED : b.available() ? PM_STATE_READY : 0;
        p.multiplier = b.maxGeneratedFrames() + 1;
        put(p.version, b.providerVersion());
    }
};
struct AmdFrc {
    using Backend = AmfFrcBackend;
    static constexpr bool built = kFrcBuilt;
    static constexpr const char* missing = kNoAmf;
    static bool files() { return Backend::runtimeInstalled(); }
    static bool start(Backend& b, const PmOpen& o) { return b.initialize(o.device, o.queue, o.width, o.height, o.format, (o.flags & PM_OPEN_LOW_POWER) != 0); }
    static bool in(Backend& b, const PmStep& s) { return b.capture(s.list, s.in[PM_IN_CURRENT]); }
    static bool run(Backend& b, const PmStep& s) { return b.generate(s.pts100ns, reset(s)); }
    static bool out(Backend& b, const PmStep& s) { return b.copyOutput(s.list, s.out); }
    static bool submitted(Backend& b) { b.submitted(); return true; }
    static void state(const Backend& b, PmState& p) {
        p.flags = (b.ready() ? PM_STATE_READY : 0) | (b.warmingUp() ? PM_STATE_WARMING_UP : 0);
        p.multiplier = 2;
        put(p.version, b.runtimeVersion());
    }
};
struct AmdScaler {
    using Backend = AmfVideoSrBackend;
    static constexpr bool built = kScalerBuilt;
    static constexpr const char* missing = kNoAmf;
    static bool files() { return Backend::available(); }
    static bool start(Backend& b, const PmOpen& o) {   // variant: VideoSR 1.<variant>
        return b.initialize(o.device, o.queue, o.width, o.height, o.outWidth, o.outHeight, o.variant == 1, (o.flags & PM_OPEN_LINEAR_TO_SRGB) != 0, o.format);
    }
    static bool in(Backend& b, const PmStep& s) { return b.copyIn(s.list, s.in[PM_IN_CURRENT]); }
    static bool run(Backend& b, const PmStep&) { return b.evaluate(); }
    static bool out(Backend& b, const PmStep& s) { return b.copyOut(s.list, s.out); }
    static bool submitted(Backend& b) { return b.retireSubmitted(); }
    static void state(const Backend&, PmState& p) { p.flags = PM_STATE_READY; }
};

// one open method: the part's own reference on device and queue outlives its backend
template <class M> struct Held { ComPtr<ID3D12Device> device; ComPtr<ID3D12CommandQueue> queue; typename M::Backend backend; };
template <class M> typename M::Backend& of(void* h) { return static_cast<Held<M>*>(h)->backend; }

template <class M> int32_t probe(const PmOpen* from, PmProbe* out) {
    return guarded([&] {
        const PmOpen o = taken(from);
        const FfxFolder folder(o);
        PmProbe p{};
        const bool files = M::built && M::files();
        p.flags = (M::built ? PM_PROBE_BUILT : 0) | (files ? PM_PROBE_RUNTIME : 0);
        // Asked about the files alone, they are enough. Whether AMD's runtime takes this card and this size only an open shows, so with a
        // device the answer never promises it: a refused open is a normal state of the card, not a fault of the part.
        if (files && !o.device) p.flags |= PM_PROBE_RUNS;
        put(p.why, !M::built ? "this part was built without AMD's headers for it" : !files ? M::missing : o.device ? "only an open shows whether AMD's runtime takes this card (its own reason is in the log)" : "");
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}
template <class M> int32_t open(const PmOpen* from, void** handle) {
    *handle = nullptr;
    return guarded([&] {
        const PmOpen o = taken(from);
        const FfxFolder folder(o);
        auto held = std::make_unique<Held<M>>();
        held->device = o.device; held->queue = o.queue;
        if (!M::start(held->backend, o)) return PM_FAILED;
        *handle = held.release();
        return PM_DONE;
    });
}
// the device is gone: AMD's runtimes wait on its fences when they end, so the object is left as it is
template <class M> void close(void* h, int32_t abandon) { if (!abandon) guarded([&] { delete static_cast<Held<M>*>(h); return PM_DONE; }); }
template <class M> int32_t recordIn(void* h, const PmStep* s) { return guarded([&] { return done(M::in(of<M>(h), taken(s))); }); }
template <class M> int32_t run(void* h, const PmStep* s, uint64_t* ticket) {
    if (ticket) *ticket = 0;   // AMF's work is ordered by its fences on the host's queue: nothing to join
    return guarded([&] { return done(M::run(of<M>(h), taken(s))); });
}
template <class M> int32_t recordOut(void* h, const PmStep* s) { return guarded([&] { return done(M::out(of<M>(h), taken(s))); }); }
template <class M> int32_t submitted(void* h) { return guarded([&] { return done(M::submitted(of<M>(h))); }); }
template <class M> int32_t state(void* h, PmState* out) {
    return guarded([&] {
        PmState p{};
        M::state(of<M>(h), p);
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}
// one list does it all: pictures in, the result out
template <class M> constexpr PmMethod recorded(const char* id, D3D12_RESOURCE_STATES in, D3D12_RESOURCE_STATES out) {
    return {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, id, in, out, probe<M>, open<M>, close<M>, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
            recordOut<M>, nullptr, nullptr, state<M>, nullptr};
}
// AMF works on queues of its own between two lists of the host
template <class M> constexpr PmMethod queued(const char* id) {
    return {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, id, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST, probe<M>, open<M>, close<M>, nullptr,
            nullptr, nullptr, recordIn<M>, run<M>, nullptr, nullptr, recordOut<M>, submitted<M>, nullptr, state<M>, nullptr};
}
const PmMethod kFsr = recorded<FsrUpscale>("amd.fsr", D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
               kFsr4 = recorded<Fsr4Named>("amd.fsr4", D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
               kFsrFg = recorded<FsrFrames>("amd.fsrfg", D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON),
               kFrc = queued<AmdFrc>("amd.frc"), kVideoSr = queued<AmdScaler>("amd.videosr");
}  // namespace

namespace veyra::gfx { std::filesystem::path pushMpcFfxFolder() { return ffx; } }   // FidelityFxModule.h
PM_PART("core-amd", 0, &kFsr, &kFsr4, &kFsrFg, &kFrc, &kVideoSr)
