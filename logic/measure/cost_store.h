// logic/measure/cost_store.h - what each method costs on this PC, as it was measured here: the one store of every engine, player and system. A film or a
// trial puts a figure in, a plan reads it. One text for all of it (platform/store/cost_file.h keeps it on the disk, so this file does no I/O); two
// players may write: a store is merged into what the disk holds. Pure: no OS, no GPU, no clock. Contract: tests/contract/cost_store.cpp
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <string>
#include <tuple>
#include <vector>
#include "../json.h"
#include "account.h"   // State: what the PC was doing while a figure was taken

namespace pm::measure {

// what is measured. card: the maker's and the device's number (CardId), or the processor's name and its threads; engine: who ran it; method: the id
// of schema/auto/types.json (what is no method: the element's name, account.h); level: its quality; times: pictures it made of one, 0 = it makes none
struct CostKey {
    std::string card, engine, method, level;
    int times = 0, inW = 0, inH = 0, outW = 0, outH = 0;
    auto all() const { return std::tie(card, engine, method, level, times, inW, inH, outW, outH); }
    friend bool operator<(const CostKey& a, const CostKey& b) { return a.all() < b.all(); }
    friend bool operator==(const CostKey& a, const CostKey& b) { return a.all() == b.all(); }
    bool butForSize(const CostKey& b) const { return std::tie(card, engine, method, level, times) == std::tie(b.card, b.engine, b.method, b.level, b.times); }
};

enum class Taken : uint8_t { Trial, Film };   // a film's figure is the better one: what runs for a film runs beside everything else of it

// one film's or one trial's figure: p95 in ms for one source picture. at: when it began, ms since 1970 (one film = one figure: a later one of it replaces it)
struct Figure {
    int64_t at = 0;
    double ms = 0;
    uint32_t pictures = 0;
    Taken by = Taken::Film;
    bool atMost = false;             // an upper bound (account.h Reading.atMost; a resting card)
    std::string driver, version;     // the card's driver, the method's own version
    bool doubt = false;              // other programs used the card meanwhile, or nobody looked: it counts until a quiet one comes
};

// the newest films count, the lowest of them wins: other programs can only make a card look slower. band: a stored cost stays until that leaves it by
// more than this, so noise of 20 % moves no plan (1 / (1 - 0.2)). sizes: twice what a line with an error of its own needs (robust.h scaleDefined).
// Declared, not measured: to be tuned in the test pass
inline constexpr double kCostBand = 1.25;
// versions: two builds of one program share a PC (the app's part and a player's module of another release): each keeps its own figures, and the one measured longest ago goes. Declared as well
inline constexpr size_t kFilmsKept = 3, kVersionsKept = 3;
struct StoreRule { size_t films = kFilmsKept; double band = kCostBand; size_t sizes = 8, versions = kVersionsKept; };

// what the store says of a key. doubt: the figure's own, or of another driver or version of the method: it counts, and is tried again where it would win.
// out: it crashed or was refused with this driver in this version
struct Known {
    double ms = -1;
    Taken by = Taken::Film;
    bool atMost = false, doubt = false, out = false;
    uint32_t pictures = 0;
    int64_t at = 0;
    std::vector<int64_t> ran;     // when the runs behind it were, of this driver and version
    explicit operator bool() const { return ms > 0; }
};

// where a plan's figure comes from, the best first (the accepted order): the user's own; this film; a film before; a trial here; a published time of
// this card; the table at the speed this resource was measured at here; the table at the speed of the card's name. off: it may be off by this factor
enum class From : uint8_t { User, ThisFilm, Film, Trial, Published, SpeedHere, SpeedByName, None };
struct Cost {
    double ms = -1, off = 1;
    From from = From::None;
    bool atMost = false, doubt = false;
    bool measured() const { return from >= From::ThisFilm && from <= From::Trial && !doubt; }
    double least() const { return ms / off; }   // its most favourable: whether it could win at all
    double most() const { return atMost ? ms : ms * off; }
};
inline Cost Which(std::initializer_list<Cost> have)
{
    Cost best;
    for (const Cost& c : have) if (c.ms > 0 && c.from < best.from) best = c;
    return best;
}
inline Cost CostOf(const Known& k) { return k ? Cost{ k.ms, kCostBand, k.by == Taken::Film ? From::Film : From::Trial, k.atMost, k.doubt } : Cost{}; }

class StoredCosts {
public:
    StoredCosts() = default;
    explicit StoredCosts(StoreRule r) : rule_(r) {}

