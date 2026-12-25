// grain_passes.h: the numbers the grain stage's units (grain_meter.cpp, grain_merge.cpp) share
#pragma once
#include "logic/picture/grain.h"   // its bands

namespace pushmpc::core {

using pm::grain::kBands;
inline constexpr int kTriplet = 3;       // the frames of a merge: before, centre, after

}  // namespace pushmpc::core
