// pushcore: the frame generation groups right after the GPU idled run cold, and their GPU time is not what the stream
// costs (P71, from Veyra 2.2.3's FgRecoveryBudget warm-up: "the first 2 full groups after a reset are warm-up"; it measured
// a cold 4K VFG High 3X group at 74-80 ms against 39 ms steady, and that one sample kept even the 2X step-down out for
// 24 s). pushcore starts the count when the GPU idled for the stream: a flush (a seek, while playing too), a reload, the
// first frame of a graph. It does not start on a caller's discontinuity flag alone (a catch-up skip): the GPU kept
// working then. The groups are run and counted as usual (PushCoreStats fgFull / fgReduced); their GPU timings are kept out
// of the admission's cost windows (costFull / costReduced) and out of the timings handed to the hosts (Auto's learned
// costs), as round 15a does for pairs made at the old multiplier.
//
// Header-only: pushmpc/src/PushCoreGpu.cpp uses it; filter\tools\auto_test.cpp replays a seek storm through it.
#pragma once

namespace pushmpc {

struct ColdGroups {
    static constexpr int kGroups = 2;
    int left = 0;
    // the GPU idled (flush, reload, first frame): the next kGroups evaluated groups are cold
    void Start() { left = kGroups; }
    // one evaluated frame generation group (full or reduced; a pair without generated frames is none): true = cold
    bool Take(bool group)
    {
        if (!group || left <= 0) return false;
        --left;
        return true;
    }
};

} // namespace pushmpc
