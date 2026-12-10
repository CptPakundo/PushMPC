// grain_passes.h: the numbers the grain stage's two units (grain_meter.cpp, grain_merge.cpp) share with their shaders: thread groups, slots, marks
#pragma once
#include "engine/src/stages/grain.h"
#include "logic/picture/grain.h"   // its bands
#include <iterator>

namespace pushmpc::core {

// thread groups of the shaders: 8 x 8 pixels, the cut statistic 16 x 16
inline constexpr int kGroupPx = 8, kCutGroupPx = 16;
constexpr auto Groups(auto px) { return (px + (kGroupPx - 1)) / kGroupPx; }
constexpr auto CutGroups(auto px) { return (px + (kCutGroupPx - 1)) / kCutGroupPx; }
// what the passes bind
inline constexpr int kSrvSlots = 7, kPassUavs = 3, kCutSrvs = 3, kMergeSrvs = 5, kTileTex = 5;   // views per pass family (all a pass may use: kSrvSlots)
inline constexpr int kCutFlagSlot = 7, kSubPixelSlot = 3;                                          // the cut flag's t7, the sub-pixel seed's u3
// the frames of a merge (before, centre, after), its noise bands and its last pass
inline constexpr int kTriplet = 3, kLastPass = 3, kCutWords = 3;
using pm::grain::kBands;
// the search: 17 x 17 offsets at the coarsest of its levels, 3 x 3 in the refinement; the bias for staying put (MakeAlignConsts)
inline constexpr int kCoarsest = 3, kGm2Offsets = 17 * 17, kRefineOffsets = 3 * 3;
inline constexpr double kStayBias = 0.98;
// states past "waiting": GmStage (mapped, the worker reads), GmAFeedEnt (unpacked), the slot tile (failed)
inline constexpr int kStageMapped = 3, kFeedUnpacked = 3, kTileFailed = 3;
// meter (c): 16 tiles of 400 blocks, 11 values each; its gradient taps' fine sigma; its tile textures up to the two flows
inline constexpr int kMcTileBlocks = 400, kMcBlocks = 16 * kMcTileBlocks, kMcBlockWords = 11, kTileFlowEnd = 3;
inline constexpr double kFineSigma = 1.5;
// TEST ONLY: profile marks (GrainStage::kGmPName, gmPNm), the steps of a level among them, and the marks of the crop merge
inline constexpr int kMarkPyramid = 3, kMarkFinest = 7, kMarkPix = 9, kMarkWarmUp = 11, kMarkChainEnd = 12, kStepBlocks = 3, kStepMedian = 5;
inline constexpr int kMarks = int(std::size(GrainStage::kGmPName)), kLevelSteps = (GrainStage::kGmPN - kMarks) / (kCoarsest + 1);
inline constexpr int kMarkPass0 = 3, kMarkPass2 = 5, kMarkPass3 = 6, kMarkEnd = 7, kProfSplit = 3;
// TEST ONLY: how many calls are logged or watched, what a dump holds, the median self-test's input (an LCG, uneven spacings)
inline constexpr int kLogFirst = 3, kWatchCalls = 5, kDumpLevels = 6, kDumpRuns = 40, kDumpHead = 3;
inline constexpr uint64_t kLcgMul = 6364136223846793005ull, kLcgAdd = 1442695040888963407ull;
inline constexpr uint32_t kSpacings = 97u;

}  // namespace pushmpc::core
