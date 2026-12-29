// What VapourSynth tells of the film that plays (logic/auto/step/playing.h), for every engine there. The player asks for pictures by number, and may ask late: our work is the time spent
// inside the pipeline for one source picture, so a paused window or a slow source leaves it small, and then nothing is given up. No VapourSynth, lock or clock here (tests/unit/vs_sched_test.cpp)
#pragma once
#include "../../../logic/auto/step/playing.h"
#include "schedule.h"

namespace pmvs {

// output n was handed over (its pacing record). true: another source picture began, and the film may be judged
inline bool Handed(pm::step::PlayingFilm& film, const Grid& grid, int64_t n, const pm_pacing& p)
{
    const Pos at = grid.Map(n);
    return film.Handed({ .handoff = p.handoff }, grid.Pts(at.src, at.sub), at.src, double(p.handoff - p.asked) / 1e4);   // when it asked is in the work alone: a request that waits is no sign that all is well
}

} // namespace pmvs
