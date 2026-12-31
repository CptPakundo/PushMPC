// Module "cost_store": contract of logic/measure/cost_store.h (what this PC measured), logic/auto/first_costs.h (what counts before that) and
// platform/store/cost_file.h (the store on the disk, two writers). Every cost is given: no clock, no GPU, no speed of this PC.
#include "logic_test.h"
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#ifdef _WIN32
#include <share.h>
#endif
#include <thread>
#include "../../base/clock.h"
#include "../../logic/auto/decide_text.h"
#include "gpu_cards.h"
#include "../../logic/auto/first_costs.h"
#include "../../logic/measure/cost_store.h"
#include "../../logic/measure/robust.h"
#include "../../platform/core/core_film.h"
#include "../../platform/store/cost_file.h"
#include "../../platform/store/engine_costs.h"
#include "../../platform/store/own_root.h"
#include "../../logic/auto/portable_k.h"   // kPortableProvider
#include "../../logic/auto/speeds.h"
#include "../../platform/store/policy_files.h"

namespace {
using namespace pm::measure;
const CostKey kVfg{ "10DE:2B85", "core", "nvidia.vfg", "medium", 4, 1920, 1080, 3840, 2160 };
constexpr int64_t kDay = 86400000;
Figure Film(int64_t day, double ms, const char* driver = "610.1", const char* version = "1") { return { day * kDay, ms, 240, Taken::Film, false, driver, version }; }
Figure Trial(int64_t day, double ms) { Figure f = Film(day, ms); f.by = Taken::Trial; return f; }
bool Put(StoredCosts& s, const CostKey& k, const Figure& f, uint32_t state = 0) { return s.put(k, f, state | kWatched); }   // somebody looked, nobody else was there
double Ms(const StoredCosts& s, const CostKey& k = kVfg) { return s.of(k, "610.1", "1").ms; }
}  // namespace

