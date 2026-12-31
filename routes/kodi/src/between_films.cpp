// between_films.cpp: the processor's engine measured while nothing plays. Auto adds no pictures where nothing was measured, and a film without them measures nothing; elsewhere our app
// measures the PC, but Kodi often runs where it is not (Android, LibreELEC). So a film that closes leaves a note of what it ran with, for the add-on's service (service.py Between); that one
// loads this library once more when nobody is there, calls the functions at the end of this file and lets it go. One sitting measures the film's own size and the common ones, so what a
// later film brings has an estimate at least: once a version of the engine. It is the app's own trial of an engine that times itself (platform/store/engine_trial.h), with the app's store and
// its rule of three. Kodi never made this copy of the add-on: nothing of Kodi's may be called here (Log neither)
#include "adapter.h"
#include "../../../platform/os/in_front.h"
#include "../../../platform/os/library_file.h"
#include "../../../platform/os/live_table.h"
#include "../../../platform/os/quiet_thread.h"
#include "../../../platform/store/engine_trial.h"
#include "portable_engine.h"
#include <cmath>
#include <filesystem>
#include <sstream>
#include <thread>

namespace pmkodi {
namespace {
namespace ms = pm::measure; namespace engine = pmvs::portable;
const char* const kState = pm::cost_file::kPlayerTrials;
constexpr int kPatience = int(ms::kFilmsKept);       // films that asked in vain: from then on Kodi's own work is what a film meets here too, and no longer waited for
constexpr int kMostSittings = int(ms::kFilmsKept);   // the rule of three; one whose end nobody saw (a fault, or the system ended Kodi) weighs kUnseen
constexpr int kUnseen = 2;
constexpr int kRuns = -1;

// what a film under Auto ran with: its size, depth, threads and quality as the engine's key has them
struct Ran { int w = 0, h = 0, bits = 8, threads = 0, quality = 0; };
std::string NoteFile() { return pm::SideFile("measure"); }
std::string NoteOf(const Ran& k, bool patient)   // the library's file; from how many percent of the processor on work beside it counts (the preset's number), and 1 where Kodi's own is waited for no longer; the film
{
    static const char here = 0;
    std::ostringstream t; t << pm::LibraryFile(&here) << "\n" << std::lround(100 * pm::learned::ForeignShare(pm::PlayerPreset::Now())) << " " << !patient << "\n" << k.w << " " << k.h << " " << k.bits << " " << k.threads << " " << k.quality << "\nend\n"; return t.str();
}
bool Read(const char* note, Ran& k)
{
    std::istringstream in(note ? note : ""); std::string file, end; int share = 0, late = 0; std::getline(in, file);
    return (in >> share >> late >> k.w >> k.h >> k.bits >> k.threads >> k.quality >> end) && end == "end";
}

bool Over(const ms::TrialState& s) { return s.whole || s.sittings >= kMostSittings; }   // this version of the engine was measured, or given up
ms::TrialState State() { return pm::cost_file::Trials(engine::kProgram, kState); }
// our app is on this PC and its runner has been here: it measures. The runner's file alone does not say so, it may outlive the app
bool AppMeasures()
{
    std::error_code e; const std::filesystem::path app = pm::InstalledApp();
    return !app.empty() && std::filesystem::exists(app, e) && std::filesystem::exists(std::filesystem::path(pm::cost_file::Folder()) / pm::cost_file::kTrials, e);
}

struct Work { std::atomic<bool> stop{ false }; std::atomic<int> is{ 0 }; std::thread at; std::mutex lock; std::string doing, said, last; };   // doing: the cost it is at; said: by the work; last: what the service was handed
Work& Now() { static auto* const w = new Work(); return *w; }   // never destroyed: Kodi may end first
void Say(const std::string& text) { Work& w = Now(); const std::lock_guard<std::mutex> lk(w.lock); (w.said += w.said.empty() ? "" : "; ") += text; }
bool Go() { return !Now().stop && !pm::platform::OnBattery() && pm::platform::InFront(); }

// the film's own size first: what a cut sitting has measured is of use, and the next one goes on behind it. A size above the largest common one that is no more than twice its width and height
// is measured at half of both: as far as one size tells of another (robust.h), a quarter of the time and of the memory
std::vector<ms::EngineTrial> All(const Ran& film, bool& busy, const pm::trial::Log& log)
{
    constexpr int64_t kEver = 0;   // what this version has measured is known, whenever and by whom: a film, or the sitting before
    std::vector<ms::EngineTrial> all; std::set<ms::EngineKey> seen; const ms::StoredCosts store = pm::cost_file::Load();
    const auto add = [&](int w, int h, int bits) {
        constexpr int kHalf = 2; static_assert(kHalf * kHalf <= ms::kFarthest);
        if (constexpr auto whole = ms::kTrialFilms[0]; int64_t(w) * h > int64_t(whole.w) * whole.h) { w = (w + 1) / kHalf; h = (h + 1) / kHalf; }
        const int threads = film.threads, quality = film.quality; const auto key = engine::KeyOf(w, h, bits, threads, quality);
        if (seen.insert(key).second) all.push_back(pm::trial::Of<engine::Calibration>(engine::Costs(), key, store, kEver, log, [=, &busy](pm::trial::Tried& t) {
            auto c = engine::Measure(w, h, bits, threads, quality, &t.others, { &Now().stop, pm::QuietThread });
            busy |= (t.others & ms::kLoaded) != 0;
            if (t.cut = !Go(); t.cut) c.reset();   // what is known then is an older figure's
            if (!c) t.why = t.cut ? "told to end" : "not measured";
            return c; }));
    };
    add(film.w, film.h, film.bits);
    for (const ms::TrialFilm& f : ms::kTrialFilms) add(f.w, f.h, f.hdr ? 10 : 8);
    return all;
}

// the work's thread, behind everything else. True: this version is measured
bool Sit(const Ran& film)
{
    pm::QuietThread();
    const pm::cost_file::OneRun one;
    if (!one.held()) { Say("this PC is being measured already"); return false; }
    const auto count = [](auto&& change) { return pm::cost_file::ChangeTrials(engine::kProgram, change, kState); };
    if (count([](ms::TrialState& s) { s.sittings += kUnseen; }) != pm::StoreSave::Ok) { Say("what was tried cannot be kept"); return false; }   // it would be tried for ever
    const int runs = State().beside ? int(ms::kFilmsKept) : 1; bool busy = false;   // more than one: a figure in doubt is none (trial.h EngineTrial)
    const ms::Trials t = ms::Search([&](const ms::Names& given) { return pm::trial::Step(runs, given, engine::kProgram, Say, [&](int64_t, const pm::trial::Log& log, const pm::trial::Opens&) { return All(film, busy, log); },
        [](const char*, const std::string& name) { const std::lock_guard<std::mutex> lk(Now().lock); Now().doing = name; }, kState); }, [&] { return Go() && !(busy && runs > 1); });   // others at work again: another day
    const bool whole = t.known && !busy && engine::PlanCosts(film.w, film.h, film.bits, film.threads, film.quality, false)().pairMs < pm::PortableCosts::kNeverFits;   // the film's own plan finds it
    count([&](ms::TrialState& s) { s.whole = whole; if (busy || t.known) s.beside = busy; s.sittings -= whole ? kUnseen : kUnseen - 1; });
    return whole;
}
}  // namespace

void BetweenStop() { Now().stop = true; }

void BetweenAsk(const CodecSys* sys)
{
    const pmk::IEngine* const e = Eng(sys);
    if (!e || e->IsGpu() || !e->pace.ask) return;
    const pm::PortableFacts& f = e->pace.ask->facts; const pmk::EngineCfg& c = EngCfg(sys);
    if (!f.enable || f.smoother != PM_SMOOTHER_AUTO || NoteFile().empty()) return;
    ms::TrialState now = State(); const bool app = AppMeasures();
    if (Over(now)) return;   // else it asks, whatever figures there are: they may be in doubt, or this film's size alone
    if (!app) pm::cost_file::ChangeTrials(engine::kProgram, [&](ms::TrialState& s) { ++s.asked; now = s; }, kState, pm::cost_file::kFilmEndMs);
    const std::string note = app ? "app\n" : NoteOf({ c.width, c.height, c.bits, c.threads, pm::wire::CpuLevel(c.quality) }, now.asked < kPatience);
    pm::SideWrite(NoteFile(), note.data(), note.size());   // one that cannot be written: the next film writes it
}
}  // namespace pmkodi

