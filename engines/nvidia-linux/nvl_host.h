// SPDX-License-Identifier: GPL-3.0-or-later
// The Linux NVIDIA backend's host-side rules, shared by every host that runs nvl::Engine (the VapourSynth plugin,
// nvidia_linux_vs.cpp; capture mode, routes/capture/src/cap_engines.cpp), so both decide the same way:
//   ProbeGated     ProbeGpu once per process, then the RTX 30 VFG gate: VFG through the Ampere compatibility only after
//                  pushmpc-nvvfx-selftest passed on this GPU and driver (cached; PUSHMPC_VFG_AMPERE=1/0 forces it)
//   HereCosts      what the methods cost on this card: the first estimates under what films and trials measured here, from the one store
//                  (platform/store/cost_file.h), where the engine puts them at a film's end (nvl_auto.h RowsOf)
#pragma once
#include "../../base/env.h"   // the one environment reader
#include "../../platform/store/cost_file.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include "nvl_engine.h"
#include "nvl_selftest.h"

namespace pmvs::nvl {

// once per process (the first call's arguments count); log gets one line per finding
inline const GpuInfo& ProbeGated(int device, const std::string& runtimeDir, const std::function<void(const std::string&)>& log)
{
    static std::mutex m;
    static bool done = false;
    static GpuInfo g;
    std::lock_guard<std::mutex> lk(m);
    if (done) return g;
    done = true;
    g = ProbeGpu(device, runtimeDir);
    if (!g.driver) { log("nvidia (Linux): " + g.why); return g; }
    char b[512];
    std::snprintf(b, sizeof(b), "nvidia (Linux): %s (SM %d.%d, %s, %zu MB), driver %d.%d; runtime %s%s", g.name.c_str(), g.major, g.minor, g.arch.label,
                  g.memBytes >> 20, g.driverVersion / 1000, (g.driverVersion % 1000) / 10, g.runtimeDir.c_str(), g.runtime ? "" : (" MISSING (" + g.runtimeWhy + ")").c_str());
    log(b);
    if (g.runtime && g.arch.vfg == pm::gpu::kVfgPort) {
        const char* force = pm_env("PUSHMPC_VFG_AMPERE");
        const std::string key = SelfTestKey(g);
        int r = force ? (std::strcmp(force, "0") ? 1 : 0) : ReadSelfTest(key);
        std::string why = force ? std::string("PUSHMPC_VFG_AMPERE=") + force : std::string("cached");
        if (r < 0) r = RunSelfTest(SelfTestExe(), g.runtimeDir, g.device, 120, why);
        if (r == 1) { g.caps.vfg = true; g.caps.vfgWhy.clear(); }
        else g.caps.vfgWhy = r == 0 ? "RTX 30: the VFG compatibility self-test failed on this GPU / driver (" + why + ")" : "RTX 30: the VFG compatibility self-test could not run (" + why + ")";
        log("nvidia (Linux): RTX 30 VFG compatibility: " + std::string(r == 1 ? "on" : "off") + " (" + (r == 1 ? why : g.caps.vfgWhy) + ")");
    }
    return g;
}

// a plan's costs for a source of that size; targetH: the height asked for
inline Costs HereCosts(const GpuInfo& g, int w, int h, int targetH)
{
    Costs c = CardCosts(g.name, g.arch); c.here = pm::cost_file::Load(); c.who = { g.name, std::to_string(g.driverVersion), kEngine };
    const FlowAt at{ g.name, c.who.driver, w, h, targetH };
    if (const auto a = c.here.of(at.key("flow"), at.driver, {}), b = c.here.of(at.key("warp"), at.driver, {}); a && b) { c.flowMeasured = a.ms; c.warpMeasured = b.ms; }
    return c;
}

} // namespace pmvs::nvl
