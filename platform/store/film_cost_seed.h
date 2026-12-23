// film_cost_seed.h: does a host of the core keep what a film's pictures cost? The host tests with the stub core (mpv's module, VapourSynth's host, VLC's and Kodi's
// bridge) play a film whose pictures take what kFilmCost says; the store of the test's own data folder has it then. TEST-ONLY,
// as setting_seed.h
#pragma once
#include <windows.h>
#include <string>
#include "cost_file.h"

struct FilmCost {   // the stub core's pictures take this while it lives (PUSHCORE_STUB_COST: frame generation, the upscaler, the rest, ms)
    static constexpr double kRest = 0.1;
    FilmCost() { SetEnvironmentVariableW(L"PUSHCORE_STUB_COST", L"0.5,0.5,0.1"); }
    ~FilmCost() { SetEnvironmentVariableW(L"PUSHCORE_STUB_COST", nullptr); }
    // a figure of the graph's own work, a film's and no more than it took
    static bool Stored()
    {
        bool is = false;
        pm::cost_file::Load().each([&](const pm::measure::CostKey& k, const pm::measure::Known& x) { is = is || (k.engine == "core" && k.method == "unstaged" && x.by == pm::measure::Taken::Film && x.ms > 0 && x.ms <= kRest); });
        return is;
    }
    static void Forget() { pm::cost_file::Again(); }
};
