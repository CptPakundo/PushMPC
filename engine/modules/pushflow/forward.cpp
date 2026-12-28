// core-pushflow, the base's side: veyra::pushflow::PushFlowBackend as the engine's graph knows it, on the part (method_host.h).
#include "base/utf8.h"
#include "engine/modules/pushflow/values.h"
#include "pushmpc/method_host.h"
#include "veyra/pushflow/PushFlowBackend.h"
#include <mutex>

using namespace pushmpc::parts;

namespace veyra::pushflow {
namespace {
constexpr char kPart[] = "core-pushflow", kMethod[] = "push.flow";
void take(double& to, const PmItem& i) { to = i.number; }
void take(float& to, const PmItem& i) { to = float(i.number); }
void take(bool& to, const PmItem& i) { to = i.number != 0; }
void take(uint32_t& to, const PmItem& i) { to = uint32_t(i.number); }
void take(uint64_t& to, const PmItem& i) { to = uint64_t(i.number); }
void take(std::string& to, const PmItem& i) { to = i.text; }
PmStep pairStep(ID3D12GraphicsCommandList* list, ID3D12Resource* previous, ID3D12Resource* current, ID3D12Resource* out, float t) {
    PmStep s = stepOf(list);
    s.in[PM_IN_PREVIOUS] = previous; s.in[PM_IN_CURRENT] = current; s.out = out; s.t = t;
    return s;
}
}  // namespace

struct PushFlowBackend::Impl {
    Open open{kPart, kMethod};
    std::mutex m;
    PmState seen{};
    Status status;
};

bool runtimeInstalled(const std::wstring& runtimeDir, std::wstring* reason) {
    const std::string why = whyNot(method(kPart, kMethod), runtimeDir);
    if (!why.empty() && reason) *reason = pm::stored::Wide(why);
    return why.empty();
}

PushFlowBackend::PushFlowBackend() : p_(std::make_unique<Impl>()) {}
PushFlowBackend::~PushFlowBackend() = default;
void PushFlowBackend::shutdown() { p_ = std::make_unique<Impl>(); }
bool PushFlowBackend::initialize(ID3D12Device* device, ID3D12CommandQueue* queue, const std::wstring& runtimeDir, uint32_t width, uint32_t height,
                                 DXGI_FORMAT format, Encoding encoding, uint32_t tier, int motionHeight, bool encoderCache, bool guard, bool predict) {
    shutdown();
    PmOpen o = openOf(device, queue);
    o.runtimeDir = runtimeDir.c_str();
    o.width = width; o.height = height; o.format = format; o.encoding = uint32_t(encoding); o.quality = tier;
    o.motionHeight = uint32_t(motionHeight);
    o.flags = (encoderCache ? PM_OPEN_ENCODER_CACHE : 0) | (guard ? PM_OPEN_GUARD : 0) | (predict ? PM_OPEN_PREDICT : 0);
    return p_->open.open(o) == PM_DONE;
}
bool PushFlowBackend::pack(ID3D12GraphicsCommandList* list, ID3D12Resource* previous, ID3D12Resource* current, float timestep, bool timeOnly,
                           uint64_t previousId, uint64_t currentId) {
    PmStep s = pairStep(list, previous, current, nullptr, timestep);
    s.flags = timeOnly ? PM_STEP_TIME_ONLY : 0; s.id[0] = previousId; s.id[1] = currentId;
    return p_->open.recordIn(s) == PM_DONE;
}
bool PushFlowBackend::infer() { return p_->open.run(stepOf()) == PM_DONE; }
bool PushFlowBackend::resolve(ID3D12GraphicsCommandList* list, ID3D12Resource* previous, ID3D12Resource* current, ID3D12Resource* output) {
    return p_->open.recordOut(pairStep(list, previous, current, output, 0)) == PM_DONE;
}
bool PushFlowBackend::resolveAt(ID3D12GraphicsCommandList* list, ID3D12Resource* previous, ID3D12Resource* current, ID3D12Resource* output, float t, float tRef) {
    PmStep s = pairStep(list, previous, current, output, t);
    s.flags = PM_STEP_FROM_MOTION; s.tFound = tRef;
    return p_->open.recordOut(s) == PM_DONE;
}
bool PushFlowBackend::forecast(ID3D12GraphicsCommandList* list, ID3D12Resource* previous, ID3D12Resource* current, ID3D12Resource* output, float ahead,
                               double intervalSeconds) {
    PmStep s = pairStep(list, previous, current, output, ahead);
    s.flags = PM_STEP_FORECAST; s.intervalSeconds = intervalSeconds;
    return p_->open.recordOut(s) == PM_DONE;
}
// the cheap state on every call; the named values only when it has changed (what they say changes only with it)
const Status& PushFlowBackend::status() const {
    auto& p = *p_;
    std::lock_guard lock(p.m);
    const PmState now = p.open.state();
    if (!memcmp(&now, &p.seen, sizeof now)) return p.status;
    p.seen = now;
    Status& s = p.status;
    const auto on = [&](uint32_t f) { return (now.flags & f) != 0; };
    s.ready = on(PM_STATE_READY); s.rebuild = on(PM_STATE_REBUILD); s.split = on(PM_STATE_ENCODER_CACHE); s.guard = on(PM_STATE_GUARD); s.predict = on(PM_STATE_PREDICT);
    s.modelW = now.modelWidth; s.modelH = now.modelHeight;
    for (const PmItem& i : p.open.report()) {
#define V(f) if (!strcmp(i.key, #f)) take(s.f, i);
        PM_PUSHFLOW_NUMBERS(V)
        PM_PUSHFLOW_TEXTS(V)
#undef V
    }
    return s;
}
Telemetry PushFlowBackend::telemetry() const {
    Telemetry t;
    for (const PmItem& i : p_->open.report()) {
#define V(f) if (!strcmp(i.key, #f)) take(t.f, i);
        PM_PUSHFLOW_TELEMETRY(V)
#undef V
    }
    return t;
}

}  // namespace veyra::pushflow
