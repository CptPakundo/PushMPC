// engines/grain/cost.h: what a step over a film's pictures takes on one piece of hardware, whoever does it there: film grain removal, putting the grain back, and Colour vision assist on the processor: the one place of their figures and of their verdict. The processor's own:
// engines/portable/portable_grain.h; a card's: engines/gpu/gpu_costs.cpp. No system in it: the store comes in.
#pragma once
#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include "../../base/clock.h"
#include "../../logic/auto/learned_costs.h"
#include "../../logic/auto/plan_costs.h"       // Costs: the first estimates
#include "../../logic/auto/plan_types.h"       // kFilmFps
#include "../../logic/auto/portable_costs.h"   // GrainMs
#include "../../logic/measure/live_cost.h"     // FilmRows
#include "../../logic/number.h"                // Printed
#include "wish.h"

namespace pm::grain {

// what takes the grain out, as the one store names it (cost_store.h CostKey)
struct Home { std::string name, driver; const char* engine; measure::Side side; std::string version = {}; };   // version: the program's, where the driver does not name it
struct Takes { GrainMs of; bool known = false; };   // known: films of this size measured it here
// What it takes there for a source picture of that size: measured here (store), else a first estimate. c: the table's estimates; here(ms it may take): a figure this machine gives at the open,
// in their place, and the only estimate that is a verdict: it decides until three films have (Judged), so a film is never slowed down to find that out. why: not "" where it does not fit the wish's film (plan_costs.h GrainFits): it stays off, and these are the words
// what: Back (the wish's `back`) and Seen are over a finished picture of w x h; beside: what the user's other steps take of this hardware for the same picture already
enum class What { Removal, Back, Seen };
struct Question { int w, h; What what = What::Removal; double beside = 0; };
// what a film of that rate leaves for it of a picture's time, by the user's preset
inline double MayTake(double fps, const std::string& preset) { return 1000.0 / (fps > 0 ? fps : kFilmFps) * policy::NumberOf(policy::OrderOf(preset).policy, policy::Num::Share); }
inline double Before(const Home& home, const Wish& wish) { return wish.byHand ? 0 : home.side == measure::Side::Processor ? wish.beforeOwn : wish.before; }   // of this hardware's time
inline Takes AskedNow(const Home& home, const measure::StoredCosts& store, Costs c, const Question& q, const Wish& wish, std::string& why, const std::function<double(double)>& here)
{
    learned::Load(store, { home.name, home.driver, home.engine, home.version }, c);
    const Costs::Sized& s = q.what == What::Back ? c.grainBack : q.what == What::Seen ? c.seen : c.grain; const costs::Id by4k = q.what == What::Back ? costs::Id::Itm4k : q.what == What::Seen ? costs::Id::Vision4k : costs::Id::Grain4k; const uint32_t w = uint32_t(q.w), h = uint32_t(q.h); const bool known = Measured(s, w, h), judged = Judged(s, w, h);
    const double may = std::max(0.0, MayTake(wish.fps, wish.preset) - q.beside - Before(home, wish));
    const double now = here && !judged ? here(may) : 0, ms = known || !here ? SizedMs(s, c.card, w, h) : now, by = now > 0 ? now : ms;
    if (!GrainFits(by, judged || here, may)) { why = TooSlow(by, may); return { { .wants = by, .left = may } }; }
    return { { ms, known ? 1 : c.off[size_t(by4k)], home.side == measure::Side::Processor }, known };
}
// The film that plays, for a player that gives it a name: one verdict for all of it, whatever was measured meanwhile, so grain does not come or go at a seek; and one beginning, so what its
// opens measured is one film's figure in the store and not one each. The next film asks again
class OneFilm {
public:
    using Of = std::tuple<std::string, std::string, What, bool, int, int, double, std::string>;   // where, what it is, whether something goes before it, the size, the film's rate, the preset
    template <class Ask> static Takes Verdict(const std::string& film, const Of& of, std::string& why, Ask&& ask)
    {
        OneFilm& f = Now(); const std::lock_guard<std::mutex> lk(f.lock_);
        if (film.empty() || film != f.name_) { f.name_ = film; f.said_.clear(); f.began_ = 0; }
        if (const auto was = f.said_.find(of); was != f.said_.end()) { if (!was->second.second.empty()) why = was->second.second; return was->second.first; }
        std::string no; const Takes takes = ask(no); if (!no.empty()) why = no;
        if (!film.empty()) f.said_[of] = { takes, no };
        return takes;
    }
    static int64_t Began(int64_t now) { OneFilm& f = Now(); const std::lock_guard<std::mutex> lk(f.lock_); if (f.name_.empty()) return now; if (!f.began_) f.began_ = now; return f.began_; }
private:
    static OneFilm& Now() { static auto* f = new OneFilm(); return *f; }   // never destroyed: an engine may close after the statics
    std::mutex lock_; std::string name_; std::map<Of, std::pair<Takes, std::string>> said_; int64_t began_ = 0;
};
inline Takes TakesOn(const Home& home, const measure::StoredCosts& store, const Costs& c, const Question& q, const Wish& wish, std::string& why, const std::function<double(double)>& here = {})
{
    Takes t = OneFilm::Verdict(wish.film, { home.name, home.engine, q.what, Before(home, wish) > 0, q.w, q.h, wish.fps, wish.preset }, why, [&](std::string& no) { return AskedNow(home, store, c, q, wish, no, here); });
    t.of.byHand = wish.byHand; return t;
}
// what the merged centres of one film take, or (Back, Seen) its finished pictures with that laid over them, in the one store under the names every plan reads (learned_costs.h kGrain, kGrainBack, kSeen), whoever
// makes the pictures. wall: only the wall's time of them is known
class FilmTakes {
public:
    FilmTakes(measure::CostHome to, const Home& home, int w, int h, bool wall, What what = What::Removal)
        : what_(what == What::Back ? measure::element::GrainBack : what == What::Seen ? measure::element::Vision : measure::element::Grain),
          film_(OfFilm(std::move(to)), home.driver, { { { what_, home.side }, { home.name, home.engine, what == What::Back ? learned::kGrainBack : what == What::Seen ? learned::kSeen : learned::kGrain, "", 0, w, h, w, h } } }, wall, home.version) {}
    void add(double ms, int64_t at = Mono100ns()) { film_.Add(what_, ms, at); last_.add(ms, at); }
    double ms() const { return last_.empty() ? 0 : last_.pct(0.5, Mono100ns()); }   // the median of the last ones; 0: none
private:
    static measure::CostHome OfFilm(measure::CostHome to) { to.wallMs = [wall = std::move(to.wallMs)] { return OneFilm::Began(wall()); }; return to; }
    measure::Element what_; measure::FilmRows film_; measure::Times<64> last_;
};

}  // namespace pm::grain
