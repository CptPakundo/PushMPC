// hold_plan_state.h: what the planner thread knows of the last pairs when it plans the holds (HoldPlan.h; PushCoreGpu.cpp holdClassify)
#pragma once
#include "engine/src/core_types.h"
#include <atomic>
#include <map>
#include <utility>

namespace pushmpc::core {

struct HoldPlanState {
    std::map<uint64_t, float> meanOf;                           // planner thread: grid means
    std::map<uint64_t, std::vector<pushmpc::held::ObjectClass>> objOf;
    std::map<uint64_t, pushmpc::held::TransientMarks> marksOf;
    std::map<uint64_t, std::array<pushmpc::held::HoldPlan, 2>> holdOf;
    std::vector<int16_t> slidX, slidY;
    pushmpc::held::ShowClassifier showClass;
    std::atomic<uint32_t> animClassNow{0};
    std::atomic<bool> holdAnimNow{false};
    std::atomic<double> holdMatchMs{0.0};                       // planner CPU per pair for the block match (running mean)
    std::map<uint64_t, std::pair<float, float>> camFixOf;      // planner thread: MatchBlocks' camera correction per pair (compose warp)
    pushmpc::held::FilmTimeDetector filmTime;                  // P9 (off unless PUSHCORE_HOLD_FILM_TIME): 24p-grid drawings in 29.97
    std::map<uint64_t, float> filmSwitchOf;                    // per pair: the drawn layer's film-time switch t (-1: none)
    std::map<uint64_t, int64_t> ptsOf;                         // planner thread: the frames' submitted pts (100 ns)
    std::atomic<uint64_t> holdScrollPairs{0};                   // pairs with a scrolling layer (credits; ScrollPair), planner thread
};

}  // namespace pushmpc::core
