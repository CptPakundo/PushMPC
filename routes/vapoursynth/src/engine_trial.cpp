// routes/vapoursynth/src/engine_trial.cpp - one trial of the processor's or the Vulkan engine without a film (engine_trial.h), in every module that has them:
// each times itself (its Measure) under the key a player's open builds from the user's settings. The side engines: routes/mpv/engine/side_trial.cpp
#include <algorithm>
#include "../../../logic/number.h"   // Printed
#include "../../../logic/settings/core_wire.h"   // wire::CpuLevel
#include "../../../platform/store/engine_costs.h"
#include "../../../platform/store/engine_trial.h"
#include "platform.h"
#include "portable_engine.h"
#ifdef PMVS_GPU
#include "gpu_backend.h"
#endif

namespace {
namespace ms = pm::measure;
using ms::EngineTrial;
using pm::trial::Log, pm::trial::Since;

int BitsOf(const ms::TrialFilm& f) { return f.hdr ? 10 : 8; }
// one key of an engine that times itself
struct Tried { uint32_t others = 0; bool full = false; std::string why; };   // others: account.h State, what other programs did meanwhile; full: its memory was
template <class V> EngineTrial Of(ms::EngineCosts<V>& costs, const ms::EngineKey& key, const ms::StoredCosts& store, int64_t since, const Log& log, std::function<std::optional<V>(Tried&)> tries)
{
    const ms::CostKey row = key.row(V::kWork[V::Gen].what);
    std::string name = key.at.card + " | " + key.driver + " | " + key.part + " | " + key.at.engine + " " + key.at.level + pm::Printed(" %dx%d", key.at.inW, key.at.inH);
    std::replace(name.begin(), name.end(), ',', ';');   // a list of names is comma-separated
    return { name,
        [k = store.of(row, key.driver, {}), since](int runs) { return runs == 1 ? Since(k, since) : k && !k.doubt; }, [&costs, key] { return costs.Out(key); },
        [tries, name, &log] {
            Tried t; const std::optional<V> c = tries(t);
            log(name + (c ? pm::Printed(": %.3f ms a pair, %.3f ms a picture", (*c).*V::kCosts[V::Motion], (*c).*V::kCosts[V::Gen]) : ": " + t.why) + (t.others & ms::kLoaded ? ", in doubt: other programs used it" : t.others & ms::kWatched ? "" : ", in doubt: nobody could look"));
            return EngineTrial::Did{ c.has_value(), !(t.others & ms::kLoaded) && !t.full, t.why };
        },
        [&costs, key](const std::string& why) { costs.Refuse(key, why); } };
}
std::vector<EngineTrial> All(int64_t since, const Log& log)
{
    std::vector<EngineTrial> all; const pmvs::PortableSettings s = pmvs::LoadPortableSettings(); const ms::StoredCosts store = pm::cost_file::Load();
#ifdef PMVS_GPU
    using namespace pmvs::gpu;
    std::string none; DeviceRequest req; req.device = s.device;
    const std::shared_ptr<Context> ctx = s.device == "cpu" ? nullptr : Context::Get(req, none);
    if (!ctx && !none.empty()) log(none);
#endif
    for (const ms::TrialFilm& f : ms::kTrialFilms) {
#ifdef PMVS_GPU
        if (ctx) for (const Travel& way : kTravels) {
            Config c; c.width = f.w; c.height = f.h; c.bits = BitsOf(f);
            ApplySettings(c, s.quality, s.motion, s.hudLock, s.areas); way.To(c);
            all.push_back(Of<GpuCalibration>(Costs(), KeyOf(ctx->Info(), c), store, since, log, [ctx, c](Tried& t) -> std::optional<GpuCalibration> {
                Engine e; const auto got = e.Configure(c, ctx, t.why) ? Measure(e, &t.others, &t.why) : std::nullopt; t.full = t.why.find(kMemoryFull) != t.why.npos; return got; }));
        }
#endif
        const int w = f.w, h = f.h, bits = BitsOf(f), threads = s.threads, quality = pm::wire::CpuLevel(s.quality);
        all.push_back(Of<pmvs::portable::Calibration>(pmvs::portable::Costs(), pmvs::portable::KeyOf(w, h, bits, threads, quality), store, since, log, [=](Tried& t) { return pmvs::portable::Measure(w, h, bits, threads, quality, &t.others); }));
    }
    return all;
}
}  // namespace

PUSHMPC_TRIAL_EXPORT int pushmpc_engine_trial(int runs, const char* given, const char* pc, pushmpc_trial_say_fn say) { return pm::trial::Run(runs, given, pc, say, All); }
