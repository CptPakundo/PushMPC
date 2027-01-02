// engines/gpu/film_around.h: what is done with a film's pictures around an engine that does none of it: film grain removal in front of it (grain_front.h) and Colour vision assist behind it, on the
// processor (engines/portable/portable_vision.h). Each has its own verdict; here is which goes first where there is no time for both: what the user switched on before what a default did
#pragma once
#include <string>
#include "../portable/portable_vision.h"
#include "grain_front.h"

namespace pmvs::gpu {

// Colour vision assist over the finished pictures of this film. s: a host's settings of an engine of ours (PortableSettings)
template <class S> portable::Seeing SeeingOf(const S& s, const pm::vision::Film& film, int w, int h, double fps) { return { film, w, h, fps, s.preset, s.grain.film, s.threads }; }

struct Around {
    pm::GrainMs grain; portable::Seen seen;
    pm::grain::ShownAs Light() const { return seen.Runs() ? pm::grain::ShownAs::Seen(seen.takes.ms, true) : pm::grain::ShownAs::Films(); }   // of the finished pictures, for who opens grain removal
    double Of(int shown) const { return grain.Of(shown) + seen.takes.ms * shown; }   // for a source picture of which so many are shown
};
// what removal and laying again take of the processor for each of the film's own pictures
inline double OfProcessor(const pm::GrainMs& g) { return (g.processor ? g.ms : 0) + (g.back.processor ? g.back.ms : 0); }
// film: the picture as removal gets it; seeing: of the finished one
inline Around AroundFilm(const pm::grain::Wish& wish, Size film, portable::Seeing seeing)
{
    Around a; const auto grain = [&] { return GrainBeside(wish, film, { seeing.w, seeing.h, a.Light() }); };
    if (wish.byHand) a.grain = grain(), seeing.beside = OfProcessor(a.grain);
    a.seen = portable::SeenOn(seeing); if (!wish.byHand) a.grain = grain();
    return a;
}

// ... as an engine module hears it whose host does both itself (pmeng.h own_pictures)
inline std::string AroundOptions(const Around& a) { return GrainOptions(a.grain) + (a.seen.Runs() ? pm::Printed("seen_ms=%.3f\n", a.seen.takes.ms) : ""); }

}  // namespace pmvs::gpu
