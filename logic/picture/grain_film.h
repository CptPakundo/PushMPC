// logic/picture/grain_film.h: what is known of a film's grain. Grain belongs to the film's stock and its scan, not to a scene, so no cut and no seek takes
// anything away: Film keeps the newest measured tiles of the whole film, and the meter's table of them (grain_meter.h) gives the levels. It is filled in rounds:
// kLooks looks (three pictures in a row each), then place by place over all of them, since a band needs several blocks of the same places. Each round is held against
// the film: one that contradicts it stays beside it until as much stands behind the other side, and what agrees with the film wears that down, so odd rounds here and there never add up. Pure: who copies and measures is engines/grain/.
// Contract: tests/contract/grain_film.cpp.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <set>
#include <utility>
#include <vector>
#include "grain_meter.h"
#include "grain_plan.h"   // the cut's rule and its numbers

namespace pushmpc::grainmeter {

constexpr int kLooks = ref::kRuleTrips;   // a round has the triplets a table needs

// Is a piece of a look worth the search? lit: its blocks that have light a band knows and are no black bar (a bar would count as a dark band
// without grain). other: by the cut's rule it is another picture before or after (a cut inside the look, a whipped camera)
struct Worth { int lit = 0; bool other = false; bool Any() const { return !other && lit >= ref::kRuleBlocks; } };
inline bool Lit(double light) { return light > kBar && light < ref::E[ref::NB]; }
template <class T> Worth WorthOf(const T* const (&slot)[kSlots], size_t row, int w, int h)   // the piece in the three pictures, as 10-bit codes
{
    constexpr int B = ref::fe::kBlock, R = ref::fe::kRim; Worth out; uint32_t active = 0, changed[2] = {};
    for (int y = R; y <= h - R - B; y += B) for (int x = R; x <= w - R - B; x += B) {
        float m[kSlots] = {}; for (int s = 0; s < kSlots; ++s) { double sum = 0; for (int j = 0; j < B; ++j) for (int i = 0; i < B; ++i) sum += double(slot[s][size_t(y + j) * row + size_t(x + i)]); m[s] = float(sum / (B * B)); }
        out.lit += Lit(m[1]); if (!std::any_of(m, m + kSlots, [](float v) { return v > pm::grain::kCutAct; })) continue;
        ++active; for (int k : {0, 1}) changed[k] += std::fabs(m[1] - m[2 * k]) > pm::grain::kCutDiff; }
    out.other = pm::grain::CutTrip(active, changed[0]) || pm::grain::CutTrip(active, changed[1]); return out;
}

class Film {
public:
    enum class Word : uint8_t { Measuring, Grain, Clean, Unsure };   // Unsure: it remembers all it can, and that decides nothing
    using Blocks = std::vector<ref::Block>;
    struct Says { Word word = Word::Measuring; double level[ref::NB] = {}; ref::Likes likes; };   // levels: 0 where nothing goes out
    static constexpr size_t kRemembers = size_t(kTiles) * 4;   // tiles: what the offline reference measured of a scene (4 triplets of all its tiles)
    static constexpr int kGlance = kGrid;                      // places a round takes at most once the film is known: a quarter of them
    // From this deviation on grain is believed at the first word of it. What is fainter must hold for the whole memory, filled at leisure: a clean film looks like that for seconds where its
    // picture moves (an anime, 48 starts a second apart: 6 said grain, none with an interval above 2.9; two films with grain, 90 starts: most of them 5 and more)
    static constexpr double kClear = 2 * ref::FLOOR;
    // how many times as much has to stand against a thing before it is let go: the grain of a film whose newest rounds find none anywhere (a grainy emblem before a clean film), and the way
    // back to the grain after a clean scene that went on so long that it was the film
    static constexpr size_t kStands = 4;

