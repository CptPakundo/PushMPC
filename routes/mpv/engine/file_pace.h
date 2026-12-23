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

namespace pme {

// The facts Auto plans a portable engine of this module from (portable_k.h DecidePortable): the settings, the player's display from the options
// (display_fs, pushmpc-native.lua: VRR by vrr_probe.h, 1 = full screen, no composition) and the engine's costs, measured only when the plan reads
// them (route: its engine, the CPU one or a GPU one), with the user's Auto preset. S: pmvs::PortableSettings. Tests: test_pair_ms and
// test_picture_ms in place of the measured cost, which a busy PC moves
template <class S> pm::PortableAsk DecideFacts(const S& s, const Options& o, double srcFps, double displayHz, int h, int route, const std::function<pm::PortableCosts()>& costs)
{
    pm::PlayerPreset::Is(s.preset);   // the film's looks at other programs count by it too
    const std::string fs = Opt(o, "display_fs");   // empty: unknown
    const pm::PortableCosts given{ OptNumber(o, "test_pair_ms"), OptNumber(o, "test_picture_ms") };
    return { pm::PortableFactsFor(s.enable, s.smoother, srcFps, displayHz, h, fs.empty() ? -1 : std::atoi(fs.c_str()), route != pm::kRouteMpvCpu, fs == "1" ? 0.0 : -1.0, given.pairMs > 0 ? given : costs, pmvs::VrrActive),
             s.preset, pm::RouteId(route) };
}

// what film grain removal takes in front of an engine of this module without its own (TakeGrainOut opens it, behind the engine's plan)
template <class S> pm::GrainMs GrainInFront(const S& s, const Options& o, int w, int h, double srcFps)
{
    return pmvs::gpu::GrainBeside({ s.grainRemoval, s.grainStrength, {}, {}, {}, srcFps, s.preset }, w, h, Opt(o, "vulkan_device", "auto"), Opt(o, "vulkan_allow_cpu") == "1");
}

struct FilePace : pm::FilePace {
    explicit FilePace(const Options& o) : pm::FilePace(Opt(o, "file")) {}
    Watched Film() { if (!ask) return {}; const pm::PortableFacts& f = ask->facts; return { &kept, ask->preset, f.fps, f.displayHz, f.vrr == 1, Auto(2) > 1 }; }   // as it was planned
};

}  // namespace pme
