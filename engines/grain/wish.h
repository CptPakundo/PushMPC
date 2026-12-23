// engines/grain/wish.h: what a stream's user asked of grain removal, and who hears of it (front.h StreamFront takes it).
#pragma once
#include <array>
#include <functional>
#include <optional>
#include <string>
#include "../../logic/picture/grain.h"

namespace pm::grain {

struct Wish {
    bool on = false;
    double strength = kStrengthDefault;
    std::function<void(const std::string&)> log, detail;   // what the user should know, once each; every line of the meter, from its thread too
    std::optional<std::array<double, kBands>> levels;      // a test's strengths as they are, instead of the measured ones
    double fps = 0; std::string preset;                    // the film's rate and the user's preset: how long it may take for a picture (fps 0: not known, nobody judges it)
    int threads = 0;                                       // the processor's, where it does the work (0 or less: as many as its engine takes)
};

}  // namespace pm::grain
