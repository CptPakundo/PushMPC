// grain_hold_state.h: the one source frame the core holds back while the grain merge runs (its routing: grain_hold.inl)
#pragma once
#include "engine/src/core_types.h"
#include <chrono>

namespace pushmpc::core {

struct GrainHoldState {
    // P418: hold-one-frame on the direct path while the merge runs: frame t waits for t+1's submit, gets the merged
    // luma in its slot there and goes to the graph then (same pts/flags/timing). EOF/pause: poll hands it out unmerged after 250 ms;
    // seek/reload/close drop it. Counts in pendingOut().
    int64_t gmSkipPts = INT64_MIN;   // P664g: the frame whose merge already ran in the hold-off branch (its BUSY resubmit skips it)
    // P686g (route Q, TEST ONLY): q = the held frame entered on the queue path; it leaves into pendingIn (gmQOut), never straight to the graph
    struct GmHeld { bool on = false, debandPending = false, q = false; uint32_t slot = 0; uint64_t copyValue = 0, seq = 0; int64_t pts = 0; uint32_t flags = 0; bool haveTiming = false; PushCoreSubmitTiming timing{}; } gmHeld;
    size_t gmQHeldN() const { return gmHeld.on && gmHeld.q ? 1u : 0u; }   // P686g: the q held frame (its test result is unread, its slot is live)
    int gmNoHoldSeen = 0;   // P637g TEST ONLY: non-warm-up submits counted for PUSHMPC_TEST_GRAIN_MERGE_NOHOLD
    uint64_t gmHeldMerged = 0, gmHeldPlain = 0, gmDebandHeldRuns = 0; bool gmNv12DebandLogged = false;   // P566; P567: deband runs on held frames
    uint64_t gmHeldEntered = 0, gmHeldDropped = 0, gmSwitchMerged = 0, gmSwitchCut = 0, gmBusySite[6] = {};   // P671g TEST ONLY: closed hold totals + BUSY per site (knob on)
    int64_t gmBusyPts = INT64_MIN; std::chrono::steady_clock::time_point gmBusyT0{};
    uint64_t gmQHeldRefused = 0;   // P686g TEST ONLY: canSubmit refusals the q held frame decided (cap or slot)
};

}  // namespace pushmpc::core
