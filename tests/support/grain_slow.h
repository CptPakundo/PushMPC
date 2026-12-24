// tests/support/grain_slow.h: grain removal judged. A plan takes it off only by what three quiet films with this driver measured (plan_costs.h Judged): one film's figure in the store
// becomes three here
#pragma once
#include <algorithm>
#include <string>
#include "../../logic/auto/learned_costs.h"
#include "../../platform/store/engine_costs.h"

namespace pm::test {
// method: removal's, or kGrainBack. ms: what each of them measured; 0: what the one there did. How many there are then; 0: no film has measured it here
inline int GrainFilms(const std::string& driver, double ms = 0, const char* method = learned::kGrain)
{
    measure::StoredCosts more; int films = 0;
    cost_file::Load().each([&](const measure::CostKey& k, const measure::Known& v) {
        const int64_t last = std::max(v.at, v.ran.empty() ? v.at : *std::max_element(v.ran.begin(), v.ran.end()));   // the store keeps the newest
        for (int i = 1; v && k.method == method && i <= int(measure::kFilmsKept); ++i, ++films)
            more.put(k, { .at = last + i, .ms = ms > 0 ? ms : v.ms, .pictures = v.pictures, .driver = driver }, measure::kWatched); }, driver);
    return films && cost_file::Add(more) != StoreSave::Failed ? films : 0;
}
}  // namespace pm::test