LOGIC_MODULE(cost_store) {
    // two cards in turn: each keeps its own
    { StoredCosts s; CostKey other = kVfg; other.card = "1002:7550";
      for (int d = 1; d < 5; ++d) Put(s, d % 2 ? kVfg : other, Film(d, d % 2 ? 10 : 20));
      CHECK(Ms(s) == 10 && Ms(s, other) == 20); }

    // a new driver or version: the figure stays, in doubt, until one of its own comes; that one counts though it is slower, and no late writer brings the old one back
    { StoredCosts s; Put(s, kVfg, Film(1, 10));
      const Known asWas = s.of(kVfg, "610.1", "1"), driver = s.of(kVfg, "620.2", "1"), version = s.of(kVfg, "610.1", "2");
      CHECK(!asWas.doubt && driver.ms == 10 && driver.doubt && version.ms == 10 && version.doubt && !CostOf(driver).measured() && CostOf(asWas).measured());
      Put(s, kVfg, Film(2, 14, "620.2"));
      const Known now = s.of(kVfg, "620.2", "1");
      CHECK(now.ms == 14 && !now.doubt && !Put(s, kVfg, Film(1, 10)) && s.of(kVfg, "620.2", "1").ms == 14); }

    // a slower first figure counts at once; the lowest of the newest three films; a film beats a trial, and a trial says nothing beside a film
    { StoredCosts s; Put(s, kVfg, Film(1, 50)); CHECK(Ms(s) == 50);
      Put(s, kVfg, Film(2, 10)); Put(s, kVfg, Film(3, 30)); Put(s, kVfg, Film(4, 30)); CHECK(Ms(s) == 10);
      Put(s, kVfg, Film(5, 30)); CHECK(Ms(s) == 30);
      CHECK(!Put(s, kVfg, Trial(6, 5)) && Ms(s) == 30);
      StoredCosts t; Put(t, kVfg, Trial(1, 5)); CHECK(Ms(t) == 5 && CostOf(t.of(kVfg, "610.1", "1")).from == From::Trial); Put(t, kVfg, Film(2, 9)); CHECK(Ms(t) == 9); }

    // on battery or cold nothing is kept; a resting card: "at most", never over an exact figure below it, and an exact one ends it
    { StoredCosts s; for (const uint32_t state : { uint32_t(kBattery), uint32_t(kCold), uint32_t(kLoaded | kCold) }) CHECK(!Put(s, kVfg, Film(1, 10), state));
      CHECK(s.empty() && !Put(s, kVfg, Film(1, 0)) && !Put(s, kVfg, Film(1, std::nan(""))));
      CHECK(Put(s, kVfg, Film(1, 10), kResting) && s.of(kVfg, "610.1", "1").atMost && CostOf(s.of(kVfg, "610.1", "1")).most() == 10);
      Put(s, kVfg, Film(2, 6)); CHECK(Ms(s) == 6 && !s.of(kVfg, "610.1", "1").atMost);
      for (int d = 3; d < 7; ++d) CHECK(!Put(s, kVfg, Film(d, 12), kResting));
      CHECK(Ms(s) == 6); }

    // beside other programs, or with nobody looking, a figure counts in doubt: a PC that is never quiet plans with its own, by the same rules; one quiet
    // figure ends them, also on the disk and in a merge either way; one in doubt beside a quiet one is kept only where it is lower, nor does a doubted film stand over a quiet trial
    for (const uint32_t state : { uint32_t(kWatched | kLoaded), 0u, uint32_t(kLoaded) }) {
        StoredCosts s; for (int d = 1; d < 5; ++d) CHECK(s.put(kVfg, Film(d, d == 2 ? 18 : 25), state));
        const Known k = s.of(kVfg, "610.1", "1"), back = StoredCosts::read(s.text()).of(kVfg, "610.1", "1"); CHECK(k.ms == 18 && k.doubt && !CostOf(k).measured() && back.ms == 18 && back.doubt);
        StoredCosts quiet, disk = s; Put(quiet, kVfg, Trial(5, 21)); disk.merge(quiet); quiet.merge(s);
        for (const StoredCosts* x : { &disk, &quiet }) CHECK(Ms(*x) == 21 && !x->of(kVfg, "610.1", "1").doubt);
        CHECK(!disk.put(kVfg, Film(6, 30), state) && Ms(disk) == 21 && StoredCosts::read(disk.text()).text() == disk.text()); }

    // refused: out until the driver or its version changes, each in a field of its own
    { StoredCosts s; Put(s, kVfg, Film(1, 10)); s.refuse(kVfg, "610.1", "1", "it crashed"); StoredCosts back = StoredCosts::read(s.text());
      for (const StoredCosts* x : { &s, &back }) CHECK(x->of(kVfg, "610.1", "1").out && !x->of(kVfg, "610.2", "1").out && x->of(kVfg, "610.2", "1").ms == 10 && !x->of(kVfg, "610.1", "2").out);
      CHECK(s.of(kVfg, "610.1", "1").out && !s.of(kVfg, "610.1", "1") && Ms(StoredCosts::read(s.text())) < 0);
      CHECK(s.of(kVfg, "610.1", "2").ms == 10 && s.of(kVfg, "610.1", "2").doubt && !s.of(kVfg, "610.1", "2").out);
      // asked for by hand and it ran: allowed again, its figures stay; a row that held nothing else goes
      CHECK(s.whyOut(kVfg) == "it crashed"); s.allow(kVfg); CHECK(!s.of(kVfg, "610.1", "1").out && s.of(kVfg, "610.1", "1").ms == 10);
      StoredCosts bare; bare.refuse(kVfg, "610.1", "1", "no"); CHECK(!bare.empty() && StoredCosts::read(bare.text()).whyOut(kVfg) == "no"); bare.allow(kVfg); CHECK(bare.empty() && bare.whyOut(kVfg).empty()); }

    // ten openings, every time with 20 % noise: the stored cost changes once at most. Without the band it changes more often
    for (const double band : { StoreRule{}.band, 1.0 }) {
        std::mt19937 gen(12); std::uniform_real_distribution<double> d(0.8, 1.2);
        int most = 0;
        for (int pc = 0; pc < 20; ++pc) {
            StoredCosts s(StoreRule{ 3, band }); int moved = 0; double was = -1;
            for (int open = 0; open < 10; ++open) {
                std::vector<double> t; for (int i = 0; i < 24 + 24 * open; ++i) t.push_back(10 * d(gen));
                Put(s, kVfg, open ? Film(open + 1, nearestRank(t.data(), t.size(), kHigh)) : Trial(1, nearestRank(t.data(), t.size(), kHigh)));
                moved += was > 0 && Ms(s) != was; was = Ms(s);
            }
            most = std::max(most, moved);
        }
        logic_test::Report(lt_counts_, band > 1 ? most <= 1 : most > 1, band > 1 ? "20 % noise: one change at most" : "without the band: more", __FILE__, __LINE__, "(" + std::to_string(most) + ")");
    }

    // the text: what is read back says the same; two writers lose nothing; what is none of ours is an empty store. The sizes measured last stay
    { StoredCosts a, b; CostKey odd = kVfg; odd.card = "cpu: \"Ryzen\" \\ 9 | 32"; odd.times = 0;
      Put(a, kVfg, Film(1, 10.0 / 3)); Put(a, odd, Film(1, 7), kResting); a.refuse(odd, "610.1", "2", "no \n file"); Put(b, kVfg, Film(2, 2)); Put(b, odd, Film(3, 6));
      const StoredCosts back = StoredCosts::read(a.text()); CHECK(back.text() == a.text() && std::fabs(Ms(back) - 10.0 / 3) < 1e-4);
      StoredCosts both = a; both.merge(b); CHECK(Ms(both) == 2 && Ms(both, odd) == 6 && both.of(odd, "610.1", "2").out);
      for (const char* none : { "", "{", "[]", "{ \"format\": 2, \"costs\": [] }", "{ \"format\": 1, \"costs\": [{ \"in\": 3 }, { \"in\": [1], \"out\": [], \"figures\": [] }, 4] }" }) CHECK(StoredCosts::read(none).empty()); }
    { StoredCosts s; for (int i = 1; i <= 10; ++i) { CostKey k = kVfg; k.inW = 100 * i; Put(s, k, Film(i, i)); }
      const auto at = s.sizesOf(kVfg, "610.1", "1"); double least = 1e9; for (const auto& x : at) least = std::min(least, x.second.ms); CHECK(at.size() == StoreRule{}.sizes && least == 3); }

    // which figure wins
    { const Cost film{ 9, 1.25, From::Film }, name{ 4, 2, From::SpeedByName }, user{ 20, 1, From::User };
      CHECK(Which({ name, film }).ms == 9 && Which({ film, name, user }).ms == 20 && Which({ Cost{}, name }).least() == 2 && Which({}).from == From::None); }

    // the disk: two players in turn and at once; a half-written file never stands there
    { namespace fs = std::filesystem; std::error_code ec; const fs::path dir = fs::temp_directory_path(ec) / "pushmpc-cost-store-test"; fs::remove_all(dir, ec);
      StoredCosts a, b; CostKey other = kVfg; other.method = "push.pushflow"; Put(a, kVfg, Film(1, 10)); Put(b, other, Film(1, 20));
      CHECK(pm::cost_file::Load(dir.wstring()).empty() && pm::cost_file::Add(a, dir.wstring()) == pm::StoreSave::Ok && pm::cost_file::Add(b, dir.wstring()) == pm::StoreSave::Ok);
      const StoredCosts got = pm::cost_file::Load(dir.wstring()); CHECK(Ms(got) == 10 && Ms(got, other) == 20);
      { std::ofstream(dir / pm::cost_file::kMeasured) << "{ broken"; } CHECK(pm::cost_file::Load(dir.wstring()).empty() && pm::cost_file::Add(a, dir.wstring()) == pm::StoreSave::Ok && Ms(pm::cost_file::Load(dir.wstring())) == 10);
#ifdef _WIN32
      // another program holds the file: for a moment it is read all the same; for longer nothing is read, and nothing written over what stands there
      { std::FILE* held = _wfsopen((dir / pm::cost_file::kMeasured).c_str(), L"rb", _SH_DENYRW); std::thread off([&] { std::this_thread::sleep_for(std::chrono::milliseconds(30)); std::fclose(held); }); const double ms = Ms(pm::cost_file::Load(dir.wstring())); off.join(); CHECK_MSG(held && ms == 10, "the store, held for 30 ms: %g ms read of 10", ms); }
      { std::FILE* held = _wfsopen((dir / pm::cost_file::kMeasured).c_str(), L"rb", _SH_DENYRW); const bool none = pm::cost_file::Load(dir.wstring()).empty(); const auto save = pm::cost_file::Add(b, dir.wstring(), 50); if (held) std::fclose(held);
        const StoredCosts left = pm::cost_file::Load(dir.wstring()); CHECK_MSG(held && none && save == pm::StoreSave::Failed && Ms(left) == 10 && Ms(left, other) < 0, "the store, held all the time: empty %d, saved %d, then %g ms", none, int(save), Ms(left)); }
#endif
      fs::remove_all(dir, ec); }

    // the wait for a lock another has: by the clock, whatever a sleep really takes; none where it cannot be had at all (T: taken, H: had, N: never; the last one goes on)
    { struct Row { const char* tries; double waitMs, sleepsMs; bool had; int asked; };
      for (const Row& r : { Row{ "H", 2000, 10, true, 1 }, Row{ "TTH", 2000, 10, true, 3 }, Row{ "N", 2000, 10, false, 1 }, Row{ "TN", 2000, 10, false, 2 }, Row{ "T", 100, 10, false, 11 }, Row{ "T", 2000, 35, false, 59 }, Row{ "T", 0, 10, false, 1 } }) {
          double now = 5; int asked = 0; const char* at = r.tries;
          const bool had = pm::WaitForLock([&] { ++asked; const char t = *at; if (at[1]) ++at; return t == 'H' ? pm::LockTry::Had : t == 'T' ? pm::LockTry::Taken : pm::LockTry::Never; }, r.waitMs, [&] { return now; }, [&](int) { now += r.sleepsMs; });
          CHECK_MSG(had == r.had && asked == r.asked, "a lock, %s for %g ms, a sleep takes %g: had %d, asked %d times (want %d)", r.tries, r.waitMs, r.sleepsMs, had, asked, r.asked); } }
    // a film ends while another writer holds the store: nobody waits for it, either way a film has to store; a trial, which nobody waits for, does
    { const pm::test::OwnRoot world(L"film-end"); std::error_code ec; std::filesystem::remove_all(pm::cost_file::Folder(), ec); StoredCosts a; Put(a, kVfg, Film(1, 10));
      const auto ms = [](auto&& f) { const double from = pm::MonoMs(); f(); return pm::MonoMs() - from; };
      const pm::measure::CostHome film = pm::CostHomeOf(Side::Card); const pm::CoreFilm::Home core; std::string coreSaid; HANDLE in = CreateEventW(nullptr, TRUE, FALSE, nullptr), go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      std::thread other([&] { const pm::WriterLock l(pm::names::kCostWriteMutexWin); SetEvent(in); WaitForSingleObject(go, INFINITE); }); WaitForSingleObject(in, INFINITE);
      const double engine = ms([&] { film.change([&](StoredCosts& s) { s.merge(a); }); }), graph = ms([&] { pm::CoreFilm::Write(a, [&](const std::string& t) { coreSaid += t; }); }); pm::StoreSave trial{}; const double patient = ms([&] { trial = pm::cost_file::Add(a); });
      CHECK_MSG(engine < pm::WriterLock::kWaitMs / 2 && graph < pm::WriterLock::kWaitMs / 2 && coreSaid == "measured costs: not kept, the store's lock was not had" && trial == pm::StoreSave::Busy && patient >= pm::WriterLock::kWaitMs - 50, "another writer holds the store: a film's end waits %.0f and %.0f ms, a trial %.0f", engine, graph, patient);
      SetEvent(go); other.join(); CloseHandle(in); CloseHandle(go);
      film.change([&](StoredCosts& s) { s.merge(a); }); CHECK(Ms(pm::cost_file::Load()) == 10 && (core.add(a) == pm::StoreSave::Ok || core.add(a) == pm::StoreSave::Unchanged));
      for (const pm::StoreSave is : { pm::StoreSave::Failed, pm::StoreSave::Ok, pm::StoreSave::Unchanged }) { pm::CoreFilm::Home home; home.add = [is](const StoredCosts&) { return is; }; std::string t; pm::CoreFilm::Write(a, [&](const std::string& x) { t += x; }, home); CHECK(t == (is == pm::StoreSave::Failed ? "measured costs: the store could not be written" : "")); }
      std::filesystem::remove_all(pm::cost_file::Folder(), ec); }

    // what the app lists of it (speeds.h): the methods this PC runs, the newest figure of each, an engine's stages as one, another card's not
    { using namespace pm; StoredCosts s; const policy::Types& types = policy::Current().types; const std::string card = kVfg.card;
      CostKey vsr = kVfg, stage = kVfg, stage2, other = kVfg; vsr.method = "nvidia.vsr.high"; vsr.level = "4"; vsr.times = 0; other.card = "1002:7550"; other.method = "nvidia.dlssg";
      stage.card = "a processor"; stage.engine = "vulkan"; stage.method = kPortableProvider; stage.level = "k5.flow"; stage.times = 0; stage2 = stage; stage2.level = "k5.fgNext";
      CostKey high = kVfg; high.level = "high"; 
      Put(s, high, Film(1, 12)); Put(s, kVfg, Film(3, 9)); Put(s, vsr, Film(2, 5)); Put(s, other, Film(2, 7)); Put(s, stage, Film(4, 3)); Put(s, stage2, Film(4, 2)); CostKey small = kVfg; small.method = "pushfps.nis"; small.level = ""; small.times = 0; Put(s, small, Film(2, 0.4)); CostKey grain = small; grain.method = "push.grain"; Put(s, grain, Film(5, 6));
      Gpu g = test::Family(kRtx50, L"10DE:2B85"); g.available = (1u << kCapVfg) | (1u << kCapDlssg) | (1u << kCapRtxVsr) | (1u << kCapNis); Display d; d.width = 3840; d.height = 2160; d.refreshHz = 120;
      const auto all = [&](const Gpu* card) { std::string t; for (const auto& x : speeds::Of(s, types, { card, "610.1", "", d })) { t += x.id + (x.measured ? std::format(" {:g} {} {}", x.ms, x.at / kDay, x.key.level) : " estimate") + "; ";
          CHECK_MSG(x.ms > 0 && !x.label.empty() && x.label != x.id && x.key.outW == 3840 && (x.measured || (x.key.times > 1) == (x.id == "nvidia.dlssg")), "speeds: %s: %g ms, \"%s\"", x.id.c_str(), x.ms, x.label.c_str()); } return t; };
      CHECK_EQ(all(&g), std::string("nvidia.vsr 5 2 4; pushfps.nis 0.4 2 ; nvidia.vfg 9 3 medium; nvidia.dlssg estimate; push.grain 6 5 ; "));   // neither another card's, nor what this one cannot run
      CHECK_EQ(all(nullptr), std::string("nvidia.vfg 9 3 medium; nvidia.dlssg 7 2 medium; push.portable 5 4 k5; nvidia.vsr 5 2 4; pushfps.nis 0.4 2 ; "));   // the card not asked yet: only what has a figure
      // the status text's word for a plan's figure: an estimate as long as one part of it is one, also on the card the estimates were taken on
      Source film; film.w = 1920; film.h = 1080; film.fps = 23.976; Costs c; Choice p = Decide(Settings{}, film, d, c, g); const bool first = learned::OnEstimates(c, p);
      for (const learned::Slot& slot : learned::Slots(c)) if (slot.flag) *slot.flag = true;
      const bool none = !learned::OnEstimates(c, p); p.srMethod = Upscaler::Nis; p.srWay = SrWay::Once; const bool nis = !learned::OnEstimates(c, p); c.learnedNis = false; CHECK(p.sr && p.multiplier > 1 && first && none && nis && learned::OnEstimates(c, p)); }

    // the first estimates: the shipped file is read whole; a user's row wins without a build, a broken one changes nothing and is named
    { const pm::first::Table own = pm::first::Read(); CHECK_EQ(own.report, std::string()); CHECK(own.find("VfgMedium") && own.row("card", "NVIDIA GEFORCE RTX 5070 TI", "RTX 50")->v[0] == 2.0 && own.row("card", "RTX 5050", "RTX 50")->v[0] == 2.0);
      const pm::first::Table mine = pm::first::Read({}, "{ \"format\": 1, \"rows\": [ { \"id\": \"card\", \"card\": \"5070 TI\", \"factor\": 3.5, \"source\": \"me\" }, { \"id\": \"NisSr\", \"ms\": 0 } ] }");
      const pm::first::Row* r = mine.row("card", "NVIDIA GEFORCE RTX 5070 TI", "RTX 50"); CHECK(r && r->user && r->v[0] == 3.5 && mine.rows.size() == own.rows.size() && mine.find("NisSr")->v[0] > 0 && !mine.report.empty());
      for (const char* broken : { "{", "{ \"format\": 9, \"rows\": [] }" }) { const pm::first::Table t = pm::first::Read(broken); CHECK(t.rows.size() == own.rows.size() && !t.report.empty()); } }

    // RTX VSR takes as long as its input is large, whatever it makes of it; at the output's own size (cleaning) the output says it
    { using namespace pm; Costs c; c.srcPix = Pix(1920, 1080);
      const auto vsr = [&](unsigned w, unsigned h) { return VsrCost(c, 4, false, Pix(w, h), 1, Upscaler::Rtx, 0); };
      const double to4k = vsr(3840, 2160), to1440 = vsr(2560, 1440); CHECK(to4k > 0 && std::fabs(to4k / to1440 - 1) < 1e-9);
      c.srcPix = Pix(1280, 720); CHECK(std::fabs(vsr(3840, 2160) / to4k - 4.0 / 9) < 1e-9); c.srcPix = Pix(3840, 2160); CHECK(std::fabs(vsr(3840, 2160) - to4k) < 1e-9);
      Source film; film.w = 1920; film.h = 1080; film.fps = 23.976; Settings pin; pin.smoother = kOff; pin.sharper = 4;   // a plan knows the film's size: its upscaler's share, by doubling that alone
      const auto share = [&](unsigned w, unsigned h) { Display d; d.refreshHz = 60; d.width = w; d.height = h; const Gpu g = test::Family(kRtx50, L"RTX 5090"); Costs two; two.vsrP95 *= 2; return Decide(pin, film, d, two, g).predictedMs - Decide(pin, film, d, Costs{}, g).predictedMs; };
      const double at4k = share(3840, 2160), at1440 = share(2560, 1440); CHECK(at4k > 1 && std::fabs(at4k / at1440 - 1) < 1e-6); }

    // what a family makes of a cost is a row like any other: the user's own file reaches it; only the general figure of Neural Rendering is a measurement
    { const auto own = pm::first::Read(), mine = pm::first::Read({}, R"({ "format": 1, "rows": [ { "id": "Nr", "family": "RTX 40", "factor": 3, "source": "mine" }, { "id": "DlssgFlow", "family": "RTX 20", "factor": 1, "source": "mine" } ] })");
      const auto of = [](const pm::first::Table& t, const char* f) { return pm::Costs(t.of("", f)); };
      CHECK(of(own, "RTX 40").nrMs == 6 && of(mine, "RTX 40").nrMs == 12 && of(own, "RTX 50").nrMeasured && !of(own, "RTX 40").nrMeasured && of(own, "RTX 20").dlssgFlow == 1.5 * of(mine, "RTX 20").dlssgFlow && of(own, "GTX").vsrUp[0] == 4 * of(own, "RTX 50").vsrUp[0]); }

    // a card's own figures: a published time of it, at the output it was taken at; what of a card is slower than the card; the cards left out so far
    { using namespace pm; const auto of = [](const wchar_t* name, uint32_t f) { return Costs(FirstCostsOf(name, f)); };
      const Costs rx = of(L"AMD Radeon RX 9070 XT", kRdna4); const double fg = FgPrior(rx, FgMethod::Fsr, 0, 2, 1.0); CHECK(fg > 5.5 && fg < 7 && std::fabs(rx.fsrSr * rx.card - 1.32) < 1e-9);
      CHECK(std::fabs(of(L"AMD Radeon RX 7800 XT", kRdna3).fsrSr * 3.5 * Pix(2560, 1440) - 2.05) < 1e-9 && std::fabs(of(L"AMD Radeon RX 6800", kRdna2).fsrSr - 2 * Costs{}.fsrSr) < 1e-9);
      const Costs ampere = of(L"NVIDIA GeForce RTX 3060", kRtx30), ada = of(L"NVIDIA GeForce RTX 4070", kRtx40);
      CHECK(ampere.card == 5.5 && std::fabs(ampere.vfgMedium[0] - 2 * Costs{}.vfgMedium[0]) < 1e-9 && ampere.dlssSr == Costs{}.dlssSr && ampere.nvofEngine == 2 * Costs{}.nvofEngine && ada.vfgMedium == Costs{}.vfgMedium && ada.nvofEngine == Costs{}.nvofEngine);
      for (const auto& [name, f, card] : { std::tuple{ L"NVIDIA GeForce RTX 4090", uint32_t(kRtx40), 1.3 }, { L"AMD Radeon RX 6650 XT", uint32_t(kRdna2), 9.0 }, { L"Intel(R) Arc(TM) A380 Graphics", uint32_t(kIntel), 12.0 }, { L"Intel(R) Arc(TM) B580 Graphics", uint32_t(kIntel), 5.0 }, { L"Intel(R) Arc(TM) Graphics", uint32_t(kIntel), 16.0 } }) CHECK_EQ(of(name, f).card, card); }
}
