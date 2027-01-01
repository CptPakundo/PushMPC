// logic/auto/step/count.h: the number of pictures on the screen while a film plays, one rule for every player. Any change of it is seen, so it moves only where the
// film breaks anyway, at the user's own change, on another screen, for a second frame rate in the file, down where the film falls behind (the ladder in MPC, film.h elsewhere), and back up
// to what the film had once there is time to spare (given.h Bar says when). Whatever else makes Auto plan again (costs that moved, a lost upscaler, the measured class, the held-frame route's
// work) lets what a frame costs give way. A host says what happened (Since) and plans through PlanCount: it never decides itself whether the count may move. GiveWay: what a late film
// gives up, asked through the host's own plan. No clock, lock, log or thread
#pragma once
#include <algorithm>
#include "../caps.h"         // kDlssgLiteQ
#include "../plan_types.h"
#include "film.h"

namespace pm::step {

// What happened since Auto last decided. A host sets what it sees; one that could not be acted on yet (a graph on its way) stays set until Auto has decided with it
struct Since {
    bool open = false;      // nothing plays yet: the film's first plan
    bool broke = false;     // the film broke (given.h Breaks): a seek, a pause, another speed. What a late film gave up comes back there, so a limit that is gone is one
    bool user = false;      // the user's own change
    bool screen = false;    // another screen, or the same one in another mode
    bool cadence = false;   // a second frame rate in the file, or one the container does not name
    bool drawn = false;     // the picture is newly measured as drawn. No reason to move the count by itself: see PlanCount
    bool lighter = false;   // the anime upscaler that runs is not drawn here and goes: the pictures that gave way for it come back, see PlanCount
    bool cheaper = false;   // the film is late, and the preset would rather have cheaper pictures than fewer
    int spare = 0;          // a film that had given something up has time to spare: up to so many pictures, the most it had; what it runs stays where the plan makes no more
    bool Free() const { return open || broke || user || screen || cadence; }
};

// The settings and the running graph as a plan sees them that must keep the count: it is the plan's ceiling and floor. s.autoCap is the most a late film still takes
// (film.h, the ladder's half): the one way down. runs: Auto's last word, also where its graph was refused and is asked for again
struct Held { Settings s; Running run; };
inline Held HeldAt(const Choice& runs, Settings s, Running run)
{
    const int k = std::max(1, runs.multiplier), graph = std::max(1, GraphMultOf(runs));
    run.countHeld = s.autoCap <= 0 || s.autoCap >= graph;   // for the words: no late film's limit stands below it
    s.autoCap = run.countHeld ? graph : s.autoCap;
    run.countFloor = std::min(k, s.autoCap);
    return { std::move(s), run };
}
inline bool IsAnime(const Choice& c) { return c.sr && c.srMethod == Upscaler::Anime; }
// frame generation gives way from one plan to the other: fewer pictures, or as many of the same method at a lower quality (VFG High -> Medium -> Low, PushFlow Quality -> Balanced -> Fast,
// DLSS-G standard -> FG Lite)
inline bool FgQualityLower(FgMethod m, int running, int next)
{
    if (m == FgMethod::Dlssg) return next == kDlssgLiteQ && running != kDlssgLiteQ;
    if (m == FgMethod::Vfg || m == FgMethod::PushFlow) return next < running;
    return false;
}
inline bool FgGivesWay(const Choice& from, const Choice& to)
{
    return to.multiplier < from.multiplier || (to.multiplier == from.multiplier && to.multiplier >= 2 && to.fgMethod == from.fgMethod && FgQualityLower(from.fgMethod, from.fgQuality, to.fgQuality));
}
// Auto again while a film plays: the one question, "may the count move?", and the plan under its answer. plan(settings, running): the host's Decide. The user's own count is
// no question. Newly drawn: the anime upscaler may take frames where it does not fit beside them, as the preset says (the user, 12-12: it stays, frames give way)
template <class Plan> inline Choice PlanCount(const Since& since, const Choice& runs, const Settings& s, Running run, Plan&& plan)
{
    if (!since.open && !since.user && !since.screen) run.hdrRuns = runs.hdr;   // Auto's SDR to HDR is no question in the film either
    if (since.Free() || s.smoother != kAuto) return plan(s, run);
    const Held held = HeldAt(runs, s, run);
    Running own = run; own.fgRunningMethod = 0; own.countHeld = true;   // as if nothing ran: what runs does not fit any more, or there is room for more
    if (since.cheaper) if (const Choice c = plan(held.s, own); c.multiplier == runs.multiplier && FgGivesWay(runs, c)) return c;
    if (since.spare) { Settings had = s; had.autoCap = s.autoCap > 0 ? std::min(s.autoCap, since.spare) : since.spare; if (const Choice c = plan(had, own); FgGivesWay(c, runs) && c.predictedMs <= c.budgetMs) return c; }
    const Choice stays = plan(held.s, held.run);
    if (since.drawn && !IsAnime(runs) && !IsAnime(stays)) { Settings most = s; most.autoCap = held.s.autoCap; if (const Choice c = plan(most, run); IsAnime(c) && c.multiplier < stays.multiplier) return c; }
    if (since.lighter && IsAnime(runs) && !IsAnime(stays)) if (const Choice c = plan(s, run); !IsAnime(c) && c.multiplier > stays.multiplier) return c;
    return stays;
}
// that plan took the count elsewhere for the anime upscaler that comes or goes, or up where there is time to spare: a host that keeps the count of what runs for every other reason goes with it
inline bool Moves(const Since& since, const Choice& runs, const Choice& c)
{
    const bool had = IsAnime(runs), has = IsAnime(c);
    return (since.drawn && !had && has && c.multiplier < runs.multiplier) || (since.lighter && had && !has && c.multiplier > runs.multiplier) || (since.spare && c.multiplier > runs.multiplier);
}

// A late film whose host has a plan that knows what each thing costs: what gives way, in the preset's order (film.h Judge). runs: the choice that plays; ours: the count
// is Auto's own. under(most, code, beside): the plan with at most so many pictures and the preset's list walked down to that code; beside: next to what runs, its count
// held; else as if nothing ran. A picture step is one whose plan costs less at the count that runs; Step: the host plans under the film's new Code(), or for Since.cheaper. StepBack, CountBack: the
// other way (film.h)
template <class Under> inline LateFilm::HostPlan HostPlanOf(const Choice& runs, Under&& under, int most, int code)
{
    const Choice c = under(most, code, false); return { c.multiplier, c.predictedMs / c.budgetMs, c.multiplier != runs.multiplier ? 0 : FgGivesWay(runs, c) ? -1 : FgGivesWay(c, runs) ? 1 : 0 };
}
template <class Under> inline LateFilm::Gives GiveWay(LateFilm& film, double nowS, const Choice& runs, bool ours, Under&& under)
{
    constexpr double kLessMs = 1e-6;
    const auto gives = film.Judge(nowS, ours ? runs.multiplier : 1,
        [&](std::string_view, int code) { const Choice c = under(film.Cap(), code, true); return c.multiplier == runs.multiplier && c.predictedMs < under(film.Cap(), film.Code(), true).predictedMs - kLessMs; },
        [&](int most) { return HostPlanOf(runs, under, most, film.Code()); });
    if (gives == LateFilm::Gives::Step) film.StepGiven(nowS);
    return gives;
}
template <class Under> inline std::string_view StepBack(LateFilm& film, double nowS, const Choice& runs, Under&& under)
{
    return film.StepBack(nowS, [&](int code) { const Choice c = under(film.Cap(), code, true); return c.multiplier == runs.multiplier && c.predictedMs <= c.budgetMs; });
}
template <class Under> inline bool CountBack(LateFilm& film, double nowS, const Choice& runs, Under&& under)
{
    return film.CountBack(nowS, runs.multiplier, [&](int most) { return HostPlanOf(runs, under, most, film.Code()); });
}

}  // namespace pm::step
