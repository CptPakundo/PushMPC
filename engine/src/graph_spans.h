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
inline void AddGraphSpans(FrameSpans& spans, const veyra::diagnostics::GpuFrameTiming& t) {
    using G = veyra::diagnostics::GpuStage;
    const auto measured = [&](G g) { return t.gpu[size_t(g)].state == veyra::diagnostics::SampleState::Measured; };
    for (const auto& r : kGraphRows) {
        if (!measured(r.from) || (r.stage == stagecost::Nr && r.from != G::Nr && measured(G::Nr))) continue;   // NR by its layers only where no span holds them all
        const auto& x = t.gpu[size_t(r.from)];
        if (x.frequency) spans.addGraph(t.identity.sourceFrameId, r.stage, x.begin, x.end, x.frequency);
    }
    spans.graphDone(t.identity.sourceFrameId);
}

}  // namespace pushmpc::core
