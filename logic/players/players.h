// logic/players/players.h: the players of the table (pm_players.h, schema/players.json) on one PC: the state each is in, the list a page shows
// and the one operation on one of them. Pure apart from what a host injects (Pc, Ways) and the install folder it reads.
//   Marks     what says that a player is connected is data (players.json marksAbout); Holds is the one reader of every form.
//   StateOf   Absent | Found (PushMPC is not in it) | Connected | Repair (connected once, something it needs is gone).
//   ListJson  this system's rows: those found here, and those that can be got somewhere; "with" = the others one disconnect takes along.
//   Run       connect | repair | disconnect: refused while the player runs (it rewrites its settings when it closes); a step with a row of its
//             own in the component catalogue goes through the component engine, every other one is Setup's step. What lies on the PC
//             afterwards is the outcome, never the step's exit code alone. Where a player has several ways (Linux), connect tries them in order.
#pragma once
#include "../../base/utf8.h"
#include "../../engine/include/pushmpc/pm_players.h"
#include "../components/components.h"
#include <fstream>
#include <functional>
#include <span>

namespace pm { namespace players {

namespace fs = std::filesystem;
struct Pc {
    virtual std::vector<fs::path> Files(const Row&) const = 0;   // the player's files, the one it starts from first
    virtual std::string Version(const fs::path&) const = 0;
    virtual std::vector<std::string> Running() const = 0;        // the programs that run, small letters, no ".exe"
    virtual bool Entry(const std::string&, const std::string&, int) const { return false; }   // a filter entry of ours (key, value) that is switched on (Windows)
    virtual fs::path Place(std::string_view) const { return {}; }   // a folder of the user by its word in the table (HOME, CONFIG, DATA); empty = none here
    virtual ~Pc() = default;
};
enum class State { Absent, Found, Connected, Repair };
inline constexpr const char* kStates[] = { "absent", "found", "connected", "repair" };
inline constexpr const char* kActs[] = { "connect", "repair", "disconnect" };
enum class Act { Connect, Repair, Disconnect };
struct Seen { State state = State::Absent; bool running = false; fs::path exe; const Step* by = nullptr; };   // by = the step that connected it

struct Way { const Source* source = nullptr; const Tool* tool = nullptr; };   // how a player can be installed from here: install.h
inline Way WayOf(const Row& r)
{
    for (int i = 0; i < r.sourceCount; i++) if (std::string_view(r.sources[i].state) == "offer")
        for (const Tool& t : kTools) if (std::string_view(t.kind) == r.sources[i].kind && std::string_view(t.os) == r.os) return { &r.sources[i], &t };
    return {};
}
inline std::span<const Step> StepsOf(const Row& r) { return r.stepCount ? std::span(&kSteps[r.step], size_t(r.stepCount)) : std::span<const Step>(); }
// a row of this system: the components' word for it (components.h kThisOs) begins with the table's ("windows", "win")
inline bool OnOs(const Row& r, std::string_view os) { return os.starts_with(r.os); }
inline const Row* Find(std::string_view id, std::string_view os = components::kThisOs) { for (const Row& r : kRows) if (id == r.player && OnOs(r, os)) return &r; return nullptr; }
inline std::string Lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a'); return s; }

// the name a route's record gives the player: the row's, or another name of it (aka), also with a note behind it ("mpv (a build)")
inline bool Called(const Row& r, const std::string& s)
{
    const auto is = [&](std::string_view n) { return s == n || s.starts_with(std::string(n) + " ("); };
    if (is(r.name)) return true;
    for (auto a = r.aka; a && *a; ++a) if (is(*a)) return true;
    return false;
}
// a path of the table: below root, or below the user's folder it names in front ("%HOME%/x"); empty = no such folder here
inline fs::path At(const Pc& pc, const fs::path& root, std::string_view path)
{
    if (!path.starts_with('%')) return root / stored::Path(path);
    const size_t end = path.find("%/", 1);
    const fs::path place = end == path.npos ? fs::path() : pc.Place(path.substr(1, end - 1));
    return place.empty() ? place : place / stored::Path(path.substr(end + 2));
}
inline bool Like(std::string_view s, std::string_view p)   // * = anything, ? = one character
{
    if (p.empty() || (s.empty() && p[0] != '*')) return s.empty() && p.empty();
    if (p[0] == '*') return Like(s, p.substr(1)) || (!s.empty() && Like(s.substr(1), p));
    return (p[0] == '?' || p[0] == s[0]) && Like(s.substr(1), p.substr(1));
}
inline bool Holds(const Pc& pc, const fs::path& root, const Row& r, const Step& step, const fs::path& exe, std::string_view mark)
{
    const auto p = ListArg(mark, '|');
    const std::string_view form = p[0];
    const auto there = [](const fs::path& f) { std::error_code e; return fs::is_regular_file(f, e); };
    const auto json = [&](std::string_view rel) { JValue v; std::string err; bool is = false; const std::string t = components::ReadText(root / stored::Path(rel), is); if (!is || !JsonParse(t, v, err)) v = {}; return v; };
    if (form == "file") return there(At(pc, root, p[1]));
    if (form == "line") { std::ifstream in(At(pc, root, p[1])); for (std::string l; std::getline(in, l);) if (Like(l, p[2])) return true; return false; }
    if (form == "near") return there(exe.parent_path() / stored::Path(p[1]));
    if (form == "entry") return pc.Entry(std::string(step.regRoot) + "\\" + std::string(p[1]), std::string(p[2]), std::atoi(std::string(p[3]).c_str()));
    if (form == "list") {
        const JValue v = json(p[1]); const JValue* a = p[2].empty() ? &v : v.get(std::string(p[2]).c_str());
        if (a && a->type == JValue::Object) return Called(r, a->str(std::string(p[3]).c_str()));   // a list of one, as PowerShell writes it
        return a && std::any_of(a->a.begin(), a->a.end(), [&](const JValue& x) { return Called(r, x.str(std::string(p[3]).c_str())); });
    }
    const std::string said = json(install_root::kStateJsonA).str(std::string(p[1]).c_str());   // state | in
    return !said.empty() && (form == "state" || there(stored::Path(said) / stored::Path(p[2])));
}
inline Seen StateOf(const Pc& pc, const fs::path& root, const Row& r, const std::vector<std::string>& running)
{
    Seen s;
    const auto runs = [&](std::string n) { n = Lower(n); if (n.ends_with(".exe")) n.resize(n.size() - 4); return std::find(running.begin(), running.end(), n) != running.end(); };
    for (auto n = r.proc; n && *n; ++n) s.running |= runs(*n);
    for (auto n = r.file; n && *n; ++n) s.running |= !Lower(*n).ends_with(".dll") && runs(*n);
    const auto files = pc.Files(r);
    if (files.empty()) return s;
    s.state = State::Found; s.exe = files[0];
    for (const Step& t : StepsOf(r)) for (int i = 0; i < t.markCount; i++) {
        const Mark& m = t.marks[i];
        if (!Holds(pc, root, r, t, s.exe, m.by)) continue;
        s.state = State::Connected; s.by = &t;
        for (auto w = m.with; w && *w; ++w) if (!Holds(pc, root, r, t, s.exe, *w)) s.state = State::Repair;
        return s;
    }
    return s;
}
// the component row that sets a step's players up (its files come and go through the component engine): the one that names the step, or that the
// step (Linux, macOS) names; nullptr: Setup's own step
inline const components::Item* PartOf(const Step& s, std::string_view os = components::kThisOs)
{
    for (const components::Item& i : components::kCatalogue) if (std::string_view(*i.step ? i.step : i.id) == s.id && components::OnOs(i, os)) return &i;
    return nullptr;
}
// it is here from a source that takes nothing from outside alone (players.json shut): there is no way to connect it
inline bool Shut(const Pc& pc, const Row& r)
{
    const auto files = pc.Files(r); const std::span<const Source> all(r.sources, size_t(r.sourceCount));
    return !files.empty() && std::all_of(files.begin(), files.end(), [&](const fs::path& f) { return std::any_of(all.begin(), all.end(), [&](const Source& s) {
        for (auto at = s.shut ? s.at : nullptr; at && *at; ++at) if (f == At(pc, "", *at)) return true;
        return false; }); });
}
// the players one disconnect of r takes along: the connected others of a step that is no player's own (regRoot)
struct On { const Row* r; Seen s; };
inline std::vector<On> All(const Pc& pc, const fs::path& root, std::string_view os)
{
    std::vector<On> all; const auto running = pc.Running();
    for (const Row& r : kRows) if (OnOs(r, os)) all.push_back({ &r, StateOf(pc, root, r, running) });
    return all;
}
inline std::vector<On> Along(const std::vector<On>& all, const Row& r)
{
    std::vector<On> out; const Step* s = StepsOf(r).data();
    for (const On& x : all) if (x.r == &r && x.s.by) s = x.s.by;
    if (s && !s->regRoot) for (const On& x : all) if (x.r != &r && x.s.by && !strcmp(x.s.by->id, s->id)) out.push_back(x);
    return out;
}
inline std::string Quoted(const std::string& s) { return "\"" + JsonEscape(s) + "\""; }

inline std::string ListJson(const Pc& pc, const fs::path& root, std::string_view os = components::kThisOs)
{
    const std::vector<On> all = All(pc, root, os);
    std::string t = "{\"rows\":[";
    for (const On& o : all) {
        const Row& r = *o.r;
        if (o.s.state == State::Absent && !r.homepage) continue;   // not here, and nowhere to send the user
        std::string with;
        for (const On& x : Along(all, r)) with += (with.empty() ? "" : ",") + Quoted(x.r->name);
        std::string needs;
        for (auto n = r.needs; n && *n; ++n) for (const On& x : all) if (!strcmp(x.r->player, *n) && x.s.state == State::Absent) needs += (needs.empty() ? "" : ",") + Quoted(x.r->name);
        t += std::string(t.back() == '[' ? "" : ",") + "{\"id\":" + Quoted(r.player) + ",\"name\":" + Quoted(r.name) + ",\"state\":\"" + kStates[int(o.s.state)] + "\",\"inUse\":" + (o.s.running ? "true" : "false") +
             ",\"level\":" + Quoted(r.level) + ",\"version\":" + Quoted(o.s.exe.empty() ? "" : pc.Version(o.s.exe)) + ",\"install\":" + (o.s.state == State::Absent && WayOf(r).tool ? "true" : "false") + ",\"homepage\":" + (r.homepage ? "true" : "false") + ",\"shut\":" + (o.s.state == State::Found && Shut(pc, r) ? "true" : "false") + ",\"with\":[" + with + "],\"needs\":[" + needs + "]}";
    }
    return t + "]}";
}

struct Ways {
    std::function<int(const components::Item&, const char* op)> part;                     // one operation of the component engine (kOps word); its exit code
    std::function<int(const Step&, bool in, std::string& why)> step;                      // one of Setup's steps; why = what it said last
    std::function<void(const std::string&)> out;                                           // one JSON line
};
inline constexpr const char* kRunId = "player/";   // a run's id in the page's list of runs: never a component's
inline int Run(const Pc& pc, const fs::path& root, std::string_view op, std::string_view id, const Ways& ways, std::string_view os = components::kThisOs)
{
    const auto a = std::find(std::begin(kActs), std::end(kActs), op);
    const Row* r = Find(id, os);
    if (a == std::end(kActs) || !r || !r->stepCount) return 64;
    const Act act = Act(a - std::begin(kActs));
    const auto end = [&](bool ok, const std::string& why, bool inUse = false) {
        ways.out("{\"op\": \"" + std::string(op) + "\", \"id\": \"" + kRunId + r->player + "\", \"ok\": " + (ok ? "true" : "false") + (inUse ? ", \"inUse\": true" : "") + ", \"why\": " + Quoted(why) + "}");
        return ok ? 0 : 1;
    };
    const auto now = [&] { return StateOf(pc, root, *r, pc.Running()); };
    const std::string name = r->name; const Seen before = now();
    if (before.state == State::Absent) return end(false, name + " is not on this PC");
    if (before.running) return end(false, name + " is running: close it first", true);
    if (act == Act::Disconnect) for (const On& x : Along(All(pc, root, os), *r)) if (x.s.running) return end(false, std::string(x.r->name) + " is running: close it first", true);
    const bool in = act != Act::Disconnect, had = before.state >= State::Connected;
    if (act == Act::Connect ? before.state == State::Connected : !had) return end(act != Act::Repair, in && !had ? name + " is not connected" : "");
    std::string why; int rc = 0; State after = before.state;
    for (const Step& s : before.by ? std::span(before.by, 1) : StepsOf(*r)) {
        if (const components::Item* part = PartOf(s, os)) rc = ways.part(*part, !in ? "uninstall" : components::Marked(root, *part) ? "repair" : "install");
        else rc = ways.step(s, in, why);
        if ((after = now().state) == State::Connected) break;
    }
    if (in ? after == State::Connected : after == State::Found) return end(true, "");
    return end(false, !why.empty() ? why : name + (in ? " could not be connected" : " could not be disconnected") + (rc ? " (code " + std::to_string(rc) + ")" : ""));
}

} }  // namespace pm::players
