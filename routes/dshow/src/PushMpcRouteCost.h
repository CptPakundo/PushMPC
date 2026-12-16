// PushMpcRouteCost.h: the hosts' one reader of the held-frame route's measured work from a pushcore_stats answer
// (pm::RouteCost, logic/auto/plan_types.h). The MPC-HC filter (FG admission, the Auto tick) and the mpv engine (d3d11_backend.cpp)
// both use it, so both count the same term. Kept apart from logic/auto, which stays free of the ABI header
// (its users build without include paths); routes/dshow/tools/reload_test.cpp checks it against old and new cores.
#pragma once

#include <cmath>
#include "../../../logic/auto/plan_types.h"   // RouteCost
#include "pushmpc/pushcore_abi.h"

namespace pm {

// The route block (round 6; a core that has it answers structSize >= PUSHCORE_STATS_SIZE_ROUTE_COST), only while the
// route is armed: that is the work the graph's stage costs leave out (FG admission and Auto add it as its own term). An
// older core, a failed call or a disarmed route: nothing measured. Round 12b: lineInCompose from the stage block (the
// cost study; structSize >= PUSHCORE_STATS_SIZE_STAGE_COST): the hold compose carried line art in its window (composeLine
// measured), so the term already holds the line-art compose. A core without the stage block: false (Decide keeps its
// line-art prior, as before).
inline RouteCost RouteCostFromStats(const PushCoreStats& st, bool ok)
{
    RouteCost r;
    if (!ok || st.structSize < PUSHCORE_STATS_SIZE_ROUTE_COST || !st.routeArmed) return r;
    r.testMs = st.testMsP50; r.repairMs = st.repairMsP50; r.composeMs = st.composeMsP50;
    r.repairShare = st.repairShare; r.composeShare = st.composeShare;
    r.lineInCompose = st.structSize >= PUSHCORE_STATS_SIZE_STAGE_COST && st.composeLineMsP50 > 0 && std::isfinite(st.composeLineMsP50);
    return r;
}

// P492 (ladder rung 2): the core runs VFG with the per-pair fast model loaded (the VFG fast block, structSize >=
// PUSHCORE_STATS_SIZE_VFG_FAST). An older core, a failed call, another route or no fast model: no rung 2.
inline bool Rung2Available(const PushCoreStats& st, bool ok)
{
    return ok && st.structSize >= PUSHCORE_STATS_SIZE_VFG_FAST && st.fgBackend == PUSHCORE_FG_VFG && st.vfgFastLoaded == 1;
}

}  // namespace pm
