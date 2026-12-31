// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glpace: does a step of ours fit the film, and does the window stand still; see pm_glpace.h.
#include "pm_glpace.h"
#include <algorithm>
#include <array>
#include <utility>
#include "../../../../../../../logic/auto/step/film.h"
#include "../../../../../src/pm_film.h"

namespace {
constexpr mtime_t kPace = 2 * CLOCK_FREQ;        // the least time between two pictures of so long is the film's pace: added pictures shorten it, those that were dropped only make it longer
constexpr mtime_t kAgain = 3 * CLOCK_FREQ;       // between the three pictures that were too slow and the three that have to agree
constexpr const char *kStep = "enlarge";
constexpr int64_t k100ns = 10;                   // in one of VLC's units
constexpr size_t kTimed = 3;
constexpr double kMiddle = 0.5, kMs = 1000;
double Ms(mtime_t t) { return double(t) * kMs / CLOCK_FREQ; }
}

struct pm_glpace {
    vlc_object_t *log; video_format_t film; const char *what;
    const void *id = nullptr; bool byHand = false;
    mtime_t date = VLC_TS_INVALID, judged = VLC_TS_INVALID, from = 0, least = 0, pace = 0;
    pm_glstill size{}; bool moves = false;
    int seen = 0; std::array<double, kTimed> took{}; mtime_t takes = 0, again = 0;   // again: too slow once, and from this date on looked at a second time. Of this size: the drawings timed, the first one, which builds the shaders, not counted; 0: not known yet
    pm::step::LateFilm rule = pm::step::LateFilm(); bool said = false, out = false;   // said: judged for good at this size

    mtime_t Every() const                         // the film's time for a picture, 0: nobody knows
    {
        const mtime_t own = film.i_frame_rate && film.i_frame_rate_base ? CLOCK_FREQ * film.i_frame_rate_base / film.i_frame_rate : 0;
        return !pace ? 0 : own ? std::min(own, pace) : pace;
    }
    void Anew() { seen = 0; takes = again = 0; said = out = false; rule = pm::step::LateFilm(); rule.Last(kStep); }
};

pm_glpace *PM_GlPace(vlc_object_t *log, const video_format_t *film, const char *what) { auto *const p = new pm_glpace{ log, *film, what }; p->Anew(); return p; }
void PM_GlPaceEnd(pm_glpace *p) { delete p; }

void PM_GlPaceFilm(pm_glpace *p, mtime_t date, bool byHand)
{
    if (byHand != p->byHand) { p->byHand = byHand; p->Anew(); }
    const mtime_t step = date - p->date;
    if (step == 0) return;
    if (p->date == VLC_TS_INVALID || step < 0 || step > CLOCK_FREQ) {   // the first one, a seek, a pause, or the next film, for which VLC keeps the output
        video_format_t f; const void *id = nullptr;
        if (PM_FilmOf(p->log, &p->film, &f, &id) && (id != p->id || !PM_SameRate(&f, &p->film))) { p->id = id; p->film.i_frame_rate = f.i_frame_rate; p->film.i_frame_rate_base = f.i_frame_rate_base; p->pace = 0; p->Anew(); }
        p->from = date; p->least = 0;
    } else {
        p->least = p->least ? std::min(p->least, step) : step;
        if (!p->pace || p->least < p->pace) p->pace = p->least;
        if (date - p->from >= kPace) { p->pace = p->least; p->from = date; p->least = 0; }
    }
    p->date = date;
}

void PM_GlPaceMoves(pm_glpace *p, bool moves) { if (p) p->moves = moves; }
bool PM_GlPaceRuns(pm_glpace *p, int w, int h)
{
    if (w != p->size.w || h != p->size.h) p->Anew();
    return PM_GlStill(&p->size, w, h) && !p->moves && !p->out;
}
bool PM_GlPaceTimes(const pm_glpace *p) { return !p->takes && p->pace && p->date >= p->again; }

void PM_GlPaceDrew(pm_glpace *p, mtime_t begun, mtime_t took)
{
    if (took && p->seen++ > 0) {
        p->took[size_t(p->seen) - 2] = double(took);
        if (size_t(p->seen) > p->took.size()) p->takes = std::max<mtime_t>(1, mtime_t(pm::measure::quantile(p->took.data(), p->took.size(), kMiddle)));
    }
    const mtime_t every = p->Every();
    if (!p->takes || !every || p->said || p->date == std::exchange(p->judged, p->date)) return;   // the same picture drawn again, in a pause, is not late
    if (p->again) {                               // the second three
        p->said = true;
        if (p->takes <= every) return;
        p->out = !p->byHand;
        msg_Info(p->log, "%s: %s: it takes %.1f ms for a picture of %dx%d, the film has %.1f ms", p->what, p->out ? "left out, VLC enlarges" : "too slow, but switched on by hand", Ms(p->takes), p->size.w, p->size.h, Ms(every));
        return;
    }
    // on time: finished before the next picture is due. The work is the same for each picture of a size, so what was timed stands for all
    const double now = double(begun) / CLOCK_FREQ;
    p->rule.Picture({ .due = (p->date + every) * k100ns, .ready = (begun + p->takes) * k100ns, .handoff = begun * k100ns }, p->date * k100ns);
    p->rule.Work(Ms(p->takes), Ms(every));
    if (p->rule.Judge(now, 1, [](std::string_view, int) { return false; }) != pm::step::LateFilm::Gives::Step) return;
    p->again = p->date + kAgain; p->seen = 0; p->takes = 0;
}
