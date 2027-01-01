// What this PC can do, measured without a film, on every system: the one runner of the search of logic/measure/trial.h over every engine that is installed: the
// Windows core, each module with engines of its own and each program that times its own (engine_trial.h). Each trial runs in a child process (--trial of the same program, or of that one), so a
// driver that breaks ends the child alone. What the host has to know before anything is timed (which methods work here at all) it asks first, under the same rules. An install starts it, the app at its start and at "Measure again"; the updater, once it has done its work, asks alone. It ends by itself: the first time after the
// whole search, later after one trial at most; at once when a video is opened, another program uses the graphics card or who started it is gone. It loads nothing and starts nothing again.
// The hosts: the updater on Windows, pushmpc-components elsewhere. Contract: tests/contract/trial.cpp
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include "../../engine/include/pushmpc/pm_components.h"
#include "../../engine/include/pushmpc/engine_trial.h"
#include "../../logic/components/components.h"
#include "../../logic/json.h"
#include "../../logic/measure/trial.h"
#include "../../platform/os/child.h"
#include "../../platform/os/live_watch.h"
#include "../../platform/os/power.h"
#include "../../platform/store/cost_file.h"
#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace pm::measure_run {
namespace fs = std::filesystem;
namespace ms = pm::measure;
using Is = ms::TrialStep::Is;

inline constexpr const char* kTrial = "--trial";   // <film> <runs> --ids <given up, comma-separated> --module <file, "" = the Windows core> --install-dir <dir>
inline constexpr int kIs = PUSHMPC_TRIAL_EXIT;     // a trial's exit code: this and its Is; any other: it broke
// a trial that takes longer is ended: the time the core's own start test has
inline std::chrono::seconds Limit()
{
    using namespace pm::components;
    return std::chrono::seconds(std::find_if(std::begin(kRows), std::end(kRows), [](const Row& r) { return r.check == Check::CoreStartup; })->checkSeconds);
}

struct Ended { int code = -1; std::string text, stopped; bool late = false, never = false; };   // stopped: why it was ended before its time (StopOf); late: it took too long; never: it was not to be started
// ... or its system ended it before its own first line: it is no program of this system, or a library it needs is not here (a shell's words for that; Windows': DLL not found, no such entry, bad image)
inline bool NeverBegan(const Ended& e)
{
    constexpr uint32_t kBefore[] = { 126, 127, 0xC0000135, 0xC0000139, 0xC000007B };
    return e.never || std::find(std::begin(kBefore), std::end(kBefore), uint32_t(e.code)) != std::end(kBefore);
}
struct Host {
    fs::path self, root;                                    // this program; the install folder
    std::string pc;                                         // what the trials' state is for: the card, its driver and the parts' versions, as far as this system tells them
    bool core = false;                                      // the Windows core may be here
    std::function<std::shared_ptr<void>()> lock;            // the install folder's: no part is exchanged under a trial. None: another change is being made
    std::function<void(const std::string&)> out;            // one line of JSON each, the last one is the outcome
    std::function<bool()> gone = [] { return false; };
    std::function<Ended(const fs::path& program, const std::vector<std::string>&)> run = {};   // a test's child
    // asked before anything is timed: go = may it go on, child = one child, ended after limit or as a trial is, say = a line for the log; its answer: why it was stopped, "" = it is done
    using Child = std::function<Ended(const std::vector<std::string>& words, std::chrono::seconds limit)>;
    std::function<std::string(const std::function<bool()>& go, const Child& child, const std::function<void(const std::string&)>& say)> before = {};
    std::function<std::string()> taken = [] { return std::string(); };   // who else has the graphics card now: nothing begins beside them, and what runs ends ("" = nobody, or this system does not say). Asked often: it looks by its own clock
    bool timed = true;                                      // false: `before` alone, nothing is timed
    const char* os = components::kThisOs;                   // whose parts count
};

// the installed modules with engines of their own, wherever a part of this system has its folder, and the programs the catalogue names
struct Module { fs::path file; bool program = false; const char* part = ""; bool operator<(const Module& o) const { return file < o.file; } bool operator==(const Module& o) const { return file == o.file; } };
inline std::vector<Module> Modules(const fs::path& root, const char* os = components::kThisOs)
{
    constexpr const char* kNames[] = { "pushmpc_engine", "libpushmpc_engine", "pushmpc_vs" }, *kKinds[] = { ".dll", ".so", ".dylib" };
    std::vector<Module> all; std::error_code e;
    for (const components::Item& part : components::kCatalogue) if (*part.folder && components::OnOs(part, os)) for (fs::directory_iterator i(root / part.folder, e), end; !e && i != end; i.increment(e)) {
        const std::string name = stored::Text(i->path().filename());
        if (std::any_of(std::begin(kNames), std::end(kNames), [&](const char* n) { return name.starts_with(n); }) && std::any_of(std::begin(kKinds), std::end(kKinds), [&](const char* k) { return name.ends_with(k); }))
            all.push_back({ i->path(), false, part.name });
        else if (*part.trial && name == part.trial) all.push_back({ i->path(), true, part.name });
    }
    std::sort(all.begin(), all.end()); all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
}