    // a film's or a trial's figure; state: account.h State while it was taken. Loaded, or nobody looked (no kWatched): kept in doubt, so a PC that is never
    // quiet plans with what it measured too. false: it taught nothing and is not kept
    bool put(const CostKey& k, Figure f, uint32_t state = 0)
    {
        if (state & (kBattery | kCold)) return false;
        f.atMost = f.atMost || (state & kResting);
        f.doubt = f.doubt || (state & kLoaded) || !(state & kWatched);
        return keep(k, std::move(f));
    }
    // the same for a figure whose state is judged already. Two ways back for a method one slow figure shuts out, which no film measures again: a trial counts
    // beside films until `films` of them stand, and one in doubt beside an older quiet one where it is lower (other programs only make it slower)
    bool keep(const CostKey& k, Figure f)
    {
        if (!(f.ms > 0) || !std::isfinite(f.ms)) return false;
        Row r; r.version = f.version;
        if (const auto was = rows_.find(k); was != rows_.end()) if (const Row* same = in(was->second, f.version)) r = *same;
        auto& have = r.figures;
        const auto other = [&](const Figure& x) { return x.driver != f.driver; };
        const auto stands = [&](const Figure& x) { return !other(x) && (!x.doubt || f.doubt); };   // a quiet figure ends those in doubt
        const auto any = [&](auto&& is) { return std::any_of(have.begin(), have.end(), is); };
        if (any([&](const Figure& x) { return x.at > f.at && other(x); })) return false;   // of a driver that is gone
        if (f.doubt && any([&](const Figure& x) { return stands(x) && !x.doubt && (f.ms >= r.ms || f.at <= x.at); })) return false;
        const auto film = [&](const Figure& x) { return stands(x) && x.by == Taken::Film; };
        if (f.by == Taken::Trial && size_t(std::count_if(have.begin(), have.end(), film)) >= rule_.films) return false;
        if (f.atMost && f.ms >= r.ms && any(stands)) return false;   // "at most" more than is known: nothing new
        const auto goes = [&](const Figure& x) { return x.at == f.at || !stands(x) || (f.by == Taken::Film && x.by == Taken::Trial); };
        have.erase(std::remove_if(have.begin(), have.end(), goes), have.end());
        if (have.empty() || (!f.atMost && std::all_of(have.begin(), have.end(), [](const Figure& x) { return x.atMost; }))) r.ms = 0;   // the first exact figure replaces a bound
        have.push_back(f); if (f.by == Taken::Film && f.driver == r.refusedOn) r.refused = false;   // it plays
        std::sort(have.begin(), have.end(), [](const Figure& a, const Figure& b) { return a.at < b.at; });
        while (have.size() > rule_.films) have.erase(have.begin());
        const double low = std::min_element(have.begin(), have.end(), [](const Figure& a, const Figure& b) { return a.ms < b.ms; })->ms;
        if (!(r.ms > 0) || low > r.ms * rule_.band || low * rule_.band < r.ms) r.ms = low;
        row(k, f.version) = std::move(r); settle(rows_[k]);
        prune(k);
        return true;
    }
    // it crashed or was refused: out until the card's driver or its own version changes
    void refuse(const CostKey& k, const std::string& driver, const std::string& version, const std::string& why) { Row& r = row(k, version); r.refused = true; r.refusedOn = driver; r.why = why; settle(rows_[k]); }
    // what was refused may run again: somebody asked for it by hand, and it ran
    void allow(const CostKey& k) { if (const auto i = rows_.find(k); i != rows_.end()) { std::erase_if(i->second, [](Row& r) { r.refused = false; return r.figures.empty(); }); if (i->second.empty()) rows_.erase(i); } }
    // "Measure again": a card's figures go (empty: every card's)
    void forget(const std::string& card) { for (auto i = rows_.begin(); i != rows_.end();) i = card.empty() || i->first.card == card ? rows_.erase(i) : std::next(i); }

