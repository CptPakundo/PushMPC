// pushcore: the frame generation groups right after the GPU idled run cold, and their GPU time is not what the stream
// costs (P71, from Veyra 2.2.3's FgRecoveryBudget warm-up: "the first 2 full groups after a reset are warm-up"; it measured
// a cold 4K VFG High 3X group at 74-80 ms against 39 ms steady, and that one sample kept even the 2X step-down out for
// 24 s). pushcore starts the count on every reset pair: a flush (a seek, while playing too), a reload, the first frame of
// a graph, and a host's discontinuity flag (mpvnative's seek is only the flag; a catch-up skip loses two samples, no
// more). The groups are run and counted as usual (PushCoreStats fgFull / fgReduced); their GPU timings, and the reset
// pair's seed group's, are kept out of the admission's cost windows (costFull / costReduced) and out of the timings
// handed to the hosts (Auto's learned costs), as round 15a does for pairs made at the old multiplier.
//
// Header-only: engine/src/PushCoreGpu.cpp uses it; routes\dshow\tools\auto_test.cpp replays a seek storm through it.
#pragma once

namespace pushmpc {

struct ColdGroups {
    static constexpr int kGroups = 2;
    int left = 0;
    // a reset pair (flush, reload, first frame, a discontinuity): the next kGroups evaluated groups are cold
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
