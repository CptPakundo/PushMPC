// logic/measure/live_cost.h - what the pictures of an engine without the Windows core cost (Vulkan, processor, NVIDIA on Linux, machine learning, Apple):
// its times go into an account of its own (account.h), and at a film's end what they say goes into the one store (cost_store.h), which a plan reads at
// an open. So nothing a plan reads changes inside a film. An open only reads: who measures while no film plays calls Try. Which figures count is the store's rule,
// not this file's. No OS, no GPU, no I/O: what the system gives comes in (CostHome). Contract: tests/contract/live_cost.cpp
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include "account.h"
#include "cost_store.h"
#include "../../base/clock.h"

namespace pm::measure {

inline constexpr size_t kLeastTimes = 48;       // a stage with fewer times in a film teaches nothing (the Windows core's least: core_film.h kFgFitMinSamples)
struct CostRule { size_t least = kLeastTimes; StoreRule store; };

// A stage of an engine's cost: which element of the one account its times are, and whose time
struct Work { Element what; Side side = Side::Card; };
// An engine's cost V: kCosts = its members in ms, the first two what a plan needs (the pair, the made picture); kWork = its stages, the first ones those of the
// members, in their order; Gen = the made picture's; OfStages = the members, made of the stages' medians (0: not measured). A cost of one member is a work of its own, whole with that one;
// kOfOutput: it goes by the finished picture's size, not by the film's
template <class V> bool whole(const V& c) { return c.*V::kCosts[0] > 0 && c.*V::kCosts[std::min<size_t>(1, V::kCosts.size() - 1)] > 0; }
template <class V> double PixelsOf(const CostKey& k) { if constexpr (requires { V::kOfOutput; }) return double(k.outW) * k.outH; else return double(k.inW) * k.inH; }
template <class V> struct CostRead {
    V cost{}; uint32_t state = 0, pictures = 0; bool atMost = false;
};
// what an account's last times say of each kind of work at `now`, its median in p50; n = 0: fewer than `least` of them. all: no kind that ran is left out
struct Read : std::vector<Reading> { using vector::vector; bool all = true; };
// The last kWindow of the film; where that has too few good times (a slow film, one that was paused) twice as far back, and so on: the pictures count, not the clock.
// Where the whole film has too few that somebody looked at, those nobody looked at count with them (unlooked): a cost in doubt is one, none is none
inline Read ReadOf(const Account& a, const Work* work, size_t n, size_t least, int64_t now, bool unlooked = true)
{
    Read r(n); least = std::max<size_t>(1, least);
    for (size_t i = 0; i < n; ++i) {
        const auto& times = a.of(work[i].what, work[i].side);
        if (times.empty()) continue;
        Reading x;
        for (const bool anyWarm : { false, true }) {
            if (x.n >= least || (anyWarm && !unlooked)) break;
            for (int64_t span = kWindow;; span *= 2) if ((x = a.read(work[i].what, now, span, work[i].side, anyWarm)).n >= least || now - span <= times.oldest()) break;
        }
        if (x.n >= least) r[i] = x; else r.all = false;
    }
    return r;
}
// ... and the cost they make, of all its stages or none: a sum without one of them would read as a cheap engine. A film's and a trial's
template <class V> CostRead<V> CostOf(const Read& r)
{
    CostRead<V> c; std::array<double, V::kStages> med{}; uint32_t all = kWatched;
    if (!r.all) return c;
    for (size_t i = 0; i < med.size(); ++i) if (r[i].n) { med[i] = r[i].p50; c.atMost |= r[i].atMost; c.state |= r[i].state & ~uint32_t(kWatched); all &= r[i].state; }
    c.pictures = r[V::Gen].n; c.cost = V::OfStages(med); c.state |= all;
    return c;
}
template <class V> CostRead<V> CostOf(const Account& a, size_t least, int64_t now) { return CostOf<V>(ReadOf(a, std::data(V::kWork), V::kStages, least, now)); }

// what is measured: the store's key (level: the engine's settings) and the card's driver. A member's row has the name of its element behind the level, and
// counts ms of one pair or of one made picture, so it holds for every count (times 0). Figures are medians: the plan's share of a picture's time is their reserve
struct EngineKey {
    CostKey at; std::string driver;
    CostKey row(Element e) const { CostKey k = at; k.level += (k.level.empty() ? "" : ".") + std::string(element::kRows[e].name); return k; }
    std::string part = {};   // the engine's own version, in each of its figures: one of another version counts, in doubt, until this one is measured, and what failed there is tried again
    friend bool operator<(const EngineKey& a, const EngineKey& b) { return std::tie(a.at, a.driver) < std::tie(b.at, b.driver); }
};

// Looks for other programs that use what our work runs on; none of it waits. Ask: look now, for everything up to then (false: one still runs). Take: the
// answer, for all since the answer before it (state 0: nobody knows, as after the first look)
struct OtherPrograms {
    struct Said { int64_t upTo = 0; uint32_t state = 0; };
    virtual ~OtherPrograms() = default;
    virtual bool Ask(int64_t upTo) = 0;
    virtual std::optional<Said> Take() = 0;
};
// What the system gives (platform/store/engine_costs.h); as it stands: a store in memory, nobody looks
struct CostHome {
    using Change = std::function<void(StoredCosts&)>;
    std::function<StoredCosts()> load;
    std::function<void(const Change&)> change;                    // made on the store as it is on the disk now
    std::function<std::unique_ptr<OtherPrograms>()> look;         // none, or an empty one: nobody knows
    std::function<uint32_t()> state = [] { return 0u; };          // account.h State of the PC just now: its battery
    std::function<int64_t()> wallMs = [n = int64_t(0)]() mutable { return ++n; };   // ms since 1970; without a clock: one film after the other
    std::function<std::function<uint32_t()>()> beside = {};       // for a trial, which waits: each call of what it gives says what others did since the call before (State); none: nobody knows
    Taken by = Taken::Film;                                       // what plays in this process: a film, or a trial of the runner's
};

// The times of one film on one engine, in an account of their own, from its first picture on. One thread. Other programs are looked for twice round a
// stretch of kWindow, and what counts is the last stretch they left alone, else the last one; a film shorter than that has times nobody looked at
class FilmTimes {
public:
    // wall: the engine has only the wall's time of its work, so every figure is an upper bound
    FilmTimes(const CostHome& h, std::vector<Work> work, size_t least, bool wall) : m_home(h), m_work(std::move(work)), m_least(least), m_began(h.wallMs()), m_state(h.state())
    {
        if (wall) for (const Work& w : m_work) m_times.wall(w.what, w.side);
    }
    void Add(size_t work, double ms, int64_t at)
    {
        if (!m_from) { m_from = at; m_times.start(at); }
        m_last = at;
        m_times.time(m_work[work].what, ms, at, m_work[work].side);
        look(at);
    }
    Read Last() const   // a kind of work the last such stretch had too few times of: from the whole film
    {
        if (!m_best.empty() && m_best.all) return m_best;
        Read now = read(m_last, true); if (m_best.empty()) return now;
        for (size_t i = 0; i < now.size(); ++i) if (m_best[i].n) now[i] = m_best[i];
        return now;
    }
    uint32_t State() const { return m_state | m_home.state(); }   // the PC's, at the film's two ends
    int64_t Began() const { return m_began; }
    const Account& Times() const { return m_times; }
private:
    Read read(int64_t now, bool unlooked) const { return ReadOf(m_times, m_work.data(), m_work.size(), m_least, now, unlooked); }
    static bool timed(const Read& r) { return std::any_of(r.begin(), r.end(), [](const Reading& x) { return x.n > 0; }); }
    static bool loaded(const Read& r) { return std::any_of(r.begin(), r.end(), [](const Reading& x) { return (x.state & kLoaded) != 0; }); }
    void look(int64_t at)
    {
        if (at - m_from < kColdFor || !m_home.look) return;
        if (!std::exchange(m_looks, true)) m_look = m_home.look();
        if (!m_look) return;
        if (const auto said = m_look->Take()) {
            if (said->state & kWatched) {
                m_times.during(said->state, m_seen, said->upTo);
                // one with nothing timed in it (the film's cold seconds) is none
                if (Read now = read(said->upTo, false); timed(now) && (now.all || !m_best.all) && (m_best.empty() || !loaded(now) || loaded(m_best))) m_best = std::move(now);
            }
            m_seen = said->upTo;
        }
        if ((!m_asked || at - m_asked >= kWindow) && m_look->Ask(at)) m_asked = at;
    }
    const CostHome& m_home; const std::vector<Work> m_work; const size_t m_least;
    Account m_times;
    int64_t m_began, m_from = 0, m_last = 0, m_asked = 0, m_seen = 0;   // m_seen: up to where somebody looked
    uint32_t m_state; bool m_looks = false;
    std::unique_ptr<OtherPrograms> m_look;
    Read m_best;   // of the last stretch that was looked at, a quiet one before a loaded one
};

// One film on an engine whose plan reads no cost made of several stages: what it timed goes into the store as it stands, each kind of work under a key of its
// own, ms per time it ran. What was not timed, or too seldom, is not there
class FilmRows {
public:
    struct Row { Work work; CostKey at; double times = 1; };   // times: how often it runs for what the key's ms are of (a made picture's work, kept as the pair's)
    FilmRows(CostHome h, std::string driver, std::vector<Row> rows, bool wall = false, std::string version = {}, size_t least = kLeastTimes)   // version: the program's own
        : m_home(std::move(h)), m_driver(std::move(driver)), m_version(std::move(version)), m_rows(std::move(rows)), m_film(m_home, works(m_rows), least, wall) {}
    ~FilmRows()
    {
        const Read r = m_film.Last(); const uint32_t state = m_film.State();
        if (!m_home.change || std::none_of(r.begin(), r.end(), [](const Reading& x) { return x.n > 0; })) return;
        m_home.change([&](StoredCosts& s) { for (size_t i = 0; i < r.size(); ++i) if (r[i].n) s.put(m_rows[i].at, { m_film.Began(), r[i].p50 * m_rows[i].times, r[i].n, m_home.by, r[i].atMost, m_driver, m_version }, r[i].state | state); });
    }
    FilmRows(const FilmRows&) = delete;
    FilmRows& operator=(const FilmRows&) = delete;
    void Add(Element e, double ms, int64_t at = pm::Mono100ns()) { for (size_t i = 0; i < m_rows.size(); ++i) if (m_rows[i].work.what == e) m_film.Add(i, ms, at); }   // an element without a row: not asked for
private:
    static std::vector<Work> works(const std::vector<Row>& rows) { std::vector<Work> w; for (const Row& r : rows) w.push_back(r.work); return w; }
    const CostHome m_home; const std::string m_driver, m_version; const std::vector<Row> m_rows;
    FilmTimes m_film;
};

template <class V> class EngineCosts {
public:
    explicit EngineCosts(CostHome h = {}, CostRule r = {}) : m_home(std::move(h)), m_rule(r), m_store(r.store) {}

    // what a plan reads: the store's figure; none: nothing was measured here, and the engine says what a plan counts with then. No open ever tries a key
    std::optional<V> Have(const EngineKey& key) { std::lock_guard<std::mutex> lk(m_lock); Entry& e = m_at[key]; return e.given ? e.given : held(key, e); }
    // where Have knows nothing: a first estimate from the other sizes measured here with the same settings, on the same card or processor (BySize, by PixelsOf).
    // The first film at this size replaces it; none: nothing to go by was measured here. quiet: only from figures not in doubt
    std::optional<V> Near(const EngineKey& key, bool quiet = false)
    {
        std::lock_guard<std::mutex> lk(m_lock); load();
        V v = V::OfStages({});
        for (size_t i = 0; i < V::kCosts.size(); ++i) {
            std::map<double, double> ms;
            for (const auto& [at, is] : m_store.sizesOf(key.row(V::kWork[i].what), key.driver, key.part)) if (!quiet || !is.doubt) { double& m = ms[PixelsOf<V>(at)]; m = (std::max)(m, is.ms); }
            v.*V::kCosts[i] = BySize(ms, PixelsOf<V>(key.at));
        }
        return whole(v) ? std::optional(v) : std::nullopt;
    }
    // Have, then Near, for a work a plan leaves out by its figure, so that no film measures it again: beside a figure in doubt of another process a lower one counts that quiet ones at other
    // sizes give (the store's own rule for one key, over its sizes). reckoned: it is one of those
    struct Standing { V cost; bool reckoned = false; };
    std::optional<Standing> Stands(const EngineKey& key)
    {
        const std::optional<V> own = Have(key);
        const bool doubt = own && [&] { std::lock_guard<std::mutex> lk(m_lock); const Entry& e = m_at[key]; return !e.given && !e.again && !e.played && m_store.of(key.row(V::kWork[0].what), key.driver, key.part).doubt; }();
        if (own && !doubt) return Standing{ *own };
        if (const auto others = Near(key, own.has_value()); others && (!own || under(*others, *own, 1))) return Standing{ *others, true };
        return own ? std::optional(Standing{ *own }) : std::nullopt;
    }
    // a trial of a key, for who measures while no film plays: its figure goes into the store as a trial's, and what is known then comes back. One the store
    // does not take (on battery) counts in this process where nothing else is known. One that fails leaves nothing: when a key is refused is the runner's rule
    // (trial.h EngineStep). others: what other programs did meanwhile (State)
    template <class Trial> std::optional<V> Try(const EngineKey& key, Trial&& trial, uint32_t* others = nullptr)
    {
        const auto look = m_home.beside ? m_home.beside() : std::function<uint32_t()>();
        if (look) look();
        const std::optional<V> now = trial();   // outside the lock: nobody waits for it
        const uint32_t seen = look ? look() : 0u, state = m_home.state() | seen;
        if (others) *others = seen;
        std::lock_guard<std::mutex> lk(m_lock);
        Entry& e = m_at[key];
        if (e.given) return e.given;
        if (now && whole(*now) && !put(key, { *now, state, 1 }, Taken::Trial, m_home.wallMs()) && !held(key, e)) e.again = now;
        return held(key, e);
    }
    // the key is out (Out) for every film until the driver or the engine changes, a trial works, or the user has the PC measured again (StoredCosts::forget)
    void Refuse(const EngineKey& key, const std::string& why)
    {
        std::lock_guard<std::mutex> lk(m_lock);
        if (!works(key)) write([&](StoredCosts& s) { s.refuse(key.at, key.driver, key.part, why); return true; });
    }
    // it was refused here at this size or at a smaller one, with this driver and this version of the engine
    bool Out(const EngineKey& key)
    {
        std::lock_guard<std::mutex> lk(m_lock); bool out = false;
        if (works(key)) return false;
        m_store.each([&](const CostKey& at, const Known& is) { out |= is.out && at.butForSize(key.at) && at.inW <= key.at.inW && at.inH <= key.at.inH && at.outW <= key.at.outW && at.outH <= key.at.outH; },
                     key.driver, key.part);
        return out;
    }
    // a test's cost: nothing measured moves it
    void Give(const EngineKey& key, const V& v) { std::lock_guard<std::mutex> lk(m_lock); Entry& e = m_at[key]; e = {}; e.given = v; }
    template <class Is> size_t Count(Is&& is) { std::lock_guard<std::mutex> lk(m_lock); size_t n = 0; for (const auto& [k, e] : m_at) n += is(k); return n; }

    // One film on one engine, from its first picture to the end of the engine (or its next set-up): an engine makes one at its first picture
    class Film {
    public:
        Film(EngineCosts& s, EngineKey key) : m_costs(s), m_key(std::move(key)), m_film(s.m_home, { std::begin(V::kWork), std::end(V::kWork) }, s.m_rule.least, false)
        {
        }
        ~Film()
        {
            CostRead<V> f = CostOf<V>(m_film.Last());
            f.state |= m_film.State();
            std::lock_guard<std::mutex> lk(m_costs.m_lock);
            Entry& e = m_costs.m_at[m_key];
            if (e.given || !whole(f.cost) || (f.state & kCold)) return;   // a pair and a picture made of it, or nothing
            if (m_costs.put(m_key, f, Taken::Film, m_film.Began())) { e.again.reset(); e.played = true; return; }
            // the store did not take it (a battery's, or a busy PC's beside a quiet figure): no other process reads it, but this one plans with the PC as it is now
            const std::optional<V> was = m_costs.held(m_key, e); const double band = m_costs.m_rule.store.band;
            if (!was || ((f.state & (kLoaded | kBattery)) && (under(f.cost, *was, band) || under(*was, f.cost, band)))) e.again = f.cost;
        }
        Film(const Film&) = delete;
        Film& operator=(const Film&) = delete;
        void Add(size_t stage, double ms, int64_t at = pm::Mono100ns()) { m_film.Add(stage, ms, at); }
    private:
        EngineCosts& m_costs;
        EngineKey m_key;
        FilmTimes m_film;
    };
private:
    struct Entry { std::optional<V> given, again; bool played = false; };   // a test's; what counts here though the store did not take it; a film in this process measured it
    std::optional<V> held(const EngineKey& key, const Entry& e)
    {
        if (e.again) return e.again;
        load();
        V v = V::OfStages({});
        for (size_t i = 0; i < V::kCosts.size(); ++i) if (const measure::Known k = m_store.of(key.row(V::kWork[i].what), key.driver, key.part); k) v.*V::kCosts[i] = k.ms;
        return whole(v) ? std::optional(v) : std::nullopt;
    }
    bool works(const EngineKey& key) { load(); const Known k = m_store.of(key.row(V::kWork[0].what), key.driver, key.part); return !k.ran.empty(); }   // it has made a picture with this driver in this version, looked at or not
    bool put(const EngineKey& key, const CostRead<V>& c, Taken by, int64_t at)
    {
        return write([&](StoredCosts& s) {
            bool kept = false;
            for (size_t i = 0; i < V::kCosts.size(); ++i) if (const double ms = c.cost.*V::kCosts[i]; ms > 0)
                kept |= s.put(key.row(V::kWork[i].what), { at, ms, c.pictures, by, c.atMost, key.driver, key.part }, c.state);
            return kept;
        });
    }
    // into(a store) = it took something: into this process's copy, then into the disk's as it is now
    template <class Into> bool write(Into&& into)
    {
        load();
        const bool kept = into(m_store);
        if (kept && m_home.change) m_home.change([&](StoredCosts& disk) { into(disk); m_store = disk; });   // what other players wrote meanwhile comes with it
        return kept;
    }
    void load() { if (!std::exchange(m_loaded, true) && m_home.load) m_store = m_home.load(); }
    static bool under(const V& a, const V& b, double band) { return std::any_of(V::kCosts.begin(), V::kCosts.end(), [&](auto c) { return a.*c > 0 && a.*c * band < b.*c; }); }
    CostHome m_home;
    CostRule m_rule;
    std::mutex m_lock;
    bool m_loaded = false;
    StoredCosts m_store;   // this process's copy: the disk is read at the first read and at each write
    std::map<EngineKey, Entry> m_at;
};

}  // namespace pm::measure
