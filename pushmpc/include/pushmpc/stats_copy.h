// pushcore_stats' copy rule (C++ helper; pushcore_abi.h stays plain C). PushCoreStats only grows at its end; a caller
// passes its own sizeof in structSize and gets the struct as far as both it and the core know it, never a byte past
// the caller's structSize; the size written comes back in structSize, so a caller sees which appended blocks it got.
// The cores since M2c copy this way (an old core with a smaller struct returns its own size; a new core with an old
// caller writes only the caller's part). reload_test checks both directions.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include "pushmpc/pushcore_abi.h"

namespace pushmpc {

// dst->structSize: the caller's size; coreSize: sizeof(PushCoreStats) of the core that answers. Returns the size written.
inline uint32_t CopyStatsPrefix(PushCoreStats* dst, const PushCoreStats& src, uint32_t coreSize)
{
    const uint32_t n = std::min<uint32_t>(dst->structSize, coreSize);
    PushCoreStats tmp = src;
    tmp.structSize = n;
    std::memcpy(dst, &tmp, n);
    return n;
}
// the caller side: did the answer carry the route block (round 6)?
inline bool StatsHaveRouteBlock(const PushCoreStats& st) { return st.structSize >= PUSHCORE_STATS_SIZE_ROUTE_COST; }
// ... and the stage block (the cost study)?
inline bool StatsHaveStageBlock(const PushCoreStats& st) { return st.structSize >= PUSHCORE_STATS_SIZE_STAGE_COST; }

}  // namespace pushmpc
