// pm::step::State: the facts of the graph that runs, and the one place that turns them into Decide's Running (plan_types.h). The host
// reads the facts once per decision; pure: no clock, lock or thread. The rest of the stepper's state joins here (a06 to a12).
#pragma once
#include "../methods.h"      // the method and quality behind pushcore's numbers
#include "../plan_types.h"   // Running

namespace pm::step {

struct State {
    bool active;                      // a graph delivers frames; without one only the guard's hysteresis stays (the next open's plan)
    uint32_t fgRun;                   // the method pushcore reports (its own fallback included); none or unknown: no tier
    const PushCoreSettings& applied;  // what the graph was asked for
    bool rung2Avail;                  // the running VFG graph has the fast model loaded
    bool swapLatch;                   // P603: Auto plans the swap behind the live rung: it costs the true tier, without rung 2
    int costAsk, ladderCap;           // the ladder word: the per-frame-cost code (pending or landed) and the half's k (0 = none)

    Running running() const
    {
        Running r; r.guardFlowRunning = applied.multiplier >= 2 ? (applied.cutGuard == kCutGuardFlow ? 1 : 0) : -1;
        if (!active) return r;
        if (KnownFg(fgRun)) {
            const FgMethod m = applied.multiplier >= 2 ? MethodOf(applied.fgBackend) : FgMethod::Auto;
            r.fgRunningMethod = int(m); r.fgRunningQ = CoreFgQuality(m, applied); r.fgRunningMult = int(applied.multiplier); r.rung2Loaded = rung2Avail && !swapLatch;
        }
        r.nrRunningSize = applied.nr ? int(applied.nrSize) : -1;   // also without frame generation
        r.ladderUpCap = costAsk; r.ladderFloor = swapLatch ? ladderCap : 0; r.halfHold = ladderCap > 0 && !swapLatch;
        return r;
    }
};
static_assert(int(FgMethod::Auto) == 0);   // Running.fgRunningMethod: 0 = none
// the plan the ladder's half would lift to: the tier must hold without rung 2 once the ladder lets it go (CAD-23), and nothing holds the multiplier or the tiers
inline Running LiftTrial(Running r) { r.rung2Loaded = false; r.ladderFloor = 0; r.halfHold = false; return r; }

}  // namespace pm::step