#ifdef _WIN32
#define PM_SERVICE extern "C" __declspec(dllexport)
#else
#define PM_SERVICE extern "C" __attribute__((visibility("default")))
#endif
using namespace pmkodi;
// note: the note's text; battery: what Kodi says is left in it, in percent, 0 or less: it knows of none; works: Kodi itself is at work (a screen saver that draws). 1: it runs; 0: there is nothing to measure any more; -1: not now (said)
PM_SERVICE int pushmpc_between_films_start(const char* note, int battery, int works)
{
    Work& w = Now(); Ran film;
    try {
        if (w.at.joinable()) return -1;
        { const std::lock_guard<std::mutex> lk(w.lock); w.said.clear(); w.doing.clear(); }
        if (!Read(note, film) || !pmk::StoredEnabled() || Over(State()) || AppMeasures()) return 0;
        if (!pm::platform::Spares(pm::platform::SupplyNow(), battery)) { Say("this device runs on its battery"); return -1; }
        if (!pm::platform::InFront() || !pm::live::List().empty()) { Say("another program is in use"); return -1; }
        (void)engine::Costs();   // before a trial says so of this process: a film may play in it later (engine_costs.h InTrial)
        w.stop = false; w.is = kRuns; pm::PlayerWorks() = works != 0;
        w.at = std::thread([film] {
            bool whole = false;
            try { whole = Sit(film); } catch (const std::exception& e) { Say(e.what()); }
            pm::InTrial() = false; pm::PlayerWorks() = false; Now().is = whole;
        });
        return 1;
    } catch (const std::exception& e) { w.is = 0; Say(e.what()); }
    return -1;
}
PM_SERVICE void pushmpc_between_films_stop() { BetweenStop(); }
// -1: it runs. 1: this version of the engine is measured; 0: it is not, or not yet. From then on nothing of this library runs any more: whoever loaded it may let it go.
// Asked many times a second, so an uninstall that wants this PC's one run over (cost_file.h EndRun) is heard here, and the work ends in the middle of a picture
PM_SERVICE int pushmpc_between_films_done()
{
    Work& w = Now();
    if (w.is == kRuns) { if (pm::cost_file::ToEnd()) BetweenStop(); return kRuns; }
    if (w.at.joinable()) w.at.join();
    return w.is;
}
PM_SERVICE const char* pushmpc_between_films_said() { Work& w = Now(); const std::lock_guard<std::mutex> lk(w.lock); return (w.last = w.is == kRuns ? w.doing : w.said).c_str(); }   // while it runs what it measures now, then what came of it, for Kodi's log; until the next call
