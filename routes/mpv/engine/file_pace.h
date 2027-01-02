// What a backend of this module plans with: its facts, and its pace (logic/auto/portable_k.h FilePace, the file option being the player's file number).
#pragma once
#include <cstdlib>
#include <functional>
#include <string>
#include "../../../engines/gpu/grain_front.h"
#include "../../../logic/auto/portable_k.h"
#include "../../../platform/display/vrr_active.h"
#include "../../../platform/store/engine_costs.h"   // PlayerPreset
#include "engine.h"
#include "platform.h"      // PortableSettings
#include "player_file.h"   // the scripts' side file
#ifndef PME_SIDECAR
#include "../../../platform/os/status_file.h"   // the record of what plays
#endif

namespace pme {

inline constexpr const char* kUnwatched = "unwatched";   // the module's own word: as far as anybody knows the film is written to a file (pmeng_module.cpp Written), where changed colours would stay for good
// the user's settings, this open's options over them, and the film's name for what keeps to one film
inline pmvs::PortableSettings SettingsOf(const Options& o, pm::RouteId route = pm::kRouteCount)
{
    pmvs::PortableSettings s = pmvs::PortableSettingsWith([&](const char* n) { return Opt(o, n); }, route);
    if (Opt(o, "own_pictures") == "1") s.grain = {}, s.noiseFilter = false, s.vision = {};   // pmeng.h
    if (Opt(o, kUnwatched) == "1") s.vision = {};
    s.grain.film = pmvs::FilmName(Opt(o, "file")); return s;
}

// the film has no time for HDR (player_screen.h): Auto makes none in it any more, for every engine here; what the user set stays
inline constexpr const char* kHdrLate = "hdr_late";
inline pm::Settings InFilm(pm::Settings s, const Options& o) { if (s.sdrToHdr == pm::kAuto && Opt(o, kHdrLate) == "1") s.sdrToHdr = 0; return s; }

// The facts Auto plans a portable engine of this module from (portable_k.h DecidePortable): the settings, the player's display from the options
// (display_fs, pushmpc-native.lua: VRR by vrr_probe.h, 1 = full screen, no composition) and the engine's costs, measured only when the plan reads
// them (route: its engine, the CPU one or a GPU one), with the user's Auto preset. Tests: test_pair_ms and
// test_picture_ms in place of the measured cost, which a busy PC moves
inline pm::PortableAsk DecideFacts(const pmvs::PortableSettings& s, const Options& o, double srcFps, double displayHz, int h, int route, const std::function<pm::PortableCosts()>& costs)
{
    pm::PlayerPreset::Is(s.preset);   // the film's looks at other programs count by it too
    const std::string fs = Opt(o, "display_fs");   // empty: unknown
    const pm::PortableCosts given{ OptNumber(o, "test_pair_ms"), OptNumber(o, "test_picture_ms") };
    return { pm::PortableFactsFor(s.enable, s.smoother, srcFps, displayHz, h, fs.empty() ? -1 : std::atoi(fs.c_str()), route != pm::kRouteMpvCpu, fs == "1" ? 0.0 : -1.0, given.pairMs > 0 ? given : costs, pmvs::VrrActive),
             s.preset, pm::RouteId(route) };
}

inline double FpsOf(const pmeng_stream& st) { return st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 0; }   // 0: not known

// film grain removal of an engine of this module: its own, or in front of it, for its plan and for TakeGrainOut, which opens it behind that; backend=portable-cpu is the user's own word for the processor
inline pm::grain::Wish GrainWish(const pmvs::PortableSettings& s, const Options& o, double fps)
{
    pm::grain::Wish w = pm::grain::OfFilm(s.grain, fps, Log, Log);
#ifndef PME_SIDECAR
    w.lacks = pm::live::Held::Lacks;   // a side engine's module has no record: whoever loaded it hears it with its description (grain_backend.h)
#endif
    return pm::grain::OnDevice(std::move(w), { .processor = Opt(o, "backend") == "portable-cpu", .name = Opt(o, "vulkan_device", "auto"), .allowCpu = Opt(o, "vulkan_allow_cpu") == "1" });
}

struct FilePace : pm::FilePace {
    explicit FilePace(const Options& o) : pm::FilePace(Opt(o, "file")) {}
    Watched Film() { if (!ask) return {}; const pm::PortableFacts& f = ask->facts; return { &kept, ask->preset, f.fps, f.displayHz, f.vrr == 1, Auto(2) > 1 }; }   // as it was planned
};

}  // namespace pme
