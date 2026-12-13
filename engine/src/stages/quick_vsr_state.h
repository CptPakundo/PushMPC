// quick_vsr_state.h: the state of the fast start's upscaler
#pragma once
#include "engine/src/core_types.h"
#include "pushmpc/src/PushCoreQuickVsr.h"   // fast start Route B: driver RTX VSR through the D3D11 video processor

namespace pushmpc::core {

// fast start: RTX VSR through the D3D11 video processor
struct QuickVsrState {
    // ---- fast start, Route B (PUSHCORE_FLAG_QUICK_VSR, PushCoreQuickVsr.h) ----
    pushmpc::QuickVsr qvsr;
    uint32_t qvsrSrcW = 0, qvsrSrcH = 0;   // the source size before the video processor (stream holds the scaled size)
};

}  // namespace pushmpc::core
