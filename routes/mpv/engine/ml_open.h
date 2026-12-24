// ml_open.h: what a file's options and the stored settings ask of pmml (engines/ml/ml_choice.h), for mpv's two ML engines (ml_backend.cpp, ml_pme_backend.cpp) and the
// runner's trials
#pragma once
#include <algorithm>
#include <memory>
#include <string>
#include "engine.h"
#include "file_pace.h"
#include "../../../engines/ml/ml_choice.h"
#include "platform.h"   // PortableSettings, ReadUnlockSetting

namespace pme {

inline pmvs::ml::Ask MlAsk(const pmvs::PortableSettings& s, const Options& o, double srcFps, double displayHz, int w, int h, int route)
{
    pm::PortableAsk plan = DecideFacts(s, o, srcFps, displayHz, h, route, pm::PortableCosts{});
    plan.facts.grain = pmvs::gpu::GrainBeside(GrainWish(s, o, srcFps), { w, h }, { w, h });
    return { std::move(plan), w, h, Opt(o, "ml_backend"), Opt(o, "ml_tier"), s.flowOnce, s.fgMethod,
             pmvs::ReadUnlockSetting(pmu::Unlock::DmlVfg) == pmu::UnlockMode::Off, s.vfgOnly };
}
// the way a file runs, open: how many pictures a pair makes at most, and its words
struct MlRun { std::unique_ptr<pmml::Interpolator> on; bool flowOnce = false; int k = 2; std::string tier, why; };
inline MlRun MlOpen(const pmvs::ml::Ask& ask, const pmml::Options& po, FilePace& pace)
{
    pmvs::ml::Opened got = pmvs::ml::Open(ask, pmvs::ml::Look(po.runtimeDir, ask.w, ask.h), po, pace, [](const std::string& line) { Log(line); });
    return { std::move(got.on), got.way.runs.flowOnce, std::clamp(pace.Nominal(), 2, pm::kPortableMaxK), got.way.runs.tier, got.why };
}

}  // namespace pme
