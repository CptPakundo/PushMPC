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
#include "engines/gpu/programs.h"   // kShaders

namespace pmvs::gpu {

template <class V> static pm::measure::EngineCosts<V>& CostsFor() { static auto* s = new pm::measure::EngineCosts<V>(pm::CostHomeOf(pm::measure::Side::Card)); return *s; }   // never destroyed: an engine may close after the statics
pm::measure::EngineCosts<GpuCalibration>& Costs() { return CostsFor<GpuCalibration>(); }
pm::measure::EngineCosts<EnlargeCost>& EnlargeCosts() { return CostsFor<EnlargeCost>(); }
pm::measure::EngineCosts<CurveCost>& CurveCosts() { return CostsFor<CurveCost>(); }

// the engine's version in every figure and refusal: the shaders' own, and a number raised with every other change that could make a card work that failed its trial
std::string EngineVersion() { return std::string("vulkan 2 ") + kShaders; }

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
    add("hudFull", &Config::hudFullRange); if (c.upscaler != Upscaler::None) level += ".enlarged"; if (c.hdr || c.seen) level += ".hdr";   // drawn on the card first
    if (pm::areas::Any(c.areas.boxes)) level += ".areas";   // that there are some, not where: a moved box costs the same
    return { { d.name, "vulkan", pm::kPortableProvider, level, 0, c.width, c.height, c.width, c.height }, d.driver, EngineVersion() };
}
static pm::Upscaler MethodOf(Upscaler u) { return u == Upscaler::Nis ? pm::Upscaler::Nis : pm::Upscaler::Fsr; }
pm::measure::EngineKey EnlargeKeyOf(const DeviceInfo& d, const Config& c)
{
    const Enlarging up = EnlargingOf(c);
    const std::string level = (up.TwoSteps() ? "two." : "") + std::to_string(c.bits) + "bit" + (c.deviceReadback ? ".deviceReadback" : "") + (c.semiPlanarOut ? ".semiPlanar" : "") + (c.msbOut ? ".msb" : "") + (c.hdr || c.seen ? ".hdr" : "");
    return { { d.name, "vulkan", pm::UpRowOf(MethodOf(up.kind)).method, level, 0, c.width, c.height, c.outWidth, c.outHeight }, d.driver, EngineVersion() };
}

pm::measure::EngineKey CurveKeyOf(const DeviceInfo& d, const Config& c)
{
    const int w = c.outWidth > 0 ? c.outWidth : c.width, h = c.outHeight > 0 ? c.outHeight : c.height;
    return { { d.name, "vulkan", c.hdr ? "push.curve" : "push.vision", std::to_string(c.bits) + "bit" + (c.hdr && c.seen ? ".seen" : "") + (c.deviceReadback ? ".deviceReadback" : "") + (c.semiPlanarOut ? ".semiPlanar" : ""), 0, w, h, w, h }, d.driver, EngineVersion() };
}

