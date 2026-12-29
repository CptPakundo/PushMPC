// engines/grain/asked.h: the stored settings' word on grain removal as every portable engine takes it.
#pragma once
#include <string>
#include "../../logic/auto/policy_set.h"   // the preset's word for Auto
#include "../../logic/settings/settings.h"
#include "../../logic/settings/settings_table.h"
#include "wish.h"

namespace pm::grain {

// GrainRemoval (Auto: the preset's autoOn, off as shipped), GrainStrength and GrainRestore
inline Wish Asked(const Settings& p)
{
    Wish w;
    w.on = AutoSwitch(p.grainRemoval, policy::AutoOn(policy::OrderOf(p.preset).policy, settings::kTable[settings::kRow_grainRemoval].field), false) != 0;
    w.byHand = p.grainRemoval != kAuto; w.back = w.on && p.grainRestore; w.strength = p.grainStrength; w.preset = p.preset; w.threads = p.portableThreads;
    return w;
}

}  // namespace pm::grain
