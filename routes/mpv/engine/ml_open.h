// ml_open.h: what a file's options and the stored settings ask of pmml (engines/ml/ml_choice.h), for mpv's two ML engines (ml_backend.cpp, ml_pme_backend.cpp) and the
// runner's trials
#pragma once
#include <algorithm>
#include <memory>
#include <string>
#include "engine.h"
#include "file_pace.h"
#include "seen_backend.h"   // SeeingOf
#include "../../../engines/ml/ml_choice.h"

namespace pme {

inline pmvs::ml::Ask MlAsk(const pmvs::PortableSettings& s, const Options& o, double srcFps, double displayHz, int w, int h, int route)
{
    pm::PortableAsk plan = DecideFacts(s, o, srcFps, displayHz, h, route, pm::PortableCosts{});
    const pmvs::gpu::Around around = pmvs::gpu::AroundFilm(GrainWish(s, o, srcFps), { w, h }, SeeingOf(s, pm::vision::FilmOf(s.vision, {}), w, h, srcFps));
    plan.facts.grain = around.grain; plan.facts.each.vision = around.seen.takes;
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
