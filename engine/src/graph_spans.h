// graph_spans.h: the graph's sample of one frame (the engine's diagnostics record) as spans on the stage table's rows
#pragma once
#include "engine/src/frame_spans.h"
#include "veyra/diagnostics/FrameMetrics.h"

namespace pushmpc::core {

struct GraphRow { veyra::diagnostics::GpuStage from; stagecost::Stage stage; };
inline constexpr GraphRow kGraphRows[] = {
    { veyra::diagnostics::GpuStage::Color, stagecost::Color }, { veyra::diagnostics::GpuStage::Sr, stagecost::Sr }, { veyra::diagnostics::GpuStage::Flow, stagecost::Flow },
    { veyra::diagnostics::GpuStage::Nr, stagecost::Nr }, { veyra::diagnostics::GpuStage::NrLayer0, stagecost::Nr }, { veyra::diagnostics::GpuStage::NrLayer1, stagecost::Nr },
    { veyra::diagnostics::GpuStage::NrLayer2, stagecost::Nr }, { veyra::diagnostics::GpuStage::NrLayer3, stagecost::Nr },
    { veyra::diagnostics::GpuStage::FgBatch, stagecost::FgBatch }, { veyra::diagnostics::GpuStage::Fg1, stagecost::Fg1 },
    { veyra::diagnostics::GpuStage::Fg2, stagecost::FgNext }, { veyra::diagnostics::GpuStage::Fg3, stagecost::FgNext }, { veyra::diagnostics::GpuStage::Fg4, stagecost::FgNext },
    { veyra::diagnostics::GpuStage::Fg5, stagecost::FgNext }, { veyra::diagnostics::GpuStage::Fg6, stagecost::FgNext }, { veyra::diagnostics::GpuStage::Fg7, stagecost::FgNext },
    { veyra::diagnostics::GpuStage::VideoHdr, stagecost::VideoHdr },
};
// the cut guard's own span of one source frame (EnhanceGraph::cutGuardSpan: ticks at hz; have false = no guard, or not there yet):
// one row (stagecost::CutGuard) in both views, the span block (AddGraphSpans) and the cost account (TakeGuard, ms)
struct GuardSpan {
    bool have = false;
    uint64_t b = 0, e = 0, hz = 0;
    double ms() const { return have ? stagecost::InsideMs(b, e, b, e, hz) : -1.0; }
};
inline void AddGraphSpans(FrameSpans& spans, const veyra::diagnostics::GpuFrameTiming& t, const GuardSpan& guard) {
    using G = veyra::diagnostics::GpuStage;
    const auto measured = [&](G g) { return t.gpu[size_t(g)].state == veyra::diagnostics::SampleState::Measured; };
    for (const auto& r : kGraphRows) {
        if (!measured(r.from) || (r.stage == stagecost::Nr && r.from != G::Nr && measured(G::Nr))) continue;   // NR by its layers only where no span holds them all
        const auto& x = t.gpu[size_t(r.from)];
        if (x.frequency) spans.addGraph(t.identity.sourceFrameId, r.stage, x.begin, x.end, x.frequency);
    }
    if (guard.have) spans.addGraph(t.identity.sourceFrameId, stagecost::CutGuard, guard.b, guard.e, guard.hz);
    spans.graphDone(t.identity.sourceFrameId);
}
// A18-F3: the part of the cut guard's span inside stage s of this sample comes off its ms v (v <= 0: not measured; another tick
// rate: not comparable); the guard counts on its own row instead. PushFlow's and FSR FG's guard runs before their FgBatch opens,
// VFG's inside it: the overlap is right for both. Returns the ms taken off.
inline double TakeGuard(const veyra::diagnostics::GpuFrameTiming& t, veyra::diagnostics::GpuStage s, double& v, const GuardSpan& guard) {
    const auto& g = t.gpu[size_t(s)];
    const double x = v > 0 && guard.have && g.frequency == guard.hz ? stagecost::InsideMs(g.begin, g.end, guard.b, guard.e, guard.hz) : 0.0;
    v -= x;
    return x;
}

}  // namespace pushmpc::core
