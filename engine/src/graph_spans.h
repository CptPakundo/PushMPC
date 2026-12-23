// graph_spans.h: the graph's sample of one frame (the engine's diagnostics record) as spans on the stage table's rows
#pragma once
#include "engine/src/frame_spans.h"
#include "veyra/diagnostics/FrameMetrics.h"
#include "veyra/pipeline/EnhanceGraph.h"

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
using stagecost::GuardSpan;   // the cut guard's span: one row in the span block (here) and the cost account (StageCost.h)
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

// the passes of one frame that hold a logo, a subtitle or a sign still, on the stage table's rows
using stagecost::HoldSpans;
inline HoldSpans HoldsOf(const veyra::pipeline::EnhanceGraph& graph, uint64_t sourceFrameId) {
    HoldSpans x;
    graph.holdTimes().each(sourceFrameId, [&](veyra::pipeline::HoldTimes::Hold h, uint64_t b, uint64_t e, uint64_t hz) {
        x.at.push({ h == veyra::pipeline::HoldTimes::Hold::Logo ? stagecost::Logo : stagecost::Subtitle, b, e, hz }); });
    return x;
}
// one sample in the cost account: the graph's stages of this source frame, its optical flow and the further made pictures (p has no field for them), and what
// of the execution span no stage covers. The holds' passes lie inside frame generation's spans: in p (the hosts') they are its cost, here their own
inline void AddGraphCosts(stagecost::Set& to, const veyra::diagnostics::GpuFrameTiming& t, const PushCoreGpuTiming& p, const GuardSpan& guard, const HoldSpans& holds, int64_t now) {
    using G = veyra::diagnostics::GpuStage;
    const auto ms = [&](G s) { const auto& g = t.gpu[size_t(s)]; return g.state == veyra::diagnostics::SampleState::Measured && g.milliseconds ? *g.milliseconds : -1.0; };
    const auto own = [&](G s, double x) { const auto& g = t.gpu[size_t(s)]; return x > 0 ? x - holds.inside(g.begin, g.end, g.frequency) : x; };
    const auto next = [&](G s) { return own(s, ms(s)); };
    to.pushGraph(p.colorMs, p.srMs, ms(G::Flow), own(G::FgBatch, p.fgBatchMs), own(G::Fg1, p.fg1Ms), p.videoHdrMs, p.nrMs, guard, p.graphMs, now, holds);
    to.pushNext({ next(G::Fg2), next(G::Fg3), next(G::Fg4), next(G::Fg5), next(G::Fg6), next(G::Fg7) }, now);
}

}  // namespace pushmpc::core