// what was measured here; a pair and a made picture of an engine that enlarges, or that shows its film in HDR: its own, else those of the one that does not; else the card's first estimate, enlarging by the plain picture's
// error there (ByThisCard); a software device (the processor's own speed): nothing known
pm::PortableCosts CostsOf(const DeviceInfo& d, const Config& c)
{
    const bool enlarges = c.upscaler != Upscaler::None; const Config as = Plain(c);
    const auto dark = [](Config x) { x.hdr.reset(); x.seen.reset(); return x; };
    auto made = Costs().Have(KeyOf(d, c)); for (const Config& like : { dark(c), PlainSize(c), as }) if (!made) made = Costs().Have(KeyOf(d, like));
    const pm::PortableCosts first = d.cpu ? pm::PortableCosts::Unknown() : FirstCosts(d.vendorId, d.name, c.width, c.height);
    pm::PortableCosts takes = made ? pm::PortableCosts{ made->meMs, made->genMs } : first;
    // the last step: HDR, the assist, or both in one pass, where the assist takes what the pass takes more with it
    const auto last = [&](const Config& like) {
        if (const auto is = CurveCosts().Stands(CurveKeyOf(d, like))) return pm::ShownMs{ is->cost.ms, is->reckoned ? portable::kNearOff : 1, is->reckoned, is->reckoned };
        if (d.cpu) return pm::ShownMs{};
        pm::ShownMs is = FirstLast(d.vendorId, d.name, enlarges ? pm::Extent{ uint32_t(c.outWidth), uint32_t(c.outHeight) } : pm::Extent{ uint32_t(c.width), uint32_t(c.height) }, c.deviceReadback, like.hdr.has_value(), like.seen.has_value());
        return made && !enlarges ? ByThisCard(is, first, *made) : is;
    };
    Config plain = c; plain.seen.reset(); if (c.hdr) takes.each.hdr = last(plain);
    if (c.seen) { takes.each.vision = last(c); if (c.hdr) takes.each.vision.ms = std::max(0.0, takes.each.vision.ms - takes.each.hdr.ms); }
    if (!enlarges) return takes;
    if (const auto is = EnlargeCosts().Stands(EnlargeKeyOf(d, c))) { takes.each.enlarge = { is->cost.ms, is->reckoned ? portable::kNearOff : 1, is->reckoned, is->reckoned }; return takes; }
    if (d.cpu) return takes;
    const Enlarging up = EnlargingOf(c); if (!made) made = Costs().Near(KeyOf(d, as));
    takes.each.enlarge = FirstEnlarge(d.vendorId, d.name, { uint32_t(c.width), uint32_t(c.height) }, { uint32_t(c.outWidth), uint32_t(c.outHeight) }, MethodOf(up.kind), up.via);
    if (made) takes.each.enlarge = ByThisCard(takes.each.enlarge, first, *made);
    return takes;
}

pm::PortableAsk AskOf(const Config& c, const pm::PortableCosts& takes)
{
    pm::PortableAsk a = *c.film; if (a.facts.pairMs > 0) a.facts.each = takes.each; else a.facts.Take(takes);
    return a;
}

