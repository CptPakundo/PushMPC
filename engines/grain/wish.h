// engines/grain/wish.h: what a stream's user asked of grain removal, and who hears of it (front.h StreamFront takes it).
#pragma once
#include <array>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include "../../logic/number.h"   // Printed
#include "../../logic/picture/grain.h"
#include "../../logic/status/lack.h"

namespace pm::grain {

struct Wish {
    bool on = false, byHand = false;                       // byHand: the user's own word, no default's
    double strength = kStrengthDefault;
    std::function<void(const std::string&)> log, detail;   // what the user should know, once each; every line of the meter, from its thread too
    std::function<void(const pm::live::Lack&)> lacks;      // ... and who tells the app where it does not run, and why; or that it does (why empty)
    std::optional<std::array<double, kBands>> levels;      // a test's strengths as they are, instead of the measured ones
    double fps = 0; std::string preset;                    // the film's rate and the user's preset: how long it may take for a picture (fps 0: not known, judged as a film is planned: kFilmFps)
    bool anyFilm = false;                                  // nobody tells one film from the next here (Capture): behind each gap may be another one, so the meter looks at once; what is known stays in force until that says otherwise
    std::string film;                                      // the player's own name of the film: opened again under the same one (mpv makes its filter anew at every seek) it keeps its verdict (cost.h OneFilm); "": each open is a film
    int threads = 0;                                       // the processor's, where it does the work (0 or less: as many as its engine takes)
    bool back = false;                                     // as much and as coarse grain goes back over each finished picture (back.h)
    double inFront = 0;                                    // inside an engine, on false and back true: the ms removal takes in front of it, of the same card's time
    double before = 0;                                     // where a default switched it on: the ms of the card's time that go before it for each picture (Auto's HDR); it runs in what they leave. Of the finished picture's light (ShownAs), never a host's to fill
    double beforeOwn = 0;                                  // ... and of the processor's, where it is the one that takes it out (Colour vision assist behind the engine)
    double across = 0, down = 0;                           // with levels: how alike neighbours are, in place of what the meter would say
    struct Cannot { const char* kind = ""; std::string why; } cannot;   // the host has no picture to give for it, whatever the user asked (the app's word, lack.h, and the log's): nobody is asked who could do it
    std::string device; bool allowCpu = false;             // in front of an engine (engines/gpu/grain_front.h): the card that is asked first (vk_context.h DeviceRequest's words), or kProcessor
};
inline constexpr const char* kProcessor = "cpu";   // Wish::device where the user named the processor: no card is asked
inline std::string TooSlow(double ms, double left) { return pm::Printed("too slow here: %.1f ms a picture, %.1f ms are left for it", ms, left); }
// The light the finished pictures are shown in: the film's own, or HDR made of it on the same card (ms: what that takes for each picture). In HDR their codes are not those the grain was measured in, so none goes
// back, and what HDR takes goes before a removal that a default switched on. No default: a host that takes grain out in front of its engine says it, or does not compile
class ShownAs {
public:
    static constexpr ShownAs Films() { return { false, 0 }; }
    static constexpr ShownAs Hdr(double ms) { return { true, ms }; }
    static constexpr ShownAs Seen(double ms, bool processor = false) { return { false, ms, processor }; }   // the film's light, and something that takes so much is laid over it (Colour vision assist); processor: of its time
    static constexpr ShownAs Of(std::optional<double> hdrMs) { return hdrMs ? Hdr(*hdrMs) : Films(); }
    constexpr bool film() const { return !hdr_; }
    constexpr double ms(bool processor = false) const { return processor == processor_ ? ms_ : 0; }   // of the card's time, or of the processor's
private:
    constexpr ShownAs(bool hdr, double ms, bool processor = false) : hdr_(hdr), ms_(ms), processor_(processor) {}
    bool hdr_; double ms_; bool processor_;
};
// a finished picture, over which the grain goes back: its size, by which that is judged, and its light
struct Finished { int w, h; ShownAs light; };
// the user's wish (asked.h) for one film, and who hears of it
inline Wish OfFilm(Wish w, double fps, std::function<void(const std::string&)> log = {}, std::function<void(const std::string&)> detail = {}) { w.fps = fps; w.log = std::move(log); w.detail = std::move(detail); return w; }
// ... and which device takes it out in front of an engine: processor: the user named that one; device, allowCpu: the card's (Wish)
struct Device { bool processor = false; std::string name = {}; bool allowCpu = false; };
inline Wish Without(Wish w, const char* kind, std::string why) { w.back = false; w.cannot = { kind, std::move(why) }; return w; }
inline Wish OnDevice(Wish w, Device on) { w.device = on.processor ? kProcessor : std::move(on.name); w.allowCpu = on.allowCpu; return w; }

}  // namespace pm::grain
