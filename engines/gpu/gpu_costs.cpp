// SPDX-License-Identifier: GPL-3.0-or-later
// What the portable GPU engine's pictures cost: its rows in the one store (logic/measure/live_cost.h) and the times of each job, the GPU's own from two
// time stamps on its command buffer and the processor's recording of it. A trial and a film take them the same way (gpu_cost.h: the rule).
#include "engines/gpu/gpu_engine_impl.h"
#include <sstream>
#include <type_traits>
#include "../../logic/auto/portable_k.h"   // kPortableProvider
#include "../../platform/store/engine_costs.h"
#include "gpu_grain.h"

namespace pmvs::gpu {

pm::measure::EngineCosts<GpuCalibration>& Costs() { static auto* s = new pm::measure::EngineCosts<GpuCalibration>(pm::CostHomeOf(pm::measure::Side::Card)); return *s; }   // never destroyed: an engine may close after the statics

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
    add("hudFull", &Config::hudFullRange); add("upscaler", &Config::upscaler); add("sharpness", &Config::sharpness); add("twoSteps", &Config::twoSteps);
    if (pm::areas::Any(c.areas.boxes)) level += ".areas";   // that there are some, not where: a moved box costs the same
    const int w = c.outWidth ? c.outWidth : c.width, h = c.outHeight ? c.outHeight : c.height;
    return { { d.name, "vulkan", pm::kPortableProvider, level, 0, c.width, c.height, w, h }, d.driver, kPart };
}

static constexpr const char* kGrainEngine = "vulkan";   // CostKey.engine: the one stage, inside the Vulkan engine and in front of the others
pm::GrainMs GrainOn(const DeviceInfo& d, int w, int h, const pm::grain::Wish& wish, std::string& why)
{
    const std::wstring name(d.name.begin(), d.name.end());
    pm::Costs c(pm::FirstCostsOf(name, pm::FamilyOf(d.vendorId, name))); pm::learned::Load(pm::cost_file::Load(), { d.name, d.driver, kGrainEngine }, c);
    const bool known = pm::GrainMeasured(c, uint32_t(w), uint32_t(h)); const double ms = pm::GrainCost(c, uint32_t(w), uint32_t(h)), may = wish.fps > 0 ? 1000.0 / wish.fps * pm::policy::NumberOf(pm::policy::OrderOf(wish.preset).policy, pm::policy::Num::Share) : 0;
    if (may > 0 && !pm::GrainFits(ms, pm::GrainJudged(c, uint32_t(w), uint32_t(h)), may)) { why = pm::Printed("too slow here: %.1f ms a picture, %.1f ms are left for it", ms, may); return {}; }
    return known ? pm::GrainMs{ ms, 1 } : d.cpu ? pm::GrainMs{} : pm::GrainMs{ ms, c.off[size_t(pm::costs::Id::Grain4k)] };
}
GrainFilm::GrainFilm(const DeviceInfo& d, int w, int h, bool wall)
    : film_(pm::CostHomeOf(pm::measure::Side::Card), d.driver, { { { pm::measure::element::Grain }, { d.name, kGrainEngine, pm::learned::kGrain, "", 0, w, h, w, h } } }, wall) {}
void GrainFilm::add(double ms) { film_.Add(pm::measure::element::Grain, ms); last_.add(ms, pm::Mono100ns()); }
double GrainFilm::ms() const { return last_.empty() ? 0 : last_.pct(0.5, pm::Mono100ns()); }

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
    else { Count(j.stage, partMs, j.trial); Count(GpuCalibration::Host + j.stage, partHostMs, j.trial); }
    partMs = partHostMs = 0;
}

void Engine::Impl::EndFilm()
{
    SeeDone(value);
    ReadAll();
    film.reset();
    if (stamps) vkDestroyQueryPool(ctx->Dev(), stamps, nullptr);
    stamps = VK_NULL_HANDLE;
    partMs = partHostMs = 0;
}

GpuCalibration Engine::TrialCost(std::string& err)
{
    const bool done = m->WaitValue(m->value, err);
    if (done) m->ReadAll();
    const GpuCalibration c = pm::measure::CostOf<GpuCalibration>(m->trialTimes, done ? 1 : SIZE_MAX, pm::Mono100ns()).cost;
    m->trialTimes.clear();
    return c;
}

}  // namespace pmvs::gpu