    // the blocks of the round's next place, in all its looks. True: another place is wanted
    bool Place(const Blocks& blocks)
    {
        std::copy_if(blocks.begin(), blocks.end(), std::back_inserter(own_), [](const ref::Block& b) { return b.lvl > kBar; }); ++places_;
        if (Known(says_.word)) return !Speaks(Table(own_)) && places_ < kGlance;
        Blocks all = film_; all.insert(all.end(), own_.begin(), own_.end()); const ref::Result now = Table(all);
        return (now.clip == "abstain" || (now.clip == "grain" && !Clear(now) && !Faint(now))) && (places_ < kGlance || Tiles(film_) < kRemembers);
    }
    // the round is over. True: no hurry for the next one: the memory is full, and the round said nothing new; or what there is is faint
    bool End()
    {
        const ref::Result own = Table(own_); const bool grain = says_.word == Word::Grain, against = Known(says_.word) && Against(own, table_); const size_t measured = Tiles(own_); bool turned = false;
        Add(against ? other_ : film_);
        if (!against && Speaks(own)) { Keep(other_, Tiles(other_) - std::min(Tiles(other_), measured)); since_ += measured; if (since_ > kStands * Tiles(was_)) was_.clear(); }
        if (!grain || Any(own, Grainy)) quiet_.clear(); else if (Speaks(own)) Add(quiet_);
        if (against) {
            const bool back = !was_.empty() && Alike(own, Table(was_)); Blocks side = back ? was_ : Blocks{}; side.insert(side.end(), other_.begin(), other_.end()); Keep(side, kRemembers);
            if (Tiles(side) >= Tiles(film_) && Known(WordOf(Table(side), Tiles(side) >= kRemembers))) { Turn(std::move(side), grain); turned = true; }
        }
        const size_t with = Tiles(Without(film_, quiet_)), none = Tiles(quiet_);   // the tiles that made it a film with grain, and those since that found none
        if (none && none >= std::min(kStands * with, kRemembers)) { Turn(quiet_, true); turned = true; }
        const bool lent = none && none >= with && Any(Table(quiet_), Clean);   // what a band has from another one's grain alone goes sooner
        table_ = Table(film_); own_.clear(); places_ = 0; const bool full = Tiles(film_) >= kRemembers;
        const bool goes = says_.word == Word::Grain && !turned && table_.clip != "clean";   // what is known to have grain keeps its levels until something says it has none
        if (!goes) says_ = { WordOf(table_, full), {}, {} };
        if (says_.word == Word::Grain && table_.clip == "grain") { says_.likes = table_.likes; for (int m = 0; m < ref::NB; ++m) says_.level[m] = Clean(own.b[m]) || (lent && !table_.b[m].decidable) ? 0.0 : table_.b[m].levelOut; }   // a scene that is clean there keeps its picture
        if (Faint(table_)) return true;
        return full && (turned || !(against || Apart(own, table_)));
    }
    const Says& Now() const { return says_; }
    const ref::Result& Of() const { return table_; }   // the film's table, for the log
    size_t Remembered() const { return Tiles(film_); }
    size_t Beside() const { return Tiles(other_); }    // what speaks against it

private:
    static ref::Result Table(const Blocks& b) { return ref::meter(b, kKhp, true); }
    void Add(Blocks& to) { to.insert(to.end(), own_.begin(), own_.end()); Keep(to, kRemembers); }
    // the film is this side now. grain: it had grain until here, and one round like that brings it back while this is fresh. Not where it went back itself: then the other side was the odd one
    void Turn(Blocks side, bool grain) { was_ = grain ? Without(film_, quiet_) : Blocks{}; film_ = std::move(side); other_.clear(); quiet_.clear(); since_ = 0; }
    template <class Is> static bool Any(const ref::Result& r, Is is) { return std::any_of(std::begin(r.b), std::end(r.b), is); }
    // grain in the same light, and as strong
    static bool Alike(const ref::Result& own, const ref::Result& film)
    {
        for (int m = 0; m < ref::NB; ++m) if (Grainy(own.b[m]) && Grainy(film.b[m])) return !Apart(own, film);
        return false;
    }
    static Blocks Without(const Blocks& b, const Blocks& less) { const auto gone = TilesOf(less); Blocks o; std::copy_if(b.begin(), b.end(), std::back_inserter(o), [&](const ref::Block& x) { return !gone.contains({x.t, x.j}); }); return o; }
    static bool Speaks(const ref::Result& r) { return std::any_of(std::begin(r.b), std::end(r.b), ref::speaks); }
    static bool Clear(const ref::Result& r) { return std::any_of(std::begin(r.b), std::end(r.b), [](const ref::Band& e) { return e.decidable && e.state == "grain" && e.ciLo > kClear; }); }
    static bool Faint(const ref::Result& r) { return r.clip == "grain" && std::none_of(std::begin(r.b), std::end(r.b), [](const ref::Band& e) { return e.decidable && e.ciHi > kClear; }); }
    static Word WordOf(const ref::Result& r, bool full)
    {
        if (r.clip == "clean") return Word::Clean; if (Clear(r)) return Word::Grain; if (!full) return Word::Measuring;
        if (std::any_of(std::begin(r.b), std::end(r.b), [](const ref::Band& e) { return e.state == "clean"; })) return Word::Clean;   // a little in one band, none in another: that is no film grain
        return r.clip == "grain" ? Word::Grain : Word::Unsure;
    }
    static bool Clean(const ref::Band& e) { return ref::speaks(e) && e.ciHi < ref::FLOOR; }
    static bool Grainy(const ref::Band& e) { return ref::speaks(e) && e.ciLo > ref::FLOOR; }
    // both have grain in a band, but their intervals do not meet: another stock, or a scene that was coded harder. No contradiction: the memory slides there, only faster
    static bool Apart(const ref::Result& own, const ref::Result& film)
    {
        for (int m = 0; m < ref::NB; ++m) if (film.b[m].decidable && ref::speaks(own.b[m]) && (own.b[m].ciHi < film.b[m].ciLo || own.b[m].ciLo > film.b[m].ciHi)) return true;
        return false;
    }
    static bool Against(const ref::Result& own, const ref::Result& film)
    {
        for (int m = 0; m < ref::NB; ++m) if (film.b[m].decidable && (film.b[m].state == "grain" ? Clean(own.b[m]) : film.b[m].state == "clean" && Grainy(own.b[m]))) return true;
        return false;
    }
    static std::set<std::pair<int64_t, int64_t>> TilesOf(const Blocks& b) { std::set<std::pair<int64_t, int64_t>> s; for (const ref::Block& x : b) s.emplace(x.t, x.j); return s; }
    static size_t Tiles(const Blocks& b) { return TilesOf(b).size(); }
    static void Keep(Blocks& b, size_t most)   // the newest tiles
    {
        std::set<std::pair<int64_t, int64_t>> seen; size_t from = b.size();
        for (; from > 0; --from) { seen.emplace(b[from - 1].t, b[from - 1].j); if (seen.size() > most) break; }
        b.erase(b.begin(), b.begin() + ptrdiff_t(from));
    }
    static bool Known(Word w) { return w == Word::Grain || w == Word::Clean; }

    // own_: the round at hand. quiet_: the rounds since the last one with grain, of a film that has it. was_: the film with grain before this one, until enough was measured since (since_, tiles)
    Blocks film_, other_, own_, quiet_, was_; size_t since_ = 0; int places_ = 0; ref::Result table_; Says says_;
};

}   // namespace pushmpc::grainmeter
