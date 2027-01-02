// The runner that measures this PC without a film (app/components/measure.h) on Windows: --components measure and its children, --trial. Before it times
// anything the engine's self-test says which methods work here: a refused one is not planned, so it is not timed either
#include "updater.h"
#include "win_host.h"
#include "../../components/measure.h"
#include "../../../logic/components/tested.h"
#include "../../../platform/core/core_trial.h"

namespace pm::updater {
namespace {
namespace mr = pm::measure_run;
// one more try of a key on this card is not needed: it has said something, or broke off three times
constexpr int kEnough = int(measure::kFilmsKept);
std::string On(const cl::On& on) { return " " + on.card + " " + on.driver; }
std::string VersionOf(const std::string& part) { const int i = update::IndexOf(kUnits, part); if (i >= 0) return InstalledUnit(kUnits[i]).version; const cl::State s = cl::Load(InstallDir()); const cl::Record* r = cl::Find(s, part); return r ? r->version : ""; }
std::vector<cl::Asking> UnaskedOn(const cl::On& on, const measure::TrialState& done) {
    const cl::State s = cl::Load(InstallDir()); const cl::Newest n = cl::NewestOf(s); const cl::When now = cl::Now();
    auto all = cl::Untested(s, [&](const std::string& key) { const auto n = done.tried.find(key + On(on)); return n != done.tried.end() && n->second >= kEnough; });
    // one whose clock ended it is asked again on another evening, with more time, and after kCutEvenings of them no more (cuts.h)
    std::erase_if(all, [&](const cl::Asking& a) { const std::string v = VersionOf(a.part); return cl::CutTonight(n, a.part, v, now) || cl::CutsBefore(n, a.part, v, now) >= update::kCutEvenings; });
    return all;
}
std::chrono::seconds Longer(const std::string& part, std::chrono::seconds usual) { return std::chrono::seconds(update::Seconds(int(usual.count()), cl::CutsBefore(cl::NewestOf(cl::Load(InstallDir())), part, VersionOf(part), cl::Now()))); }
const cl::Row& CoreRow() { return *std::find_if(std::begin(kUnits), std::end(kUnits), [](const cl::Row& u) { return u.check == cl::Check::CoreStartup; }); }
std::string PartsText()   // the versions of all parts: another one may cost another time
{
    std::string s; for (const auto& u : kUnits) if (const update::Installed in = InstalledUnit(u); in.present) s += (s.empty() ? "" : " ") + std::string(u.id) + "=" + in.version;
    return s;
}
// the methods nobody has asked about with these files on this card, one child per part of the engine, on every card of this PC; the words go into the install record (tested.h). Counted
// as a trial is: before it runs, given back when it was stopped, no more once it has said something, or after three that broke off or said nothing beside other programs. "" = all are known
std::string SelfTests(const std::string& pc, const std::function<std::shared_ptr<void>()>& lock, const std::function<bool()>& go, const mr::Host::Child& child, const std::function<void(const std::string&)>& say)
{
    const fs::path root = InstallDir();
    const measure::TrialState done = cost_file::Trials(pc);
    for (const cl::On& on : Here()) {
        const std::string here = On(on);
        const auto count = [&](const std::vector<std::string>& keys, const std::function<int(int)>& to) { cost_file::ChangeTrials(pc, [&](measure::TrialState& t) { for (const std::string& k : keys) { int& n = t.tried[k + here]; n = to(n); } }); };
        for (const cl::Asking& a : UnaskedOn(on, done)) {
            if (!go()) return "";   // the runner knows why
            const auto held = lock(); if (!held) return "another change is being made";
            PlayersNotes(root);   // a start that broke off twice is a refusal by then
            const auto part = std::find_if(std::begin(kUnits), std::end(kUnits), [](const cl::Row& u) { return u.check == cl::Check::PartMethods; });
            count(a.keys, [](int n) { return n + 1; });
            mr::Ended c; const std::chrono::seconds usual = std::max(std::chrono::seconds(part->checkSeconds), int(a.methods.size()) * mr::Limit()), own = Longer(a.part, usual), most = SecondsLeft() ? std::min(own, std::chrono::seconds(SecondsLeft())) : own;
            const update::Methods words = AskCore(on.card, a.part, a.methods, [&](const std::vector<std::string>& w) { c = child(w, most); return Ran{ c.late ? int(kTimedOut) : c.code, c.late }; });
            const bool lost = std::any_of(words.begin(), words.end(), [](const auto& w) { return update::Unsaid(w.second); });
            if (c.late && most == own) cl::NoteCut(root, a.part, VersionOf(a.part), cl::Now());   // else the run's end came first, which is no evening of this test's
            if (!c.stopped.empty() || c.late) count(a.keys, [](int n) { return std::max(0, n - 1); }); else if (!words.empty() && !lost) count(a.keys, [](int) { return kEnough; });
            if (!words.empty()) { cl::State s = cl::Load(root); cl::TakeWords(s, on, words, cl::Today()); if (!cl::Save(root, s)) return cl::kNotKept; }
            for (const auto& [method, word] : words) if (update::Refuses(word) || update::InUse(word)) say(method + ": " + word);
            if (!c.stopped.empty()) return c.stopped;
            if (words.empty() || c.late) say("the self-test of " + a.part + (c.late ? " took too long" : " broke off (" + std::to_string(c.code) + ")"));
        }
    }
    return "";
}
void Word(const char* word, const char* text) { Out(Widen(std::string(word) + " " + text)); }
}

bool Unasked()
{
    const measure::TrialState done = cost_file::Trials(core_trial::PcOf(FirstGpu(), PartsText())); const std::vector<cl::On> cards = Here();
    return std::any_of(cards.begin(), cards.end(), [&](const cl::On& on) { return !UnaskedOn(on, done).empty(); });
}

int Trial()   // measure.h kTrial
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | SEM_NOGPFAULTERRORBOX);
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);   // as a player's; a run starts its children below it (platform/os/child.h)
    const int runs = std::max(1, _wtoi(g.arg2.c_str())); const std::string parts = PartsText(), given = Narrow(g.ids);
    mr::Is is;
    if (!g.module.empty()) is = mr::ModuleTrial(g.module, runs, given, core_trial::PcOf(FirstGpu(), parts), Word);
    else {
        core_trial::Ask ask; ask.dll = JoinPath(UnitDir(CoreRow()), L"pushcore.dll"); ask.root = Dir(Widen(CoreRow().needs).c_str()); ask.parts = parts;
        ask.film = std::min<size_t>(size_t(_wtoi(g.arg1.c_str())), std::size(measure::kTrialFilms) - 1); ask.runs = runs;
        for (std::string_view n : ListArg(given)) ask.given.emplace(n);
        ask.say = [](const std::string& word, const std::string& text) { Word(word.c_str(), text.c_str()); };
        is = core_trial::Run(ask);
    }
    TerminateProcess(GetCurrentProcess(), UINT(mr::kIs + int(is)));   // a driver's threads may not end with the engine
    return 0;
}

int Measure(bool again, bool timed, const std::function<void(const std::string&)>& out)
{
    const auto lock = []() -> std::shared_ptr<void> { auto held = std::make_shared<StoreLock>(InstallDir()); return *held ? held : nullptr; };
    const std::string pc = core_trial::PcOf(FirstGpu(), PartsText());
    const auto before = [&](const auto& go, const auto& child, const auto& say) { return SelfTests(pc, lock, go, child, say); };
    // nobody waits for it, so it runs while the card is free; "Measure again" is a person's word. Where every method is known there is nothing to look at the card for
    const std::function<std::string()> taken = [] { return std::string(CardFree("") ? "" : update::kSayTaken); }; const bool looks = !again && (timed || Unasked());
    const int rc = mr::Measure({ ModulePath(), InstallDir(), pc, true, lock, out, ParentGone, {}, before, looks ? taken : [] { return std::string(); }, timed }, again);
    if (!timed && StoodAside()) WaitForCard(update::kWaitsMethods);
    return rc;
}
}  // namespace pm::updater