    std::string whyOut(const CostKey& k) const { const auto i = rows_.find(k); std::string why; if (i != rows_.end()) for (const Row& r : i->second) if (!r.why.empty()) why = r.why; return why; }
    Known of(const CostKey& k, const std::string& driver, const std::string& version) const
    {
        const auto i = rows_.find(k);
        return i == rows_.end() ? Known{} : known(i->second, driver, version);
    }
    // every size this was measured at (k's own sizes are not read)
    std::vector<std::pair<CostKey, Known>> sizesOf(const CostKey& k, const std::string& driver, const std::string& version) const
    {
        std::vector<std::pair<CostKey, Known>> out;
        each([&](const CostKey& at, const Known& v) { if (v && at.butForSize(k)) out.push_back({ at, v }); }, driver, version);
        return out;
    }
    // f(key, what is known of it); no driver or version given: those of its newest figure
    template <class F> void each(F&& f, const std::string& driver = {}, const std::string& version = {}) const
    {
        for (const auto& [k, r] : rows_) { const Row* has = newest(r); const Figure last = has ? has->figures.back() : Figure{}; f(k, known(r, driver.empty() ? last.driver : driver, version.empty() ? last.version : version)); }
    }
    bool empty() const { return rows_.empty(); }

    // what another writer has and this one not (one film's two figures: `b`'s)
    void merge(const StoredCosts& b)
    {
        for (const auto& [k, all] : b.rows_) for (const Row& r : all) {
            for (const Figure& f : r.figures) keep(k, f);
            if (r.refused) refuse(k, r.refusedOn, r.version, r.why);
        }
    }

