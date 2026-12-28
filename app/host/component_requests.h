// The component requests of the bridge (bridge.h; CM6): the page's view of the component manager, over the one engine (logic/components).
// Host = this PC's facts, the install root with the engine's records, and the start of the one program that changes components
// (components_host.h: its lock, fetch and in-use check); no rule of the engine is repeated here.
//   components.list       every catalogue row with its record and the plan's verdict (components.h ListJson); a removed row is in it
//   components.plan       {"choices": {"<id>": "removed" | "wanted" | "auto"}} (optional): the plan with these over the records; nothing is written
//   components.run        {"op", "id", "withDependants"}: one operation, started hidden; its outcome is the row's record (components.list) and the run's last line (components.work)
//   components.provision  {"choices"}: the choices saved and the PC brought to the plan, started the same way
//   components.measure    {"again": true | false}: what this PC can do, without a film (app/components/measure.h): its own run, kMeasureRun
//   components.newest     {"do": a word of kNewest, "id": the part it is about, where it is about one}: the makers' newer versions (logic/components/newest.h), started the same way
//   components.stop       {"id"}: the run of this part, or of all (kAllParts), ends as soon as it has loaded nothing half: {"stopping": whether it may be stopped now (Stoppable)}
//   components.work       {"runs": [{op, id, running, done: files in their place, last: the engine's last line (operations.h ProgressJson, ResultJson;
//                         another text = {"ok": false, "why": the text}), null = nothing said, code: what it ended with (commands.h; -1 = not yet), stop: it loads, so it may be
//                         stopped, at: the part it last spoke of, loaded, total: bytes, looks: true while it asks which programs use the files and that takes long}]}: the last run of each part this window started, and of all parts together
//                         (id kAllParts; of a provision, done = the parts finished so far, last = operations.h RunJson)
// A start answers {"started": true}: the page stays free while files come; kNotStarted: the updater is not there. A refusal ("in use by")
// leaves no record: it stands in the run's last line. Runs wait for each other at the store's own lock.
#pragma once
#include "../../base/utf8.h"
#include "../../logic/components/operations.h"
#include "bridge.h"
#include <format>

