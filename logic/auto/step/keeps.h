// What a delivery-cap step keeps as it runs (a09): the cap lowers the multiplier alone, which the core applies live; the fields that path
// would rebuild for stay as they run. The three rules came word for word from the filter's Auto header. P = the core's settings.
#pragma once
#include <cstdint>

namespace pm {

// P461: the delivery cap just tightened (none -> a cap, or a lower cap): that step changes the multiplier alone, which
// pushcore applies live (no swap); the frame generation quality and the VSR level stay as they run for that step, so a cap
// never turns into a seamless swap (run r11: 8x q0 -> 4x q1). A later decision may still change them on its own
inline bool CapJustTightened(int capNow, int capApplied) { return capNow > 0 && (capApplied <= 0 || capNow < capApplied); }
// P464: a cap step lowers the multiplier alone (pushcore's live path, liveMultiplierOk). At the lower multiplier Decide may
// also flip fields that path rebuilds for: the upscaler (Prefer smoothness: GivesWay takes the anime upscaler once
// the cap evens the two multipliers), the cut guard's optical flow (more room at a lower multiplier) and the hold flags
// (deferred since the last input change; the cap counts as one). They stay as they run for the step. P = PushCoreSettings.
// Returns what was kept: 1 the upscaler (method, anime model, style, level), 2 the cut guard, 4 the hold flags.
template <class P> inline unsigned CapStepKeepRunning(const P& cur, P& next)
{
    unsigned kept = 0;
    if (next.sr && cur.sr && (next.srMethod != cur.srMethod || next.animeSrModel != cur.animeSrModel || next.srFamily != cur.srFamily)) {
        next.srMethod = cur.srMethod; next.animeSrModel = cur.animeSrModel; next.srFamily = cur.srFamily; next.srQuality = cur.srQuality; kept |= 1u;
    }
    if (next.cutGuard != cur.cutGuard) { next.cutGuard = cur.cutGuard; kept |= 2u; }
    if (next.holdFlags != cur.holdFlags) { next.holdFlags = cur.holdFlags; kept |= 4u; }
    return kept;
}
// P464: while the cap whose step kept the running choice stays, a later decision at the same multiplier does not switch the
// upscaler to an anime model (animeMethod = PUSHCORE_SR_METHOD_PMML): heavier, and a rebuild; a lighter switch stays free
template <class P> inline bool CapHoldUpscaler(const P& cur, P& next, uint32_t animeMethod)
{
    if (!next.sr || !cur.sr || next.srMethod != animeMethod || (cur.srMethod == animeMethod && next.animeSrModel == cur.animeSrModel)) return false;
    next.srMethod = cur.srMethod; next.animeSrModel = cur.animeSrModel; next.srFamily = cur.srFamily; next.srQuality = cur.srQuality;
    return true;
}

}  // namespace pm
