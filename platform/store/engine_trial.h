// platform/store/engine_trial.h - what every engine module's trial (engine_trial.h) does around its own list of costs: the words of the child, the trials' state on
// the disk and the runner's rule, which cost is next and when an engine is refused (logic/measure/trial.h EngineStep)
#pragma once
#include <algorithm>
#include <functional>
#include <string>
#include <vector>
#include "../../engine/include/pushmpc/engine_trial.h"
#include "../../logic/measure/trial.h"
#include "../os/power.h"
#include "cost_file.h"
#include "engine_costs.h"
#if defined(_WIN32)
#define PUSHMPC_TRIAL_EXPORT extern "C" __declspec(dllexport)
#else
#define PUSHMPC_TRIAL_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace pm::trial {
using Log = std::function<void(const std::string&)>;

inline bool Since(const measure::Known& k, int64_t since) { return std::any_of(k.ran.begin(), k.ran.end(), [&](int64_t at) { return at >= since; }); }

// opens(what, open): a driver's opening, which may end this process: told and counted on the disk before it, as a cost is before its trial (logic/measure/trial.h
// EngineStep), and taken back once it is open. False: it ended a trial of this run, or three of them: not opened, and the module's other engines are measured
using Opens = std::function<bool(const std::string& what, const std::function<void()>& open)>;

// all(since, log, opens): the costs of this module's engines, the most wanted first; none: no engine of it runs here
inline int Run(int runs, const char* given, const char* pc, pushmpc_trial_say_fn say, const std::function<std::vector<measure::EngineTrial>(int64_t, const Log&, const Opens&)>& all)
{
    using Is = measure::TrialStep::Is;
    const Log log = [&](const std::string& t) { if (!t.empty()) say("log", t.c_str()); };
    try {
        if (platform::OnBattery()) { log("this PC runs on its battery"); return int(Is::Stopped); }
        InTrial() = true;
        measure::Names up; for (const char* at = given; *at;) { const char* end = at; while (*end && *end != ',') ++end; if (end != at) up.emplace(at, end); at = *end ? end + 1 : end; }
        const measure::TrialState state = cost_file::Trials(pc);
        const auto count = [&](const std::string& name, int by) { int n = 0; cost_file::ChangeTrials(pc, [&](measure::TrialState& s) { n = s.tried[name] = std::max(0, s.tried[name] + by); }); return n; };
        const Opens opens = [&](const std::string& what, const std::function<void()>& open) {
            const auto n = state.tried.find(what);
            if (up.count(what) || (n != state.tried.end() && n->second >= int(measure::kFilmsKept))) { log(what + " ended a trial here: it is not opened"); return false; }
            say("open", what.c_str()); count(what, 1);
            open();
            count(what, -1); say("opened", what.c_str());
            return true;
        };
        const std::vector<measure::EngineTrial> costs = all(state.since, log, opens);
        if (costs.empty()) return int(Is::Absent);
        const measure::TrialStep r = measure::EngineStep(costs, state, runs, up, count, [&](const std::string& name) { say("open", name.c_str()); });
        for (const std::string& n : r.missing) say("missing", n.c_str());
        return int(r.is);
    } catch (const std::exception& e) { log(e.what()); }
    return int(Is::Broke);
}

}  // namespace pm::trial
