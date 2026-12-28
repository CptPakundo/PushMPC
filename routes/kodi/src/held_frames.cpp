// held_frames.cpp: repeats of a drawing (animation on twos, threes, fours: cadence.h HeldCadence)
#include "../../../base/env.h"   // the one environment reader
#include "adapter.h"

namespace pmkodi {

// PUSHMPC_DEDUP=0 turns it off
bool DedupWanted(const CodecSys* sys) { return PaceK(sys) > 1 && !(pm_env("PUSHMPC_DEDUP") && pm_env("PUSHMPC_DEDUP")[0] == '0'); }

bool HeldStep(CodecSys* sys, int64_t pts, bool contiguous, bool pushed)
{
    const bool dup = pushed && Eng(sys)->LastDup();
    const bool pair = pushed && Eng(sys)->HavePair();
    for (const pmk::Slot& s : sys->held.cad.Next(pts, dup, contiguous, PaceK(sys), pair)) Queue(sys, Out{s, Prev(sys).slot, s.newest});
    return dup;
}
void HeldDrain(CodecSys* sys) { for (const pmk::Slot& s : sys->held.cad.Drain()) Queue(sys, Out{s, Prev(sys).slot, true}); }   // with held repeats
void HeldReset(CodecSys* sys) { sys->held.cad.Reset(); }
void HeldClose(CodecSys* sys)
{
    if (sys->held.cad.Repeats()) Log(ADDON_LOG_INFO, "held frames: %llu repeats waited for the next drawing, %llu stills",
                              static_cast<unsigned long long>(sys->held.cad.Repeats()), static_cast<unsigned long long>(sys->held.cad.Stills()));
}

} // namespace pmkodi
