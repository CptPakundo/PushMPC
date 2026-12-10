// deband_state.h: the state of the deband pass on the source
#pragma once
#include "engine/src/core_types.h"
#include "pushmpc/src/PushCoreDeband.h"

namespace pushmpc::core {

// the deband pass on the source
struct DebandState {
    // ---- deband (PushMPC's own pass on the source, PushCoreDeband.h) ----
    pushmpc::Deband deband;
    bool debandEligible = false;           // 8-bit SDR stream and the pass initialised on this device
    int debandLogged = -1;                 // last state logged (on/off/strength), to log changes only
};

}  // namespace pushmpc::core
