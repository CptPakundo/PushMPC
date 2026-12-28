// vlc_film_stands.h: a part of vlc_film_test.cpp, inside its own namespace
#pragma once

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
        { Film f(2, true, 2, 0, false, 0, 1, 0, 0, false, 0, { device ? VLC_STAND_WARP : VLC_STAND_MEMORY }); CHECK(!f.open || !Said("pushcore: stub"), "%s: the next film takes the core that stands: %s", id.c_str(), vlc_stand_log()); f.close(); }
        SetEnvironmentVariableA(stands, nullptr); bool back = false;
        for (const ULONGLONG t = GetTickCount64(); !back && GetTickCount64() - t < 10000; Sleep(50)) { Film f(2, true, 2, 0, false, 0, 1, 0, 0, false, 0, { device ? VLC_STAND_WARP : VLC_STAND_MEMORY }); back = f.open && Said("pushcore: stub"); f.close(); }
        CHECK(back, "%s: the call is back, and the core is not taken again: %s", id.c_str(), vlc_stand_log());
    }
}
