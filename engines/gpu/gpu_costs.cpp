// SPDX-License-Identifier: GPL-3.0-or-later
// What the portable GPU engine's pictures cost: its rows in the one store (logic/measure/live_cost.h) and the times of each job, the GPU's own from two
// time stamps on its command buffer and the processor's recording of it. A trial and a film take them the same way (gpu_cost.h: the rule).
#include "engines/gpu/gpu_engine_impl.h"
#include <mutex>
#include <sstream>
#include <type_traits>
#include "../../logic/auto/methods.h"   // UpRowOf
#include "../../platform/store/engine_costs.h"
#include "../grain/front.h"   // never
#include "gpu_grain.h"

namespace pmvs::gpu {

template <class V> static pm::measure::EngineCosts<V>& CostsFor() { static auto* s = new pm::measure::EngineCosts<V>(pm::CostHomeOf(pm::measure::Side::Card)); return *s; }   // never destroyed: an engine may close after the statics
pm::measure::EngineCosts<GpuCalibration>& Costs() { return CostsFor<GpuCalibration>(); }
pm::measure::EngineCosts<EnlargeCost>& EnlargeCosts() { return CostsFor<EnlargeCost>(); }

// raised with every change that could make a card work that failed its trial
static constexpr const char* kPart = "vulkan 2";

pm::measure::EngineKey KeyOf(const DeviceInfo& d, const Config& c)
{
    const Config as;
    std::string level = std::to_string(c.bits) + "bit";
    const auto add = [&](const char* name, auto Config::* v) { if (c.*v != as.*v) { std::ostringstream s; s << '.' << name << '=' << std::conditional_t<std::is_enum_v<std::decay_t<decltype(c.*v)>>, int, std::decay_t<decltype(c.*v)>>(c.*v); level += s.str(); } };
    add("quality", &Config::quality); add("sweeps", &Config::sweeps); add("extended", &Config::extended); add("levels", &Config::levels); add("range", &Config::searchRange);
    add("smoothness", &Config::smoothness); add("blocks", &Config::blockMatcherOnly); add("errorLow", &Config::errorLow); add("errorHigh", &Config::errorHigh); add("importable", &Config::importable);
    add("deviceReadback", &Config::deviceReadback); add("semiPlanar", &Config::semiPlanarOut); add("msb", &Config::msbOut); add("refined", &Config::refined);
    add("boundary", &Config::boundaryPx); add("prefilter", &Config::prefilter); add("lambda", &Config::lambdaScale); add("equiangular", &Config::equiangular); add("merge", &Config::merge);
    add("global", &Config::globalCandidate); add("mergeSpread", &Config::mergeSpread); add("mergeGain", &Config::mergeGain); add("nvofPreset", &Config::nvofPreset); add("nvofInput", &Config::nvofInput);
    add("nvofDense", &Config::nvofDense); add("nvofCost", &Config::nvofCost); add("nvofHybrid", &Config::nvofHybrid); add("nvofMax", &Config::nvofMaxCost); add("hud", &Config::hudLock);
    add("hudFull", &Config::hudFullRange); if (c.upscaler != Upscaler::None) level += ".enlarged";
    if (pm::areas::Any(c.areas.boxes)) level += ".areas";   // that there are some, not where: a moved box costs the same
    return { { d.name, "vulkan", pm::kPortableProvider, level, 0, c.width, c.height, c.width, c.height }, d.driver, kPart };
}
static pm::Upscaler MethodOf(Upscaler u) { return u == Upscaler::Nis ? pm::Upscaler::Nis : pm::Upscaler::Fsr; }
pm::measure::EngineKey EnlargeKeyOf(const DeviceInfo& d, const Config& c)
{
    const Enlarging up = EnlargingOf(c);
    const std::string level = (up.TwoSteps() ? "two." : "") + std::to_string(c.bits) + "bit" + (c.deviceReadback ? ".deviceReadback" : "") + (c.semiPlanarOut ? ".semiPlanar" : "") + (c.msbOut ? ".msb" : "");
    return { { d.name, "vulkan", pm::UpRowOf(MethodOf(up.kind)).method, level, 0, c.width, c.height, c.outWidth, c.outHeight }, d.driver, kPart };
}

// what was measured here; a pair and a made picture of an engine that enlarges: its own, else those of the one that does not; else the card's first estimate, enlarging by the plain picture's
// error there (ByThisCard); a software device (the processor's own speed): nothing known
pm::PortableCosts CostsOf(const DeviceInfo& d, const Config& c)
{
    const bool enlarges = c.upscaler != Upscaler::None; const Config as = Plain(c);
    auto made = Costs().Have(KeyOf(d, c)); if (!made && enlarges) made = Costs().Have(KeyOf(d, as));
    const pm::PortableCosts first = d.cpu ? pm::PortableCosts::Unknown() : FirstCosts(d.vendorId, d.name, c.width, c.height);
    pm::PortableCosts takes = made ? pm::PortableCosts{ made->meMs, made->genMs } : first;
    if (!enlarges) return takes;
    if (const auto is = EnlargeCosts().Stands(EnlargeKeyOf(d, c))) { takes.enlarge = { is->cost.ms, is->reckoned ? portable::kNearOff : 1, is->reckoned, is->reckoned }; return takes; }
    if (d.cpu) return takes;
    const Enlarging up = EnlargingOf(c); if (!made) made = Costs().Near(KeyOf(d, as));
    takes.enlarge = FirstEnlarge(d.vendorId, d.name, { uint32_t(c.width), uint32_t(c.height) }, { uint32_t(c.outWidth), uint32_t(c.outHeight) }, MethodOf(up.kind), up.via);
    if (made) takes.enlarge = ByThisCard(takes.enlarge, first, *made);
    return takes;
}

pm::PortableAsk AskOf(const Config& c, const pm::PortableCosts& takes)
{
    pm::PortableAsk a = *c.film; if (a.facts.pairMs > 0) a.facts.enlarge = takes.enlarge; else a.facts.Take(takes);
    return a;
}

// what grain removal and putting it back take of this card, before the engine opens them (GrainOpen): the plan makes room for them first, they are the user's own
static pm::GrainMs GrainAhead(const DeviceInfo& d, const Config& c)
{
    std::string no; pm::GrainMs g; if (!c.grain.on) g.ms = c.grain.inFront;
    else if (*pm::grain::StreamFront::never(c.grain, uint32_t(c.width), uint32_t(c.height), no).kind) return g;   // it runs nowhere, so nothing goes back either
    else g = GrainOn(d, c.width, c.height, c.grain, no);
    if (c.grain.back) g.back = BackOn(d, c.outWidth, c.outHeight, c.grain, g.ms, no);
    return g;
}
static struct { std::mutex lock; LeftOut of; } g_leftOut;
static pm::measure::CostKey LeftKey(pm::measure::EngineKey k, const Config& c) { k.at.times = int(std::lround(c.film->facts.fps)); return k.at; }   // of films of that rate alone: what a faster one had no time for says nothing of a slower one
// The plan's answer for a film with that enlarging (c: as Configure has it before anything is made): Auto's, whether it stays; the user's own, whether the film is in time with it, its count
// making room. asked: the plan had a film to judge by. left: ms for each shown picture beside the rest
struct Judged { bool fits = false, asked = false, refused = false; pm::EnlargeMs takes; double left = 0; int shown = 1; };
static Judged Judge(const DeviceInfo& d, const Config& c)
{
    Judged r; const pm::measure::EngineKey key = EnlargeKeyOf(d, c);
    if (r.refused = EnlargeCosts().Out(key); r.refused || !c.film) return r;
    pm::PortableCosts takes = CostsOf(d, c); takes.grain = GrainAhead(d, c); takes.enlarge.mayGo = c.byAuto;
    if (c.byAuto) { const std::lock_guard<std::mutex> lk(g_leftOut.lock); takes.enlarge.spare = g_leftOut.of.Spare(LeftKey(key, c)); }
    r.asked = true; r.takes = takes.enlarge; if (!(r.takes.ms > 0)) { r.fits = true; return r; }   // nothing known: as it is
    const pm::PortablePlan p = pm::DecidePortable(AskOf(c, takes)); const double all = r.takes.ms * p.shown, rest = std::max(0.0, p.costMs - all);
    r.shown = p.shown; r.fits = c.byAuto ? p.enlarges : rest + all <= p.budgetMs; r.left = c.byAuto ? p.leftMs : std::max(0.0, p.budgetMs - rest) / p.shown;
    return r;
}
bool Enlarges(const DeviceInfo& d, const Config& c) { return c.upscaler != Upscaler::None && (!c.byAuto || Judge(d, c).fits); }

void Engine::Impl::FitEnlarging()
{
    if (cfg.upscaler == Upscaler::None) return;
    const Judged is = Judge(ctx->Info(), cfg);
    if (is.asked && cfg.byAuto) { const std::lock_guard<std::mutex> lk(g_leftOut.lock); g_leftOut.of.Now(LeftKey(EnlargeKeyOf(ctx->Info(), cfg), cfg), !is.fits); }
    if (is.fits || (!cfg.byAuto && !is.asked && !is.refused)) return;
    std::string why = "nobody says which film it is for";
    if (is.refused) why = "this card made no enlarged picture each time it was measured here; it is tried again with another driver or version, or by Measure again";
    else if (is.asked) why = pm::Printed("this card needs about %.1f ms for each picture of %dx%d (%s), this film leaves %.1f ms", is.takes.ms, outW, outH,
                                         !is.takes.guess ? "measured here" : is.takes.here ? "estimated from what other pictures took here" : "estimated, nothing was measured here yet", is.left)
                           + (is.shown > 1 ? pm::Printed(" for each of %d", is.shown) : "");
    if (cfg.byAuto) { enlarging = {}; enlarging.words = "enlarging left out: " + why; cfg = Plain(cfg); outW = cfg.width; outH = cfg.height; }
    else enlarging.words += (enlarging.words.empty() ? "" : "; ") + std::string("enlarging stays as you set it, expect dropped frames: ") + why;
    enlarging.takes = is.takes.ms; enlarging.left = is.left;
}

pm::grain::Home HomeOf(const DeviceInfo& d) { return { d.name, d.driver, "vulkan", pm::measure::Side::Card }; }
static pm::GrainMs Takes(const DeviceInfo& d, const pm::grain::Question& q, const pm::grain::Wish& wish, std::string& why)
{
    const std::wstring name(d.name.begin(), d.name.end()); const pm::grain::Takes t = pm::grain::TakesOn(HomeOf(d), pm::cost_file::Load(), pm::Costs(pm::FirstCostsOf(name, pm::FamilyOf(d.vendorId, name))), q, wish, why);
    return t.known || !d.cpu ? t.of : pm::GrainMs{};
}
pm::GrainMs GrainOn(const DeviceInfo& d, int w, int h, const pm::grain::Wish& wish, std::string& why) { return Takes(d, { w, h }, wish, why); }
pm::GrainMs::Back BackOn(const DeviceInfo& d, int w, int h, const pm::grain::Wish& wish, double removal, std::string& why) { const pm::GrainMs t = Takes(d, { w, h, removal }, wish, why); return { t.ms, t.off, t.processor }; }

bool Engine::Impl::MakeStamps(std::string& err)
{
    const uint32_t bits = ctx->TimestampBits();
    if (!bits) return true;   // a queue without time stamps: SeeDone
    VkQueryPoolCreateInfo ci{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    ci.queryType = VK_QUERY_TYPE_TIMESTAMP; ci.queryCount = uint32_t(jobs.size()) * 2;
    if (vkCreateQueryPool(ctx->Dev(), &ci, nullptr, &stamps) != VK_SUCCESS) { err = "vkCreateQueryPool failed"; return false; }
    stampMask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
    stampMs = double(ctx->Limits().timestampPeriod) / 1e6;
    return true;
}

// A queue whose stamps do not tell when a job began, or that has none: a job's wall time, from its hand-over (or the end of the jobs before it) to the look
// that found it done; jobs found done by one look share its time
void Engine::Impl::SeeDone(uint64_t v)
{
    if (stamps && ctx->Info().stampsBegin) return;
    const double now = pm::MonoMs();
    double from = now;
    std::vector<Job*> done;
    for (Job& j : jobs) if (j.open && j.wallMs < 0 && j.value <= v) { done.push_back(&j); from = std::min(from, j.sentMs); }
    for (Job* j : done) j->wallMs = (now - std::max(from, doneMs)) / double(done.size());
    if (!done.empty()) doneMs = now;
}

// Each stamp is written when all work before it on the queue is done, so a job's time holds no waiting for the jobs before it; a job after the
// optical flow counts from the end of the job before it: the flow runs between the two. Where the first stamp tells no beginning a job took at most the time
// since the end of the one before, for they run one after the other, and at most its wall time: the shorter one counts
void Engine::Impl::ReadTimes(Job& j)
{
    if (!std::exchange(j.open, false)) return;
    double ms = j.wallMs;
    if (stamps) {
        const bool begins = ctx->Info().stampsBegin; uint64_t t[2] = {};
        const bool told = vkGetQueryPoolResults(ctx->Dev(), stamps, uint32_t(&j - jobs.data()) * 2, 2, sizeof(t), t, sizeof(t[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
        if (!told && begins) { partMs = partHostMs = 0; return; }
        if (told) {
            const uint64_t from = j.after || !begins ? stampEnd : t[0] & stampMask;
            stampEnd = t[1] & stampMask;
            const double span = double((stampEnd - from) & stampMask) * stampMs;
            ms = begins ? span : std::min(ms, span);
        }
    }
    if (j.stage == Job::kNothing) return;
    partMs += ms; partHostMs += j.hostMs;
    if (j.part) return;
    if (j.stage == Job::kGrain) GrainTook(partMs);
    else if (j.stage == Job::kLay) BackTook(partMs);
    else if (j.stage == Job::kEnlarge) { CountEnlarging(EnlargeCost::Enlarge, partMs, j.trial); CountEnlarging(EnlargeCost::Host + EnlargeCost::Enlarge, partHostMs, j.trial); }
    else { Count(j.stage, partMs, j.trial); Count(GpuCalibration::Host + j.stage, partHostMs, j.trial); }
    partMs = partHostMs = 0;
}

void Engine::Impl::EndFilm()
{
    SeeDone(value);
    ReadAll();
    film.reset(); enlarged.reset();
    if (stamps) vkDestroyQueryPool(ctx->Dev(), stamps, nullptr);
    stamps = VK_NULL_HANDLE;
    partMs = partHostMs = 0;
}

template <class V> V Engine::Impl::TrialOf(std::string& err)
{
    const bool done = WaitValue(value, err);
    if (done) ReadAll();
    const V c = pm::measure::CostOf<V>(trialTimes, done ? 1 : SIZE_MAX, pm::Mono100ns()).cost;
    trialTimes.clear();
    return c;
}
GpuCalibration Engine::TrialCost(std::string& err) { return m->TrialOf<GpuCalibration>(err); }
EnlargeCost Engine::EnlargeTrialCost(std::string& err) { return m->TrialOf<EnlargeCost>(err); }

}  // namespace pmvs::gpu