    std::string text() const
    {
        std::string t = "{ \"format\": 1, \"costs\": [";
        const char* next = "\n";
        for (const auto& [k, all] : rows_) for (const Row& r : all) {   // an entry for each version
            t += next; next = ",\n";
            t += "{ \"card\": " + quoted(k.card) + ", \"engine\": " + quoted(k.engine) + ", \"method\": " + quoted(k.method) + ", \"level\": " + quoted(k.level)
               + Printed(", \"times\": %d, \"in\": [%d, %d], \"out\": [%d, %d], \"ms\": %.6g", k.times, k.inW, k.inH, k.outW, k.outH, r.ms);
            if (r.refused) t += ", \"refused\": " + quoted(r.version) + ", \"refusedOn\": " + quoted(r.refusedOn) + ", \"why\": " + quoted(r.why);
            t += ", \"figures\": [";
            for (const Figure& f : r.figures)
                t += (&f == r.figures.data() ? "" : ", ") + Printed("{ \"at\": %lld, \"ms\": %.6g, \"pictures\": %u, \"by\": \"%s\", \"atMost\": %s", static_cast<long long>(f.at), f.ms, f.pictures,
                     f.by == Taken::Film ? "film" : "trial", f.atMost ? "true" : "false") + (f.doubt ? ", \"doubt\": true" : "") + ", \"driver\": " + quoted(f.driver) + ", \"version\": " + quoted(f.version) + " }";
            t += "] }";
        }
        return t + "\n] }\n";
    }
    // a text that is none of ours, or of a newer format: an empty store (everything is measured anew)
    static StoredCosts read(const std::string& text, StoreRule rule = {})
    {
        StoredCosts s(rule);
        JValue v; std::string err;
        const JValue* rows = JsonParse(text, v, err) ? v.get("costs") : nullptr;
        if (!rows || rows->type != JValue::Array || number(v, "format") != 1) return s;
        for (const JValue& x : rows->a) {
            const JValue *in = x.get("in"), *out = x.get("out"), *list = x.get("figures");
            if (!in || !out || !list || in->a.size() != 2 || out->a.size() != 2) continue;
            const CostKey k{ x.str("card"), x.str("engine"), x.str("method"), x.str("level"), int(number(x, "times")), int(in->a[0].n), int(in->a[1].n), int(out->a[0].n), int(out->a[1].n) };
            for (const JValue& f : list->a) {
                const Figure y{ int64_t(number(f, "at")), number(f, "ms"), uint32_t(number(f, "pictures")), f.str("by") == "film" ? Taken::Film : Taken::Trial, f.boolean("atMost"), f.str("driver"), f.str("version"), f.boolean("doubt") };
                if (y.ms > 0 && std::isfinite(y.ms)) if (Row& r = s.row(k, y.version); r.figures.size() < rule.films) r.figures.push_back(y), r.ms = number(x, "ms") > 0 ? number(x, "ms") : y.ms;
            }
            if (x.get("refused")) s.refuse(k, x.str("refusedOn"), x.str("refused"), x.str("why"));
            if (const auto i = s.rows_.find(k); i != s.rows_.end()) s.settle(i->second);
        }
        return s;
    }

private:
    struct Row { std::string version; std::vector<Figure> figures; double ms = 0; bool refused = false; std::string refusedOn, why; };   // one version's. figures: the newest last; ms: what counts (the band); refusedOn: the driver
    using Rows = std::vector<Row>;   // the version measured last is the last one
    static const Row* in(const Rows& all, const std::string& version) { const auto i = std::find_if(all.begin(), all.end(), [&](const Row& r) { return r.version == version; }); return i == all.end() ? nullptr : &*i; }
    static const Row* newest(const Rows& all) { const Row* n = nullptr; for (const Row& r : all) if (!r.figures.empty()) n = &r; return n; }
    Row& row(const CostKey& k, const std::string& version) { Rows& all = rows_[k]; if (const Row* r = in(all, version)) return all[size_t(r - all.data())]; all.push_back({}); all.back().version = version; return all.back(); }
    void settle(Rows& all) const
    {
        const auto when = [](const Row& r) { return r.figures.empty() ? int64_t(0) : r.figures.back().at; };
        std::stable_sort(all.begin(), all.end(), [&](const Row& a, const Row& b) { return when(a) < when(b); });
        while (all.size() > rule_.versions) all.erase(all.begin());
    }
    // what is known of that version; where it has no figure yet the newest of the others counts, in doubt
    static Known known(const Rows& all, const std::string& driver, const std::string& version)
    {
        Known k; const Row* own = in(all, version);
        k.out = own && own->refused && own->refusedOn == driver;
        const Row* has = own && !own->figures.empty() ? own : newest(all);
        if (k.out || !has) return k;
        const Row& r = *has;
        const Figure& last = r.figures.back();
        k.ms = r.ms; k.by = last.by; k.pictures = last.pictures; k.at = last.at;
        k.atMost = std::all_of(r.figures.begin(), r.figures.end(), [](const Figure& f) { return f.atMost; });
        k.doubt = last.doubt || last.driver != driver || last.version != version;
        for (const Figure& f : r.figures) if (f.driver == driver && f.version == version) k.ran.push_back(f.at);
        return k;
    }
    void prune(const CostKey& k)   // the sizes measured last stay
    {
        for (;;) {
            auto oldest = rows_.end(); size_t n = 0;
            for (auto i = rows_.begin(); i != rows_.end(); ++i) if (i->first.butForSize(k) && newest(i->second)) {
                ++n;
                if (oldest == rows_.end() || newest(i->second)->figures.back().at < newest(oldest->second)->figures.back().at) oldest = i;
            }
            if (n <= rule_.sizes) return;
            rows_.erase(oldest);
        }
    }
    static double number(const JValue& v, const char* key) { const JValue* x = v.get(key); return x && x->type == JValue::Number ? x->n : 0; }
    static std::string quoted(const std::string& s) { return "\"" + JsonEscape(s) + "\""; }

    StoreRule rule_;
    std::map<CostKey, Rows> rows_;
};

}  // namespace pm::measure
