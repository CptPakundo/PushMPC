// intel_state.h: the state of the Intel stages around the graph and of the ZLUDA upscaler
#pragma once
#include "engine/src/core_types.h"
#include "engine/src/stages/outflow.h"   // Outflow::Vpl: what the outflow reads of VPL
#include "pushmpc/src/PushCoreIntelVsr.h"
#include "pushmpc/src/PushCoreZludaVsr.h"   // G11: RTX VSR on AMD RX 7000 / 9000 through ZLUDA (worker process)
#include <optional>
#include <string>

namespace pushmpc::core {

// Intel VSR (before the graph) and Intel VPL frame interpolation (after it; the outflow reads it as Outflow::Vpl)
struct IntelState : Outflow::Vpl {
    pushmpc::IntelVsrStage ivsr;
    bool ivsrOn = false; uint32_t ivsrW = 0, ivsrH = 0, ivsrFallback = PUSHCORE_SR_METHOD_FSR;
    std::string ivsrNote;
    pushmpc::VplEgress vpl;
    bool vplWanted = false, vplOn = false; uint32_t vplWant = 2;
    int64_t lastRealPts = 0;              // VPL: the previous real frame's time (the generated frames' timestamps)
    bool vplLive() const override { return vplOn; }
    bool vplStart(ID3D12Resource* r, uint64_t v, bool d, std::string& why) override { return vpl.start(r, v, d, why); }
    bool vplBusy() const override { return vpl.busy(); }
    bool vplWait(uint32_t ms) override { return vpl.waitDone(ms); }
    bool vplFinish(uint64_t& v, std::vector<pushmpc::VplEgress::Gen>& g, std::string& why) override { return vpl.finish(v, g, why); }
    void vplReleased(int slot, uint64_t v) override { vpl.released(slot, v); }
    uint32_t vplMultiplier() const override { return vpl.multiplier(); }
    double vplLastMs() const override { return vpl.lastMs(); }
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
