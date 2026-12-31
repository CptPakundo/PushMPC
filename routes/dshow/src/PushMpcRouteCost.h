// PushMpcRouteCost.h: the hosts' one reader of the held-frame route's measured work from a pushcore_stats answer
// (pm::RouteCost, logic/auto/plan_types.h). The MPC-HC filter (FG admission, the Auto tick) and the mpv engine (d3d11_backend.cpp)
// both use it, so both count the same term. Kept apart from logic/auto, which stays free of the ABI header
// (its users build without include paths); routes/dshow/tools/reload_test.cpp checks it.
#pragma once

#include <cmath>
#include "../../../logic/auto/plan_types.h"   // RouteCost
#include "pushmpc/pushcore_abi.h"

namespace pm {

// The route's work, only while the route is armed: that is what the graph's stage costs leave out (FG admission and Auto add it as its own
// term). A failed call or a disarmed route: nothing measured. lineInCompose: the hold compose carried line art in its window (composeLine
// measured), so the term already holds the line-art compose.
inline RouteCost RouteCostFromStats(const PushCoreStats& st, bool ok)
{
    RouteCost r;
    if (!ok || !st.routeArmed) return r;
    r.testMs = st.testMsP50; r.repairMs = st.repairMsP50; r.composeMs = st.composeMsP50;
    r.repairShare = st.repairShare; r.composeShare = st.composeShare;
    r.lineInCompose = st.composeLineMsP50 > 0 && std::isfinite(st.composeLineMsP50);
    return r;
}

// P492 (ladder rung 2): the core runs VFG with the per-pair fast model loaded. A failed call, another route
// or no fast model: no rung 2.
inline bool Rung2Available(const PushCoreStats& st, bool ok)
{
    return ok && st.fgBackend == PUSHCORE_FG_VFG && st.vfgFastLoaded == 1;
}

}  // namespace pm
