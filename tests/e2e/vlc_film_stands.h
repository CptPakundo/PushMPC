// vlc_film_stands.h: a part of vlc_film_test.cpp, inside its own namespace
#pragma once

// how often PushMPC's own log of this process has a line with these words
int LogLines(const char* words)
{
    int n = 0; const std::string mine = "-" + std::to_string(GetCurrentProcessId()) + ".log"; std::error_code ec;
    for (const auto& f : std::filesystem::directory_iterator(std::filesystem::path(pm::DataRoot()) / "logs", ec)) if (f.path().string().ends_with(mine)) { std::ifstream in(f.path(), std::ios::binary); for (std::string l; std::getline(in, l);) n += l.find(words) != l.npos; }
    return n;
}

// a core that was only slow, as on a full PC: its call comes back after the film had to go on. The film has its added pictures again without a seek, each in its place and time, and no picture of
// the film waits for the graph that opens meanwhile. Where it happens once more in the same film the core stays out, and whatever comes then, a seek too, is over at once
void SlowOnce(bool device)
{
    if (!Core("PM_TEST_CORE")) return;
    SetEnvironmentVariableA("PUSHMPC_TEST_PC_SCREEN", "SDR"); _putenv_s("PUSHMPC_VLC_DRAWN", ""); CHECK(Set(false) && pm::test::SeedSetting(pm::settings::kRow_animation, L"Off"), "the settings are stored");
    constexpr int kBefore = 12, kStretch = 24; constexpr double kQuickS = 1, kBackS = 30; const char* const where = device ? "on the graphics device" : "in memory", *const stands = "PUSHCORE_STUB_STANDS";
    Film f(2, true, 2, 0, false, 0, 1, 0, 0, false, 0, { device ? VLC_STAND_WARP : VLC_STAND_MEMORY }); CHECK(f.open && Said("pushcore: stub"), "slow once, %s: the filter opens on the core: %s", where, vlc_stand_log()); if (!f.open) return;
    int n = 0; int64_t from = 0; double longest = 0; const auto one = [&] { const ULONGLONG t = GetTickCount64(); f.put(Draw(n % grain_film::kDrawn), 0, from + n * kStep); ++n; const double s = double(GetTickCount64() - t) / 1000; longest = std::max(longest, s); Sleep(10); return s; };
    const auto stand = [&] { SetEnvironmentVariableA(stands, "submit"); const double held = one(); SetEnvironmentVariableA(stands, nullptr); longest = 0; return held; };
    const auto own = [](const Shown& s) { for (int d = 0; d < grain_film::kDrawn; ++d) if (Off(s.luma, Draw(d), Draw(d), 0) < 0.25) return true; return false; };   // one of the film's, which stands in for a made one that does not come
    const auto added = [&](size_t at) { return std::count_if(f.out.begin() + ptrdiff_t(at), f.out.end(), [&](const Shown& s) { return s.at % kStep != 0 && !own(s); }); };
    for (int i = 0; i < kBefore; ++i) one();
    const double held = stand(); const std::string off = LiveSeen(); const size_t since = f.out.size(); const ULONGLONG t0 = GetTickCount64();
    while (added(since) < 3 && double(GetTickCount64() - t0) < kBackS * 1000) one();
    const double back = double(GetTickCount64() - t0) / 1000; const int first = n; for (int i = 0; i < kStretch; ++i) one();
    int order = 0, other = 0, pairs = 0; bool there = false;   // from the first added picture on every pair has its one, half way
    for (size_t i = since; i < f.out.size(); ++i) {
        const Shown& s = f.out[i]; order += i && f.out[i - 1].at >= s.at; const int64_t p = s.at / kStep; const auto& a = Draw(double(p % grain_film::kDrawn)); if (s.at % kStep == 0) { other += Off(s.luma, a, a, 0) >= 2; continue; }
        const auto& b = Draw(double((p + 1) % grain_film::kDrawn)); other += std::llabs(s.at % kStep - kStep / 2) > 1000 || Off(s.luma, a, b, 0.5) >= 2; there = true;
    }
    for (int i = first; i + 2 < n; ++i) pairs += std::any_of(f.out.begin() + ptrdiff_t(since), f.out.end(), [&](const Shown& s) { return s.at / kStep == i && s.at % kStep != 0 && !own(s); });
    const std::string on = LiveSeen(); const double wait = longest;
    std::printf("  slow once, %s: held for %.1f s; added pictures again after %.1f s, in %d of %d pairs, %d out of order, %d not their own; at most %.2f s a picture meanwhile\n", where, held, back, pairs, kStretch - 2, order, other, wait);
    CHECK(there && pairs == kStretch - 2 && !order && !other && wait < kQuickS && off.find("does not answer") != std::string::npos && on.find("does not answer") == std::string::npos, "slow once, %s: back %d in %d pairs, %d out of order, %d not their own, %.2f s a picture; the status text said %s, then %s; %s",
        where, int(there), pairs, order, other, wait, off.c_str(), on.c_str(), vlc_stand_log());
    const double again = stand(); const size_t last = f.out.size(); for (int i = 0; i < kStretch; ++i) one(); const ULONGLONG t = GetTickCount64(); vlc_stand_flush(); const double seek = double(GetTickCount64() - t) / 1000;
    n = 0; from = kSought; for (int i = 0; i < kStretch; ++i) one();
    // it stays out: a setting the user changes now is read all the same, and PushMPC's log says once why nothing comes of it
    CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRemoval, L"On"), "the setting is stored"); const auto told = [] { return LogLines("a change: the new graph is not opened: pushcore does not answer"); };
    const int before = told(); for (const ULONGLONG t1 = GetTickCount64(); told() == before && GetTickCount64() - t1 < 10000;) one(); for (int i = 0; i < kStretch; ++i) one();
    CHECK(told() == before + 1, "twice slow, %s: a setting changed afterwards is refused %d times in the log, once is right", where, told() - before);
    std::printf("  twice slow, %s: held for %.1f s, then at most %.2f s a picture, a seek %.2f s, %d added\n", where, again, longest, seek, int(added(last)));
    CHECK(longest < kQuickS && seek < kQuickS && !added(last) && LiveSeen().find("does not answer") != std::string::npos, "twice slow, %s: %.2f s a picture, a seek %.2f s, %d added: %s", where, longest, seek, int(added(last)), vlc_stand_log());
    f.close(); CHECK(vlc_stand_alive() == 0, "slow once, %s: %d pictures were not given back", where, vlc_stand_alive());
}
// a process of its own: the film is closed and the program returns while a call still stands
constexpr int kEnds = 5;
int Ends()
{
    if (!Core("PM_TEST_CORE")) return kEnds;
    SetEnvironmentVariableA("PUSHMPC_TEST_PC_SCREEN", "SDR"); Set(false);
    { Film f(2, true, 2, 0, false, 0, 1, 0, 0, false, 0, { VLC_STAND_WARP }); if (!f.open) return 1; for (int i = 0; i < 12; ++i) f.put(Draw(i), 0, i * kStep), Sleep(10); SetEnvironmentVariableA("PUSHCORE_STUB_STANDS", "submit"); f.put(Draw(12), 0, 12 * kStep); }
    return fails ? 1 : kEnds;
}
// a call into the core does not come back, at each stage it can stand in: the player waits for it once, as long as the film can (logic/auto/step/patience.h). Then the film goes on: every
// picture of its own is shown, once and in order, and what is shown between two of them is one of the film's; the next film opens without the core as long as the call stands
void Stands(bool device)
{
    if (!Core("PM_TEST_CORE")) return;
    SetEnvironmentVariableA("PUSHMPC_TEST_PC_SCREEN", "SDR"); _putenv_s("PUSHMPC_VLC_DRAWN", ""); CHECK(Set(false) && pm::test::SeedSetting(pm::settings::kRow_animation, L"Off"), "the settings are stored");
    constexpr int kBefore = 12, kAfter = 30; constexpr double kMostS = pm::step::CallTime::kMostMs / 1000 + 2, kQuickS = 1; const char* const where = device ? "on the graphics device" : "in memory", *const stands = "PUSHCORE_STUB_STANDS";
    for (const char* stage : { "submit", "poll", "presented", "flush" }) {
        const std::string id = std::string("a ") + stage + " that stands, " + where;
        std::vector<Put> film; double longest = 0, last = 0;
        {
            Film f(2, true, 2, 0, false, 0, 1, 0, 0, false, 0, { device ? VLC_STAND_WARP : VLC_STAND_MEMORY }); CHECK(f.open && Said("pushcore: stub"), "%s: the filter opens on the core: %s", id.c_str(), vlc_stand_log()); if (!f.open) return;
            const auto put = [&](int64_t at, int run) { film.push_back({ at, double(int(film.size()) % grain_film::kDrawn), false, run }); const ULONGLONG from = GetTickCount64(); f.put(Draw(film.back().picture), 0, at); last = double(GetTickCount64() - from) / 1000; longest = std::max(longest, last); Sleep(10); };
            for (int i = 0; i < kBefore; ++i) put(i * kStep, 0);
            SetEnvironmentVariableA(stands, stage); int64_t from = kBefore * kStep; int run = 0;
            if (*stage == 'f') { const ULONGLONG t = GetTickCount64(); vlc_stand_flush(); longest = double(GetTickCount64() - t) / 1000; from = kSought; run = 1; }
            for (int i = 0; i < kAfter; ++i) put(from + i * kStep, run);
            const std::string seen = LiveSeen();   // the status text, as the app reads it
            const ULONGLONG t = GetTickCount64(); f.close(); const double end = double(GetTickCount64() - t) / 1000;
            int lost = 0, twice = 0, other = 0; for (size_t i = 0; i < film.size(); ++i) { const auto n = std::count_if(f.out.begin(), f.out.end(), [&](const Shown& s) { return s.at == film[i].at; }); lost += !n && i + 2 < film.size() && !(run && film[i].run == 0 && i + 2 >= size_t(kBefore)); twice += n > 1; }
            for (const Shown& s : f.out) { const auto next = std::find_if(film.begin(), film.end(), [&](const Put& q) { return q.at >= s.at; }); if (next == film.end()) continue; const auto& b = Draw(next->picture); if (next->at == s.at) { other += Off(s.luma, b, b, 0) >= 2; continue; } if (next == film.begin()) continue; const auto& a = Draw(next[-1].picture); other += Off(s.luma, a, b, 0.5) >= 2 && Off(s.luma, a, a, 0) >= 2; }
            const bool said = Said("has not come back for") && seen.find("does not answer") != std::string::npos;
            std::printf("  %s: held for %.1f s, then %.2f s a picture, the end %.1f s; %zu shown of the film's %zu and what is between; %d lost, %d twice, %d none of the film's\n", id.c_str(), longest, last, end, f.out.size(), film.size(), lost, twice, other);
            CHECK(longest < kMostS && last < kQuickS && end < kMostS && !lost && !twice && !other && said, "%s: held for %.1f s, then %.2f s, the end %.1f s, %d lost, %d twice, %d none of the film's, said %d (%s); %s", id.c_str(), longest, last, end, lost, twice, other, int(said), seen.c_str(), vlc_stand_log());
            CHECK(vlc_stand_alive() == 0, "%s: %d pictures were not given back", id.c_str(), vlc_stand_alive());
        }
        { Film f(2, true, 2, 0, false, 0, 1, 0, 0, false, 0, { device ? VLC_STAND_WARP : VLC_STAND_MEMORY }); CHECK(!f.open || !Said("pushcore: stub"), "%s: the next film takes the core that stands: %s", id.c_str(), vlc_stand_log());
          // and its one record says so, beside the engine that plays it instead
          const std::string mine = std::to_string(pm::live::Self()) + "-"; std::vector<pm::live::Record> all; for (const auto& x : pm::live::List()) if (x.file.rfind(mine, 0) == 0) if (const auto r = pm::live::Read(x.text)) all.push_back(*r);
          const bool one = all.size() == 1, told = one && all[0].lacks == std::vector<pm::live::Lack>{ pm::live::EngineAway() } && all[0].runs.empty() == !all[0].off.empty(); f.close();
          CHECK(told, "%s: the next film: %d records, %s", id.c_str(), int(all.size()), all.empty() ? "none" : pm::live::Text(all[0]).c_str()); }
        SetEnvironmentVariableA(stands, nullptr); bool back = false;
        for (const ULONGLONG t = GetTickCount64(); !back && GetTickCount64() - t < 10000; Sleep(50)) { Film f(2, true, 2, 0, false, 0, 1, 0, 0, false, 0, { device ? VLC_STAND_WARP : VLC_STAND_MEMORY }); back = f.open && Said("pushcore: stub"); f.close(); }
        CHECK(back, "%s: the call is back, and the core is not taken again: %s", id.c_str(), vlc_stand_log());
    }
}
// the same for the module's own engines, the Vulkan one and the processor's: a call into one does not come back (pm::testStands: it stands on the engine's thread, as in a driver). Behind it every picture of
// the film's is shown, once and in order, a seek and the close are over at once, and the log and the app say why. The next film is opened at once, without that engine: with the processor's in its place where
// the engine is Auto's choice, passed through where that one alone is asked for; and where it was the engine's end that was left, with that engine as soon as the end is over. Once the call is back it has it again, and what the call had of VLC's pictures is given back
struct Holds {
    static inline std::mutex lock; static inline std::condition_variable on; static inline std::string at; static inline int stood = 0;
    static void Here(const char* engine, const char* call) { std::unique_lock<std::mutex> lk(lock); if (at == std::string(engine) + " " + call) { ++stood; on.wait(lk, [] { return at.empty(); }); } }
    static void At(const std::string& call) { const std::lock_guard<std::mutex> lk(lock); at = call; stood = 0; on.notify_all(); }
    static double OpenMs(const char* engine) { const std::lock_guard<std::mutex> lk(lock); return at == std::string(engine) + " open" ? 1500 : 0; }
};
void OwnStands(int engine)
{
    // Auto takes PushMPC's core first: no folder of it is stored now, whatever rows went before, and this process has loaded none
    static const pm::TestStands test{ Holds::Here, Holds::OpenMs }; pm::testStands = &test; const bool vulkan = engine != kCpu, any = engine == kAuto; if (any) RegDeleteKeyValueW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubFilter).c_str(), L"CoreFolder"); const char* const name = vulkan ? pm::kVulkanName : pm::kCpuName, *const words = vulkan ? "GPU engine (Vulkan)" : "CPU engine";
    constexpr int kBefore = 12, kAfter = 30; constexpr double kMostS = pm::step::CallTime::kMostMs / 1000 + 2, kQuickS = 1; Set(false);
    for (const char* stage : { "open", "push", "make a picture", "forget", "close" }) {
        if (any && std::strcmp(stage, "open") && std::strcmp(stage, "push")) continue;   // what stands is the same: here it is what comes in its place
        const std::string id = std::string(any ? "Auto, " : "") + name + ", its " + stage + " stands"; const bool opens = !std::strcmp(stage, "open"), seeks = !std::strcmp(stage, "forget"), closes = !std::strcmp(stage, "close");
        std::vector<Put> film; double longest = 0, last = 0, end = 0, sought = 0; const auto timed = [](auto&& does) { const double from = pm::MonoMs(); does(); return (pm::MonoMs() - from) / 1000; };
        {
            const std::string call = std::string(name) + " " + stage; if (opens) Holds::At(call);
            std::optional<Film> own; longest = timed([&] { own.emplace(2, true, engine); }); Film& f = *own; CHECK(f.open && Said(words) != opens && Said("CPU engine, ") == (engine == kCpu ? !opens : any && opens), "%s: the filter opens: %s", id.c_str(), vlc_stand_log()); if (!f.open) { Holds::At(""); break; }
            const auto put = [&](int64_t at, int run) { film.push_back({ at, double(grain_film::At(int64_t(film.size()))), false, run }); last = timed([&] { f.put(Draw(film.back().picture), 0, at); }); longest = std::max(longest, last); };
            for (int i = 0; i < kBefore; ++i) put(i * kStep, 0);
            if (!opens && !closes) Holds::At(call);
            if (seeks) longest = std::max(longest, timed([] { vlc_stand_flush(); })); else for (int i = 0; i < kAfter; ++i) put((kBefore + i) * kStep, 0);
            const std::string seen = LiveSeen(); if (!seeks) sought = timed([] { vlc_stand_flush(); }); for (int i = 0; i < kAfter; ++i) put(kSought + i * kStep, 1);
            if (closes) Holds::At(call);
            end = timed([&] { f.close(); }); int lost = 0, twice = 0, other = 0;
            for (size_t i = 0; i < film.size(); ++i) { const auto n = std::count_if(f.out.begin(), f.out.end(), [&](const Shown& s) { return s.at == film[i].at; }); const bool waits = i + 1 == film.size() || film[i + 1].run != film[i].run; lost += !n && !waits; twice += n > 1; }   // VLC takes the one that waits for its next along
            for (const Shown& s : f.out) { const auto next = std::find_if(film.begin(), film.end(), [&](const Put& q) { return q.at >= s.at; }); if (next == film.end()) continue; const auto& b = Draw(next->picture); if (next->at == s.at) { other += Off(s.luma, b, b, 0) >= 0.25; continue; }
                const auto& a = Draw(next == film.begin() ? next->picture : (next - 1)->picture); other += Off(s.luma, a, b, 0.5) >= 2 && Off(s.luma, a, a, 0) >= 0.25; }
            const bool said = opens || (closes && Said("the engine's end is left to itself (close has not come back for ")) || (Said("the engine does not answer (") && seen.find("does not answer") != std::string::npos) || seeks;
            std::printf("  %s: held for %.1f s, then %.3f s a picture, a seek %.2f s, the end %.1f s; %zu shown of the film's %zu and what is between; %d lost, %d twice, %d none of the film's\n", id.c_str(), longest, last, sought, end, f.out.size(), film.size(), lost, twice, other);
            CHECK(longest < kMostS && last < kQuickS && sought < kQuickS && end < (closes ? kMostS : kQuickS) && !lost && !twice && !other && said && Holds::stood == 1, "%s: held for %.1f s, then %.3f s, a seek %.2f s, the end %.1f s, %d lost, %d twice, %d none of the film's, stood %d times, said %d (%s); %s",
                id.c_str(), longest, last, sought, end, lost, twice, other, Holds::stood, said, seen.c_str(), vlc_stand_log());
        }
        std::thread over; if (closes) over = std::thread([] { Sleep(DWORD(kQuickS * 1000)); Holds::At(""); });
        const bool away = pm::EnginesAway::Is(name); bool open = false; std::string next, seen; size_t shown = 0; const double at = timed([&] { Film f(2, true, engine); open = f.open; for (int i = 0; i < 4; ++i) f.put(Draw(i), 0, i * kStep); next = vlc_stand_log(); seen = LiveSeen(); f.close(); shown = f.out.size(); });
        if (closes) { over.join(); CHECK(away && open && at > kQuickS / 2 && at < kMostS && next.find(words) != std::string::npos && shown > 4, "%s: the next film: away %d, open %d after %.1f s, %zu pictures of 4: %s", id.c_str(), away, open, at, shown, next.c_str()); }
        else CHECK(away && open && at < kQuickS + 1 && next.find("a call of it has not come back yet") != std::string::npos && (any ? next.find("CPU engine, ") != std::string::npos && seen.rfind("2x CPU engine", 0) == 0 && shown > 4 : next.find("[pass-through]") != std::string::npos && seen.find("does not answer") != std::string::npos && shown <= 4), "%s: the next film: away %d, open %d after %.1f s, %zu pictures of 4, the app sees '%s': %s", id.c_str(), away, open, at, shown, seen.c_str(), next.c_str());
        Holds::At(""); for (int i = 0; i < 4000 && pm::EnginesAway::Any(); ++i) Sleep(5);
        CHECK(!pm::EnginesAway::Any() && vlc_stand_alive() == 0, "%s: back: %d pictures were not given back", id.c_str(), vlc_stand_alive());
        { Film f(2, true, engine); CHECK(f.open && Said(words), "%s: the call is back, and the engine is not taken again: %s", id.c_str(), vlc_stand_log()); }
    }
    pm::testStands = nullptr;
}
