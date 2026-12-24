// engines/grain/wish.h: what a stream's user asked of grain removal, and who hears of it (front.h StreamFront takes it).
#pragma once
#include <array>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include "../../logic/picture/grain.h"

namespace pm::grain {

struct Wish {
    bool on = false;
    double strength = kStrengthDefault;
    std::function<void(const std::string&)> log, detail;   // what the user should know, once each; every line of the meter, from its thread too
    std::optional<std::array<double, kBands>> levels;      // a test's strengths as they are, instead of the measured ones
    double fps = 0; std::string preset;                    // the film's rate and the user's preset: how long it may take for a picture (fps 0: not known, judged as a film is planned: kFilmFps)
    std::string film;                                      // the player's own name of the film: opened again under the same one (mpv makes its filter anew at every seek) it keeps its verdict (cost.h OneFilm); "": each open is a film
    int threads = 0;                                       // the processor's, where it does the work (0 or less: as many as its engine takes)
    bool back = false;                                     // as much and as coarse grain goes back over each finished picture (back.h)
    double inFront = 0;                                    // inside an engine, on false and back true: the ms removal takes in front of it, of the same card's time
    double across = 0, down = 0;                           // with levels: how alike neighbours are, in place of what the meter would say
    int shownW = 0, shownH = 0;                            // the finished picture's size (0: the film's): what putting it back takes goes by it
    std::string device; bool allowCpu = false;             // in front of an engine (engines/gpu/grain_front.h): the card that is asked first (vk_context.h DeviceRequest's words), or kProcessor
};
inline constexpr const char* kProcessor = "cpu";   // Wish::device where the user named the processor: no card is asked
// the user's wish (asked.h) for one film, and who hears of it
inline Wish OfFilm(Wish w, double fps, std::function<void(const std::string&)> log = {}, std::function<void(const std::string&)> detail = {}) { w.fps = fps; w.log = std::move(log); w.detail = std::move(detail); return w; }
// ... and which device takes it out in front of an engine; processor: the user named that one
inline Wish OnDevice(Wish w, bool processor, std::string device, bool allowCpu) { w.device = processor ? kProcessor : std::move(device); w.allowCpu = allowCpu; return w; }

}  // namespace pm::grain
