// Module "trial": what a PC measures without a film (logic/measure/trial.h) with the real planner and cards whose true costs are given: the search ends at the plan
// those true costs give, having tried no plan twice and not every method; what gives no figure, breaks or may not go on ends it too. Further the rule of three tries of the engines
// without the Windows core, and the one runner (app/components/measure.h) with given children. No GPU, no clock.
#include "logic_test.h"
#include "../../app/components/measure.h"
#include "../../engines/gpu/gpu_cost.h"
#include "../../platform/store/engine_trial.h"
#include "../../platform/store/own_root.h"
#include "../../logic/auto/learned_costs.h"
#include "../../logic/auto/step/plan.h"   // Decide
#include "../../logic/measure/trial.h"
#include "../../logic/update/trial.h"   // kSayTaken
#include <cstdio>
#include <process.h>
#include <fstream>
#include <map>
#include <random>

pm::Gpu PlanGpu(const char* id);   // plan_grid.cpp: a row's GPU from the one capability table

namespace {
using namespace pm;
using measure::CostKey; using measure::Names; using measure::StoredCosts; using measure::Trials; using measure::TrialFilm; using measure::TrialStep;
const Display kScreen{ L"4K 240", 239.96, 3840, 2160, false };
const learned::Who kPc{ "a card", "610.1" };
std::string Text(const Choice& c) { return std::to_string(int(c.fgMethod)) + "/" + std::to_string(c.fgQuality) + " x" + std::to_string(c.multiplier) + " sr " + std::to_string(c.sr ? c.srLevel : -1) + "/" + std::to_string(int(c.srMethod)) + "/" + std::to_string(int(c.srWay)); }
// a PC: its card, what each member truly costs against the first estimate, and what its trials do
struct Pc {
    Gpu g; Settings s; std::map<std::string, double> times; Names silent, broken; StoredCosts store; measure::TrialState at; Trials said; int64_t clock = 0; int steps = 0, most = 1 << 20; std::set<std::string> tried; bool twice = false; uint32_t state = measure::kWatched;
    static Source Film(const TrialFilm& f) { return { uint32_t(f.w), uint32_t(f.h), double(f.fpsNum) / f.fpsDen, f.hdr, 0.5 }; }
    Costs Prior() const { return Costs(FirstCostsOf(g.name, g.family)); }
    Costs Now() const { Costs c = Prior(); learned::Load(store, kPc, c); return c; }
    double Of(const std::string& name) const { const auto i = times.find(name); return i == times.end() ? 1.0 : i->second; }
    Costs Truth() const
    {
        Costs c = Prior(); for (learned::Slot& x : learned::Slots(c)) if (*x.v > 0 && (x.name != L"VsrScale" || g.has(kCapRtxVsr))) { *x.v *= Of(learned::CardOf(x.name)); if (x.flag) *x.flag = true; }
        if (g.has(kCapHlxFsr4)) c.fsrScale *= c.hlxFsrShare;   // FSR as this card runs it: what is measured has the share in it, as the first estimate has (methods.h PlanCosts)
        for (int i = 0; i < kAnimeSrModels; ++i) c.animeSrLearned[i] = AnimeSrMsPerMpx(i) * c.card * Of("AnimeSr-" + learned::CardOf(AnimeSrModel(i).id));
        return c;
    }
    Choice Pick(const Costs& c, const TrialFilm& f) const { return Decide(s, Film(f), kScreen, c, g); }
    // what one start of the app does for a film: the whole search, or with more than one run asked the one trial that could change the pick
    Trials Start(const TrialFilm& f, int runs = 1)
    {
        steps = 0; tried.clear();
        return said = measure::Search([&](const Names& given) {
            const learned::Asked a = learned::Next(store, kPc, Prior(), at, runs, given, [&](const Costs& c) { return Pick(c, f); });
            TrialStep t; t.open = a.open;
            if (t.open.empty()) { t.is = TrialStep::Is::Known; return t; }
            ++steps; ++clock; twice |= !tried.insert(Text(a.plan)).second;
            for (const std::string& n : t.open) ++at.tried[n];
            t.is = TrialStep::Is::Ran;
            for (const std::string& n : t.open) if (broken.contains(n)) { t.is = TrialStep::Is::Broke; return t; }
            Costs truth = Truth(), prior = Prior(); StoredCosts mine;
            for (const learned::Slot& x : learned::Slots(truth)) if (const std::string n = learned::CardOf(x.name); t.open.contains(n)) {
                const CostKey k = learned::KeyOf(n, a.plan, f.w, f.h);
                if (silent.contains(n) || !x.is(k) || !learned::PutMs(mine, prior, kPc, k, *x.v * x.unit(prior, k), clock, 240, state, measure::Taken::Trial)) t.missing.insert(n);
            }
            store.merge(mine);
            return t;
        }, [&] { return steps < (runs > 1 ? 1 : most); });
    }
};
}  // namespace

