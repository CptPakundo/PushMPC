// A film that falls behind on PushMPC's core in VapourSynth (step/film.h, the one rule): what this host knows of it. Late: the film's own time runs behind the clock at the
// hand-over. Our work: the time spent inside the pipeline for one source picture. A player that asks late, a paused window or a slow source leaves that time small, and then
// nothing is given up. Only in playback (Enhance playback=1), never in an encode, where slower than real time is normal. No VapourSynth, lock or clock here (tests/unit/vs_sched_test.cpp)
#pragma once
#include <string>
#include "../../../logic/auto/step/film.h"
#include "schedule.h"

namespace pmvs {

struct VsLate {
    pm::step::LateFilm film;
    std::string name;             // the player's film it is about: mpv makes a new filter at every seek, and what the film gave up goes on there
    int most = 0, code = 0;       // what of it the newest plan was made under
    bool owed = false;            // a lower count this filter could not take (its rate was declared to the player): the next one opens with it

    // a filter opens on that film. again: the same one, so this is a break in it (a seek)
    void Open(const std::string& of, const std::string& preset, double nowS, double hz, double fps, bool vrr)
    {
        if (of.empty() || of != name) film = pm::step::LateFilm(pm::policy::OrderOf(preset));
        else if (owed) film.Restart(); else film.Break(nowS);
        name = of; owed = false; m_src = -1; m_workMs = 0;
        film.Shown(hz, fps, vrr);
    }
    void Anew(const std::string& preset, double hz, double fps, bool vrr) { film = pm::step::LateFilm(pm::policy::OrderOf(preset)); film.Shown(hz, fps, vrr); }   // the user's own change
    // output n was handed over (its pacing record). true: a source picture is complete, and the film may be judged
    bool Handed(const Grid& grid, int64_t n, const pm_pacing& p, double frameMs)
    {
        const Pos at = grid.Map(n); const bool next = at.src != m_src;
        if (next && m_src >= 0 && at.src != m_src + 1) { film.Break(double(p.handoff) / 1e7); m_workMs = 0; }
        else if (next && m_src >= 0) film.Work(m_workMs, frameMs);
        if (next) m_src = at.src, m_workMs = 0;
        m_workMs += double(p.handoff - p.asked) / 1e4;
        film.Picture({ .handoff = p.handoff }, grid.Pts(at.src, at.sub));
        return next;
    }
private:
    int64_t m_src = -1; double m_workMs = 0;
};

} // namespace pmvs
