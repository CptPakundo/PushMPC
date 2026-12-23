// engines/portable/portable_grain.h: what film grain removal takes on one piece of hardware, for whoever takes it out (the one place of its figures and its verdict), and removal
// on the processor itself: the reference (engines/grain/reference.h), its rows over the threads the processor's engine runs on, behind the front stage every engine shares
// (engines/grain/front.h). Who opens it: engines/gpu/grain_front.h.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include "../grain/front.h"
#include "../../logic/auto/plan_costs.h"       // Costs: the first estimates
#include "../../logic/auto/portable_costs.h"   // GrainMs
#include "../../logic/measure/live_cost.h"     // FilmRows

namespace pmvs {

// what takes the grain out, as the one store names it (cost_store.h CostKey)
struct GrainHome { std::string name, driver; const char* engine; pm::measure::Side side; };
struct GrainTakes { pm::GrainMs of; bool known = false; };   // known: films of this size measured it here
// What it takes there for a source picture of that size: measured here, else a first estimate. first: the table's estimates; here: a figure this machine gives at the open, in their
// place, and the only estimate that is a verdict. why: not "" where it does not fit the wish's film (plan_costs.h GrainFits): it stays off, and these are the words
GrainTakes GrainOn(const GrainHome& home, pm::Costs first, int w, int h, const pm::grain::Wish& wish, std::string& why, const std::function<double()>& here = {});
// what the centres of one film take, in the one store under the name every plan reads (learned_costs.h kGrain), whoever makes the pictures behind it. wall: only the wall's time of them is known
class GrainFilm {
public:
    GrainFilm(const GrainHome& home, int w, int h, bool wall);
    void add(double ms);
    double ms() const;   // the median of the last ones; 0: none
private:
    pm::measure::FilmRows film_; pm::measure::Times<64> last_;
};

namespace portable {

// ... on this processor with as many threads as the wish says
pm::GrainMs GrainOn(int w, int h, const pm::grain::Wish& wish, std::string& why);
// the front stage's Remover on it; null with the reason: it does not fit the film
std::unique_ptr<pm::grain::Remover> OpenGrain(uint32_t w, uint32_t h, const pm::grain::Storage& store, const pm::grain::Wish& wish, std::string& why);

}  // namespace portable
}  // namespace pmvs
