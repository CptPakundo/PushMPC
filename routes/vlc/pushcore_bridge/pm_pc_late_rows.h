// pm_pc_late_rows.h: the bridge test's rows about a film that falls behind (3e, 3f), a part of pm_pc_abi_test.cpp: its streams, planes and calls are that file's
#pragma once

constexpr int kDark = 60, kLight = 180;   // the flat pictures' luma
constexpr uint32_t kUpW = 2560, kUpH = 1440;
constexpr int64_t kFrame24 = 417083;   // 100 ns: a film's picture
constexpr ULONGLONG kLongestMs = 30000, kCostsMs = 9000, kCostsMostMs = 60000; constexpr int kCostPictures = 400;   // until a film's costs are figures: so long, and so many pictures
constexpr DWORD kEachMs = 5, kLateEachMs = 20;
constexpr double kShortMs = 3, kWholeMs = 60;   // waited for a picture: a moment; more than a picture's time
constexpr double kWindowsS = 9, kUntilS = 30, kFaster = 1.5;   // some windows of the late rule; it has given way by then; another playing speed
constexpr double kSpareS = 26, kBackS = 100;   // longer than the time to spare the count waits for (step/params.h), and than its first try
constexpr int kAlone = -7;   // what an older struct's caller must find unchanged

// a caller whose film falls behind takes Auto's count lower while the film plays (pm_pc_cfg.most), and back where the film breaks: the upscaler stays, and
// neither an older caller's shorter struct nor a count of the user's own moves
static void TestMost()
{
    std::printf("== 3e. at most this many\n"); Planes a = Flat(W, H, kDark), b = Flat(W, H, kLight);
    for (const int fixed : { 0, 4 }) {
        pm_pc_cfg c = Base(fixed);
        c.sr = 1; c.out_width = kUpW; c.out_height = kUpH; c.content_class = 1; c.anime_model = 0;
        int k0 = 0, pushed = 0, pk = 0; char err[256] = "";
        pm_pc* pc = open_(&c, &k0, err, sizeof(err)); CHECK(pc != nullptr, "open: %s", err); if (!pc) continue;
        Sink s; s.w = c.out_width; s.h = c.out_height;
        const auto play = [&](int least, auto&& until) {
            for (const ULONGLONG t0 = GetTickCount64(); (least-- > 0 || !until()) && GetTickCount64() - t0 < kLongestMs; Sleep(kEachMs)) {
                int most = 0; const int64_t pts = pushed * kFrame24;
                CHECK(pair_(pc, pts, pushed == 0, 1.0, &pk, &most, err, sizeof(err)) >= 0 && push_(pc, pushed & 1 ? &b.p : &a.p, pts, pushed == 0, err, sizeof(err)) == 0, "picture %d: %s", pushed, err);
                ++pushed; for (int g = 0; g < 4; ++g) poll_(pc, kEachMs, SinkDest, SinkDone, &s, err, sizeof(err));
                s.bufs.clear(); s.pts.clear();
            }
        };
        const auto still = [] { return true; }; play(4, still);
        std::string got = std::to_string(Info(pc).count_auto);
        pm_pc_cfg low = c; low.most = 2; low.struct_size = offsetof(pm_pc_cfg, most);
        got += " " + std::to_string(update_(pc, &low, err, sizeof(err))); play(4, still); got += pk == k0 ? " same" : " moved";
        low.struct_size = sizeof(low);
        for (const int most : { 2, 1 }) {
            low.most = most; got += " " + std::to_string(update_(pc, &low, err, sizeof(err)));
            if (!fixed) play(1, [&] { return pk == most; }); else play(4, still);
            got += " x" + std::to_string(pk) + (Info(pc).anime_model == 0 && Info(pc).most == most ? "" : "?");
        }
        flush_(pc); pushed = 0; low.most = 0;
        got += " " + std::to_string(update_(pc, &low, err, sizeof(err))); play(4, still); got += pk == k0 ? " back" : " x" + std::to_string(pk);
        std::printf("  Smoother %d: x%d: %s\n", fixed, k0, got.c_str()); CHECK(k0 >= 4 && got == (fixed ? "0 1 same 1 x4 1 x4 1 back" : "1 1 same 0 x2 0 x1 0 back"), "Smoother %d, x%d: %s", fixed, k0, got.c_str());
        // the plan a late film is asked for (pm_pc_plan): no more than the limit, nothing for a count of the user's own, and nothing changes by asking
        double load[2] = { -1, -1 }; const int most = plan_(pc, k0, &load[0]), two = plan_(pc, 2, &load[1]);
        CHECK(fixed ? !most && !two : most == k0 && two == 2 && load[1] > 0 && load[1] < load[0] && load[0] <= 1, "Smoother %d: at most %d: %d (%.2f), at most 2: %d (%.2f)", fixed, k0, most, load[0], two, load[1]);
        play(2, still); CHECK(pk == k0 && plan_(nullptr, 2, &load[0]) == 0, "asked for a plan, x%d", pk);
        if (!fixed) for (const bool older : { true, false }) {   // the user's own change in a film that gave pictures up: a caller that reads it has them back at once; one built before it keeps its limit and its count
            const auto set = [](const wchar_t* word) { CHECK(pm::test::SeedSetting(pm::settings::kRow_cleanUp, word), "store %ls", word); };
            const auto info = [&] { pm_pc_info i = {}; i.struct_size = older ? offsetof(pm_pc_info, user_changes) : sizeof(i); i.user_changes = kAlone; CHECK(output_(pc, &i) == 0, "pm_pc_output"); return i; };
            if (older) { close_(pc); pushed = 0; pc = open_(&c, &k0, err, sizeof(err)); CHECK(pc != nullptr, "open: %s", err); if (!pc) break; play(4, still); }
            low.most = 2; update_(pc, &low, err, sizeof(err)); play(1, [&] { return pk == 2; });
            const int was = info().updates, told = info().user_changes; set(older ? L"Custom" : L"Off"); play(1, [&] { return older ? info().updates > was : info().user_changes == told + 1 && pk == k0; });
            const pm_pc_info now = info(); std::printf("  the user's change, a caller %s: x%d, at most %d, %d changes told\n", older ? "built before it" : "that reads it", pk, now.most, now.user_changes);
            CHECK(older ? pk == 2 && now.most == 2 && now.user_changes == kAlone : pk == k0 && now.most == 0 && now.user_changes == told + 1, "the user's change, older %d: x%d, at most %d, %d told (%d before)", int(older), pk, now.most, now.user_changes, told);
        }
        if (pc) close_(pc);
    }
}

