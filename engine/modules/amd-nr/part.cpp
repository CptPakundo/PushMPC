// core-amd-nr, the part's side: veyra::pipeline::LmxxfNrBackend (RX 9000) and Rdna3NrBackend (RX 7000), the engine tree's own sources, behind
// method_abi.h. Neither is an NVIDIA path: an adapter of another maker is refused by the sources themselves.
#include "base/env.h"
#include "engine/modules/common/part.h"
#include "veyra/pipeline/AmdHipPreflight.h"
#include "veyra/pipeline/LmxxfNrBackend.h"
#include "veyra/pipeline/Rdna3NrBackend.h"
#include <memory>
#include <utility>

using namespace pushmpc::part;
using veyra::pipeline::LmxxfNrBackend;
using veyra::pipeline::NrPreparation;
using veyra::pipeline::Rdna3NrBackend;
namespace fs = std::filesystem;

namespace {
// the steps of the maker's own wait (Rdna3NrBackend::waitForPreparation): quick while a warm start can end, then slower
constexpr uint64_t kWarmStartMs = 2000, kWarmStepMs = 2, kColdStepMs = 50;
fs::path folder(const PmOpen& o) { return o.runtimeDir ? o.runtimeDir : L""; }

// what both have in common: one picture in, the network on the caller's queue, one picture out
template <class Backend> struct Opened { std::unique_ptr<Backend> backend = std::make_unique<Backend>(); uint64_t began = GetTickCount64(); };
struct Lmxxf : Opened<LmxxfNrBackend> { bool forget = false; };   // forget: the next picture starts without history
using Rdna3 = Opened<Rdna3NrBackend>;

template <class O> O& at(void* h) { return *static_cast<O*>(h); }
template <class O> void close(void* h, int32_t) { guarded([&] { delete &at<O>(h); return PM_DONE; }); }
template <class O> int32_t admits(void* h, uint32_t w, uint32_t height) { return guarded([&] { return done(at<O>(h).backend && at<O>(h).backend->admits(w, height)); }); }
template <class O> int32_t recordIn(void* h, const PmStep* from) {
    return guarded([&]() -> int32_t {
        const PmStep s = taken(from);
        O& o = at<O>(h);
        if (!o.backend) return PM_FAILED;
        bool reset = (s.flags & PM_STEP_RESET) != 0;
        if constexpr (requires { o.forget; }) reset |= std::exchange(o.forget, false);
        o.backend->setMotion(s.in[PM_IN_MOTION], s.motionWidth, s.motionHeight);
        return done(o.backend->recordInputs(s.list, s.in[PM_IN_CURRENT], s.id[1], reset, s.strength));
    });
}
template <class O> int32_t run(void* h, const PmStep*, uint64_t* ticket) {
    if (ticket) *ticket = 0;   // the queue waits by itself: nothing to join
    return guarded([&] { return done(at<O>(h).backend && at<O>(h).backend->enqueue()); });
}
template <class O> int32_t recordOut(void* h, const PmStep* from) {
    return guarded([&] { const PmStep s = taken(from); return done(at<O>(h).backend && at<O>(h).backend->recordOutputs(s.list, s.out)); });
}
template <class O> int32_t submitted(void* h) { return guarded([&] { return done(at<O>(h).backend && at<O>(h).backend->retireSubmitted()); }); }
int32_t give(PmState* out, uint32_t flags, const std::string& why) {
    PmState p{};
    p.flags = flags;
    put(p.why, why);
    pmGive(out, &p, sizeof p);
    return PM_DONE;
}
// RUNS only where no card is named: on a card the maker's source decides at open (the HIP try-out, the worker's start), and a RUNS there
// would turn one failed start into a lasting refusal of the part (method_host.cpp, Open::open).
int32_t give(PmProbe* out, const PmOpen& what, bool files, bool hip, const char* missing) {
    PmProbe p{};
    p.flags = PM_PROBE_BUILT | (files ? PM_PROBE_RUNTIME : 0) | (hip ? PM_PROBE_HIP : 0) | (files && hip && !what.device ? PM_PROBE_RUNS : 0);
    put(p.why, !files ? missing : !hip ? "AMD's HIP 7 runtime is not installed" : what.device ? "AMD's runtime decides on this card when it opens; the log has its words" : "");
    pmGive(out, &p, sizeof p);
    return PM_DONE;
}

// ---- RX 9000: lmxxf's runtime, in this process once a child has tried HIP on the same card
int32_t lmxxfProbe(const PmOpen* from, PmProbe* out) {
    return guarded([&] {
        const PmOpen o = taken(from);
        std::error_code ec;
        return give(out, o, fs::is_regular_file(folder(o) / L"LmxxfNrRuntime.dll", ec), Rdna3NrBackend::hipRuntimeAvailable(),
                    "the RX 9000 Neural Rendering runtime (amd-nr) is not installed");
    });
}
int32_t lmxxfOpen(const PmOpen* from, void** handle) {
    *handle = nullptr;
    return guarded([&] {
        const PmOpen o = taken(from);
        pm_env_refresh();   // the maker's source refuses what some of its variables ask for
        veyra::pipeline::amdhip::setPreflightExecutable(path(PM_PATH_HIP_PREFLIGHT).wstring());
        auto b = std::make_unique<Lmxxf>();
        if (!b->backend->open(folder(o), o.device, o.queue, o.vendorId, (o.flags & PM_OPEN_PERFORMANCE) != 0)) return PM_FAILED;
        *handle = b.release();
        return PM_DONE;
    });
}
// A picture under way is given up first: the maker's source does that only when it parks a session, and gives the same one back.
int32_t lmxxfReset(void* h) {
    return guarded([&]() -> int32_t {
        Lmxxf& o = at<Lmxxf>(h);
        if (!o.backend) return PM_FAILED;
        if (!o.backend->idle()) {
            const auto key = o.backend->parkKey();
            o.backend = LmxxfNrBackend::park(std::move(o.backend)) ? LmxxfNrBackend::takeParked(key) : nullptr;
        }
        o.forget = true;
        return done(o.backend != nullptr);
    });
}
int32_t lmxxfState(void* h, PmState* out) {
    return guarded([&] {
        const LmxxfNrBackend* b = at<Lmxxf>(h).backend.get();
        if (!b) return give(out, PM_STATE_LOST, "the session could not give up its last picture");
        return give(out, (b->ready() ? PM_STATE_READY : 0) | (b->idle() ? PM_STATE_IDLE : 0) | (b->faulted() ? PM_STATE_LOST : 0), b->error());
    });
}

// ---- RX 7000: a worker process of its own, which may translate its kernels for minutes the first time
int32_t rdna3Probe(const PmOpen* from, PmProbe* out) {
    return guarded([&] {
        const PmOpen o = taken(from);
        return give(out, o, Rdna3NrBackend::runtimeAvailable(folder(o)), Rdna3NrBackend::hipRuntimeAvailable(),
                    "the RX 7000 Neural Rendering worker (amd-nr-rdna3) is not installed");
    });
}
int32_t answer(NrPreparation p) { return p == NrPreparation::Ready ? PM_DONE : p == NrPreparation::Pending ? PM_PENDING : PM_FAILED; }
int32_t rdna3Poll(void* h, uint32_t waitMs) {
    return guarded([&]() -> int32_t {
        Rdna3& o = at<Rdna3>(h);
        for (const uint64_t end = GetTickCount64() + waitMs;;) {
            const int32_t r = answer(o.backend->pollPreparation());
            const uint64_t now = GetTickCount64();
            if (r != PM_PENDING || now >= end) return r;
            Sleep(DWORD((std::min)(end - now, now - o.began < kWarmStartMs ? kWarmStepMs : kColdStepMs)));
        }
    });
}
int32_t rdna3Open(const PmOpen* from, void** handle) {
    *handle = nullptr;
    return guarded([&]() -> int32_t {
        const PmOpen o = taken(from);
        auto b = std::make_unique<Rdna3>();
        if (!b->backend->openAsync(folder(o), o.device, o.queue, o.width, o.height, (o.flags & PM_OPEN_PERFORMANCE) != 0)) return PM_FAILED;
        int32_t r = PM_PENDING;
        while (!(o.flags & PM_OPEN_MAY_WAIT) && (r = rdna3Poll(b.get(), uint32_t(kColdStepMs))) == PM_PENDING)
            if (o.cancelled && o.cancelled(o.cancelUser)) return PM_FAILED;
        if (r != PM_FAILED) *handle = b.release();
        return r;
    });
}
int32_t rdna3State(void* h, PmState* out) {
    return guarded([&] {
        const Rdna3NrBackend& b = *at<Rdna3>(h).backend;
        return give(out, b.ready() ? PM_STATE_READY : 0, b.error());
    });
}

constexpr auto kIn = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto kOut = D3D12_RESOURCE_STATE_COPY_DEST;
const PmMethod kLmxxf = {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, "lmxxf.nr", kIn, kOut,
    lmxxfProbe, lmxxfOpen, close<Lmxxf>, nullptr, admits<Lmxxf>, nullptr, recordIn<Lmxxf>, run<Lmxxf>, nullptr, nullptr, recordOut<Lmxxf>, submitted<Lmxxf>, lmxxfReset, lmxxfState, nullptr};
const PmMethod kRdna3 = {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, "redduke.nr", kIn, kOut,
    rdna3Probe, rdna3Open, close<Rdna3>, rdna3Poll, admits<Rdna3>, nullptr, recordIn<Rdna3>, run<Rdna3>, nullptr, nullptr, recordOut<Rdna3>, submitted<Rdna3>, nullptr, rdna3State, nullptr};
}  // namespace
PM_PART("core-amd-nr", PM_UPSTREAM, PM_PART_SHADERS, &kLmxxf, &kRdna3)