// what grain removal and putting it back take of this card, before the engine opens them (GrainOpen): the plan makes room for them first where they are the user's own; what a default switched on runs in what HDR leaves
pm::grain::ShownAs LightOf(const DeviceInfo& d, const Config& c)
{
    if (!c.hdr && !c.seen) return pm::grain::ShownAs::Films();
    const pm::ShownSteps each = CostsOf(d, c).each; double ms = 0; for (const pm::ShownMs& is : { each.hdr, each.vision }) ms += is.guess ? is.ms / is.off : is.ms;
    return c.hdr ? pm::grain::ShownAs::Hdr(ms) : pm::grain::ShownAs::Seen(ms);   // a guess at its most favourable, as the plan judges HDR itself
}
pm::grain::Wish GrainWish(const DeviceInfo& d, const Config& c) { pm::grain::Wish w = c.grain; w.before = LightOf(d, c).ms(); return w; }
static pm::GrainMs GrainAhead(const DeviceInfo& d, const Config& c)
{
    const pm::grain::Wish wish = GrainWish(d, c); std::string no; pm::GrainMs g; if (!wish.on) { g.ms = wish.inFront; g.byHand = wish.byHand; }
    else if (*pm::grain::StreamFront::never(wish, uint32_t(c.width), uint32_t(c.height), no).kind) return g;   // it runs nowhere, so nothing goes back either
    else g = GrainOn(d, c.width, c.height, wish, no);
    if (wish.back) g.back = BackOn(d, c.outWidth, c.outHeight, wish, g.ms, no);
    return g;
}
static struct { std::mutex lock; LeftOut of; } g_leftOut;
static pm::measure::CostKey LeftKey(pm::measure::EngineKey k, const Config& c) { k.at.times = int(std::lround(c.film->facts.fps)); return k.at; }   // of films of that rate alone: what a faster one had no time for says nothing of a slower one
// The plan's answer for a film with that enlarging (c: as Configure has it before anything is made): Auto's, whether it stays; the user's own, whether the film is in time with it, its count
// making room. asked: the plan had a film to judge by. left: ms for each shown picture beside the rest
// spare: the share of the budget that has to stay free where it went before
struct Judged { bool fits = false, asked = false, refused = false; pm::ShownMs takes; double left = 0; int shown = 1;
    // why it does not fit; thing: what no picture of it came of
    std::string why(const char* thing, int w, int h) const
    {
        if (refused) return std::string("this card made no ") + thing + " picture each time it was measured here; it is tried again with another driver or version, or by Measure again";
        if (!asked) return "nobody says which film it is for";
        return pm::Printed("this card needs about %.1f ms for each picture of %dx%d (%s), this film leaves %.1f ms", takes.ms, w, h,
                           !takes.guess ? "measured here" : takes.here ? "estimated from what other pictures took here" : "estimated, nothing was measured here yet", left) + (shown > 1 ? pm::Printed(" for each of %d", shown) : "");
    }
};
static double SpareOf(const pm::measure::EngineKey& key, const Config& c) { const std::lock_guard<std::mutex> lk(g_leftOut.lock); return g_leftOut.of.Spare(LeftKey(key, c)); }
static void Went(const pm::measure::EngineKey& key, const Config& c, bool gone) { const std::lock_guard<std::mutex> lk(g_leftOut.lock); g_leftOut.of.Now(LeftKey(key, c), gone); }
static pm::PortableCosts TakesFor(const DeviceInfo& d, const Config& c)   // with what the plan may leave out of it
{
    pm::PortableCosts t = CostsOf(d, c); t.grain = GrainAhead(d, c); t.each.enlarge.mayGo = c.byAuto; t.each.hdr.mayGo = c.hdrMayGo;
    if (c.byAuto && c.upscaler != Upscaler::None) t.each.enlarge.spare = SpareOf(EnlargeKeyOf(d, c), c); if (c.hdrMayGo && c.hdr) t.each.hdr.spare = SpareOf(CurveKeyOf(d, c), c);
    return t;
}
static Judged Judge(const DeviceInfo& d, const Config& c, bool refused, pm::ShownMs pm::ShownSteps::*is, pm::ShownStep pm::ShownPlan::*step)
{
    Judged r; if (r.refused = refused; refused || !c.film) return r;
    const pm::PortableCosts takes = TakesFor(d, c); r.asked = true; r.takes = takes.each.*is; if (!(r.takes.ms > 0)) { r.fits = true; return r; }   // nothing known: as it is
    const pm::PortablePlan p = pm::DecidePortable(AskOf(c, takes)); const pm::ShownStep& said = p.each.*step; r.fits = said.on && said.fits; r.left = said.leftMs; r.shown = said.of;
    return r;
}
static Judged JudgeEnlarging(const DeviceInfo& d, const Config& c) { return Judge(d, c, EnlargeCosts().Out(EnlargeKeyOf(d, c)), &pm::ShownSteps::enlarge, &pm::ShownPlan::enlarge); }
// ... and HDR, by the least the engine can do beside it: Auto's enlarging goes first
// the assist, by the least the engine can do beside it: what Auto chose goes first, enlarging and HDR
static Judged JudgeVision(const DeviceInfo& d, const Config& as) { Config c = as.byAuto ? PlainSize(as) : as; if (c.hdrMayGo) c.hdr.reset(); return Judge(d, c, CurveCosts().Out(CurveKeyOf(d, c)), &pm::ShownSteps::vision, &pm::ShownPlan::vision); }
static Judged JudgeHdr(const DeviceInfo& d, const Config& as) { const Config c = as.byAuto ? PlainSize(as) : as; return Judge(d, c, CurveCosts().Out(CurveKeyOf(d, c)), &pm::ShownSteps::hdr, &pm::ShownPlan::hdr); }
bool Enlarges(const DeviceInfo& d, const Config& c) { return c.upscaler != Upscaler::None && (!c.byAuto || JudgeEnlarging(d, c).fits); }

