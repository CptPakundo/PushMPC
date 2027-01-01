// pm_pc_away_rows.h: a part of pm_pc_abi_test.cpp: the core does not come back from a call while a film plays (the stub's PUSHCORE_STUB_STANDS). What the caller sees of its own pictures is
// in the players' tests; here is what the bridge answers meanwhile: whose settings are read, what an update and the reopen at the drawn verdict say, and that no graph opens on the film's own thread
#pragma once
#include "../../../logic/auto/step/failed.h"   // kAgainUs
#include "../../../logic/auto/step/patience.h"   // kGoneMs
#include "../../../logic/status/live.h"   // EngineAway

struct AwayFilm {
    static constexpr int64_t kStep = 417083; static constexpr int kPollMs = 5, kPolls = 100, kDark = 60, kLight = 180; static constexpr double kLongS = 30; const char* const stands = "PUSHCORE_STUB_STANDS";
    pm_pc_cfg c; pm_pc* pc = nullptr; Planes a, b; Sink s; int k = 0, n = 0; char err[512] = "";
    explicit AwayFilm(const pm_pc_cfg& cfg) : c(cfg), a(Flat(cfg.width, cfg.height, kDark)), b(Flat(cfg.width, cfg.height, kLight))
    {
        for (const double t0 = pm::MonoS(); !pc && pm::MonoS() - t0 < kLongS; Sleep(kPollMs)) pc = open_(&c, &k, err, sizeof(err));   // refused until the call of the row before is back
        CHECK(pc != nullptr, "away: open: %s", err); s.w = c.out_width; s.h = c.out_height;
    }
    ~AwayFilm() { SetEnvironmentVariableA(stands, nullptr); if (pc) close_(pc); }
    // one picture of the film; how many made ones came with it
    int picture()
    {
        int pk = k, most = k, made = 0; const int64_t pts = n * kStep; const bool first = n == 0;
        const int paired = pair_(pc, pts, first, 1.0, &pk, &most, err, sizeof(err)); CHECK(paired >= 0, "away: a pair is refused: %s", err);
        const bool took = push_(pc, n++ & 1 ? &b.p : &a.p, pts, first, err, sizeof(err)) == 0; s.pts.clear(); s.bufs.clear();
        for (int g = 0; took && g < kPolls && (s.pts.empty() || s.pts.back() < pts); ++g) if (poll_(pc, kPollMs, SinkDest, SinkDone, &s, err, sizeof(err)) < 0) break;
        for (const int64_t at : s.pts) made += at % kStep != 0;
        Sleep(kPollMs); return made;
    }
    int play(int pictures) { int made = 0; for (int i = 0; i < pictures; ++i) made += picture(); return made; }
    template <class Until> double until(double seconds, Until&& done) { const double t0 = pm::MonoS(); while (!done() && pm::MonoS() - t0 < seconds) picture(); return pm::MonoS() - t0; }
    void seek() { flush_(pc); n = 0; }
};
static int Graphs() { const std::string kWord = "open ", log = StubLog(); int n = 0; for (size_t at = 0; (at = log.find(kWord, at)) != std::string::npos; at += kWord.size()) n += (!at || log[at - 1] == '\n') && std::isdigit(static_cast<unsigned char>(log[at + kWord.size()])); return n; }