// the child's side: one trial of a module's engines, its words told
inline Is ModuleTrial(const fs::path& module, int runs, const std::string& given, const std::string& pc, void (*say)(const char* word, const char* text))
{
#ifdef _WIN32
    const HMODULE m = LoadLibraryExW(module.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    const auto f = m ? reinterpret_cast<pushmpc_engine_trial_fn>(GetProcAddress(m, PUSHMPC_ENGINE_TRIAL)) : nullptr;
#else
    void* const m = ::dlopen(module.c_str(), RTLD_NOW | RTLD_LOCAL);
    const auto f = m ? reinterpret_cast<pushmpc_engine_trial_fn>(::dlsym(m, PUSHMPC_ENGINE_TRIAL)) : nullptr;
#endif
    if (f) return Is(f(runs, given.c_str(), pc.c_str(), say));
    say("log", (stored::Text(module.filename()) + (m ? " has no engine that can be timed" : " does not load")).c_str());
    return Is::Absent;
}

// why a run may not go on now; "": it may
inline std::string StopOf(const Host& h, bool film) { return film ? "a video is open" : h.gone() || cost_file::ToEnd() ? "it was stopped" : platform::OnBattery() ? "this PC runs on its battery" : h.taken(); }

inline Ended RunChild(const Host& h, const fs::path& program, const std::vector<std::string>& words, std::chrono::seconds limit)
{
    constexpr int kLookMs = 50;
    Ended r; std::atomic<bool> film{ false }; Child c;
    const live::Watch players([&] { if (!live::List().empty()) film = true; });
    if (!c.Start(program, words)) { r.never = true; return r; }
    for (const auto from = std::chrono::steady_clock::now(); c.Running(); std::this_thread::sleep_for(std::chrono::milliseconds(kLookMs))) {
        r.stopped = StopOf(h, film); r.late = std::chrono::steady_clock::now() - from > limit;
        if (!r.stopped.empty() || r.late) { c.End(); break; }
    }
    r.text = c.Text(); r.code = c.Code();
    return r;
}

// The other end of it, an uninstall's. While it lives a run that measures ends, so it is made before anything is waited for that a trial holds
struct Leaving {
    cost_file::EndRun over{};
    // what is known of this PC goes, wherever the data folder is (on a Mac not the install's), and that folder when nothing else is in it. "" = gone, else why not
    std::string Forget()
    {
        const bool ended = cost_file::Forget();
        live::Forget();
        RemoveEmpty(DataRoot());
        return ended ? "" : "this PC is still being measured";
    }
};

inline int Measure(const Host& h, bool again)
{
    const auto say = [&](const char* step, const std::string& text) { h.out("{\"id\":\"measure\",\"step\":\"" + std::string(step) + "\",\"why\":\"" + JsonEscape(text) + "\"}"); };
    const cost_file::OneRun one;
    if (!one.held()) { say("keep", "this PC is being measured already"); return 0; }
    if (again) cost_file::Again();
    const bool whole = !cost_file::Trials(h.pc).whole; const int runs = whole ? 1 : int(ms::kFilmsKept);
    std::string stopped; bool slow = false; int ran = 0, answered = 0;
    const auto go = [&] {
        if (stopped.empty()) stopped = StopOf(h, !live::List().empty());
        return stopped.empty() && (whole || ran == 0);
    };
    const auto start = [&](const fs::path& program, const std::vector<std::string>& words, std::chrono::seconds limit) { return h.run ? h.run(program, words) : RunChild(h, program, words, limit); };
    const Host::Child child = [&](const std::vector<std::string>& words, std::chrono::seconds limit) { return start(h.self, words, limit); };
    if (h.before && go()) stopped = h.before(go, child, [&](const std::string& text) { say("load", text); });
    if (!h.timed) { say(stopped.empty() ? "got" : "keep", stopped.empty() ? "every method here has been asked" : stopped); return 0; }
    // a part that ends before it names an engine: nothing in it can be measured. That is a try too, by the rule of three of every engine (trial.h EngineStep): then it is left alone until the
    // state is another one (h.pc: another version of a part, another driver) or the user measures again
    const auto name = [&](const Module& m) { return m.file.empty() ? std::string("the engine core") : stored::Text(m.file.lexically_relative(h.root)); };
    const auto mute = [&](const Module& m, int by) { int now = 0; cost_file::ChangeTrials(h.pc, [&](ms::TrialState& s) { const std::string at = "start " + name(m); by ? void(now = s.tried[at] += by) : void(s.tried.erase(at)); }); return now; };
    const auto tried = [&](const Module& m) { const ms::TrialState s = cost_file::Trials(h.pc); const auto at = s.tried.find("start " + name(m)); return at == s.tried.end() ? 0 : at->second; };
    const auto trial = [&](const Module& module, size_t film, const ms::Names& given) {
        ms::TrialStep step; std::string ids, last;
        for (const std::string& n : given) ids += (ids.empty() ? "" : ",") + n;
        const auto held = h.lock();
        if (!held) { stopped = "another change is being made"; return step; }
        using Words = std::vector<std::string>;
        const Ended c = module.program ? start(module.file, Words{ kTrial, std::to_string(runs), "--ids", ids, "--pc", h.pc }, Limit())
            : child(Words{ kTrial, std::to_string(film), std::to_string(runs), "--ids", ids, "--module", stored::Text(module.file), "--install-dir", stored::Text(h.root) }, Limit());
        for (size_t at = 0, end; at < c.text.size(); at = end + 1) {
            end = std::min(c.text.find('\n', at), c.text.size());
            std::string line = c.text.substr(at, end - at); while (line.ends_with('\r')) line.pop_back();
            const size_t cut = line.find(' '); const std::string word = line.substr(0, cut), rest = cut == line.npos ? "" : line.substr(cut + 1);
            if (word == "open") step.open.insert(rest); else if (word == "opened") step.open.erase(rest); else if (word == "missing") step.missing.insert(rest); else if (!rest.empty()) say("load", last = rest);
        }
        step.is = !c.stopped.empty() ? Is::Stopped : !c.late && c.code >= kIs && c.code <= kIs + int(Is::Absent) ? Is(c.code - kIs) : Is::Broke;
        if (step.is == Is::Stopped) {
            stopped = !c.stopped.empty() ? c.stopped : last.empty() ? "it was stopped" : last;
            cost_file::ChangeTrials(h.pc, [&](ms::TrialState& s) { for (const std::string& n : step.open) s.tried[n] = std::max(0, s.tried[n] - 1); });   // counted before it ran, and it was no try
        }
        const bool dumb = step.is == Is::Broke && !c.late && step.open.empty() && given.empty();
        if (!dumb && !c.late && step.is != Is::Stopped && tried(module)) (void)mute(module, 0);   // it speaks again
        if (step.is != Is::Ran && step.is != Is::Broke) return step;
        if (dumb) {
            const bool last = mute(module, 1) >= int(ms::kFilmsKept);
            say("load", name(module) + (NeverBegan(c) ? " does not start (" : " broke off before it named an engine (") + std::to_string(c.code) + ")" + (last ? std::string("; it is left alone until ") + (std::string_view(h.os) == "windows" ? "a part or the driver" : "a part") + " is another one, or you measure again" : ""));
            step.is = Is::Absent;
            return step;
        }
        ++ran;
        if (step.is == Is::Ran) return step;
        slow |= c.late;
        say("load", c.late ? "a trial took too long" : "a trial broke off (" + std::to_string(c.code) + ")");
        return step;
    };
    struct Part { Module module; size_t film = 0; };   // the core plans for one film; a module's engines know their costs, all films' at once
    std::vector<Part> parts;
    if (h.core) for (size_t f = 0; f < std::size(ms::kTrialFilms); ++f) parts.push_back({ {}, f });
    for (const Module& m : Modules(h.root, h.os)) parts.push_back({ m });
    std::vector<Module> absent;
    for (const Part& p : parts) {
        if (std::find(absent.begin(), absent.end(), p.module) != absent.end()) continue;
        if (tried(p.module) >= int(ms::kFilmsKept)) { absent.push_back(p.module); continue; }
        if (!go()) break;
        const ms::Trials t = ms::Search([&](const ms::Names& given) { return trial(p.module, p.film, given); }, go);
        if (t.absent) absent.push_back(p.module);
        answered += !t.absent || t.ran;
    }
    if (stopped.empty() && slow) stopped = "a part of it took too long";
    // what the app says beside the outcome. rest: the next start may bring what is missing; lost: the parts given up, by the names the user knows
    bool rest = !stopped.empty(); std::set<std::string> lost;
    for (const Part& p : parts) if (const int n = tried(p.module); n >= int(ms::kFilmsKept)) lost.insert(*p.module.part ? p.module.part : components::kCatalogue[components::CatalogueIndex("core")].name); else rest |= n > 0;
    if (stopped.empty() && !answered) stopped = "no engine here could be measured";
    if (whole && stopped.empty()) cost_file::ChangeTrials(h.pc, [](ms::TrialState& s) { s.whole = true; });
    std::string names; for (const std::string& n : lost) names += (names.empty() ? "\"" : ",\"") + JsonEscape(n) + "\"";
    h.out(std::string("{\"id\":\"measure\",\"step\":\"") + (stopped.empty() ? "got" : "keep") + "\",\"why\":\"" + JsonEscape(!stopped.empty() ? stopped : ran ? "this PC is measured" : "nothing to measure") + "\",\"rest\":" + (rest ? "true" : "false") + ",\"lost\":[" + names + "]}");
    return 0;
}

}  // namespace pm::measure_run
