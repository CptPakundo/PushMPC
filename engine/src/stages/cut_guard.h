// cut_guard.h: the one set-up of a scene-cut guard, for every guard a picture goes through: the graph's, the XeFG route's and the source repair's span streams'
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include "engine/src/core_state.h"
#include "engine/src/gpu_work.h"
#include "veyra/pipeline/PushMpcCutGuard.h"
#include <cstdlib>
#include <format>
#include <memory>

namespace pushmpc::core {

// the scene-cut guard (every backend); TEST ONLY (the cost study's guard-off arm): PUSHMPC_CUT_GUARD=0, never set by a host
inline bool CutGuardWanted(const OpenConfig& config) {
    if (const char* e = pm_env("PUSHMPC_CUT_GUARD"); e && *e == '0' && std::atoi(e) == 0) return false;
    return !config.haveSettings || config.settings.cutGuard != 0;
}
// P55 (the user's decision 2026-12-03, "interpolate onsets too"): while Flash protection is not On (holdFlags without
// PUSHCORE_HOLD_TRANSIENTS), the cut guard does not cut a brightness step inside the same shot (VfgShotChange.hlsl, the
// same shot in another light: the jump into a flash, lightning or a muzzle flash is interpolated like the rest of the shot). With Flash protection
// On the guard decides exactly as before and the flash hold holds the flash.
inline bool CutGuardSameShot(const OpenConfig& config) { return !config.haveSettings || (config.settings.holdFlags & PUSHCORE_HOLD_TRANSIENTS) == 0; }
// The one set-up of a cut guard, for every guard a picture goes through (the graph's, a span stream's own, MakeGuard's): the
// same-shot rule follows Flash protection, the picture area is the caller's
template <class SameShot, class Area>
void GuardRules(const OpenConfig& config, SameShot sameShot, Area area) {
    sameShot(CutGuardSameShot(config));
    if (const float* a = config.settings.activeArea; config.haveSettings && a[2] > a[0] && a[3] > a[1]) area(a[0], a[1], a[2], a[3]);
}
inline void GuardRules(const OpenConfig& config, veyra::pipeline::CutGuard* g) {
    if (g) GuardRules(config, [&](bool on) { g->setSameShot(on); }, [&](auto... a) { g->setActiveArea(a...); });
}
// a cut guard of pushcore's own for w x h frames (the XeFG route; the source repair's streams without one), by the graph's rules
inline std::unique_ptr<veyra::pipeline::CutGuard> MakeGuard(GpuWork& gpu, const OpenConfig& config, uint32_t w, uint32_t h, DXGI_FORMAT format, const char* who) {
    auto g = std::make_unique<veyra::pipeline::CutGuard>();
    if (!g->initialize(gpu.ctx.device(), w, h, format, true, who)) { veyra::log::warn("pushcore", std::format("{}: the cut guard did not start (no hold on cuts)", who)); return nullptr; }
    GuardRules(config, g.get());
    if (UINT64 f = 0; SUCCEEDED(gpu.ring.queue()->GetTimestampFrequency(&f))) g->setTimestampFrequency(f);   // read with PUSHMPC_CUT_TRACE only
    return g;
}

}  // namespace pushmpc::core
