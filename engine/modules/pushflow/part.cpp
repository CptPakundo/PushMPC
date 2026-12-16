// core-pushflow, the part's side: veyra::pushflow::PushFlowBackend (the engine tree's own source) behind method_abi.h.
#include "engine/modules/common/part.h"
#include "engine/modules/pushflow/values.h"
#include "base/utf8.h"
#include "veyra/pushflow/PushFlowBackend.h"
#include <memory>
#include <vector>

using namespace pushmpc::part;
using veyra::pushflow::PushFlowBackend;

namespace {
PushFlowBackend& flow(void* h) { return *static_cast<PushFlowBackend*>(h); }
PmItem item(const char* key, double number) { PmItem i{}; put(i.key, key); i.number = number; return i; }
PmItem item(const char* key, const std::string& text) { PmItem i{}; put(i.key, key); put(i.text, text); return i; }

int32_t probe(const PmOpen* from, PmProbe* out) {
    return guarded([&] {
        const PmOpen o = taken(from);
        PmProbe p{};
        if (veyra::pushflow::runtimeInstalled(o.runtimeDir ? o.runtimeDir : L"")) p.flags = PM_PROBE_RUNS | PM_PROBE_BUILT | PM_PROBE_RUNTIME | PM_PROBE_MODEL;
        else put(p.why, "the PushFlow files are not installed (runtime\\experimental\\pushflow)");   // its maker says it in Chinese
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}
int32_t open(const PmOpen* from, void** handle) {
    *handle = nullptr;
    return guarded([&] {
        const PmOpen o = taken(from);
        auto b = std::make_unique<PushFlowBackend>();
        const auto asked = [&](uint32_t f) { return (o.flags & f) != 0; };
        if (!b->initialize(o.device, o.queue, o.runtimeDir ? o.runtimeDir : L"", o.width, o.height, o.format, veyra::pushflow::Encoding(o.encoding), o.quality,
                           int(o.motionHeight), asked(PM_OPEN_ENCODER_CACHE), asked(PM_OPEN_GUARD), asked(PM_OPEN_PREDICT))) return PM_FAILED;
        *handle = b.release();
        return PM_DONE;
    });
}
void close(void* h, int32_t) { guarded([&] { delete &flow(h); return PM_DONE; }); }
int32_t recordIn(void* h, const PmStep* from) {
    return guarded([&] {
        const PmStep s = taken(from);
        return done(flow(h).pack(s.list, s.in[PM_IN_PREVIOUS], s.in[PM_IN_CURRENT], s.t, (s.flags & PM_STEP_TIME_ONLY) != 0, s.id[0], s.id[1]));
    });
}
int32_t run(void* h, const PmStep*, uint64_t* ticket) {
    if (ticket) *ticket = 0;   // the network runs on the caller's queue: nothing to join
    return guarded([&] { return done(flow(h).infer()); });
}
int32_t recordOut(void* h, const PmStep* from) {
    return guarded([&] {
        const PmStep s = taken(from);
        ID3D12Resource *a = s.in[PM_IN_PREVIOUS], *b = s.in[PM_IN_CURRENT];
        return done(s.flags & PM_STEP_FROM_MOTION ? flow(h).resolveAt(s.list, a, b, s.out, s.t, s.tFound)
                    : s.flags & PM_STEP_FORECAST  ? flow(h).forecast(s.list, a, b, s.out, s.t, s.intervalSeconds)
                                                  : flow(h).resolve(s.list, a, b, s.out));
    });
}
int32_t state(void* h, PmState* out) {
    return guarded([&] {
        const auto& s = flow(h).status();
        PmState p{};
        p.flags = (s.ready ? PM_STATE_READY : 0) | (s.rebuild ? PM_STATE_REBUILD : 0) | (s.grids ? PM_STATE_MOTION : 0) | (s.split ? PM_STATE_ENCODER_CACHE : 0) |
                  (s.guard ? PM_STATE_GUARD : 0) | (s.predict ? PM_STATE_PREDICT : 0);
        p.modelWidth = s.modelW; p.modelHeight = s.modelH;
        put(p.version, s.provider);
        pmGive(out, &p, sizeof p);
        return PM_DONE;
    });
}
uint32_t report(void* h, PmItem* out, uint32_t count) {
    uint32_t n = 0;
    guarded([&] {
        const auto& s = flow(h).status();
        const auto t = flow(h).telemetry();
        std::vector<PmItem> v;
#define V(f) v.push_back(item(#f, double(s.f)));
        PM_PUSHFLOW_NUMBERS(V)
#undef V
#define V(f) v.push_back(item(#f, s.f));
        PM_PUSHFLOW_TEXTS(V)
#undef V
#define V(f) v.push_back(item(#f, double(t.f)));
        PM_PUSHFLOW_TELEMETRY(V)
#undef V
        n = uint32_t(v.size());
        for (uint32_t i = 0; i < n && i < count && out; ++i) out[i] = v[i];
        return PM_DONE;
    });
    return n;
}
const PmMethod kPushFlow = {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, "push.flow",
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST,
    probe, open, close, nullptr, nullptr, nullptr, recordIn, run, nullptr, nullptr, recordOut, nullptr, nullptr, state, report};
}  // namespace
PM_PART("core-pushflow", "PushFPS 2.2.5", PM_PART_SHADERS, &kPushFlow)
