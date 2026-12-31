// tests/support/grain_slow.h: grain removal judged. A plan takes it off only by what three quiet films with this driver measured (plan_costs.h Judged): one film's figure in the store
// becomes three here
#pragma once
#include <algorithm>
#include <string>
#include "../../base/rows.h"
#include "../../engines/gpu/programs.h"   // kGrainShaders
#include "../../logic/auto/learned_costs.h"
#include "../../platform/os/cpu_name.h"
#include "../../platform/store/engine_costs.h"

namespace pm::test {
// the version of who takes it out there: a figure of another one is no verdict
inline const char* GrainVersion(std::string_view engine) { return engine == "vulkan" ? pmvs::gpu::kGrainShaders : ""; }
// method: removal's, or kGrainBack. ms: what each of them measured; 0: what the one there did. How many there are then; 0: no film has measured it here
inline int GrainFilms(const std::string& driver, double ms = 0, const char* method = learned::kGrain)
{
    measure::StoredCosts more; int films = 0;
    cost_file::Load().each([&](const measure::CostKey& k, const measure::Known& v) {
        const int64_t last = std::max(v.at, v.ran.empty() ? v.at : *std::max_element(v.ran.begin(), v.ran.end()));   // the store keeps the newest
        for (int i = 1; v && k.method == method && i <= int(measure::kFilmsKept); ++i, ++films)
            more.put(k, { .at = last + i, .ms = ms > 0 ? ms : v.ms, .pictures = v.pictures, .driver = driver, .version = GrainVersion(k.engine) }, measure::kWatched); }, driver);
    return films && cost_file::Add(more) != StoreSave::Failed ? films : 0;
}
// three films that took ms a picture there, from the time `at` on (method: as above)
inline bool GrainFilmsOn(const std::string& who, const char* engine, const std::string& driver, int64_t at, int w, int h, double ms, const char* method = learned::kGrain)
{
    measure::StoredCosts more;
    for (int i = 1; i <= int(measure::kFilmsKept); ++i) more.put({ who, engine, method, "", 0, w, h, w, h }, { .at = at + i, .ms = ms, .pictures = 240, .driver = driver, .version = GrainVersion(engine) }, measure::kWatched);
    return cost_file::Add(more) != StoreSave::Failed;
}
// ... on this processor, by its rows of that version
inline bool GrainFilmsHere(const char* rows, int64_t at, int w, int h, double ms, int threads = 0, const char* method = learned::kGrain) { return GrainFilmsOn(platform::CpuName() + " | " + std::to_string(RowThreads(threads)), "processor", rows, at, w, h, ms, method); }
}  // namespace pm::test