namespace pm { namespace app {

inline constexpr const char* kNotStarted = "notStarted";

inline constexpr const char* kAllParts = "*", * kProvision = "provision";   // the id of a run that is about every part; the one that sets them up

// a started run: what the engine wrote so far, a line each; its exit code; stops = the host can end it (Host::Stop)
struct RunText { std::string op, id; bool running = false; std::string text; int code = -1; bool stops = false; };

// the page's words for the engine's commands about newer versions; one = about one part, named by option; loads = it looks or loads before it says anything
struct NewestWord { const char* word; std::vector<std::string> command; const char* one = ""; bool loads = false; };
inline const NewestWord kNewest[] = { { "look", { "newest", "--look" }, "", true }, { "takeAll", { "newest" }, "", true }, { "take", { "newest" }, "--ids", true }, { "put", { "newest", "--put" }, "--ids" },
    { "keep", { "keep" }, "--id" }, { "follow", { "keep", "--off" }, "--id" }, { "tested", { "tested" } }, { "newer", { "tested", "--off" } } };
inline const NewestWord* NewestOp(const std::string& word) { for (const NewestWord& w : kNewest) if (word == w.word) return &w; return nullptr; }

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
template <class Host> Reply Started(const std::vector<std::string>& words, const std::string& op = kProvision, const std::string& id = kAllParts) { return Host::Start(words, op, id) ? Reply{ "{\"started\":true}" } : Reply{ {}, kNotStarted }; }
template <class Host> Reply ComponentsRun(const JValue& args)
{
    const std::string op = args.str("op"), id = args.str("id");   // only words of the engine's own lists reach the command line
    if (std::find(std::begin(components::kOps), std::end(components::kOps), op) == std::end(components::kOps) || components::CatalogueIndex(id) < 0) return { {}, kBadArgs };
    std::vector<std::string> words{ "run", "--op", op, "--id", id };
    if (args.boolean("withDependants")) words.push_back("--with-dependants");
    return Started<Host>(words, op, id);
}
template <class Host> Reply ComponentsNewest(const JValue& args)
{
    const NewestWord* w = NewestOp(args.str("do")); const std::string id = args.str("id");
    if (!w || (*w->one ? components::CatalogueIndex(id) < 0 : !id.empty())) return { {}, kBadArgs };
    std::vector<std::string> words = w->command;
    if (*w->one) words.insert(words.end(), { w->one, id });
    return Started<Host>(words, w->word, *w->one ? id : kAllParts);
}
inline constexpr const char* kMeasureRun = "measure";   // a run's op and id
template <class Host> Reply ComponentsMeasure(const JValue& args)
{
    std::vector<std::string> words = Host::MeasureWords();
    for (const RunText& r : Host::Runs()) if (r.id == kMeasureRun && r.running) return { {}, "it is being measured" };
    if (args.boolean("again")) words.push_back("--again");
    return Started<Host>(words, kMeasureRun, kMeasureRun);
}
// what a run said so far, its lines read once: for the page, and for whether it may be stopped
struct Said { int done = 0; std::string last = "null", step, at; double loaded = 0, total = 0; };
inline Said Read(const RunText& r)
{
    Said s; std::string err; std::istringstream in(r.text);
    for (std::string l; std::getline(in, l);) {
        if (in.eof() && r.running) break;   // a line still being written
        while (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.empty()) continue;
        JValue v; const bool json = JsonParse(l, v, err) && v.type == JValue::Object;
        s.step = json ? v.str("step") : "?"; if (json && !v.str("id").empty()) s.at = v.str("id");
        s.done += json && (r.op == kProvision ? v.get("id") && v.get("op") : v.str("id") == r.id && (s.step == "got" || s.step == "keep"));
        if (s.step == "load") { const JValue *n = v.get("done"), *of = v.get("total"); s.loaded = n ? n->n : 0; s.total = of ? of->n : 0; }
        s.last = json ? l : "{\"ok\":false,\"why\":" + Text(l) + "}";
    }
    return s;
}
// Setup's steps and scripts are left to finish: only what our own engine loads can be ended without a trace
inline bool Stoppable(const RunText& r, const Said& s)
{
    const auto steps = [](const std::string& id) { const int row = components::CatalogueIndex(id); return row >= 0 && components::IsHosted(components::kCatalogue[row]); };
    const NewestWord* w = NewestOp(r.op);
    if (r.id == kMeasureRun) return r.running && r.stops;   // it leaves nothing half done
    return r.running && r.stops && !steps(r.id) && !steps(s.at) && (s.step == "load" || (s.step.empty() && w && w->loads));
}
template <class Host> Reply ComponentsStop(const JValue& args)
{
    const std::string id = args.str("id"); bool may = false;   // asked anew here: the page's last look may be a second old
    for (const RunText& r : Host::Runs()) may = may || (r.id == id && Stoppable(r, Read(r)));
    return { may && Host::Stop(id) ? "{\"stopping\":true}" : "{\"stopping\":false}" };
}
template <class Host> Reply ComponentsWork(const JValue&)
{
    std::string t = "{\"runs\":[";
    for (const RunText& r : Host::Runs()) {
        const Said s = Read(r);
        t += std::string(t.back() == '[' ? "" : ",") + std::format("{{\"op\":{},\"id\":{},\"running\":{},\"done\":{},\"last\":", Text(r.op), Text(r.id), r.running, s.done) + s.last
            + std::format(",\"code\":{},\"stop\":{},\"at\":{},\"loaded\":{:.0f},\"total\":{:.0f}{}}}", r.code, Stoppable(r, s), Text(s.at), s.loaded, s.total, s.step == components::kLooks ? ",\"looks\":true" : "");
    }
    return { t + "]}" };
}
// the facts as the engine reads them (AdapterFacts' text form): only known words (SwitchName); no adapter known = none said
inline std::vector<std::string> FactsArgs(const components::Facts& f)
{
    std::string name = stored::Bytes(f.name), off;
    std::erase_if(name, [](char c) { return c == '"' || c == '\\'; });
    std::vector<std::string> w;
    for (const std::string& u : f.unlocksOff) if (const std::string n = components::SwitchName(u); !n.empty()) off += (off.empty() ? "" : ",") + n;
    if (f.vendor) w.insert(w.end(), { "--gpu", std::format("{:04X}:{:04X}:{}", f.vendor, f.device, name) });
    if (!off.empty()) w.insert(w.end(), { "--unlocks-off", off });
    return w;
}
template <class Host> Reply ComponentsProvision(const JValue& args)
{
    std::string spec;
    if (!Choices(args, spec)) return { {}, kBadArgs };
    std::vector<std::string> words = FactsArgs(Host::Facts());
    words.insert(words.begin(), kProvision);
    if (!spec.empty()) words.insert(words.end(), { "--user", spec });
    return Started<Host>(words);
}

} }  // namespace pm::app
