// intel_state.h: the state of the Intel stages around the graph and of the ZLUDA upscaler
#pragma once
#include "engine/src/core_types.h"
#include "pushmpc/src/PushCoreIntelVsr.h"
#include "pushmpc/src/PushCoreZludaVsr.h"   // G11: RTX VSR on AMD RX 7000 / 9000 through ZLUDA (worker process)
#include <optional>
#include <string>

namespace pushmpc::core {

// Intel VSR (before the graph) and Intel VPL frame interpolation (after it)
struct IntelState {
    pushmpc::IntelVsrStage ivsr;
    bool ivsrOn = false; uint32_t ivsrW = 0, ivsrH = 0, ivsrFallback = PUSHCORE_SR_METHOD_FSR;
    std::string ivsrNote;
    pushmpc::VplEgress vpl;
    bool vplWanted = false, vplOn = false; uint32_t vplWant = 2;
    int64_t lastRealPts = 0;              // VPL: the previous real frame's time (the generated frames' timestamps)
};

// RTX VSR on AMD through ZLUDA
struct ZludaState {
    // G11: RTX VSR through ZLUDA on RX 7000 / 9000 (decided at open; zludaFailed = it did not start or stopped in this
    // instance: FSR from then on)
    std::optional<pushmpc::ZludaVsrState> zvsr;
    bool zludaFailed = false;
    std::shared_ptr<pushmpc::ZludaVsrSr> zludaSr;
};

}  // namespace pushmpc::core
