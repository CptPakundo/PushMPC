// The component requests of the bridge (bridge.h; CM6): the page's view of the component manager, over the one engine (logic/components).
// Host = this PC's facts, the install root with the engine's records, and the start of the one program that changes components
// (components_host.h: its lock, fetch and in-use check); no rule of the engine is repeated here.
//   components.list       every catalogue row with its record and the plan's verdict (components.h ListJson); a removed row is in it
//   components.plan       {"choices": {"<id>": "removed" | "wanted" | "auto"}} (optional): the plan with these over the records; nothing is written
//   components.run        {"op", "id", "withDependants"}: one operation, started hidden; its outcome is the row's record (components.list) and the run's last line (components.work)
//   components.provision  {"choices"}: the choices saved and the PC brought to the plan, started the same way
//   components.work       {"runs": [{op, id, running, done: files in their place, last: the engine's last line (operations.h ProgressJson, ResultJson;
//                         another text = {"ok": false, "why": the text}), null = nothing said}]}: the last run of each part this window started
// A start answers {"started": true}: the page stays free while files come; kNotStarted: the updater is not there. A refusal ("in use by")
// leaves no record: it stands in the run's last line. Runs wait for each other at the store's own lock.
#pragma once
#include "../../base/utf8.h"
#include "../../logic/components/operations.h"
#include "bridge.h"
#include <format>

namespace pm { namespace app {

inline constexpr const char* kNotStarted = "notStarted";

struct RunText { std::string op, id; bool running = false; std::string text; };   // a started run: what the engine wrote so far, a line each

// the page's choices as the engine's text form "id=removed,..."; false = no such form or not the engine's words
inline bool Choices(const JValue& args, std::string& spec)
{
    const JValue* c = args.get("choices");
    if (!c) return true;
    if (c->type != JValue::Object) return false;
    for (const auto& [id, v] : c->o) { if (v.type != JValue::String) return false; spec += (spec.empty() ? "" : ",") + id + "=" + v.s; }
    components::State none;
    return components::UserChoices(spec, none);
}
template <class Host> Reply ComponentsList(const JValue&)
{
    JValue pins; std::string err; bool there = false;
    JsonParse(components::ReadText(Host::Pins(), there), pins, err);
    return { components::ListJson(Host::Root(), Host::Facts(), components::LoadSeen(Host::Root()), pins) };
}
template <class Host> Reply ComponentsPlan(const JValue& args)
{
    std::string spec;
    if (!Choices(args, spec)) return { {}, kBadArgs };
    components::State s = components::Load(Host::Root());
    components::UserChoices(spec, s);
    const components::Facts f = Host::Facts();
    return { components::PlanJson(f, components::PlanProvision(f, s)) };
}
template <class Host> Reply Started(const std::vector<std::string>& words, const std::string& op = "provision", const std::string& id = "") { return Host::Start(words, op, id) ? Reply{ "{\"started\":true}" } : Reply{ {}, kNotStarted }; }
template <class Host> Reply ComponentsRun(const JValue& args)
{
    const std::string op = args.str("op"), id = args.str("id");   // only words of the engine's own lists reach the command line
    if (std::find(std::begin(components::kOps), std::end(components::kOps), op) == std::end(components::kOps) || components::CatalogueIndex(id) < 0) return { {}, kBadArgs };
    std::vector<std::string> words{ "run", "--op", op, "--id", id };
    if (args.boolean("withDependants")) words.push_back("--with-dependants");
    return Started<Host>(words, op, id);
}
template <class Host> Reply ComponentsWork(const JValue&)
{
    std::string t = "{\"runs\":[";
    for (const RunText& r : Host::Runs()) {
        int done = 0; std::string last = "null", err;
        std::istringstream in(r.text);
        for (std::string l; std::getline(in, l);) {
            if (in.eof() && r.running) break;   // a line still being written
            while (!l.empty() && l.back() == '\r') l.pop_back();
            if (l.empty()) continue;
            JValue v; const bool json = JsonParse(l, v, err) && v.type == JValue::Object;
            done += json && v.str("id") == r.id && (v.str("step") == "got" || v.str("step") == "keep");
            last = json ? l : "{\"ok\":false,\"why\":" + Text(l) + "}";
        }
        t += std::string(t.back() == '[' ? "" : ",") + std::format("{{\"op\":{},\"id\":{},\"running\":{},\"done\":{},\"last\":", Text(r.op), Text(r.id), r.running, done) + last + "}";
    }
    return { t + "]}" };
}
// the facts as the engine reads them (AdapterFacts' text form): only known words (KnownPackage, SwitchName); no adapter known = none said
inline std::vector<std::string> FactsArgs(const components::Facts& f)
{
    std::string name = stored::Bytes(f.name), off;
    std::erase_if(name, [](char c) { return c == '"' || c == '\\'; });
    std::vector<std::string> w;
    for (const std::string& u : f.unlocksOff) if (const std::string n = components::SwitchName(u); !n.empty()) off += (off.empty() ? "" : ",") + n;
    const std::string package = components::KnownPackage(f.package);
    if (f.vendor) w.insert(w.end(), { "--gpu", std::format("{:04X}:{:04X}:{}", f.vendor, f.device, name) });
    if (!package.empty()) w.insert(w.end(), { "--package", package });
    if (!off.empty()) w.insert(w.end(), { "--unlocks-off", off });
    return w;
}
template <class Host> Reply ComponentsProvision(const JValue& args)
{
    std::string spec;
    if (!Choices(args, spec)) return { {}, kBadArgs };
    std::vector<std::string> words = FactsArgs(Host::Facts());
    words.insert(words.begin(), "provision");
    if (!spec.empty()) words.insert(words.end(), { "--user", spec });
    return Started<Host>(words);
}

} }  // namespace pm::app
