// logic/picture/vision_film.h: Colour vision assist (colour_vision.h) over one film, as the hosts of our own engines have it: what the user asked for, and what the film's codes stand for. One answer for
// the engine that lays it over its pictures itself and for the processor's step behind one that does not (engines/portable/vision_rows.h). Pure
#pragma once
#include <string>
#include "../number.h"   // Printed
#include "colour_vision.h"
#include "out_yuv.h"

namespace pm::vision {

// how a film holds light, by what it says of itself
constexpr Light LightOf(const FilmColour& c) { return c.transfer == FilmColour::kPq ? Light::Pq : c.transfer == FilmColour::kHlg ? Light::Hlg : Light::Sdr; }

struct Film {
    Wish wish; YuvColour codes; Light light = Light::Sdr;
    bool foreign = false;   // its codes are no colours until the player makes them (Dolby Vision's own): nothing here can tell them apart
    constexpr bool On() const { return wish.On() && !foreign; }
    friend constexpr bool operator==(const Film& a, const Film& b) { return a.wish == b.wish && a.codes == b.codes && a.light == b.light && a.foreign == b.foreign; }
};
constexpr Film FilmOf(const Wish& asked, const FilmColour& is, bool foreign = false) { return { asked, { is.matrix, is.range }, LightOf(is), foreign }; }
inline std::string Words(const Film& f)   // for a log
{
    constexpr const char* kEye[kKinds] = { "", "red", "green", "blue" }; constexpr const char* kLight[] = { "an ordinary film", "a PQ film", "an HLG film", "" };
    return f.On() ? pm::Printed("on, %s-weak, %u %%, %s", kEye[uint32_t(f.wish.kind)], f.wish.percent, kLight[uint32_t(f.light)]) : "off";
}
inline constexpr const char* kForeign = "left out, this film's picture becomes colours only in the player (Dolby Vision)";   // for a log

}  // namespace pm::vision
