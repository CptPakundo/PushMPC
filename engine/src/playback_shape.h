// playback_shape.h: the multiplier and the colour mode that play: the core's state (core_state.h) and the egress (stages/egress.h)
// read it, so it stands without the rest of the core's state
#pragma once
#include "engine/src/PushCoreEabi.h"       // E-ABI: the extMask block -> engine values (logic/settings/eabi_rules.h, also checked in tests/contract)
#include "engine/src/PushCoreHdrOut.h"     // PASS-5: the curve record in force + the published output HDR info (one lock)
#include <cstdint>

namespace pushmpc::core {

struct PlaybackShape {
    uint32_t multiplier = 1;              // outputs per source frame (what the renderer paces by)
    uint32_t graphMultiplier = 1;         // the graph's built multiplier (> multiplier only with held-frame re-timing)
    uint32_t retimeK = 0;                 // buildFromPushMpc: multiplier when the graph is built larger for re-timing
    pushmpc::eabi::Resolved eabi;         // buildFromPushMpc: the E-ABI values of this graph (mask 0 = none applied)
    pm::areas::List boxes{};              // buildFromPushMpc: the areas left alone, for the frames any method adds (eabi's are the graph's own method's)
    bool fg = false;
    bool hdrIn = false, hdrOut = false;
    pushmpc::hdrout::State hdrInfo;   // HDRC-2 curve record (Batch::curve stamps its k) + PASS-4 output HDR info: PushCoreHdrOut.h
};

}  // namespace pushmpc::core