void Engine::Impl::Fit()
{
    lighting = seeing = {};
    if (cfg.seen) {
        const Judged is = JudgeVision(ctx->Info(), cfg); if (!is.fits && (is.asked || is.refused)) {
            const std::string why = is.why("assisted", cfg.byAuto ? cfg.width : outW, cfg.byAuto ? cfg.height : outH);   // the user switched it on: only a card that makes no such picture goes without
            seeing = { "Colour vision assist " + (is.refused ? "left out: " + why : pm::live::StaysWords(why)), { pm::settings::kTable[pm::settings::kRow_colourVision].key, is.refused ? "other" : pm::live::kStays, is.takes.ms, is.left } }; if (is.refused) cfg.seen.reset();
        }
    }
    if (cfg.hdr) {
        const Judged is = JudgeHdr(ctx->Info(), cfg); if (is.asked && cfg.hdrMayGo) Went(CurveKeyOf(ctx->Info(), cfg.byAuto ? PlainSize(cfg) : cfg), cfg, !is.fits);
        if (!is.fits && (is.asked || is.refused)) {
            const std::string why = is.why("HDR", cfg.byAuto ? cfg.width : outW, cfg.byAuto ? cfg.height : outH);
            if (cfg.hdrMayGo) { cfg.hdr.reset(); lighting = { "SDR to HDR left out: " + why, { "", is.refused ? "other" : "slow", is.takes.ms, is.left } }; }
            else lighting.words = "SDR to HDR stays as you set it, expect dropped frames: " + why;
        }
    }
    if (cfg.upscaler == Upscaler::None) return;
    const Judged is = JudgeEnlarging(ctx->Info(), cfg);
    if (is.asked && cfg.byAuto) Went(EnlargeKeyOf(ctx->Info(), cfg), cfg, !is.fits);
    if (is.fits || (!cfg.byAuto && !is.asked && !is.refused)) return;
    const std::string why = is.why("enlarged", outW, outH);
    if (cfg.byAuto) { enlarging = {}; enlarging.words = "enlarging left out: " + why; cfg = PlainSize(cfg); outW = cfg.width; outH = cfg.height; }
    else enlarging.words += (enlarging.words.empty() ? "" : "; ") + std::string("enlarging stays as you set it, expect dropped frames: ") + why;
    enlarging.takes = is.takes.ms; enlarging.left = is.left; if (cfg.byAuto) enlarging.lack.why = is.asked && !is.refused ? "slow" : "other", enlarging.lack.takes = is.takes.ms, enlarging.lack.left = is.left;
}

pm::grain::Home HomeOf(const DeviceInfo& d) { return { d.name, d.driver, "vulkan", pm::measure::Side::Card, kGrainShaders }; }
static pm::GrainMs Takes(const DeviceInfo& d, const pm::grain::Question& q, const pm::grain::Wish& wish, std::string& why)
{
    const std::wstring name(d.name.begin(), d.name.end()); const pm::grain::Takes t = pm::grain::TakesOn(HomeOf(d), pm::cost_file::Load(), pm::Costs(pm::FirstCostsOf(name, pm::FamilyOf(d.vendorId, name))), q, wish, why);
    return t.known || !d.cpu ? t.of : pm::GrainMs{};
}
pm::GrainMs GrainOn(const DeviceInfo& d, int w, int h, const pm::grain::Wish& wish, std::string& why) { return Takes(d, { w, h }, wish, why); }
pm::GrainMs::Back BackOn(const DeviceInfo& d, int w, int h, const pm::grain::Wish& wish, double removal, std::string& why) { const pm::GrainMs t = Takes(d, { w, h, pm::grain::What::Back, removal }, wish, why); return { t.ms, t.off, t.processor }; }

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
    else if (j.stage == Job::kCurve) { Time<CurveCost>(curved, CurveCost::Curve, partMs, j.trial); Time<CurveCost>(curved, CurveCost::Host, partHostMs, j.trial); }
    else { Count(j.stage, partMs, j.trial); Count(GpuCalibration::Host + j.stage, partHostMs, j.trial); }
    partMs = partHostMs = 0;
}

void Engine::Impl::EndFilm()
{
    SeeDone(value);
    ReadAll();
    film.reset(); enlarged.reset(); curved.reset();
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
CurveCost Engine::CurveTrialCost(std::string& err) { return m->TrialOf<CurveCost>(err); }

}  // namespace pmvs::gpu
