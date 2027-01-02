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
#include "../../logic/status/lack.h"
#include "../../platform/store/cost_file.h"
#include "../grain/wish.h"   // ShownAs
#include "../bounded_engine.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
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
    std::snprintf(b, sizeof(b), "nvidia (Linux): %s (SM %d.%d, %s, %zu MB), driver %s, CUDA %d.%d; runtime %s%s", g.name.c_str(), g.major, g.minor, g.arch.label,
                  g.memBytes >> 20, g.driverNumber.c_str(), g.driverVersion / 1000, (g.driverVersion % 1000) / 10, g.runtimeDir.c_str(), g.runtime ? "" : (" MISSING (" + g.runtimeWhy + ")").c_str());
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

// a plan's costs for a source of that size and depth; targetH: the height asked for
inline Costs HereCosts(const GpuInfo& g, const Source& src, int targetH)
{
    Costs c = CardCosts(g.name, g.arch); c.here = pm::cost_file::Load(); c.who = { g.name, g.driverNumber, EngineOf(src.tenBit) };
    const FlowAt at{ g.name, c.who.driver, src.tenBit, src.w, src.h, targetH };
    if (const auto a = c.here.of(at.key("flow"), at.driver, {}), b = c.here.of(at.key("warp"), at.driver, {}); a && b) { c.flowMeasured = a.ms; c.warpMeasured = b.ms; }
    return c;
}

// the light the finished pictures are shown in, for who takes grain out in front of this engine, and what of the card's time goes before that for each: RTX Video HDR (hdrMs), Colour vision assist (seenMs, 0: none)
inline pm::grain::ShownAs ShownIn(std::optional<double> hdrMs, double seenMs)
{
    using pm::grain::ShownAs; return hdrMs ? ShownAs::Hdr(*hdrMs + seenMs) : seenMs > 0 ? ShownAs::Seen(seenMs) : ShownAs::Films();
}
// Colour vision assist in the engine that runs, planned so: why it is not there although it was asked for, or that it stays though the film does not keep up with it ("": it is, and it does), for the log and, its row still to be named, for the app
struct SeenOut { std::string words; pm::live::Lack lack; };
inline SeenOut SeenOutOf(const Engine& e, const Plan& p)
{
    if (!e.Sees()) return { "left out: this build's kernels do not have it", { "", "failed" } };
    if (p.seenFits) return {};
    return { pm::live::StaysWords(pm::Printed("%.1f ms a picture, %.1f ms are left for it", p.seenMs, p.seenLeftMs)), { "", pm::live::kStays, p.seenMs, p.seenLeftMs } };
}

// one engine at a time in the process (the card's memory), kept between openings: a player makes its filter anew at every seek. owner: whose it is now
struct Warm {
    std::mutex lock;   // held by whoever calls what follows
    std::shared_ptr<Engine> engine;
    uint64_t owner = 0, next = 0;
    // the lock, for a host whose calls are bounded: whoever has it may stand in a call, and once that call was left nobody waits for it (none, and why)
    std::unique_lock<std::mutex> Hold(std::string& why)
    {
        constexpr auto kLook = std::chrono::milliseconds(20);
        std::unique_lock<std::mutex> lk(lock, std::try_to_lock);
        while (!lk && !pm::BoundedEngine<Engine, int>::Away(pm::kNvidiaName, why)) { std::this_thread::sleep_for(kLook); (void)lk.try_lock(); }
        return lk;
    }
    // the engine for cfg, the kept one where it is the same and sound; without added pictures where they do not start, something else is left to do and the host takes it so (less). Its owner's number, 0: none, and why
    uint64_t Take(const GpuInfo& g, EngineConfig cfg, bool less, const std::function<void(const std::string&)>& log, std::string& why)
    {
        if (engine && engine->Config() == cfg && !engine->Drain(why)) { log("nvidia: the kept engine is let go (" + why + ")"); owner = 0; engine.reset(); why.clear(); }
        if (engine && engine->Config() == cfg) {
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
        engine->See(cfg.plan.seen, cfg.light);   // the kept one still has the film's before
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
// one call of a player's filter into the kept engine: no other filter's runs beside it, and it is told when another one has taken the engine over since
struct Turn {
    const std::lock_guard<std::mutex> held; const bool mine;
    explicit Turn(uint64_t token) : held(W().lock), mine(token && W().owner == token) {}
    bool Mine(std::string& err) const { if (!mine) err = "nvidia: a newer filter took over the engine"; return mine; }
};

} // namespace pmvs::nvl
