// logic/measure/trial.h - which trials a PC needs, and when it has had enough. A trial is a run of a plan without a film, its figures in the one store
// (cost_store.h). Not every method is tried: the host plans as a player would, with each cost nobody measured here at its most favourable, and runs that
// plan; what could win is measured, what loses even then is not. It is enough when the pick stands on figures of this PC. Trials run after an install, at
// the app's first start and when the user asks, never beside a film; at a later start of the app one, where a figure with fewer than three runs keeps a way
// out that would win (a film never measures what it does not run). Pure: the host plans and runs (platform/core/core_trial.h). Contract: tests/contract/trial.cpp
#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "../json.h"
#include "cost_store.h"   // kFilmsKept

namespace pm::measure {

// the films a trial plans for, the most common first: what an interrupted run has measured is of use. Data
struct TrialFilm { int w, h, fpsNum, fpsDen; bool hdr; };
inline constexpr TrialFilm kTrialFilms[] = { { 1920, 1080, 24000, 1001, false }, { 3840, 2160, 24000, 1001, true }, { 1280, 720, 24000, 1001, false }, { 1920, 1080, 60000, 1001, false } };

using Names = std::set<std::string>;
// one step of the host. Known: the pick stands on figures of this PC, nothing ran. Ran: it ran to its end. Broke: it did not. Stopped: the host may not go on.
// Absent: this engine is not here or gives no answer on this PC, the others go on
struct TrialStep {
    enum class Is { Known, Ran, Broke, Stopped, Absent } is = Is::Stopped;
    Names open;      // the costs the plan stood on that nobody had measured
    Names missing;   // those of them without a figure now
};
struct Trials { bool known = false, absent = false; int ran = 0, broke = 0; Names given; };   // given: costs a trial gave no figure of

// step(given): plans with the costs in `given` at their first estimate and the other unmeasured ones at their most favourable, and runs that plan once.
// go(): may another one start? No set of open costs is tried twice, so it ends, whatever a host says
inline Trials Search(const std::function<TrialStep(const Names&)>& step, const std::function<bool()>& go)
{
    Trials t; std::set<Names> tried;
    while (go()) {
        const TrialStep s = step(t.given);
        if (s.is == TrialStep::Is::Known) { t.known = true; break; }
        t.absent = s.is == TrialStep::Is::Absent;
        if (t.absent || s.is == TrialStep::Is::Stopped || !tried.insert(s.open).second) break;
        const bool ran = s.is == TrialStep::Is::Ran;
        ++(ran ? t.ran : t.broke);
        t.given.insert((ran ? s.missing : s.open).begin(), (ran ? s.missing : s.open).end());
    }
    return t;
}

// What a PC's trials have done, kept beside the store: for one PC (its card, driver and the versions of the parts; another one starts anew), since when,
// whether the whole search came to its end, and how often each cost was tried. A runner that may be cut off itself (between_films.cpp) also keeps how many films asked for one,
// how many of its sittings came to no end, and whether others were at work beside the last one: its figures are in doubt
struct TrialState {
    std::string pc; int64_t since = 0; bool whole = false; std::map<std::string, int> tried; int asked = 0, sittings = 0; bool beside = false;
    static TrialState For(const std::string& text, const std::string& pc, int64_t now)   // text: the file's, "" or broken: none
    {
        TrialState s; JValue v; std::string err;
        if (!JsonParse(text, v, err) || v.str("pc") != pc) { s.pc = pc; s.since = now; return s; }
        const JValue *at = v.get("since"), *n = v.get("tried"), *cut = v.get("sittings"), *asks = v.get("asked");
        s.pc = pc; s.since = at ? int64_t(at->n) : now; s.whole = v.boolean("whole"); s.sittings = cut ? std::max(0, int(cut->n)) : 0; s.asked = asks ? std::max(0, int(asks->n)) : 0; s.beside = v.boolean("beside");
        if (n && n->type == JValue::Object) for (const auto& [name, x] : n->o) s.tried[name] = std::max(0, int(x.n));
        return s;
    }
    std::string Text() const
    {
        std::string t = "{ \"pc\": \"" + JsonEscape(pc) + "\", \"since\": " + std::to_string(since) + ", \"whole\": " + (whole ? "true" : "false") + (asked ? ", \"asked\": " + std::to_string(asked) : "") + (sittings ? ", \"sittings\": " + std::to_string(sittings) : "") + (beside ? ", \"beside\": true" : "") + ", \"tried\": {";
        for (const auto& [name, n] : tried) t += (name == tried.begin()->first ? " \"" : ", \"") + JsonEscape(name) + "\": " + std::to_string(n);
        return t + " } }\n";
    }
};

// A cost whose trial needs no plan: one key of an engine without the Windows core, which times itself (routes/vapoursynth/src/engine_trial.cpp)
struct EngineTrial {
    struct Did { bool figure = false, fair = true; std::string why; };   // fair: nobody else used what it ran on, and its memory was not full
    std::string name;                                   // its whole key: card, driver, engine, settings, size. Another driver is another name, with tries of its own
    std::function<bool(int runs)> known;                // measured since the trials began; asked with more than one run, also by a figure not in doubt
    std::function<bool()> out;                          // refused here
    std::function<Did()> run;
    std::function<void(const std::string& why)> refuse;
};
// One step over an engine's costs, the most wanted first: the first that is open is tried. The rule of three tries is this one, for every engine: a try is counted
// before it runs (what breaks counts as one too), given back when it was not fair or was stopped from outside (app/components/measure.h), and only the third
// one that fails refuses the engine at that key.
// count(name, by): the state on the disk changes by so many tries; what it is then. opens: told before it runs
inline TrialStep EngineStep(const std::vector<EngineTrial>& all, const TrialState& done, int runs, const Names& given, const std::function<int(const std::string&, int)>& count,
                            const std::function<void(const std::string&)>& opens = {})
{
    for (const EngineTrial& e : all) {
        const auto n = done.tried.find(e.name);
        if (given.count(e.name) || (n != done.tried.end() && n->second >= int(kFilmsKept)) || e.known(runs) || e.out()) continue;
        if (opens) opens(e.name);
        const int tries = count(e.name, 1);
        const EngineTrial::Did did = e.run();
        if (!did.fair) count(e.name, -1);
        if (did.figure) return { TrialStep::Is::Ran, { e.name }, {} };
        if (did.fair && tries >= int(kFilmsKept)) e.refuse(did.why);
        return { TrialStep::Is::Ran, { e.name }, { e.name } };
    }
    return { TrialStep::Is::Known, {}, {} };
}

}  // namespace pm::measure
