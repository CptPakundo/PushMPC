// SPDX-License-Identifier: GPL-3.0-or-later
// The Linux NVIDIA backend's host-side rules, shared by every host that runs nvl::Engine (the VapourSynth plugin,
// nvidia_linux_vs.cpp; capture mode, routes/capture/src/cap_engines.cpp), so both decide the same way:
//   ProbeGated     ProbeGpu once per process, then the RTX 30 VFG gate: VFG through the Ampere compatibility only after
//                  pushmpc-nvvfx-selftest passed on this GPU and driver (cached; PUSHMPC_VFG_AMPERE=1/0 forces it)
//   HereCosts      what the methods cost on this card: the first estimates under what films and trials measured here, from the one store
//                  (platform/store/cost_file.h), where the engine puts them at a film's end (nvl_auto.h RowsOf)
//   W              the one engine a process keeps from one opening to the next
#pragma once
#include "../../base/env.h"   // the one environment reader
#include "../../platform/store/cost_file.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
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

// one engine at a time in the process (the card's memory), kept between openings: a player makes its filter anew at every seek. owner: whose it is now
struct Warm {
    std::mutex lock;   // held by whoever calls what follows
    std::shared_ptr<Engine> engine;
    uint64_t owner = 0, next = 0;
    // the engine for cfg, the kept one where it is the same; without added pictures where they do not start, something else is left to do and the host takes it so (less). Its owner's number, 0: none, and why
    uint64_t Take(const GpuInfo& g, EngineConfig cfg, bool less, const std::function<void(const std::string&)>& log, std::string& why)
    {
        if (engine && engine->Config() == cfg) {
            if (!engine->Drain(why)) return 0;
            log("nvidia: engine reused (warm): " + engine->Describe());
        } else {
            owner = 0; engine.reset();
            auto e = std::make_shared<Engine>();
            if (!e->Open(g, cfg, why)) {
                if (cfg.plan.k < 2 || !less || !(cfg.plan.vsr || cfg.plan.hdr)) return 0;
                log(std::string("nvidia: ") + (cfg.plan.nvof ? "the optical-flow tier" : "VFG") + " could not start (" + why + "): upscaling only");
                cfg.plan.k = 1; cfg.plan.nvof = false; cfg.ampere = false;
                e = std::make_shared<Engine>();
                if (!e->Open(g, cfg, why)) return 0;
            }
            engine = std::move(e);
            log("nvidia: engine open: " + engine->Describe());
        }
        log("nvidia: " + engine->HudLogLine());
        return owner = ++next;
    }
    // that owner's film is over: what it cost goes into the store now, for the engine stays; after a failure it goes. Whoever took it over meanwhile keeps it
    void Release(uint64_t token, bool failed = false)
    {
        if (!engine || !token || owner != token) return;
        std::string e; engine->Drain(e); owner = 0; engine->EndFilm();
        if (failed) engine.reset();
    }
};
// never closed at the program's end: NVIDIA's libraries have ended before it by then, and letting go of a network of theirs crashes; what the process had on the card goes with it
inline Warm& W() { static Warm& w = *new Warm; return w; }

} // namespace pmvs::nvl
