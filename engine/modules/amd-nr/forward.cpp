// core-amd-nr, the base's side: veyra::pipeline::LmxxfNrBackend and Rdna3NrBackend as the engine's graph knows them, on the part
// (method_host.h), and the place of the HIP try-out program, which lies beside pushcore.dll.
#include "pushmpc/method_host.h"
#include "veyra/Log.h"
#include "veyra/pipeline/AmdHipPreflight.h"
#include "veyra/pipeline/LmxxfNrBackend.h"
#include "veyra/pipeline/Rdna3NrBackend.h"
#include <memory>
#include <mutex>
#include <utility>

using namespace pushmpc::parts;

namespace veyra::pipeline {
namespace {
constexpr char kPart[] = "core-amd-nr", kLmxxf[] = "lmxxf.nr", kRdna3[] = "redduke.nr";
constexpr uint32_t kCancelMs = 50;   // how soon a cancelled start is heard
PmOpen asked(const std::filesystem::path& directory, ID3D12Device* device, ID3D12CommandQueue* queue, uint32_t vendor, bool performance) {
    PmOpen o = openOf(device, queue);
    o.runtimeDir = directory.c_str(); o.vendorId = vendor; o.flags = performance ? PM_OPEN_PERFORMANCE : 0;
    return o;
}
PmStep picture(ID3D12GraphicsCommandList* list, ID3D12Resource* color, uint64_t frame, bool reset, float intensity) {
    PmStep s = stepOf(list);
    s.in[PM_IN_CURRENT] = color; s.id[1] = frame; s.flags = reset ? PM_STEP_RESET : 0; s.strength = intensity;
    return s;
}
PmStep output(ID3D12GraphicsCommandList* list, ID3D12Resource* destination) { PmStep s = stepOf(list); s.out = destination; return s; }
bool probed(const char* id, const std::filesystem::path& directory, uint32_t flag) {
    return pushmpc::parts::probed(method(kPart, id), asked(directory, nullptr, nullptr, 0, false)).flags & flag;
}

std::mutex gChild;
std::wstring gChildProgram;
}  // namespace

namespace amdhip {
void setPreflightExecutable(const std::wstring& path) { std::lock_guard lock(gChild); gChildProgram = path; }
std::wstring preflightExecutable() { std::lock_guard lock(gChild); return gChildProgram; }
}  // namespace amdhip

// ---- RX 9000. Its header answers ready(), idle(), faulted() and parkKey() from private members: here those hold what the part said last.
// context_ is this side's own object; job_.handle is set while a picture is under way.
namespace {
struct Session { Open open{kPart, kLmxxf}; ID3D12Resource* motion = nullptr; uint32_t motionWidth = 0, motionHeight = 0; };
Session& in(void* context) { return *static_cast<Session*>(context); }
}  // namespace
bool LmxxfNrBackend::result(int32_t code, const char*) {
    const PmState s = in(context_).open.state();
    faulted_ = (s.flags & PM_STATE_LOST) != 0;
    job_.handle = (s.flags & (PM_STATE_IDLE | PM_STATE_LOST)) ? nullptr : context_;
    if (code != PM_DONE) error_ = s.why;
    return code == PM_DONE;
}
bool LmxxfNrBackend::open(const std::filesystem::path& directory, ID3D12Device* device, ID3D12CommandQueue* queue, uint32_t vendor, bool performance) {
    close();
    auto s = std::make_unique<Session>();
    if (s->open.open(asked(directory, device, queue, vendor, performance)) != PM_DONE) { error_ = s->open.why(); return false; }
    context_ = s.release();
    device_ = device; queueRef_ = queue; queue_ = queue; directory_ = directory; performance_ = performance;
    return result(PM_DONE, "open");
}
void LmxxfNrBackend::close() noexcept {
    delete static_cast<Session*>(context_);
    context_ = nullptr; queue_ = nullptr; job_ = {}; faulted_ = false; error_.clear();
    queueRef_.Reset(); device_.Reset();
}
bool LmxxfNrBackend::admits(uint32_t width, uint32_t height) const { return ready() && in(context_).open.admits(width, height) == PM_DONE; }
void LmxxfNrBackend::setMotion(ID3D12Resource* motion, uint32_t width, uint32_t height) {
    if (ready()) in(context_).motion = motion, in(context_).motionWidth = width, in(context_).motionHeight = height;
}
bool LmxxfNrBackend::recordInputs(ID3D12GraphicsCommandList* list, ID3D12Resource* color, uint64_t frame, bool reset, float intensity) {
    if (!ready()) return false;
    Session& o = in(context_);
    PmStep s = picture(list, color, frame, reset, intensity);
    s.in[PM_IN_MOTION] = std::exchange(o.motion, nullptr); s.motionWidth = o.motionWidth; s.motionHeight = o.motionHeight;
    return result(o.open.recordIn(s), "recordIn");
}
bool LmxxfNrBackend::enqueue() { return ready() && result(in(context_).open.run(stepOf()), "run"); }
bool LmxxfNrBackend::recordOutputs(ID3D12GraphicsCommandList* list, ID3D12Resource* destination) {
    return ready() && result(in(context_).open.recordOut(output(list, destination)), "recordOut");
}
bool LmxxfNrBackend::retireSubmitted() { return !ready() || result(in(context_).open.submitted(), "submitted"); }
bool LmxxfNrBackend::abandonJob(const char*) noexcept { return result(in(context_).open.reset(), "reset"); }

// one idle session is kept between two graphs; another one, or a wish that does not fit, closes it outside the lock
namespace {
std::unique_ptr<LmxxfNrBackend> swapParked(std::unique_ptr<LmxxfNrBackend> next) {
    static std::mutex m;
    static std::unique_ptr<LmxxfNrBackend> parked;
    std::lock_guard lock(m);
    std::swap(parked, next);
    return next;
}
}  // namespace
bool LmxxfNrBackend::park(std::unique_ptr<LmxxfNrBackend> backend) {
    if (backend && backend->ready() && !backend->faulted_ && !backend->idle()) backend->abandonJob("parked");
    const bool kept = backend && backend->idle();
    log::info("amd-nr", kept ? "session parked for the next graph" : "session not parked: it failed or is not idle");
    if (kept) swapParked(std::move(backend));
    return kept;
}
std::unique_ptr<LmxxfNrBackend> LmxxfNrBackend::takeParked(const ParkKey& key) {
    auto parked = swapParked(nullptr);
    if (!parked) return nullptr;
    const bool fits = parked->parkKey() == key && parked->idle();
    log::info("amd-nr", fits ? "parked session reused across the graph rebuild (no reopen, no warm-up)" : "parked session not reused: different device, queue, runtime or model");
    return fits ? std::move(parked) : nullptr;
}
void LmxxfNrBackend::releaseParked(const char* reason) {
    if (swapParked(nullptr)) log::info("amd-nr", std::string("parked session released (") + (reason ? reason : "") + ")");
}

// ---- RX 7000: a worker process that prepares while the picture already plays
struct Rdna3NrBackend::Impl {
    Open open{kPart, kRdna3};
    std::string error;
    bool seen(int32_t code) { if (code != PM_DONE) error = open ? open.state().why : open.why(); return code == PM_DONE; }
    int32_t start(const std::filesystem::path& directory, ID3D12Device* device, ID3D12CommandQueue* queue, uint32_t width, uint32_t height, bool smallModel) {
        PmOpen o = asked(directory, device, queue, 0, smallModel);
        o.width = width; o.height = height; o.flags |= PM_OPEN_MAY_WAIT;
        const int32_t r = open.open(o);
        if (r == PM_FAILED) seen(r);
        return r;
    }
};
Rdna3NrBackend::Rdna3NrBackend() : impl_(std::make_unique<Impl>()) {}
Rdna3NrBackend::~Rdna3NrBackend() = default;
void Rdna3NrBackend::close() noexcept { impl_->open.close(); }
bool Rdna3NrBackend::runtimeAvailable(const std::filesystem::path& directory) { return probed(kRdna3, directory, PM_PROBE_RUNTIME); }
bool Rdna3NrBackend::hipRuntimeAvailable() { return probed(kRdna3, {}, PM_PROBE_HIP); }
bool Rdna3NrBackend::openAsync(const std::filesystem::path& directory, ID3D12Device* device, ID3D12CommandQueue* queue, uint32_t width, uint32_t height, bool smallModel) {
    return impl_->start(directory, device, queue, width, height, smallModel) != PM_FAILED;
}
bool Rdna3NrBackend::open(const std::filesystem::path& directory, ID3D12Device* device, ID3D12CommandQueue* queue, uint32_t width, uint32_t height, bool smallModel,
                          const std::atomic<bool>* startupCancel) {
    return openAsync(directory, device, queue, width, height, smallModel) && waitForPreparation(startupCancel);
}
NrPreparation Rdna3NrBackend::pollPreparation() {
    const int32_t r = impl_->open.poll(0);
    if (r == PM_FAILED) impl_->seen(r);
    return r == PM_DONE ? NrPreparation::Ready : r == PM_PENDING ? NrPreparation::Pending : NrPreparation::Failed;
}
bool Rdna3NrBackend::waitForPreparation(const std::atomic<bool>* startupCancel) {
    int32_t r;
    while ((r = impl_->open.poll(kCancelMs)) == PM_PENDING)
        if (startupCancel && startupCancel->load(std::memory_order_relaxed)) { impl_->error = "RDNA3 worker initialization cancelled"; log::info("amd-nr-rdna3", impl_->error); close(); return false; }
    if (!impl_->seen(r)) close();
    return r == PM_DONE;
}
bool Rdna3NrBackend::ready() const { return (impl_->open.state().flags & PM_STATE_READY) != 0; }
bool Rdna3NrBackend::admits(uint32_t width, uint32_t height) const { return impl_->open.admits(width, height) == PM_DONE; }
bool Rdna3NrBackend::recordInputs(ID3D12GraphicsCommandList* list, ID3D12Resource* color, uint64_t frame, bool reset, float intensity) {
    return impl_->seen(impl_->open.recordIn(picture(list, color, frame, reset, intensity)));
}
bool Rdna3NrBackend::enqueue() { return impl_->seen(impl_->open.run(stepOf())); }
bool Rdna3NrBackend::recordOutputs(ID3D12GraphicsCommandList* list, ID3D12Resource* destination) { return impl_->seen(impl_->open.recordOut(output(list, destination))); }
bool Rdna3NrBackend::retireSubmitted() { return impl_->seen(impl_->open.submitted()); }
const std::string& Rdna3NrBackend::error() const { return impl_->error; }

}  // namespace veyra::pipeline