// a caller that leaves the late film to the bridge (VLC, pm_pc_came): it tells which of the pictures it expected came. Where they do not, and had their time, Auto's count goes down by
// itself and pm_pc_pair tells it; a seek, another speed and the user's change bring it back; the user's own count stays. One that never tells keeps its count, as an older plug-in
static void TestCame()
{
    std::printf("== 3f. which pictures came\n"); Planes a = Flat(kDatesW, kDatesH, kDark), b = Flat(kDatesW, kDatesH, kLight);
    enum class Tells { Never, Came, Short, Late };
    bool faster = false;   // the last row: the film breaks by another speed, not by a seek
    for (const auto& [id, fixed, tells] : { std::tuple{ "an older plug-in", 0, Tells::Never }, std::tuple{ "every picture comes", 0, Tells::Came }, std::tuple{ "asked for too late", 0, Tells::Short },
                                            std::tuple{ "the user's own count", 4, Tells::Late }, std::tuple{ "none comes in its time", 0, Tells::Late }, std::tuple{ "none comes, then another speed", 0, Tells::Late }, std::tuple{ "none comes for a while, and nothing breaks", 0, Tells::Late } }) {
        pm_pc_cfg c = Base(fixed); c.width = kDatesW; c.height = kDatesH; int k0 = 0, pushed = 0, pk = 0, said = 0; double speed = 1; char err[256] = "";
        pm_pc* pc = open_(&c, &k0, err, sizeof(err)); CHECK(pc != nullptr, "open: %s", err); if (!pc) continue;
        Sink s; s.w = kDatesW; s.h = kDatesH;
        const auto play = [&](Tells how, double seconds, auto&& until) {
            for (const ULONGLONG t0 = GetTickCount64(); !until() && double(GetTickCount64() - t0) < seconds * 1000; Sleep(kLateEachMs)) {
                int most = 0; const int64_t pts = pushed * kFrame24;
                CHECK(pair_(pc, pts, pushed == 0, speed, &pk, &most, err, sizeof(err)) >= 0 && push_(pc, pushed & 1 ? &b.p : &a.p, pts, pushed == 0, err, sizeof(err)) == 0, "picture %d: %s", pushed, err);
                for (int g = 0; g < 2; ++g) poll_(pc, 2, SinkDest, SinkDone, &s, err, sizeof(err));
                s.bufs.clear(); s.pts.clear();
                if (how != Tells::Never && came_ && pushed) for (int j = 1; j < pk; ++j) said |= came_(pc, pts - kFrame24 + kFrame24 * j / pk, how == Tells::Came, how == Tells::Short ? kShortMs : kWholeMs);
                ++pushed;
            }
        };
        const auto never = [] { return false; }; const auto back = [&] { return pk == k0; };
        play(Tells::Came, 1, never); CHECK(pk == k0 && k0 >= 4, "%s: x%d at the open, x%d", id, k0, pk);
        if (tells != Tells::Late || fixed) { play(tells, kWindowsS, never); CHECK(pk == k0 && !said, "%s: x%d became x%d", id, k0, pk); close_(pc); continue; }
        const bool itself = std::string_view(id).ends_with("nothing breaks"); if (itself) play(Tells::Came, kSpareS, never);   // on time with them before: they are tried again by themselves
        play(tells, kUntilS, [&] { return pk < k0; }); const int late = pk; CHECK(late < k0 && said == 1, "%s: still x%d", id, late);
        play(Tells::Came, kWindowsS, never); const int still = pk;
        if (itself) {
            const ULONGLONG t0 = GetTickCount64(); play(Tells::Came, kBackS, back); std::printf("  x%d, late x%d, in time again x%d, by itself x%d after %.0f s\n", k0, late, still, pk, double(GetTickCount64() - t0) / 1000 + kWindowsS);
            CHECK(still == late && pk == k0, "%s: x%d, late x%d, then x%d, by itself x%d", id, k0, late, still, pk); close_(pc); continue;
        }
        if (faster) speed = kFaster; else flush_(pc), pushed = 0;
        play(Tells::Came, 10, back);
        std::printf("  x%d, late x%d, in time again x%d, %s x%d\n", k0, late, still, faster ? "at another speed" : "after a seek", pk);
        CHECK(still == late && pk == k0, "%s: x%d, late x%d, then x%d, after the break x%d", id, k0, late, still, pk);
        faster = true; close_(pc);
    }
    CHECK(came_ && came_(nullptr, 0, 1, 1) < 0, "no instance: nothing is counted");
    // a seek takes the count the film's pictures now say fits (here far dearer than the first estimates), and nothing before it does
    pm_pc_cfg c = Base(0); c.width = kDatesW; c.height = kDatesH; int k0 = 0, pk = 0, most = 0; char err[256] = ""; pm_pc* pc = open_(&c, &k0, err, sizeof(err)); CHECK(pc != nullptr, "open: %s", err); if (!pc) return;
    SetEnvironmentVariableW(L"PUSHCORE_STUB_COST", L"60,0,1"); Sink s; s.w = kDatesW; s.h = kDatesH; int64_t n = 0; bool moved = false;
    const auto one = [&](bool first) { CHECK(pair_(pc, n * kFrame24, first, 1.0, &pk, &most, err, sizeof(err)) >= 0 && push_(pc, n & 1 ? &b.p : &a.p, n * kFrame24, first, err, sizeof(err)) == 0, "picture: %s", err); poll_(pc, 1, SinkDest, SinkDone, &s, err, sizeof(err)); s.bufs.clear(); s.pts.clear(); ++n; Sleep(kEachMs); };
    for (const ULONGLONG t0 = GetTickCount64(); GetTickCount64() - t0 < kCostsMs || (n < kCostPictures && GetTickCount64() - t0 < kCostsMostMs);) { one(n == 0); moved |= n > 1 && pk != k0; }
    flush_(pc); one(true); for (int i = 0; i < 100 && pk == k0; ++i) one(false);
    std::printf("  dear pictures: x%d, while it plays moved %d, after a seek x%d\n", k0, int(moved), pk); CHECK(!moved && pk < k0, "dear pictures: x%d, moved while it plays %d, after a seek x%d", k0, int(moved), pk);
    SetEnvironmentVariableW(L"PUSHCORE_STUB_COST", nullptr); close_(pc); FilmCost::Forget();
}
