// xefg_state.h: the state of XeSS frame generation behind the graph
#pragma once
#include "engine/src/core_types.h"
#include "pushmpc/src/PushCoreXess.h"   // G10: XeSS frame generation (headless swap chain) and XeSS SR
#include "veyra/pipeline/PushMpcCutGuard.h" // the cut guard of the XeFG route (pushcore's own, on the real frames it hands XeFG)

namespace pushmpc::core {

// XeSS frame generation behind the graph, with its own cut guard
struct XefgState {
    // G10: the XeFG route (fgBackend XEFG): the stage (it owns the outputs), pushcore's own cut guard on the real frames
    // handed to XeFG, copies of the last real frames (the guard holds A / B over a cut pair's generated frames)
    std::unique_ptr<pushmpc::xess::XefgStage> xefg;
    std::unique_ptr<veyra::pipeline::CutGuard> xguard;
    static constexpr uint32_t kXReal = 4, kXLists = 8;
    ComPtr<ID3D12Resource> xreal[kXReal]; uint64_t xrealSeq[kXReal]{}; uint64_t xguardSeq[2]{};
    ComPtr<ID3D12CommandAllocator> xalloc[kXLists]; uint64_t xallocValue[kXLists]{}; ComPtr<ID3D12GraphicsCommandList> xlist; uint32_t xnext = 0;
    int64_t xlastPts = INT64_MIN; uint64_t xseq = 0, xholds = 0, xholdsSkipped = 0, xlastGraphSource = 0;
    bool srXessFailed = false;              // XeSS SR did not start in this instance: FSR from then on
    bool xessSrOn = false;                  // XeSS SR runs in the graph built last
    static constexpr uint32_t kXSource = 64;
    // XeFG sequence -> pushcore source index + the HDR curve stamped at its submit (XeFG has no Batch: its outputs, real and
    // generated, are looked up here by sequence at take, so each carries the settings of its own source frame)
    struct XSource { uint64_t sourceIndex = 0; pushmpc::hdrcurve::Constants curve; };
    XSource xsource[kXSource]{};
};

}  // namespace pushmpc::core