LOGIC_MODULE(trial) {
    int wrong = 0, most = 0, runs = 0; std::mt19937 gen(11), since(12); std::uniform_real_distribution<double> d(0.7, 1.9);   // since: for a member that came later, so the PCs stay the ones they were
    for (const char* card : { "rtx50", "rtx30", "rx9070", "gtx16", "arcb580" }) for (int pc = 0; pc < 6; ++pc) for (const TrialFilm& f : measure::kTrialFilms) {
        Pc p; p.g = PlanGpu(card); Costs names; for (const learned::Slot& x : learned::Slots(names)) p.times[learned::CardOf(x.name)] = d(x.id == first::Id::Vision4k ? since : gen);
        p.times["FgScale" + std::to_string(int(kKeyPfBal))] = 1;   // the card is what its name says: PushFlow Balanced is its factor (learned.cpp has the other cards)
        const Trials t = p.Start(f); const Choice got = p.Pick(p.Now(), f), want = p.Pick(p.Truth(), f); ++runs; most = std::max(most, t.ran);
        if (!t.known || t.broke || !t.given.empty() || Text(got) != Text(want)) { ++wrong; std::printf("  trial %s %d %dx%d: %s, its true costs give %s (%d trials)\n", card, pc, f.w, f.h, Text(got).c_str(), Text(want).c_str(), t.ran); }
        wrong += p.twice; const Trials again = p.Start(f); wrong += !again.known || again.ran;   // no plan twice; what is measured is not measured again
    }
    logic_test::Report(lt_counts_, wrong == 0, "the search ends at the plan the true costs give", __FILE__, __LINE__, "(" + std::to_string(wrong) + " of " + std::to_string(runs) + " wrong, " + std::to_string(most) + " trials at most)");
    CHECK(most < int(std::size(learned::kFgNames)));   // it does not try every method

    const TrialFilm& film = measure::kTrialFilms[0];
    const auto first = [&](Pc& p) { Costs c = p.Now(); learned::Least(c, {}); const Choice x = p.Pick(c, film); Costs now = p.Now(); return learned::Open(now, x, {}); };
    for (const bool breaks : { false, true }) {   // a method that gives no figure, or breaks: taken at its first estimate after one trial, and the search goes on
        Pc p; p.g = PlanGpu("rtx50"); const Names open = first(p); std::string fg; for (const std::string& n : open) if (n.starts_with("FgScale")) fg = n;
        (breaks ? p.broken : p.silent).insert(fg); const Trials t = p.Start(film);
        CHECK(!fg.empty() && t.known && t.given.contains(fg) && t.broke == (breaks ? 1 : 0));
    }
    { Pc p; p.g = PlanGpu("rtx50"); p.most = 1; p.Start(film); const StoredCosts half = p.store; CHECK(!p.said.known && p.said.ran == 1 && !half.empty());   // a film opens: no further one, what it has stays
      p.most = 1 << 20; CHECK(p.Start(film).known); }
    // ruling of 12-17: a figure with fewer than three runs is not settled, also a quiet film's. One slow figure first: the method is tried at the next starts, one
    // trial each, and comes back once it was fast; slow three times it stays out and nothing runs any more, also on a PC that is never quiet
    for (const bool slow : { false, true }) for (const uint32_t state : { uint32_t(measure::kWatched), uint32_t(measure::kWatched | measure::kLoaded) }) {
        Pc p; p.g = PlanGpu("rtx50"); p.state = state; p.Start(film); const Choice best = p.Pick(p.Now(), film); const std::string fg = "FgScale" + std::to_string(FgKeyOf(best.fgMethod, best.fgQuality));
        p.store = StoredCosts(); StoredCosts film1; Costs prior = p.Prior(); learned::Put(film1, prior, kPc, learned::KeyOf(fg, best, film.w, film.h), 15, ++p.clock, 240, measure::kWatched); p.store.merge(film1);
        const Choice out = p.Pick(p.Now(), film); p.at.tried.clear(); p.at.since = p.clock; if (slow) p.times[fg] = 15;
        int starts = 0; while (starts < 40 && p.Start(film, 3).ran) ++starts;
        const Choice now = p.Pick(p.Now(), film); const bool back = now.sameGraph(best);   // the same method at fewer frames is not back
        logic_test::Report(lt_counts_, !out.sameGraph(best) && back == !slow && starts > 0 && starts < 40 && !p.Start(film, 3).ran, slow ? "slow three times: it stays out" : "fast again: it comes back", __FILE__, __LINE__, "(" + std::to_string(starts) + " starts: " + Text(now) + ")");
    }
    {   // a method that is far better here than its first estimate is found, each in turn: the search takes what nobody measured at the least it could cost
        double off = 1; for (const first::Row& r : first::Current().rows) off = std::max(off, r.off);
        int moved = 0, missed = 0; for (const char* card : { "rtx50", "arcb580" }) for (int k = 0; k < kFgKeys; ++k) {
            Pc p; p.g = PlanGpu(card); p.times["FgScale" + std::to_string(k)] = 1.05 / off; const std::string want = Text(p.Pick(p.Truth(), film));
            if (want == Text(p.Pick(p.Prior(), film)) || k == int(kKeyPfBal)) continue;
            ++moved; p.Start(film); missed += Text(p.Pick(p.Now(), film)) != want;
        }
        logic_test::Report(lt_counts_, moved > 0 && !missed, "a better method is found", __FILE__, __LINE__, "(" + std::to_string(missed) + " of " + std::to_string(moved) + " missed)");
        // a cost at its least has no doubt left that the plan would count on top: it plans as a measured one
        int apart = 0; for (const char* card : { "rtx50", "rtx30", "rx9070", "gtx16", "arcb580" }) for (const TrialFilm& f : measure::kTrialFilms) for (const double slow : { 1, 2, 4, 8 }) {
            Pc p; p.g = PlanGpu(card); Costs least = p.Prior(); for (double& x : least.fgScale) x *= slow;
            learned::Least(least, {}); Costs same = least;
            for (learned::Slot& x : learned::Slots(same)) if (x.name.starts_with(L"FgScale") || x.name == L"Base4kMs") *x.flag = true;
            apart += Text(p.Pick(least, f)) != Text(p.Pick(same, f));
        }
        logic_test::Report(lt_counts_, !apart, "a trial is sought with no doubt on top", __FILE__, __LINE__, "(" + std::to_string(apart) + " of 80 plans differ)");
    }
    {   // one that gives no figure is tried three times over the starts, not for ever
        Pc p; p.g = PlanGpu("rtx50"); p.Start(film); const Choice best = p.Pick(p.Now(), film); const std::string fg = "FgScale" + std::to_string(FgKeyOf(best.fgMethod, best.fgQuality));
        p.store = StoredCosts(); StoredCosts film1; Costs prior = p.Prior(); learned::Put(film1, prior, kPc, learned::KeyOf(fg, best, film.w, film.h), 15, ++p.clock, 240, measure::kWatched); p.store.merge(film1);
        p.at.tried.clear(); p.at.since = p.clock; p.silent = { fg }; int starts = 0; while (starts < 40 && p.Start(film, 3).ran) ++starts;
        CHECK(starts > 0 && starts <= int(measure::kFilmsKept));
    }
    {   // the state on the disk: back as it was written; another driver, or no file: anew
        measure::TrialState s = measure::TrialState::For("", "card 1", 5); s.whole = true; s.tried["FgScale3"] = 2; s.tried["VsrScale"] = 1;
        const auto same = measure::TrialState::For(s.Text(), "card 1", 9), other = measure::TrialState::For(s.Text(), "card 2", 9);
        CHECK(same.Text() == s.Text() && same.since == 5 && same.tried.at("FgScale3") == 2 && s.Text().find("sittings") == std::string::npos && other.since == 9 && !other.whole && other.tried.empty());
        s.asked = 4; s.sittings = 2; s.beside = true; const auto cut = measure::TrialState::For(s.Text(), "card 1", 9), anew = measure::TrialState::For(s.Text(), "card 2", 9); CHECK(cut.asked == 4 && cut.sittings == 2 && cut.beside && cut.Text() == s.Text() && !anew.asked && !anew.sittings && !anew.beside);
    }
    {   // an engine without the core: tried three times over the starts of the app, then refused at that key; a try that was not fair (others on it, its memory full) is
        // given back and refuses nothing; a key that is refused already, or has its figure, is not tried; a state with no figure in three tries stays so
        using measure::EngineTrial;
        struct Engine { std::map<std::string, int> tried, ran, refused; std::set<std::string> have, quiet, out; bool works = false, fair = true, doubt = false; };
        const auto start = [](Engine& e, int runs) {
            measure::TrialState at; at.tried = e.tried; std::vector<EngineTrial> all;
            for (const std::string n : { "a", "b" }) all.push_back({ n, [&e, n](int r) { return r == 1 ? e.have.contains(n) : e.quiet.contains(n); }, [&e, n] { return e.out.contains(n); },
                [&e, n] { ++e.ran[n]; if (e.works) { e.have.insert(n); if (!e.doubt) e.quiet.insert(n); } return EngineTrial::Did{ e.works, e.fair, "no picture" }; }, [&e, n](const std::string&) { ++e.refused[n]; e.out.insert(n); } });
            return measure::Search([&](const Names& given) { return measure::EngineStep(all, at, runs, given, [&](const std::string& n, int by) { return at.tried[n] = e.tried[n] += by; }); }, [runs, n = 0]() mutable { return runs == 1 || !n++; });   // a later start: one trial at most, as the runner
        };
        for (const bool fair : { true, false }) {
            Engine e; e.fair = fair; int starts = 0; bool early = false;
            for (; starts < 5; ++starts) { const Trials t = start(e, 1); CHECK(t.known && !t.broke); early |= starts < 2 && !e.out.empty(); }
            CHECK_MSG(!early && e.ran["a"] == (fair ? 3 : 5) && e.ran["b"] == e.ran["a"] && e.refused["a"] == int(fair) && e.tried["a"] == (fair ? 3 : 0), "an engine that fails%s: %d trials, refused %d times%s", fair ? "" : ", not fairly", e.ran["a"], e.refused["a"], early ? ", too early" : "");
        }
        Engine e; e.works = true; e.out = { "b" }; const Trials t = start(e, 1); CHECK(t.known && t.ran == 1 && e.ran["a"] == 1 && !e.ran.contains("b") && !start(e, 1).ran);
        Engine busy; busy.works = busy.doubt = true; for (int i = 0; i < 6; ++i) start(busy, i ? 3 : 1); CHECK(busy.ran["a"] == 3 && busy.refused.empty());   // a figure in doubt is taken again, three times at most
        busy = {}; busy.works = busy.doubt = true; busy.fair = false; for (int i = 0; i < 6; ++i) start(busy, i ? 3 : 1); CHECK_MSG(busy.ran["a"] == 6 && busy.tried["a"] == 0, "a figure taken beside others: %d tries counted in %d trials, want 0 in 6", busy.tried["a"], busy.ran["a"]);
    }
    {   // the runner on a PC without the Windows core: that search alone ends, the installed module's engines are measured, and the store ends with the figures a plan reads
        namespace fs = std::filesystem; namespace mr = measure_run; std::error_code ec;
        const fs::path root = fs::temp_directory_path(ec) / ("pushmpc-runner-test-" + std::to_string(live::Self())); fs::create_directories(root / "vsplugin", ec); std::ofstream(root / "vsplugin" / "pushmpc_vs.dll") << "x"; std::ofstream(root / "vsplugin" / "other.dll") << "x";
        enum class Ends { Whole, Taken, Film, Closed, Battery, Slow, Breaks, NoLock, Nobody };
        const pm::test::OwnRoot world(L"runner");   // a data folder of its own: the store and the trials' state below are its files
        for (const Ends way : { Ends::Whole, Ends::Taken, Ends::Film, Ends::Closed, Ends::Battery, Ends::Slow, Ends::Breaks, Ends::NoLock, Ends::Nobody }) {
            fs::remove_all(cost_file::Folder(), ec);
            const std::string pc = "a PC"; const CostKey processor{ "cpu", "processor", "push.portable", "fast", 0, 1920, 1080, 1920, 1080 }, vulkan{ "card", "vulkan", "push.portable", "8bit", 0, 1920, 1080, 1920, 1080 };
            const char* const stop = way == Ends::Taken ? pm::update::kSayTaken : way == Ends::Film ? "a video is open" : way == Ends::Closed ? "it was stopped" : way == Ends::Battery ? "this PC runs on its battery" : "";
            int children = 0, core = 0, broke = 0; std::vector<std::string> lines;
            mr::Host h{ root / "none.exe", root, pc, true, [&]() -> std::shared_ptr<void> { return way == Ends::NoLock ? nullptr : std::make_shared<int>(0); }, [&](const std::string& l) { lines.push_back(l); } };
            h.run = [&](const fs::path&, const std::vector<std::string>& words) {   // the child: the core says it is not here; the module tries its two keys
                mr::Ended c; ++children; const std::string module = words.at(6), given = words.at(4);
                if (module.empty() && way == Ends::Breaks) {   // a core whose plan breaks every time
                    const bool open = given.empty() && cost_file::Trials(pc).tried["core plan"] < int(measure::kFilmsKept);
                    if (open) { ++broke; cost_file::ChangeTrials(pc, [](measure::TrialState& t) { ++t.tried["core plan"]; }); c.text = "open core plan\r\n"; }
                    c.code = open ? 3 : mr::kIs + int(mr::Is::Known); return c;
                }
                if (module.empty()) { ++core; c.code = mr::kIs + int(mr::Is::Absent); c.text = "log no core here\r\n"; return c; }
                if (way == Ends::Nobody) { c.code = mr::kIs + int(mr::Is::Absent); return c; }
                const measure::TrialState at = cost_file::Trials(pc); const StoredCosts have = cost_file::Load(); std::vector<measure::EngineTrial> all;
                for (const CostKey& k : { vulkan, processor }) all.push_back({ k.engine, [&, k](int) { return bool(have.of(k, "1", {})); }, [] { return false; },
                    [&, k] { StoredCosts s; s.put(k, { 10 + children, 5, 40, measure::Taken::Trial, false, "1" }, measure::kWatched); cost_file::Add(s); return measure::EngineTrial::Did{ true }; }, [](const std::string&) {} });
                Names up; if (!given.empty()) up.insert(given);
                const TrialStep s = measure::EngineStep(all, at, std::stoi(words.at(2)), up, [&](const std::string& n, int by) { int now = 0; cost_file::ChangeTrials(pc, [&](measure::TrialState& t) { now = t.tried[n] += by; }); return now; }, [&](const std::string& n) { c.text += "open " + n + "\n"; });
                c.code = mr::kIs + int(s.is);
                if (s.is == TrialStep::Is::Ran) c.stopped = way == Ends::Taken ? h.taken() : stop;
                if (way == Ends::Slow && s.is == TrialStep::Is::Ran) c.late = true;
                if (way == Ends::Breaks && s.is == TrialStep::Is::Ran) c.code = 3;
                return c;
            };
            if (way == Ends::Taken) {   // somebody has the card from the start: nothing begins, nothing is asked; then it is taken while the first engine runs
                int began = 0; h.taken = [] { return std::string(pm::update::kSayTaken); }; h.before = [&](const auto& go, const mr::Host::Child&, const auto&) { ++began; return go() ? std::string() : std::string("no"); };
                mr::Measure(h, false); CHECK_MSG(!children && !began && lines.back().find(stop) != std::string::npos, "the card is taken: %d children, asked %d times, %s", children, began, lines.back().c_str()); lines.clear();
                h.taken = [&, seen = 0]() mutable { return std::string(children > 1 ? pm::update::kSayTaken : ""); };
            }
            int asked = 0, before = 0; h.before = [&](const auto& go, const mr::Host::Child&, const auto&) { ++asked; before = children; return go() && way == Ends::Closed ? std::string(stop) : std::string(); };   // what is asked first: once, before any child
            if (way == Ends::Whole) { h.timed = false; mr::Measure(h, false); CHECK_MSG(asked == 1 && children == 0 && lines.back().find("\"step\":\"got\"") != std::string::npos, "asked alone: %d times, %d timed", asked, children); h.timed = true; asked = 0; lines.clear(); }
            mr::Measure(h, false); CHECK_MSG(asked == 1 && before == 0 && (way != Ends::Closed || children == 0), "what is asked first: %d times, after %d children", asked, before); if (way == Ends::Closed) { h.before = {}; mr::Measure(h, false); }
            const std::string last = lines.empty() ? "" : lines.back(); const StoredCosts now = cost_file::Load(); const bool whole = cost_file::Trials(pc).whole;
            const bool want = way == Ends::Whole || way == Ends::Breaks; const std::string why = *stop ? stop : way == Ends::Slow ? "a part of it took too long" : way == Ends::NoLock ? "another change is being made" : way == Ends::Nobody ? "no engine here could be measured" : "";
            CHECK_MSG(whole == want && last.find(want ? "\"step\":\"got\"" : "\"step\":\"keep\"") != last.npos && last.find(why) != last.npos, "the runner, way %d: whole %d, it says %s", int(way), int(whole), last.c_str());
            if (way == Ends::Whole) {
                CHECK_MSG(core == 1 && now.of(vulkan, "1", {}).ms == 5 && now.of(processor, "1", {}).ms == 5, "no core here: asked %d times, want 1; the module's engines: %.1f and %.1f ms, want 5", core, now.of(vulkan, "1", {}).ms, now.of(processor, "1", {}).ms);
                lines.clear(); children = 0; mr::Measure(h, false); CHECK(children == 2 && lines.back().find("nothing to measure") != std::string::npos);   // a later start asks each once
                lines.clear(); mr::Measure(h, true); CHECK(lines.back().find("this PC is measured") != std::string::npos && cost_file::Trials(pc).whole);   // "Measure again": all of it anew
            }
            const auto tried = [&](const char* n) { return cost_file::Trials(pc).tried[n]; };
            if (*stop) CHECK_MSG(children > 1 && tried("vulkan") == 0, "stopped because %s: %d tries counted, want 0", stop, tried("vulkan"));   // no failed try: it is tried anew as often as it takes
            if (way == Ends::Slow) CHECK_MSG(tried("vulkan") == 1, "its own time-out: %d tries counted, want 1", tried("vulkan"));
            if (way == Ends::Breaks) {   // what breaks is one try each time, the third one ends it, for the core and for a module's engines
                CHECK_MSG(tried("vulkan") == 1, "a module that broke once: %d tries counted, want 1", tried("vulkan"));
                for (int i = 0; i < 8; ++i) mr::Measure(h, false);
                CHECK_MSG(broke == 3 && tried("core plan") == 3 && tried("vulkan") <= 3, "a core that breaks: %d times, %d tries counted, want 3; the module's %d", broke, tried("core plan"), tried("vulkan"));
            }
        }
        fs::remove_all(cost_file::Folder(), ec); fs::remove_all(root, ec);
        {   // somebody wants the run over: it starts nothing (held by another thread: a process may take its own lock twice on Windows)
            std::atomic<int> at{ 0 }; std::thread other([&] { const cost_file::EndRun over; at = over.held() ? 1 : -1; while (at == 1) std::this_thread::sleep_for(std::chrono::milliseconds(1)); }); while (!at) std::this_thread::yield();
            const int took = at; int children = 0; std::string last; mr::Host h{ root / "none.exe", root, "a PC", true, [] { return std::make_shared<int>(0); }, [&](const std::string& l) { last = l; } }; h.run = [&](const fs::path&, const std::vector<std::string>&) { ++children; return mr::Ended{}; };
            mr::Measure(h, false); at = 2; other.join(); CHECK_MSG(took == 1 && !children && last.find("it was stopped") != last.npos && !cost_file::ToEnd(), "asked to end: %d children; %s", children, last.c_str());
        }
        // an uninstall takes what was measured, and the folders with it; the user's own figures stay
        for (const bool own : { true, false }) {
            const fs::path at(cost_file::Folder()); const auto was = [&] { cost_file::Again(); cost_file::ChangeTrials("a PC", [](measure::TrialState& s) { s.whole = true; }); StoredCosts s; s.put({ "card", "vulkan", "push.portable", "8bit", 0, 1920, 1080, 1920, 1080 }, { 1, 5, 40, measure::Taken::Trial, false, "1" }, measure::kWatched); cost_file::Add(s); };
            was(); fs::create_directories(live::Folder(), ec); if (own) std::ofstream(at / cost_file::kUser) << "{}"; const bool there = fs::exists(at / cost_file::kMeasured) && fs::exists(at / cost_file::kTrials) && fs::exists(at / cost_file::kPlayerTrials);
            const std::string why = mr::Leaving{}.Forget(); std::string left; for (fs::recursive_directory_iterator i(at, ec), end; !ec && i != end; i.increment(ec)) left += i->path().filename().string() + " ";
            CHECK_MSG(there && why.empty() && left == (own ? "user.json " : "") && fs::exists(at) == own && !fs::exists(live::Folder()), "an uninstall%s: written %d, '%s', left: %s", own ? " beside the user's own figures" : "", int(there), why.c_str(), left.c_str());
            fs::remove_all(at, ec);
        }
        // a folder of ours that the person keeps elsewhere (a junction): what is ours behind it goes, the junction and the person's own stay
        for (const char* which : { "", "costs", "now-playing" }) {
            const fs::path base = fs::path(world.data) / "linked", away = base / "far", home = base / "home", link = *which ? home / which : home; fs::create_directories(away, ec); if (*which) fs::create_directories(home, ec);
            const std::wstring make = L"/J \"" + link.wstring() + L"\" \"" + away.wstring() + L"\" >nul"; _wspawnlp(_P_WAIT, L"cmd.exe", L"cmd.exe", L"/d", L"/c", L"mklink", make.c_str(), nullptr); const bool made = fs::is_directory(link, ec) && fs::symlink_status(link, ec).type() != fs::file_type::directory;
            _wputenv_s(L"PUSHMPC_DATA_DIR", home.c_str()); fs::create_directories(live::Folder(), ec);
            cost_file::Again(); std::ofstream(fs::path(cost_file::Folder()) / cost_file::kUser) << "{}"; const bool there = fs::exists(fs::path(cost_file::Folder()) / cost_file::kTrials);
            const std::string why = mr::Leaving{}.Forget(); std::string left; for (fs::recursive_directory_iterator i(away, ec), end; !ec && i != end; i.increment(ec)) if (i->is_regular_file(ec)) left += i->path().filename().string() + " ";
            CHECK_MSG(made && there && why.empty() && fs::is_directory(link, ec) && fs::exists(fs::path(cost_file::Folder()) / cost_file::kUser) && left == (std::string(which) == "now-playing" ? "" : "user.json ") && (std::string(which) == "now-playing" || !fs::exists(live::Folder())),
                "a junction for '%s': made %d, written %d, '%s'; it is there: %d, behind it: %s", which, int(made), int(there), why.c_str(), int(fs::is_directory(link, ec)), left.c_str());
            _wputenv_s(L"PUSHMPC_DATA_DIR", world.data.c_str()); fs::remove(link, ec); fs::remove_all(base, ec);
        }
        // Setup's own copy lies in the install folder and goes last, by the same rule: the folder with it, a junction stays, and so does a folder with something of the person's in it
        const fs::path last = fs::path(world.data) / "last"; std::vector<std::thread> going; const auto put = [&](const char* name) { fs::create_directories(last / name, ec); std::ofstream(last / name / "setup.exe") << "x"; return last / name; };
        const fs::path away = put("far"), own = put("a folder & more"), full = put("full"), link = last / "link"; std::ofstream(full / "mine.txt") << "x";
        const std::wstring make = L"/J \"" + link.wstring() + L"\" \"" + away.wstring() + L"\" >nul"; _wspawnlp(_P_WAIT, L"cmd.exe", L"cmd.exe", L"/d", L"/c", L"mklink", make.c_str(), nullptr); const bool made = fs::is_directory(link, ec) && !IsItself(link);
        for (const fs::path& dir : { link, own, full }) going.emplace_back([dir] { _wspawnlp(_P_WAIT, L"cmd.exe", L"cmd.exe", RemoveBehind(dir / "setup.exe").c_str(), nullptr); });
        for (std::thread& t : going) t.join();
        CHECK_MSG(made && fs::is_directory(link, ec) && !fs::exists(away / "setup.exe") && !fs::exists(own) && fs::exists(full / "mine.txt") && !fs::exists(full / "setup.exe"), "Setup's last step: a junction made %d, there %d, its file %d; a folder of its own there %d; one with the person's file %d",
            int(made), int(fs::is_directory(link, ec)), int(fs::exists(away / "setup.exe")), int(fs::exists(own)), int(fs::exists(full / "mine.txt")));
        fs::remove(link, ec); fs::remove_all(last, ec);
    }
    {   // a driver that ends the process as it is opened (here: it throws): told and counted before, so the run's next child leaves it alone and measures the module's other engine; the third
        // time it is not opened at the start either. One that opens leaves no trace
        const pm::test::OwnRoot world(L"driver"); std::error_code ec; std::filesystem::remove_all(cost_file::Folder(), ec); static std::string said; static int opened; static bool dies; bool ran = false;
        const auto child = [&](const char* given) { said.clear(); opened = 0; ran = false; return pm::trial::Run(1, given, "a PC", [](const char* w, const char* t) { said += std::string(w) + " " + t + ";"; }, [&](int64_t, const pm::trial::Log&, const pm::trial::Opens& opens) {
            std::vector<measure::EngineTrial> all; const bool there = opens("a driver", [] { ++opened; if (dies) throw std::runtime_error("gone"); });
            for (const char* n : { "card", "processor" }) if (there || *n == 'p') all.push_back({ n, [](int) { return false; }, [] { return false; }, [&] { ran = true; return measure::EngineTrial::Did{ true, false }; }, [](const std::string&) {} });   // not fair: its try is given back, so only the driver's count
            return all; }); };
        const auto tried = [] { return cost_file::Trials("a PC").tried["a driver"]; };
        if (!platform::OnBattery()) {
            dies = false; CHECK_MSG(child("") == int(TrialStep::Is::Ran) && opened == 1 && tried() == 0 && said.starts_with("open a driver;opened a driver;open card;"), "a driver that opens: %d tries kept, it says %s", tried(), said.c_str());
            dies = true;
            for (int i = 1; i <= 3; ++i) {
                CHECK_MSG(child("") == int(TrialStep::Is::Broke) && opened == 1 && tried() == i && said.starts_with("open a driver;") && said.find("opened") == said.npos, "it ends the trial: %d tries, want %d; %s", tried(), i, said.c_str());
                CHECK_MSG(child("a driver") == int(TrialStep::Is::Ran) && !opened && ran && said.find("open processor;") != said.npos, "the next child of that run: %s", said.c_str());
            }
            CHECK_MSG(child("") == int(TrialStep::Is::Ran) && !opened && ran && tried() == 3, "after three: opened %d times; %s", opened, said.c_str());
        }
        pm::InTrial() = false;   // the trial's own process ends with it, this one goes on
    }
    {   // an engine that times itself, as its costs stand in that step: what enlarges one picture to another size, or by another method, is a cost with tries of its own; a cost of one figure
        // says that one and no pair's; what was told to end in the middle was no fair try
        std::string said; const pm::trial::Log log = [&](const std::string& t) { said = t; }; const StoredCosts none; Names names;
        const auto of = [&]<class V>(measure::EngineCosts<V>& costs, int w, int h, const char* method, bool cut = false) {
            return pm::trial::Of<V>(costs, { { "card", "vulkan", method, "8bit", 0, 1280, 720, w, h }, "1" }, none, 0, log, [cut](pm::trial::Tried& t) { t.cut = cut; std::array<double, V::kStages> ms{}; ms.fill(2); return std::optional(V::OfStages(ms)); }); };
        measure::EngineCosts<pmvs::gpu::EnlargeCost> larger; measure::EngineCosts<pmvs::gpu::GpuCalibration> pairs;
        for (const int h : { 1440, 2160 }) for (const char* method : { "nis", "fsr" }) names.insert(of(larger, h * 16 / 9, h, method).name);
        const bool whole = of(larger, 3840, 2160, "nis").run().fair; const std::string one = said; const bool cut = of(pairs, 1280, 720, "push.portable", true).run().fair;
        CHECK_MSG(names.size() == 4, "two sizes by two methods: %zu names; %s", names.size(), names.begin()->c_str());
        CHECK_MSG(whole && one.find(" ms a picture") != one.npos && one.find("a pair") == one.npos && !cut && said.find(" ms a pair, ") != said.npos, "whole: fair %d, '%s'; told to end: fair %d, '%s'", int(whole), one.c_str(), int(cut), said.c_str());
    }
    {   // Linux with Capture as the only part that has engines: its program is started by itself, with the words engine_trial.h names, and what it answers counts as a module's
        namespace fs = std::filesystem; namespace mr = measure_run; std::error_code ec; const fs::path root = fs::temp_directory_path(ec) / ("pushmpc-runner-capture-" + std::to_string(live::Self()));
        const fs::path capture = root / "parts" / "capture" / "pushmpc-capture"; fs::create_directories(capture.parent_path(), ec); std::ofstream(capture) << "x"; std::ofstream(capture.parent_path() / "pushmpc-capture.sh") << "x";
        const pm::test::OwnRoot world(L"runner-capture"); fs::remove_all(cost_file::Folder(), ec); std::vector<std::vector<std::string>> asked; std::vector<std::string> lines; int others = 0;
        mr::Host h{ root / "none.exe", root, "a PC", false, [] { return std::make_shared<int>(0); }, [&](const std::string& l) { lines.push_back(l); } }; h.os = "linux";
        h.run = [&](const fs::path& program, const std::vector<std::string>& words) { others += program != capture; asked.push_back(words); mr::Ended c; const bool open = asked.size() == 1; if (open) c.text = "open cpu | processor\npushmpc-capture: a line of its log\n"; c.code = mr::kIs + int(open ? mr::Is::Ran : mr::Is::Known); return c; };
        mr::Measure(h, false); const std::vector<std::string> want{ "--trial", "1", "--ids", "", "--pc", "a PC" };
        CHECK_MSG(!others && asked.size() == 2 && asked[0] == want && cost_file::Trials("a PC").whole && lines.back().find("this PC is measured") != std::string::npos, "Capture alone: asked %zu times, %d times another program; %s", asked.size(), others, lines.empty() ? "" : lines.back().c_str());
        // a part that ends before it names an engine, because its system cannot start it (Debian's old library, say) or by a crash: not measured, tried at three starts and then left alone, until
        // a part is another one or the user measures again; beside an engine that answers it costs that one nothing
        const fs::path beside = root / "parts" / "vsplugin"; int launched = 0, code = 0; bool speaks = false;
        h.run = [&](const fs::path& program, const std::vector<std::string>&) { mr::Ended c; if (program == capture && !speaks) { ++launched; c.code = code; return c; } const bool open = speaks || !cost_file::Trials(h.pc).tried["cpu"]; if (open && !speaks) cost_file::ChangeTrials(h.pc, [](measure::TrialState& s) { ++s.tried["cpu"]; }); if (open && !speaks) c.text = "open cpu\n"; c.code = mr::kIs + int(open && !speaks ? mr::Is::Ran : mr::Is::Known); return c; };
        const auto starts = [&](int n, bool again = false) { launched = 0; for (int i = 0; i < n; ++i) { lines.clear(); mr::Measure(h, again); } return launched; }; const auto last = [&] { return lines.empty() ? std::string() : lines.back(); };
        for (const bool alone : { true, false }) for (const int how : { 127, -1073741819 }) {
            code = how; h.pc = "a PC"; fs::remove_all(cost_file::Folder(), ec); fs::remove_all(beside, ec); if (!alone) { fs::create_directories(beside, ec); std::ofstream(beside / "pushmpc_vs.so") << "x"; }
            const int first = starts(1); const std::string says = lines.empty() ? "" : lines.front(), ends = last(); const bool whole = cost_file::Trials(h.pc).whole; const int more = starts(4); const std::string given = last();
            // what the app says of it: at first the next start may bring it; given up it does not, and the part is named as the user knows it
            CHECK_MSG(ends.ends_with("\"rest\":true,\"lost\":[]}") && given.ends_with("\"rest\":false,\"lost\":[\"Capture mode\"]}"), "the last word on it: %s, then %s", ends.c_str(), given.c_str());
            CHECK_MSG(first == 1 && more == 2 && whole == !alone && says.find(how == 127 ? "pushmpc-capture does not start (127)" : "pushmpc-capture broke off before it named an engine (") != says.npos && ends.find(alone ? "no engine here could be measured" : "this PC is measured") != ends.npos,
                "a part that ends with %d%s: started %d times, then %d in four more, whole %d; %s; %s", how, alone ? "" : " beside an engine that answers", first, more, whole, says.c_str(), ends.c_str());
            const int anew = starts(1, true), quiet = (starts(3), starts(1)); h.pc = "a PC with another version"; const int other = starts(1); speaks = true; starts(1); speaks = false; const int after = starts(5);
            CHECK_MSG(anew == 1 && !quiet && other == 1 && after == 3, "... measured again: started %d times, then %d; another version of a part: %d; and after it spoke once: %d", anew, quiet, other, after);
        }
        h.pc = "a PC";
        h.os = "windows"; CHECK(mr::Modules(root, h.os).empty());   // no part of that system lies there
        fs::remove_all(cost_file::Folder(), ec); fs::remove_all(root, ec);
    }
    int calls = 0;   // a host that keeps saying the same ends it
    const Trials stuck = measure::Search([&](const Names&) { ++calls; return TrialStep{ TrialStep::Is::Ran, { "a" }, {} }; }, [] { return true; }); CHECK(!stuck.known && calls == 2 && stuck.ran == 1);
}
