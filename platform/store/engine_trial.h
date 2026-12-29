// platform/store/engine_trial.h - what every engine module's trial (engine_trial.h) does around its own list of costs: the words of the child, the trials' state on
// the disk and the runner's rule, which cost is next and when an engine is refused (logic/measure/trial.h EngineStep)
#pragma once
#include <algorithm>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "../../engine/include/pushmpc/engine_trial.h"
#include "../../logic/measure/trial.h"
#include "../../logic/number.h"   // Printed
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

// one key of an engine that times itself (live_cost.h EngineCosts)
struct Tried { uint32_t others = 0; bool full = false, cut = false; std::string why; };   // others: account.h State, what other programs did meanwhile; full: its memory was; cut: it was told to end
template <class V> measure::EngineTrial Of(measure::EngineCosts<V>& costs, const measure::EngineKey& key, const measure::StoredCosts& store, int64_t since, const Log& log, std::function<std::optional<V>(Tried&)> tries)
{
    namespace ms = measure;
    const ms::CostKey row = key.row(V::kWork[V::Gen].what);
    std::string name = key.at.card + " | " + key.driver + " | " + key.part + " | " + key.at.engine + " " + key.at.level + Printed(" %dx%d", key.at.inW, key.at.inH)
                     + (key.at.outW != key.at.inW ? Printed(" to %dx%d ", key.at.outW, key.at.outH) + key.at.method : "");
    std::replace(name.begin(), name.end(), ',', ';');   // a list of names is comma-separated
    return { name,
        [k = store.of(row, key.driver, key.part), since](int runs) { return runs == 1 ? Since(k, since) : k && !k.doubt; }, [&costs, key] { return costs.Out(key); },
        [tries, name, &log] {
            Tried t; const std::optional<V> c = tries(t);
            log(name + (!c ? ": " + t.why : (V::kCosts.size() > 1 ? Printed(": %.3f ms a pair,", (*c).*V::kCosts.front()) : ":") + Printed(" %.3f ms a picture", (*c).*V::kCosts[V::Gen])) + (t.others & ms::kLoaded ? ", in doubt: other programs used it" : t.others & ms::kWatched ? "" : ", in doubt: nobody could look"));
            return ms::EngineTrial::Did{ c.has_value(), !(t.others & ms::kLoaded) && !t.full && !t.cut, t.why };
        },
        [&costs, key](const std::string& why) { costs.Refuse(key, why); } };
}

// the costs of this module's engines, the most wanted first; none: no engine of it runs here
using All = std::function<std::vector<measure::EngineTrial>(int64_t since, const Log&, const Opens&)>;
// what may end this process, for who watches it: "open" and its name before it begins, "opened" where it is known that it did not
using Tell = std::function<void(const char* word, const std::string& name)>;
// one step over them in this process. state: the file that keeps what was tried (cost_file.h Trials)
inline measure::TrialStep Step(int runs, const measure::Names& given, const std::string& pc, const Log& log, const All& all, const Tell& tell, const char* state = cost_file::kTrials)
{
    if (platform::OnBattery()) { log("this PC runs on its battery"); return {}; }
    InTrial() = true;
    const measure::TrialState done = cost_file::Trials(pc, state);
    const auto count = [&](const std::string& name, int by) { int n = 0; cost_file::ChangeTrials(pc, [&](measure::TrialState& s) { n = s.tried[name] = std::max(0, s.tried[name] + by); }, state); return n; };
    const Opens opens = [&](const std::string& what, const std::function<void()>& open) {
        const auto n = done.tried.find(what);
        if (given.count(what) || (n != done.tried.end() && n->second >= int(measure::kFilmsKept))) { log(what + " ended a trial here: it is not opened"); return false; }
        tell("open", what); count(what, 1);
        open();
        count(what, -1); tell("opened", what);
        return true;
    };
    const std::vector<measure::EngineTrial> costs = all(done.since, log, opens);
    if (costs.empty()) return { measure::TrialStep::Is::Absent, {}, {} };
    return measure::EngineStep(costs, done, runs, given, count, [&](const std::string& name) { tell("open", name); });
}
// ... for the runner in another process (engine_trial.h)
inline int Run(int runs, const char* given, const char* pc, pushmpc_trial_say_fn say, const All& all)
{
    const Log log = [&](const std::string& t) { if (!t.empty()) say("log", t.c_str()); };
    try {
        measure::Names up; for (const char* at = given; *at;) { const char* end = at; while (*end && *end != ',') ++end; if (end != at) up.emplace(at, end); at = *end ? end + 1 : end; }
        const measure::TrialStep r = Step(runs, up, pc, log, all, [&](const char* word, const std::string& name) { say(word, name.c_str()); });
        for (const std::string& n : r.missing) say("missing", n.c_str());
        return int(r.is);
    } catch (const std::exception& e) { log(e.what()); }
    return int(measure::TrialStep::Is::Broke);
}

}  // namespace pm::trial
