// routes/vapoursynth/src/engine_trial.cpp - one trial of the processor's or the Vulkan engine without a film (engine_trial.h), in every module that has them:
// each times itself (its Measure) under the key a player's open builds from the user's settings. The side engines: routes/mpv/engine/side_trial.cpp
#include <algorithm>
#include "../../../base/built_with.h"
#include "../../../logic/number.h"   // Printed
#include "../../../logic/settings/core_wire.h"   // wire::CpuLevel
#include "../../../platform/store/engine_costs.h"
#include "../../../platform/store/engine_trial.h"
#include "platform.h"
#include "portable_engine.h"
#include "backend.h"   // kAutoUpscaler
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
    std::string name = key.at.card + " | " + key.driver + " | " + key.part + " | " + key.at.engine + " " + key.at.level + pm::Printed(" %dx%d", key.at.inW, key.at.inH)
                     + (key.at.outW != key.at.inW ? pm::Printed(" to %dx%d ", key.at.outW, key.at.outH) + key.at.method : "");
    std::replace(name.begin(), name.end(), ',', ';');   // a list of names is comma-separated
    return { name,
        [k = store.of(row, key.driver, {}), since](int runs) { return runs == 1 ? Since(k, since) : k && !k.doubt; }, [&costs, key] { return costs.Out(key); },
        [tries, name, &log] {
            Tried t; const std::optional<V> c = tries(t);
            log(name + (!c ? ": " + t.why : (V::kCosts.size() > 1 ? pm::Printed(": %.3f ms a pair,", (*c).*V::kCosts.front()) : ":") + pm::Printed(" %.3f ms a picture", (*c).*V::kCosts[V::Gen])) + (t.others & ms::kLoaded ? ", in doubt: other programs used it" : t.others & ms::kWatched ? "" : ", in doubt: nobody could look"));
            return EngineTrial::Did{ c.has_value(), !(t.others & ms::kLoaded) && !t.full, t.why };
        },
        [&costs, key](const std::string& why) { costs.Refuse(key, why); } };
}
#ifdef PMVS_GPU
// enlarging as Auto does it, alone: no motion, and as few pictures at once as there can be
pmvs::gpu::Config Larger(int w, int h, int outW, int outH, int bits, const pmvs::gpu::Travel& way, pmvs::GpuUpscaler up = pmvs::kAutoUpscaler, bool twoSteps = false)
{
    using namespace pmvs::gpu; const bool nis = up == pmvs::GpuUpscaler::Nis;
    Config c; c.width = w; c.height = h; c.bits = bits; c.outWidth = outW; c.outHeight = outH; c.sourceSlots = c.outSlots = 1; c.byAuto = false; c.twoSteps = twoSteps; way.To(c);
    c.upscaler = nis ? Upscaler::Nis : Upscaler::Fsr; c.sharpness = float(nis ? pmvs::kDefaultSharpnessNis : pmvs::kDefaultSharpnessFsr); return c;
}
constexpr int kDepths[] = { 8, 10 };
// The sizes films had here whose own figure is in doubt: a busy PC, another driver, a system that cannot tell. Where such a figure had a film's enlarging go, no film measures it again
std::vector<pmvs::gpu::Config> InDoubt(const pmvs::gpu::DeviceInfo& on, const ms::StoredCosts& store)
{
    std::vector<pmvs::gpu::Config> all;
    store.each([&](const ms::CostKey& at, const ms::Known& is) {
        if (is && is.doubt && at.card == on.name && at.outW > at.inW) for (const int bits : kDepths) for (const pmvs::gpu::Travel& way : pmvs::gpu::kTravels) for (const auto up : { pmvs::GpuUpscaler::Nis, pmvs::GpuUpscaler::Fsr }) for (const bool two : { false, true })
            if (const pmvs::gpu::Config c = Larger(at.inW, at.inH, at.outW, at.outH, bits, way, up, two); pmvs::gpu::EnlargeKeyOf(on, c).row(pmvs::gpu::EnlargeCost::kWork[pmvs::gpu::EnlargeCost::Gen].what) == at) { all.push_back(c); return; }
    }, on.driver);
    return all;
}
#endif
std::vector<EngineTrial> All(int64_t since, const Log& log, const pm::trial::Opens& opens)
{
    std::vector<EngineTrial> all; const pmvs::PortableSettings s = pmvs::LoadPortableSettings(); const ms::StoredCosts store = pm::cost_file::Load();
#ifdef PMVS_GPU
    using namespace pmvs::gpu;
    std::string none; DeviceRequest req; req.device = s.device;
    std::shared_ptr<Context> ctx; if (s.device != "cpu") opens("the Vulkan driver", [&] { ctx = Context::Get(req, none); });
    if (!ctx && !none.empty()) log(none);
    const auto larger = [&](const Config& c) { all.push_back(Of<EnlargeCost>(EnlargeCosts(), EnlargeKeyOf(ctx->Info(), c), store, since, log, [ctx, c](Tried& t) -> std::optional<EnlargeCost> {
        Engine e; const auto got = e.Configure(c, ctx, t.why) ? MeasureEnlarging(e, &t.others, &t.why) : std::nullopt; t.full = t.why.find(kMemoryFull) != t.why.npos; return got; })); };
    if (ctx) for (const Config& c : InDoubt(ctx->Info(), store)) larger(c);
    constexpr int kScreenW = 3840, kScreenH = 2160;   // what a film is enlarged to here, at each depth: any other size is reckoned from that (gpu_costs.cpp)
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
#ifdef PMVS_GPU
        if (ctx && w < kScreenW) for (const int depth : kDepths) for (const Travel& way : kTravels) larger(Larger(w, h, kScreenW, kScreenH, depth, way));
#endif
    }
    return all;
}
}  // namespace

// the same modules say what they have
#ifdef PMVS_GPU
#define HAS_VULKAN " vulkan"
#else
#define HAS_VULKAN ""
#endif
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
#define HAS_IMAGE_MODEL " image-model"
#else
#define HAS_IMAGE_MODEL ""
#endif
PM_BUILT_WITH(" processor" HAS_VULKAN HAS_IMAGE_MODEL);

PUSHMPC_TRIAL_EXPORT int pushmpc_engine_trial(int runs, const char* given, const char* pc, pushmpc_trial_say_fn say) { return pm::trial::Run(runs, given, pc, say, All); }
