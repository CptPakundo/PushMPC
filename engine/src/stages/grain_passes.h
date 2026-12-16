// grain_passes.h: the numbers the grain stage's two units (grain_meter.cpp, grain_merge.cpp) share with their shaders: thread groups, slots, marks
#pragma once
#include "engine/src/stages/grain.h"
#include "logic/picture/grain.h"   // its bands

namespace pushmpc::core {

// thread groups of the shaders: 8 x 8 pixels, the cut statistic 16 x 16
inline constexpr int kGroupPx = 8, kCutGroupPx = 16;
constexpr auto Groups(auto px) { return (px + (kGroupPx - 1)) / kGroupPx; }
constexpr auto CutGroups(auto px) { return (px + (kCutGroupPx - 1)) / kCutGroupPx; }
// what the passes bind
inline constexpr int kSrvSlots = 7, kPassUavs = 3, kAlignUavs = 7, kCutSrvs = 3, kMergeSrvs = 5;   // views per pass family (all a pass may use: kSrvSlots)
inline constexpr int kCutFlagSlot = 7;                                          // the cut flag's t7
// the frames of a merge (before, centre, after), its noise bands and its last pass
inline constexpr int kTriplet = 3, kLastPass = 3, kCutWords = 3;
using pm::grain::kBands;
// the search: 17 x 17 offsets at the coarsest of its levels; the bias for staying put (MakeAlignConsts)
inline constexpr int kCoarsest = 3, kGm2Offsets = 17 * 17;
inline constexpr double kStayBias = 0.98;
// a GmStage past "waiting": mapped, the worker reads
inline constexpr int kStageMapped = 3;
inline constexpr int kLogFirst = 3;   // how many calls of a kind are logged

}  // namespace pushmpc::core