static void TestAway()
{
    std::printf("== 3g. the core does not come back from a call\n");
    constexpr int kBefore = 6, kPairs = 12, kMore = 60, kGraphs = 2; constexpr double kReadS = 15, kBackS = 20, kQuickS = 1, kLookS = 2;   // read: 10 s behind the call's own bound (step::kGoneMs), and the time until the watch looks
    const char* const refused = "a change: the new graph is not opened: pushcore does not answer";
    const auto store = [](const wchar_t* word) { CHECK(pm::test::SeedSetting(pm::settings::kRow_cleanUp, word), "store %ls", word); };
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", L"Visuals"); store(L"Off");
    pm_pc_cfg c = Base(2); c.sr = 1; c.out_width = 2 * c.width; c.out_height = 2 * c.height; c.real_out = 1; pm_pc_cfg drawn = c; drawn.content_class = 1; drawn.anime_model = 0;
    {   // the call never comes back, as far as the film can tell: for a while what is asked for is kept for the graph that may come; then it is answered as it is. When the call does come back, long after, all of it runs
        AwayFilm f(c); if (!f.pc) return;
        const int before = f.play(kBefore), graphs = Graphs(), told = Told(refused); SetEnvironmentVariableA(f.stands, "submit"); const double t0 = pm::MonoS(); f.picture(); const double held = pm::MonoS() - t0;
        const int soon = update_(f.pc, &drawn, f.err, sizeof(f.err)); const uint32_t runs = Info(f.pc).sr_method; store(L"Custom");
        const double read = f.until(f.kLongS, [&] { return Info(f.pc).user_changes > 0; }); f.play(kMore); const int once = Told(refused) - told, late = update_(f.pc, &drawn, f.err, sizeof(f.err)); const std::string why = f.err;
        const bool none = Graphs() == graphs && Info(f.pc).sr_method == PUSHCORE_SR_METHOD_NONE; int made = 0; SetEnvironmentVariableA(f.stands, nullptr);
        const double back = f.until(f.kLongS, [&] { return LastSettings().find(" nr 1") != std::string::npos && Info(f.pc).sr_method == PUSHCORE_SR_METHOD_PMML && Info(f.pc).updates > 0; }); made = f.play(kPairs);
        std::printf("  it stood for %.1f s; an update then %d, a setting is read %.1f s later and refused %d times, an update %d (%s); back: both run after %.1f s, %d pictures made for 12 pairs, %d graphs\n",
                    held, soon, read, once, late, why.c_str(), back, made, Graphs() - graphs);
        CHECK(before > 0 && held > kQuickS && !soon && runs == PUSHCORE_SR_METHOD_NONE && read < kReadS && once == 1 && late < 0 && why.find("does not answer") != std::string::npos && none,
              "away for good: held %.1f s, an update %d, method %u; read after %.1f s, refused %d times, an update %d (%s), nothing opened and none told %d", held, soon, runs, read, once, late, why.c_str(), int(none));
        CHECK(back < kBackS && made == kPairs * (f.k - 1) && Graphs() - graphs == kGraphs, "back after all: %.1f s, %d pictures made for 12 pairs at x%d, %d graphs; %s", back, made, f.k, Graphs() - graphs, LastSettings().c_str());
    }
    store(L"Off"); pm_pc_cfg open = c; open.anime_model = PM_PC_ANIME_NONE; pm_pc_cfg verdict = open; verdict.content_class = 1; verdict.anime_model = PM_PC_ANIME_AUTO;
    enum { Once, Twice, Long }; static constexpr const char* const kAway[] = { "once", "twice", "for long" };
    for (const int away : { int(Once), int(Twice), int(Long) }) {   // the drawn verdict comes right behind a seek: no graph opens on the film's own thread, and none is given away. Once: the reopen is made when the call is back. Else it is refused, also where the call does come back
        AwayFilm f(open); if (!f.pc) return; f.play(kBefore); const char* const id = kAway[away]; const bool twice = away == Twice;
        const auto stand = [&] { SetEnvironmentVariableA(f.stands, "submit"); f.picture(); };
        stand(); if (twice) { SetEnvironmentVariableA(f.stands, nullptr); f.until(f.kLongS, [&] { return f.picture() > 0; }); stand(); SetEnvironmentVariableA(f.stands, nullptr); f.play(kMore); }
        if (away == Long) f.until(pm::step::kGoneMs / 1000 + kQuickS, [] { return false; });
        f.seek(); const int graphs = Graphs(); int k = 0; pm_pc_cfg wide = verdict; wide.out_width = verdict.width; wide.out_height = verdict.height;
        const int other = reopen_(f.pc, &wide, &k, f.err, sizeof(f.err)); const double t0 = pm::MonoS(); const int r = reopen_(f.pc, &verdict, &k, f.err, sizeof(f.err)); const double took = pm::MonoS() - t0; const std::string why = f.err;
        const bool still = Graphs() == graphs; f.play(kPairs); SetEnvironmentVariableA(f.stands, nullptr);
        const double back = f.until(away ? kLookS : f.kLongS, [&] { return Info(f.pc).sr_method == PUSHCORE_SR_METHOD_PMML; }); const int made = f.play(kPairs), more = Graphs() - graphs;
        std::printf("  the drawn verdict behind a seek, away %s: at another size %d, at this one %d in %.2f s (%s); then %s, %d made for 12 pairs, %d graphs\n", id, other, r, took, why.c_str(), back < kLookS ? "the anime upscaler" : "none", made, more);
        CHECK(other == -1 && still && took < kQuickS && (twice ? r == -1 && !made && !more : away ? r == -1 && Info(f.pc).sr_method != PUSHCORE_SR_METHOD_PMML && made == kPairs * (f.k - 1) && more == 1 : !r && back < kBackS && made > 0 && more == kGraphs), "the drawn verdict, away %s: %d and %d (%s), opened there %d; back %.1f s, %d made, %d graphs", id, other, r, why.c_str(), int(!still), back, made, more);
    }
    {   // the graph that is to open again does not (the card is full): the film's own pictures for a while, then one more try. Once that opens the film has its pictures; where it does not either, nothing more is opened
        const auto tries = [] { const std::string kFails = "open fails", log = StubLog(); int n = 0; for (size_t at = 0; (at = log.find(kFails, at)) != std::string::npos; at += kFails.size()) ++n; return n; }; const auto full = [](bool is) { SetEnvironmentVariableA("PUSHCORE_STUB_FAIL", is ? "2" : nullptr); };
        constexpr double kPauseS = pm::step::FailedEngines<int>::kAgainUs / 1e6, kFilmS = AwayFilm::kStep / 1e7; constexpr int kRest = int(kPauseS / kFilmS);   // pictures
        for (const bool stays : { false, true }) {
            AwayFilm f(open); if (!f.pc) return; f.play(kBefore); SetEnvironmentVariableA(f.stands, "submit"); f.picture(); full(true); const int was = tries(); SetEnvironmentVariableA(f.stands, nullptr);
            f.until(f.kLongS, [&] { return tries() > was; }); const int from = f.n; f.play(kRest / 2); const int inside = tries() - was; if (!stays) full(false);
            const double back = f.until(stays ? kLookS + kPauseS : f.kLongS, [&] { return stays ? f.n > from + 3 * kRest : f.picture() > 0; }); const int rested = f.n - from, made = f.play(kPairs), all = tries() - was; full(false); const int later = f.play(kRest / 4);
            std::printf("  it does not open again, %s: %d try inside the pause, %d in all, %s %d pictures (%.1f s), %d made for 12 pairs\n", stays ? "ever" : "once", inside, all, stays ? "looked at for" : "back behind", rested, back, made);
            CHECK(inside == 1 && (stays ? all == 2 && !made && !later : all == 1 && made == kPairs * (f.k - 1) && rested >= kRest - 2), "it does not open again, %s: %d tries inside the pause, %d in all, %d pictures later, %d made, later %d", stays ? "ever" : "once", inside, all, rested, made, later);
        }
    }
    {   // the film after one that was left hanging: it is refused, and the bridge says why for the record of whatever plays it; nothing any more once the call is back
        char lack[96] = "unset", sound[96] = "unset", none[96] = "unset", err[512] = ""; int k = 0; pm_pc* next = nullptr; int before = -1, away = -1;
        { AwayFilm f(open); if (!f.pc) return; f.play(kBefore); before = lack_(sound, sizeof(sound)); SetEnvironmentVariableA(f.stands, "submit"); f.picture(); close_(std::exchange(f.pc, nullptr)); next = open_(&open, &k, err, sizeof(err)); away = lack_(lack, sizeof(lack)); }
        for (const double t0 = pm::MonoS(); lack_(none, sizeof(none)) && pm::MonoS() - t0 < AwayFilm::kLongS;) Sleep(AwayFilm::kPollMs);
        std::printf("  the next film: %s (%s); it lacks '%s', once the call is back '%s'\n", next ? "opened" : "refused", err, lack, none);
        CHECK(!before && !*sound && !next && away == 1 && std::string(lack) == pm::live::LackText(pm::live::EngineAway()) && !*none, "the next film: before %d '%s', %s, lack %d '%s', after '%s'", before, sound, next ? "opened" : "refused", away, lack, none);
        if (next) close_(next);
    }
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", nullptr);
}
