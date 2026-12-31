// engines/grain/asked.h: the stored settings' word on grain removal as every portable engine takes it.
#pragma once
#include <string>
#include "../../logic/auto/methods.h"      // GrainRemovalFor
#include "../../logic/auto/policy_set.h"   // the preset's word for Auto
#include "../../logic/settings/settings.h"
#include "wish.h"

namespace pm::grain {

// GrainRemoval (Auto: the preset's autoOn, off as shipped), GrainStrength and GrainRestore. film: what the host knows of it, as the core's plan is told it (nothing: an unknown bitrate, not drawn)
inline Wish Asked(const Settings& p, const Source& film = {})
{
    Wish w; const policy::Layer& preset = policy::OrderOf(p.preset).policy;
    w.on = GrainRemovalFor(p, preset, SourceFacts(preset, p, film)) != 0;
    w.byHand = p.grainRemoval != kAuto; w.back = w.on && p.grainRestore; w.strength = p.grainStrength; w.preset = p.preset; w.threads = p.portableThreads;
    return w;
}

}  // namespace pm::grain
