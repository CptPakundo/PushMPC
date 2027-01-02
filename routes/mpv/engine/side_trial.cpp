// routes/mpv/engine/side_trial.cpp - one trial of a side engine (NVIDIA on Linux, PushFlow, Apple) without a film (engine_trial.h): it plays a drawn film through
// the module's own interface, which times that as any other film. The processor's and the Vulkan engine: routes/vapoursynth/src/engine_trial.cpp
#include <cstdio>
#include "../../../base/clock.h"
#include "../../../logic/number.h"   // Printed
#include "../../../logic/measure/drawn_film.h"
#include "../../../platform/store/engine_trial.h"
#include "engine.h"

namespace {
namespace ms = pm::measure;
using ms::EngineTrial;
using pm::trial::Log, pm::trial::Since;

// the drawn film as the player's filter sends one, until its figures stand: the cold seconds, then a stretch that is looked at at both its ends (live_cost.h FilmTimes)
EngineTrial::Did Play(const ms::TrialFilm& f, const std::string& options, const Log& log)
{
    pm::platform::LookNow others(pm::ForeignOn(ms::Side::Card)); others.look();   // beside another program it was no try (a system that cannot tell: it was one)
    const auto broke = [&](std::string why) { return EngineTrial::Did{ false, !(others.look() & ms::kLoaded), std::move(why) }; };
    const pmeng_api* api = pmeng_get_api(PMENG_NOW);
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = uint32_t(f.w); st.height = uint32_t(f.h); st.fmt = f.hdr ? PMENG_FMT_YUV420P10 : PMENG_FMT_YUV420P; st.fps_num = f.fpsNum; st.fps_den = f.fpsDen;
    constexpr int kLimited = 1, kBt709 = 1, kBt2020 = 9, kPq = 16;   // FFmpeg's numbers
    st.range = kLimited; st.matrix = st.primaries = f.hdr ? kBt2020 : kBt709; st.transfer = f.hdr ? kPq : kBt709;
    pmeng_output out = pmSized<pmeng_output>(); char why[256] = {};
    const std::unique_ptr<void, void (*)(void*)> run(api->open(&dev, &st, options.c_str(), &out, why, sizeof why), api->close);
    if (!run) return broke(why);
    log(out.description);
    const ms::DrawnFilm film(f, false);
    pmeng_image in = pmSized<pmeng_image>(); in.mem = PMENG_MEM_CPU; in.fmt = st.fmt; in.width = st.width; in.height = st.height; in.range = st.range; in.matrix = st.matrix; in.primaries = st.primaries; in.transfer = st.transfer;
    pmeng_image shown = pmSized<pmeng_image>(); shown.mem = out.mem; shown.fmt = out.fmt; shown.width = out.width; shown.height = out.height;
    const size_t pitch = size_t(out.width) * 2; std::vector<uint8_t> to(pitch * out.height * 2);   // room for every layout of 4:2:0
    for (int p = 0; p < film.kPlanes; ++p) { shown.data[p] = to.data() + (p ? pitch * out.height + (p - 1) * (pitch * out.height / 2) : 0); shown.linesize[p] = ptrdiff_t(pitch); }
    constexpr int kMargin = 4; const int64_t from = pm::Mono100ns(); uint64_t shows = 0;
    for (uint64_t i = 0; pm::Mono100ns() - from < ms::kColdFor + ms::kWindow + ms::kWindow / kMargin || shows < 2 * ms::kLeastTimes;) {   // one that gives no pictures is ended by the runner's limit
        const auto& picture = film.At(i);
        for (int p = 0; p < film.kPlanes; ++p) { in.data[p] = const_cast<uint8_t*>(picture.plane[p].data()); in.linesize[p] = ptrdiff_t(picture.pitch[p]); }
        const int r = api->submit(run.get(), &in, int64_t(double(i) * 1e6 * f.fpsDen / f.fpsNum), i ? 0 : PMENG_SUBMIT_DISCONTINUITY);
        if (r != PMENG_OK && r != PMENG_BUSY) return broke(api->last_error(run.get()));
        i += r == PMENG_OK;
        constexpr uint32_t kWaitMs = 100;
        for (pmeng_out_info info = pmSized<pmeng_out_info>(); api->peek(run.get(), &info, r == PMENG_BUSY ? kWaitMs : 0) == 1; ++shows)
            if (api->write(run.get(), &shown) != PMENG_OK) return broke(api->last_error(run.get()));
    }
    return { true, !(others.look() & ms::kLoaded) };
}
// what a trial's film has to leave behind: every row of the ways the engine would run at this size (engine.h TrialsOf)
bool Measured(const pme::TrialKey& k, int64_t since, int runs)
{
    const ms::StoredCosts s = pm::cost_file::Load(); const std::vector<ms::CostKey> rows = k.rows();
    return !rows.empty() && std::all_of(rows.begin(), rows.end(), [&](const ms::CostKey& at) { const ms::Known v = s.of(at, k.driver, {}); return v && Since(v, since) && (runs == 1 || !v.doubt); });
}
std::vector<EngineTrial> All(int64_t since, const Log& log, const pm::trial::Opens&)
{
    std::vector<EngineTrial> all; std::string why;
    if (!pme::ProbeSidecar({}, why)) { log(why); return all; }
    for (const ms::TrialFilm& f : ms::kTrialFilms) for (const pme::TrialKey& k : pme::TrialsOf(f, [since](const std::vector<ms::CostKey>& rows, const std::string& driver) { return Measured({ {}, {}, driver, [&] { return rows; } }, since, 1); })) {
        std::string name = pme::SideEngine() + pm::Printed(" %dx%d %d/%d ", f.w, f.h, f.fpsNum, f.fpsDen) + k.name;
        all.push_back({ std::move(name), [k, since](int runs) { return Measured(k, since, runs); }, [] { return false; },
                        [k, &f, since, &log] { EngineTrial::Did d = Play(f, k.options, log); d.figure = d.figure && Measured(k, since, 1); return d; }, [&log](const std::string& w) { log("not tried again: " + w); } });
    }
    return all;
}
}  // namespace

PUSHMPC_TRIAL_EXPORT int pushmpc_engine_trial(int runs, const char* given, const char* pc, pushmpc_trial_say_fn say) { return pm::trial::Run(runs, given, pc, say, All); }
