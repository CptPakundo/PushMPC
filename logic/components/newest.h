// logic/components/newest.h: a maker's newest version on this PC, from its page to its place and, where it does not pass, back. Pure: the host brings
// the pages, the bytes, the signatures and the test (Fetch, Try). What is found is discover.h's, who is trusted trust.h's, what fits update.h's, the exchange operations.h's
// (the one mover), the notes installed.h's; this is their order, and what stands in the record afterwards (taken.h).
//   Package   one upstream entry with its rows: what a maker releases together moves together, all of its installed rows or none. Where a person keeps the version of one, that one stays, with those of
//             the package it needs or that need it (components.json requires); the others go on as the package that is left
//   Load      page -> the newest version that may be taken (accepts, the block list, what failed here) -> fetched into <kNewFolder>, measured, trusted, asked
//             again by its measured hashes -> its rows wait. A version that is no good is out for this run and the next older one is asked. A file a part here knows by its
//             bytes stays as it is, with those that move together with it. The list's own newer row waits the same way: its hashes are known, no maker is asked.
//             What the list names for this PC and is not here (Missing) comes the same way, each part alone: a first install has nothing to be compared with or to go
//             back to, so it goes in without a test. The store's lock is held for the one write at the end only: a long download holds nobody up.
//   Settle    under the store's lock: a part a player's note says failed gets the version before it, else the list's; then every waiting package: in use, or a player runs with any of PushMPC's files = it goes on
//             waiting (no test runs beside a player, and no exchange begins beside one: update::Fs::Playing, on every system; one that has begun waits for its own files alone); else the files, the test in a child process, and kept or put back.
//   The one rule: what ran last is kept until something newer has passed, whoever listed the newer one. A trial is one exchange of the whole package whose journal stays open until the
//             verdict (mover.h Try), so all of the old files and what the records said of them come back when a method was lost, when the test gave no answer (trial.h Silent: nothing is
//             said against the version, the next check tries it again), when a player holds the new files (as soon as it closes: operations.h Finish) and when the PC went off (kBroken
//             times in a row) or a clock ended the test (on kCutEvenings evenings: cuts.h) = it is not tried again by itself, and the page says that its test was not finished. What did not pass is not asked for again until the core, the driver or its files are others. previous/<id> holds the last files that passed, or
//             where none did the ones before; a player's word brings those back, without a trial.
//   Tested, Keep   back to the list's versions, and no newer ones until that is undone; one part's version stays until that is undone
#pragma once
#include "cuts.h"
#include "tested.h"
#include <chrono>
#include <optional>

namespace pm { namespace components {
inline constexpr const char* kNewFolder = "staging/parts";   // what waits, each file under its SHA-256
inline constexpr const char* kFirst = "first";   // in a waiting row: nothing of the part is here
inline constexpr int kBroken = 2;   // so many trials in a row that the PC or the program broke off (taken.h kBegan) are an answer: as many as starts a player did not come back from (installed.h Fold)

struct Try {   // the host's test of parts that lie in their places, in a child process
    virtual void Before(const std::vector<std::string>&) {}   // on the files that are about to go: what fails with them already is not the new ones' fault
    virtual update::Word After(const std::vector<std::string>&) { return {}; }
    int before = 0;   // told first: on so many earlier evenings a clock ended the test of these files; it gets more time (trial.h Seconds)
    virtual std::string Waits() { return ""; }   // why a test may not begin now, or had to stand aside (update/card_wait.h); "" = it may. The version then waits as it does beside a player
    virtual ~Try() = default;
};
inline std::string Today(std::chrono::hours ago = {}) {   // ISO, UTC
    using namespace std::chrono; const auto now = floor<seconds>(system_clock::now() - ago); const auto day = floor<days>(now); const year_month_day d{ day }; const hh_mm_ss t{ now - day };
    const auto two = [](auto n) { const std::string s = std::to_string(n); return s.size() < 2 ? "0" + s : s; };
    return std::to_string(int(d.year())) + "-" + two(unsigned(d.month())) + "-" + two(unsigned(d.day())) + "T" + two(t.hours().count()) + ":" + two(t.minutes().count()) + ":" + two(t.seconds().count()) + "Z";
}

// For a host without a clock of its own: the makers are asked again after a day, and before that where a newer version is out that did not come
inline bool Due(const fs::path& root) {
    const Newest n = NewestOf(Load(root)); constexpr int kDayHours = 24;
    return n.looked < Today(std::chrono::hours(kDayHours)) || n.looked > Today() || std::any_of(n.found.begin(), n.found.end(), [](const auto& f) { return f.second.state == kTold[kClick]; });
}
struct Package { const JValue* entry = nullptr; std::vector<int> rows, here, beside = {}; };   // catalogue rows in apply order: all of this system and processor that may move, and those that are installed (none: nothing of it moves); beside: installed ones that stay for one that is kept. No entry: one part that is not here
inline void Stays(Package& p, const Newest& n) {   // what is kept leaves the package, and what runs together with it
    std::vector<int> stay; for (int i : p.rows) if (n.keeps(kCatalogue[i].id)) stay.push_back(i);
    for (size_t k = 0; k < stay.size(); k++) for (int i : p.rows) if (const Item &a = kCatalogue[i], &b = kCatalogue[stay[k]]; !std::count(stay.begin(), stay.end(), i) && (update::Needs(a, b.id) || update::Needs(b, a.id))) stay.push_back(i);
    const auto stays = [&](int i) { return std::count(stay.begin(), stay.end(), i) > 0; };
    for (int i : p.here) if (stays(i) && !n.keeps(kCatalogue[i].id)) p.beside.push_back(i);
    std::erase_if(p.rows, stays); std::erase_if(p.here, stays);
}
inline std::vector<Package> Packages(const JValue& pins, const State& s, const Facts& f, const Newest& n) {
    std::vector<Package> r;
    if (const JValue* l = pins.get("upstream")) for (const JValue& e : l->a) {
        Package p{ &e };
        if (const JValue* ids = e.get("rows")) for (const JValue& id : ids->a) if (const int i = CatalogueIndex(id.s, f.os, f.arch); i >= 0 && OnArch(kCatalogue[i], f.arch) && !IsHosted(kCatalogue[i]) && PinRow(kCatalogue[i], pins, f.arch)) p.rows.push_back(i);
        std::sort(p.rows.begin(), p.rows.end());
        for (int i : p.rows) if (Is(s, kCatalogue[i], Status::Installed)) p.here.push_back(i);
        if (p.here.empty()) continue;
        Stays(p, n); r.push_back(std::move(p));
    }
    return r;
}

struct Pipeline {
    fs::path root; update::Fs& fsys; Fetch& fetch; Verb* verb; Try& test; JValue pins; Facts facts; std::vector<On> cards{ On{} };   // pins: pins.json as the release has it; cards: what the parts run with on each card a video can play on, the first one first
    std::function<std::shared_ptr<void>()> lock; std::function<void(const std::string&)> say; Progress step;   // lock: the store's
    std::vector<std::string> only;   // ids; empty = every part
    bool plan = false;   // facts say which parts this PC is to have: those that are not here come too
    bool failed = false, held = false, looked = false, checks = false; std::optional<update::Users> plays = {};   // a version did not pass; one waits: somebody holds its part, or its test gave no answer; a maker's page was read; this run is a check; what the look at every running program said, once a run

    // ------------------------------------------------------------------ Load
    void Load(bool lookOnly) {
        checks = true;
        const State s = LoadSeen(root); const Newest n = NewestOf(s);
        const JValue here = Standing(pins, s, root, facts, Asker::Auto), now = Standing(pins, s, root, facts, Asker::Check);   // what is here, and what would be if every trial passed
        std::map<std::string, discover::Answer> pages;
        const discover::Get get = [&](const std::string& url) {
            if (const auto i = pages.find(url); i != pages.end()) return i->second;
            const std::string host = discover::Host(url); discover::Answer a;
            if (fetch.shut.count(host)) a.status = kTooOften; else if (!fetch.Dead(url)) { a.status = fetch.Page(url, a.body); fetch.Answered(url, a.status != 0); }
            if (discover::Status(a.status) == discover::End::TooOften) fetch.shut.insert(host);
            return pages[url] = a;
        };
        const std::vector<update::Installed> parts = PartsHere(root, here, s, facts);
        PinRows waiting; std::map<std::string, Told> told; std::set<std::string> asked;
        std::vector<Package> packages = Packages(now, s, facts, n); for (Package& p : Missing(now, s)) packages.push_back(std::move(p));
        for (const Package& p : packages) {
            bool ready = false; const auto along = [&](const std::string& key) { const auto w = n.waiting.find(key); return waiting.count(key) || (w != n.waiting.end() && !w->second.boolean(kFirst)); };
            for (int i : p.beside) { asked.insert(kCatalogue[i].id); if (const Record* r = Find(s, kCatalogue[i].id); r && Moved(*r, Row(i, now)))
                told[kCatalogue[i].id] = { Row(i, now).str("version"), kTold[kBeside], update::Say(kSayRunsWith, { { "part", kCatalogue[i].name }, { "other", KeptWith(i, p, n) } }) }; }
            if (p.here.empty()) continue;
            if (!p.entry && along(Key(p.here[0], now))) continue;   // its maker's package moves: once that is in, the list's row is that version's
            if (fetch.stopped || !Wanted(p)) continue;
            const auto all = [&](Told t, const discover::Version* v = nullptr) { ready = t.state == kTold[kReady]; for (int i : p.here) if (!t.state.empty()) { t.version = v ? discover::Named(*p.entry, Row(i, now), *v) : Row(i, now).str("version"); if (p.entry) told[kCatalogue[i].id] = t; else Line(kCatalogue[i].id, t, true); } };   // v: of the package; none = the list's own row
            std::map<std::string, Told> out;   // the versions that are not taken, and why
            const auto next = [&](const discover::Version& v, PinRows& rows) { bool refused = false; const std::string why = Next(p, v, now, s, parts, rows, refused); if (!why.empty()) out[v.v] = { v.v, kTold[refused ? kDidNotPass : kWaits], why }; return why; };
            const discover::Takes takes = [&](const JValue&, const discover::Version& v) { const auto o = out.find(v.v); PinRows rows; return o != out.end() ? o->second.why : next(v, rows); };
            const auto waits = [&](const PinRows& rows) { return std::all_of(p.here.begin(), p.here.end(), [&](int i) { const auto r = rows.find(Key(i, now)), w = n.waiting.find(Key(i, now)); return r == rows.end() || (w != n.waiting.end() && SameSource(w->second, r->second)); }); };   // it is here already
            const std::string have = p.entry && !n.off ? discover::Have(*p.entry, Row(p.here[0], now)) : "";
            const JValue unknown, & entry = have.empty() ? unknown : *p.entry;   // a row whose addresses say no version of this maker cannot be moved: its page is not asked
            for (bool more = true; more;) {
                more = false;
                const discover::Found f = discover::Look({ { &entry, have } }, get, takes)[0];
                looked = looked || f.end == discover::End::Read;
                if (f.end == discover::End::Read || f.end == discover::End::NoPage) for (int i : p.here) asked.insert(kCatalogue[i].id);   // whoever offers a version has been asked: what was said of one nobody names any more goes
                if (!f.waits.empty()) all(out.at(f.newest.v), &f.newest);
                PinRows rows; const bool take = !f.take.v.empty(); bool refused = false; std::string why;
                if (!take) {   // no maker has a newer one: the list's own row, where it is not the one that is here
                    for (int i : p.here) { const Record* r = Find(s, kCatalogue[i].id); const JValue& row = Row(i, now); if (p.entry && !Moved(*r, row)) continue; rows[Key(i, now)] = row; refused = refused || (r && Shut(*r, row)); }
                    if (rows.empty()) break;
                    if (refused) { if (f.waits.empty()) all({ "", kTold[kDidNotPass], update::Say(kSayFailedHere, { { "part", kCatalogue[p.here[0]].name }, { "version", Row(p.here[0], now).str("version") } }) }); break; }   // all of the package or none
                    if (!lookOnly && !waits(rows)) for (int i : p.here) if (why.empty() && rows.count(Key(i, now))) why = Stage(p, i, now);
                    all({ "", lookOnly || !why.empty() ? kTold[kClick] : kTold[kReady], why });
                    for (auto& [key, row] : rows) { Set(row, kListed, Yes()); if (!p.entry) Set(row, kFirst, Yes()); }
                } else if (!next(f.take, rows).empty()) { more = true; continue; }   // its second page says more of it
                else if (lookOnly) all({ "", kTold[kClick], "" }, &f.take);
                else if (waits(rows)) { all({ "", kTold[kReady], "" }, &f.take); break; }
                else if (const Got g = Take(p, f.take.v, now, s, parts, rows, why, refused); g == Got::Later) all({ "", kTold[kClick], why }, &f.take);
                else if (g == Got::Bad) { out[f.take.v] = { f.take.v, kTold[refused ? kDidNotPass : kWaits], why }; more = true; continue; }
                else all({ "", kTold[kReady], "" }, &f.take);
                if (!lookOnly && ready) waiting.insert(rows.begin(), rows.end());
            }
        }
        const auto writer = lock(); if (!writer) return;   // the bytes are here: the next run goes on with them
        State t = components::Load(root); Newest m = NewestOf(t); if (m.off != n.off) return;
        if (looked) m.looked = Today();
        for (const std::string& id : asked) m.found.erase(id);
        for (auto& [id, x] : told) {   // what was said of a version that did not pass, and why, stays said as long as it is that one
            if (const auto had = n.found.find(id); x.state == kTold[kDidNotPass] && had != n.found.end() && had->second.version == x.version && (had->second.state == x.state || had->second.state == kTold[kUnfinished])) x = had->second;
            m.found[id] = x; Line(id, x, true); }
        for (auto& [key, row] : waiting) if (const auto w = m.waiting.find(key); w == m.waiting.end() || !Same(w->second, row)) m.waiting[key] = row;   // the same one keeps what is known of its trials
        Put(t, m); Save(root, t);
    }

    // ------------------------------------------------------------------ Settle. The caller holds the store's lock, and what an earlier run left is ended (operations.h Finish)
    void Settle() {
        {
            State s = components::Load(root); Newest n = NewestOf(s); bool any = false;
            if (const std::vector<std::string> gone = Withdrawn(n); !gone.empty()) { any = true;
                for (const std::string& key : gone) { n.waiting.erase(key); if (const auto t = n.found.find(IdOf(key)); t != n.found.end() && (t->second.state == kTold[kReady] || t->second.state == kTold[kLater])) n.found.erase(t); } }
            const JValue now = Standing(pins, s, root, facts, Asker::Auto); std::optional<JValue> before;
            for (const Package& p : Packages(now, s, facts, n)) {   // it failed in a player: the version before it, else the list's
                const auto fails = [&](int i) { return Failed(&s.at(kCatalogue[i].id)); };
                if (std::none_of(p.here.begin(), p.here.end(), fails) || std::any_of(p.here.begin(), p.here.end(), [&](int i) { return n.waiting.count(Key(i, now)) > 0; })) continue;
                for (const bool last : { true, false }) {
                    PinRows back;
                    for (int i : p.here) { const std::string key = Key(i, now); const Record& r = s.at(kCatalogue[i].id); const auto w = n.was.find(key); const JValue* list = pins.get(key.c_str());
                        JValue row = !last ? (list ? *list : JValue{}) : w != n.was.end() && (SameVersion(r, w->second) || (r.was && SameVersion(*r.was, w->second))) ? w->second   // its package's last change: another version, or this part had no part in it
                            : r.was && (fails(i) || r.trying) ? RowOf(*r.was, key, pins, n, root, before) : Row(i, now);   // a person put it in
                        if (row.type == JValue::Object && Blocked(pins, row).empty() && !RefusedHere(r, row)) back[key] = std::move(row); }
                    if (back.size() != p.here.size()) continue;
                    const std::string why = s.at(kCatalogue[*std::find_if(p.here.begin(), p.here.end(), fails)].id).refused.back().why;
                    for (int i : p.here) n.found[kCatalogue[i].id] = { s.at(kCatalogue[i].id).version, kTold[kDidNotPass], why };   // one of them failed, all of them go
                    n.waiting.insert(back.begin(), back.end()); any = true; break;
                }
            }
            if (any) { Put(s, n); Save(root, s); }
        }
        const State s = LoadSeen(root); const JValue now = Standing(pins, s, root, facts, Asker::Auto); Newest n = NewestOf(s); std::set<std::string> known; plays.reset();
        std::vector<Package> packages = Packages(now, s, facts, n);
        for (const auto& [key, row] : n.waiting) if (const int i = CatalogueIndex(IdOf(key), facts.os, facts.arch); i >= 0 && row.boolean(kFirst) && !Is(s, kCatalogue[i], Status::Installed) && !Is(s, kCatalogue[i], Status::Removed, true)) packages.push_back({ nullptr, { i }, { i } });
        for (const Package& p : packages) {
            bool waits = false; for (int i : p.rows) waits = (Of(p, n, Key(i, now)) && known.insert(Key(i, now)).second) || waits;
            if (!waits) continue;
            const int began = In(p, s, n, now) ? 0 : Began(p, n, now); const bool rests = !checks && only.empty();   // in: the exchange that broke off had its verdict
            if (began >= kBroken || (began && rests)) { Broke(p, now, began); continue; }
            const bool later = rests && std::any_of(p.here.begin(), p.here.end(), [&](int i) { const auto t = n.found.find(kCatalogue[i].id); return t != n.found.end() && t->second.state == kTold[kLater]; });   // its test gave no answer: the next check's turn, or the user's
            if (fsys.Exists(root / install_root::kMovingJsonA)) { held = true; continue; }   // a way back waits for a player to close: its files and what the records said come first, the next run goes on
            if (!later && !fetch.stopped) Exchange(p, now);
        }
        State t = components::Load(root); n = NewestOf(t);   // what waits for a part that went meanwhile waits for nothing
        if (std::erase_if(n.waiting, [&](const auto& kv) { return !known.count(kv.first); })) { Put(t, n); Save(root, t); }
        if (n.waiting.empty()) { std::error_code e; for (fs::directory_iterator i(root / kNewFolder, e), end; !e && i != end; i.increment(e)) if (i->is_regular_file(e) && i->path().filename().string().size() == kHash) fs::remove(i->path(), e); }
    }
    // back to the tested set, or (off = false) newer versions again
    bool Tested(bool off) {
        State s = components::Load(root); Newest n = NewestOf(s);
        n.off = off; n.waiting.clear();
        if (off) { n.keep.clear(); n.found.clear(); for (const auto& [key, row] : n.taken) if (const JValue* list = pins.get(key.c_str())) if (const Record* r = Find(s, IdOf(key)); !r || !RefusedHere(*r, *list)) Set(n.waiting[key] = *list, kListed, Yes()); }   // one that failed here stays away
        Put(s, n); return Save(root, s);
    }
    // this part's version stays, or (stay = false) follows its maker again; false = no such part is here
    bool Keep(const std::string& id, bool stay) {
        State s = components::Load(root); Newest n = NewestOf(s); const JValue now = Standing(pins, s, root, facts, Asker::Auto); const int i = CatalogueIndex(id, facts.os, facts.arch);
        if (i < 0 || (stay && !Is(s, kCatalogue[i], Status::Installed)) || Key(i, now).empty()) return false;
        std::erase(n.keep, id);
        if (stay) {
            n.keep.push_back(id); const std::string key = Key(i, now); const JValue& row = Row(i, now);
            for (const Package& p : Packages(now, s, facts, {})) if (std::count(p.rows.begin(), p.rows.end(), i)) { Package left = p; Stays(left, n); for (int k : p.rows) if (!std::count(left.rows.begin(), left.rows.end(), k)) n.waiting.erase(Key(k, now)); }
            if (!n.taken.count(key) && s.at(id).version == row.str("version")) n.taken[key] = Based(row, key);   // a later list does not move it either
        }
        Put(s, n); return Save(root, s);
    }

private:
    enum class Got { Yes, Later, Bad };   // Later: the version may be good, it did not come; Bad: this version is not taken
    static constexpr int kTooOften = 429; static constexpr size_t kHash = 64;
    std::string Key(int i, const JValue& in) const { return PinKey(kCatalogue[i], in, facts.arch); }
    const JValue& Row(int i, const JValue& in) const { return *PinRow(kCatalogue[i], in, facts.arch); }
    static bool Of(const Package& p, const Newest& n, const std::string& key) { const auto w = n.waiting.find(key); return w != n.waiting.end() && w->second.boolean(kFirst) == !p.entry; }   // this row waits, and for this package
    static std::string KeptWith(int i, const Package& p, const Newest& n) {   // by name: the kept one it runs with, straight or by another that stays
        std::string r; for (const Item& it : kCatalogue) if (r.empty() && n.keeps(it.id) && (update::Needs(kCatalogue[i], it.id) || update::Needs(it, kCatalogue[i].id))) r = it.name;
        for (int k : p.beside) if (r.empty() && k != i && (update::Needs(kCatalogue[i], kCatalogue[k].id) || update::Needs(kCatalogue[k], kCatalogue[i].id))) r = kCatalogue[k].name;
        return r;
    }
    // what waits and may not go in any more: the list names another version by now, or none; or it has blocked the one that waits, or does not let it in.
    // What moves together waits together
    std::vector<std::string> Withdrawn(const Newest& n) const {
        std::vector<std::string> r;
        for (const auto& [key, row] : n.waiting) { const JValue* list = pins.get(key.c_str()); const bool listed = row.boolean(kListed);
            if (list ? !Blocked(pins, row).empty() || (listed ? !SameSource(row, *list) : !list->boolean("commit") && !InRange(list->str("accepts"), SourceVersion(pins, IdOf(key), row))) : listed) r.push_back(key); }
        const auto out = [&](const std::string& key) { return std::count(r.begin(), r.end(), key) > 0; }; const auto alone = [&](const std::string& key) { return n.waiting.at(key).boolean(kFirst); };
        if (const JValue* l = pins.get("upstream"); l && !r.empty()) for (const JValue& e : l->a) if (const JValue* ids = e.get("rows")) {
            std::vector<std::string> keys; for (const auto& [key, row] : n.waiting) if (!alone(key) && std::any_of(ids->a.begin(), ids->a.end(), [&, &key = key](const JValue& id) { return id.s == IdOf(key); })) keys.push_back(key);
            if (std::any_of(keys.begin(), keys.end(), out)) for (const std::string& key : keys) if (!out(key)) r.push_back(key);
        }
        return r;
    }
    // what the list names for this PC and is not here: the plan's word, so a part the user removed or whose unlock is off is none
    std::vector<Package> Missing(const JValue& now, const State& s) const {
        std::vector<Package> r; if (!plan) return r;
        for (const Action& a : PlanProvision(facts, s).want) if (const Item& it = kCatalogue[a.row]; a.act && !IsHosted(it) && PinRow(it, now, facts.arch) && Blocked(root, kCatalogue, it).empty()) r.push_back({ nullptr, { a.row }, { a.row } });
        return r;
    }
    bool Wanted(const Package& p) const { return only.empty() || std::any_of(p.rows.begin(), p.rows.end(), [&](int i) { return std::count(only.begin(), only.end(), kCatalogue[i].id) > 0; }); }
    static bool SameSource(const JValue& a, const JValue& b) {   // the same addresses, and so the same version, whatever was measured of it
        const auto at = [](const JValue& r) { std::string t = r.str("url"); if (const JValue* l = r.get(kFiles)) for (const JValue& f : l->a) t += "\n" + f.str("rel") + " " + f.str("url") + " " + f.str("from"); return t; };
        return at(a) == at(b);
    }
    static bool Same(const JValue& a, const JValue& b) { return SameSource(a, b) && a.str("version") == b.str("version") && a.boolean(kFirst) == b.boolean(kFirst) && (!Summed(a) || !Summed(b) || FilesId(FilesOf(a)) == FilesId(FilesOf(b))); }
    static JValue Text(const std::string& s) { JValue v; v.type = JValue::String; v.s = s; return v; }
    static JValue Yes() { JValue v; v.type = JValue::Bool; v.b = true; return v; }
    static JValue Num(uint64_t n) { JValue v; v.type = JValue::Number; v.n = double(n); return v; }
    static void Drop(JValue& o, const char* key) { std::erase_if(o.o, [&](const auto& kv) { return kv.first == key; }); }
    static void Set(JValue& o, const std::string& key, JValue v) { for (auto& [k, x] : o.o) if (k == key) { x = std::move(v); return; } o.o.push_back({ key, std::move(v) }); }
    JValue Based(JValue row, const std::string& key) const { if (const JValue* list = pins.get(key.c_str())) Set(row, "base", Text(list->str("version"))); return row; }
    void Line(const std::string& id, const Told& t, bool ok) const { say("{\"op\": \"newest\", \"id\": \"" + JsonEscape(id) + "\", \"ok\": " + (ok ? "true" : "false") + ", \"version\": \"" + JsonEscape(t.version) + "\", \"state\": \"" + t.state + "\", \"why\": \"" + JsonEscape(t.why) + "\"}"); }

    bool Failed(const Record* r) const { return std::any_of(cards.begin(), cards.end(), [&](const On& on) { return Judge(r, on).use == Use::Refused; }); }   // on one of the cards
    // it failed here, and nobody asks for it: a person who names a part gets it tried once more, the whole package with it
    bool Shut(const Record& r, const JValue& row) const { return only.empty() && RefusedHere(r, row); }
    // this version, or exactly these files, failed here with this core and driver
    bool RefusedHere(const Record& r, const JValue& row) const {
        return std::any_of(cards.begin(), cards.end(), [&](const On& on) { return std::any_of(r.refused.begin(), r.refused.end(), [&](const Refusal& q) { return Against(q, row) && Fits(q.card, on.card) && Fits(q.core, on.core) && Fits(q.driver, on.driver); }); });
    }
    // the package's rows at version v, before anything is fetched; "" = it may be taken, else why it waits
    std::string Next(const Package& p, const discover::Version& v, const JValue& now, const State& s, const std::vector<update::Installed>& parts, PinRows& rows, bool& refused) const {
        for (const discover::File& f : v.files) if (f.digest.kind == "sha256") if (const std::string why = Blocked(pins, f.digest.hex); !why.empty()) return update::Say(kSayBlocked, { { "part", kCatalogue[p.here[0]].name }, { "version", v.v }, { "why", why } });
        for (int i : p.rows) {
            const Item& it = kCatalogue[i]; const JValue& row = Row(i, now); JValue next;
            const auto words = [&](const char* say) { return update::Say(say, { { "part", it.name }, { "version", v.v } }); };
            if (!InRange(row.str("accepts"), v.v)) return words(kSayNotTaken);
            if (const std::string why = discover::Offer(*p.entry, row, v, next); !why.empty()) return why;
            const auto r = s.find(it.id); if (r != s.end() && Shut(r->second, next)) { refused = true; return words(kSayFailedHere); }
            const update::Part is = AsPart(it.id, row); const std::vector<std::string> stay = update::Stays(is, {}, parts, CardOf(facts));
            if (!stay.empty() && stay.size() >= is.files.size()) {
                for (const update::Installed& x : parts) for (const update::Tie& t : x.part.knows) if (std::count(stay.begin(), stay.end(), t.file)) return update::Say(kSayKnownFile, { { "part", it.name }, { "feature", t.feature }, { "file", t.file } });
            }
            if (JValue* files = List(next)) for (size_t k = 0; k < files->a.size(); k++) if (std::count(stay.begin(), stay.end(), update::Rel(files->a[k].str("rel")))) files->a[k] = Alone(row, row.get(kFiles)->a[k]);
            rows[Key(i, now)] = std::move(next);
        }
        return "";
    }
    static JValue* List(JValue& row) { for (auto& [k, v] : row.o) if (k == kFiles) return &v; return nullptr; }
    // a file of the row as it is, whatever address the rest of its package moves to
    static JValue Alone(const JValue& row, JValue f) {
        if (f.str("from").empty()) return f;
        JValue at, also; at.type = JValue::Object; also.type = JValue::Array; if (const JValue* more = f.get("also")) also = *more;
        at.o = { { "url", Text(row.str("url")) }, { "from", Text(f.str("from")) }, { "sha256", Text(row.str("sha256")) } }; also.a.push_back(at);
        std::erase_if(f.o, [](const auto& kv) { return kv.first == "from"; }); Set(f, "also", also);
        return f;
    }
    // the files of an archive, from the place where they were in the last one, or from another one that its maker is known to keep them in: their rows then say that one
    bool Unpacked(const JValue& entry, const fs::path& archive, const fs::path& to, const std::vector<JValue*>& files) {
        std::vector<std::string> names; for (const JValue* f : files) names.push_back(f->str("from"));
        const std::vector<std::string> first = names; bool out = false, other = true; std::error_code e;
        for (size_t way = 0; other; way++) {
            out = fetch.Unpack(archive, names, to); other = false;   // some unpackers fail without a member, some do not say so: the files do
            if (out && std::all_of(names.begin(), names.end(), [&](const std::string& n) { return fs::is_regular_file(MemberAt(to, n), e); })) { for (size_t i = 0; i < files.size(); i++) Set(*files[i], "from", Text(names[i])); return true; }
            for (size_t i = 0; i < names.size(); i++) if (const auto also = discover::Elsewhere(entry, first[i]); way < also.size()) names[i] = also[way], other = true;
        }
        return out;
    }
    // the rows' bytes: fetched, measured, trusted, and kept under their hashes
    Got Take(const Package& p, const std::string& version, const JValue& now, const State& s, const std::vector<update::Installed>& parts, PinRows& rows, std::string& why, bool& refused) {
        const fs::path in = root / kNewFolder, tmp = in / "tmp"; std::error_code e; fs::create_directories(tmp, e);
        const auto bad = [&](const std::string& w) { why = w; fs::remove_all(tmp, e); return Got::Bad; };
        uint64_t size = 0; for (int i : p.here) for (const File& f : FilesOf(Row(i, now))) size += f.size;
        if (why = Room(in, size + size); !why.empty()) return Got::Later;   // nobody says how large it is: as the one that is here, loaded and unpacked
        std::vector<discover::Download> downs; std::vector<fs::path> at; std::map<std::string, size_t> by; std::map<std::string, fs::path> open;
        const auto load = [&](const std::string& url, const std::string& digest, size_t& k) {
            if (const auto i = by.find(url); i != by.end()) { k = i->second; return true; }
            Pinned q; q.url = url; const std::string host = discover::Host(url); Sha256 name; name.Update(url.data(), url.size());
            const fs::path to = tmp / name.HexUpper();
            if (fetch.shut.count(host)) { why = std::string("its source ") + discover::kEndSay[int(discover::End::TooOften)]; return false; }
            if (!Loaded(fetch, q, to)) { why = "it could not be downloaded"; return false; }
            k = downs.size(); by[url] = k; at.push_back(to);
            const discover::Digest d = digest.empty() ? discover::Digest{} : discover::Prefixed(digest, ':');
            downs.push_back({ discover::Leaf(url), d, d.kind.empty() ? "" : d.kind == "sha256" ? fsys.Hash(to) : fetch.Digest(to, d.kind) });
            return true;
        };
        fetch.loaded = fetch.total = 0;
        std::vector<discover::Member> members; std::map<std::string, fs::path> whole; bool lacks = false;   // lacks: a file that is to stay as the list has it is another one here
        for (const bool mine : { true, false }) for (int i : p.rows) if ((std::count(p.here.begin(), p.here.end(), i) > 0) == mine) {
            const std::string key = Key(i, now); JValue& row = rows.at(key); const std::string url = row.str("url"); size_t k = 0;
            if (!mine && !by.count(url)) { rows.erase(key); continue; }   // a part that is not here, in a download of its own: it stays the list's
            if (!url.empty()) {
                if (!load(url, row.str("digest"), k)) return Got::Later;
                if (!open.count(url)) {
                    std::vector<JValue*> files; for (auto& [other, r] : rows) if (r.str("url") == url) for (JValue& f : List(r)->a) if (!f.str("from").empty()) files.push_back(&f);
                    open[url] = tmp / ("x" + std::to_string(k)); fs::create_directories(open[url], e);
                    if (!Unpacked(*p.entry, at[k], open[url], files)) return bad("version " + version + " could not be unpacked, or lacks a file of it");
                }
                const std::string sha = fsys.Hash(at[k]); if (const std::string w = Blocked(pins, sha); !w.empty()) return bad(w);
                Set(row, "sha256", Text(sha)); Set(row, "size", Num(fs::file_size(at[k], e))); std::erase_if(row.o, [](const auto& kv) { return kv.first == "digest"; });
            }
            for (JValue& f : List(row)->a) {
                if (!f.str("sha256").empty() || !f.str("copy").empty()) { lacks = lacks || (mine && !f.str("sha256").empty() && !SameText(fsys.Hash(root / f.str("rel")), f.str("sha256"))); continue; }   // it stays as it is, or is whatever another part's is
                const std::string rel = f.str("rel"), from = f.str("from"); fs::path file; size_t d = k;
                if (!f.str("text").empty()) { file = tmp / ("t" + std::to_string(whole.size())); std::ofstream(file, std::ios::binary) << f.str("text"); }
                else if (!from.empty()) file = MemberAt(open[url], from);
                else if (load(f.str("url"), f.str("digest"), d)) file = at[d];
                else return Got::Later;
                const std::string sha = fsys.Hash(file); if (sha.empty()) return bad("version " + version + " has no file " + discover::Leaf(from));
                if (const std::string w = Blocked(pins, sha); !w.empty()) return bad(w);
                Set(f, "sha256", Text(sha)); Set(f, "size", Num(fs::file_size(file, e))); std::erase_if(f.o, [](const auto& kv) { return kv.first == "digest"; });
                if (mine) whole[Upper(sha)] = file;
                if (!f.str("text").empty()) continue;
                discover::Member m{ rel, discover::Sign::None, "", d };
                if (update::Program(rel)) m.sign = fetch.Signer(file, m.signer);
                members.push_back(m);
            }
        }
        if (const std::string w = discover::Trust(p.entry->str("trust"), p.entry->str("signer"), downs, members); !w.empty()) return bad(w);
        for (int i : p.here) {
            const JValue& row = rows.at(Key(i, now)); const update::Part a = AsPart(kCatalogue[i].id, row);
            if (Shut(s.at(kCatalogue[i].id), row)) return refused = true, bad(update::Say(kSayFailedHere, { { "part", kCatalogue[i].name }, { "version", version } }));
            for (const update::Installed& x : parts) if (x.part.id != a.id) if (const std::string w = update::Fits(a, x.part, CardOf(facts)); !w.empty()) return bad(w);
        }
        for (const auto& [sha, file] : whole) { fs::rename(file, in / sha, e); if (e) { why = "a file of it could not be kept"; return Got::Later; } }
        fs::remove_all(tmp, e);
        if (lacks) { JValue next = now; for (const auto& [key, row] : rows) Set(next, key, row); for (int i : p.here) if (why.empty()) why = Stage(p, i, next); }
        return why.empty() ? Got::Yes : Got::Later;
    }
    // the list's own row: what of it is not in its place, loaded and checked, under its hashes as a maker's files are; "" = all of it. A copy of another part's file is made when it goes in
    std::string Stage(const Package& p, int i, const JValue& now) {
        const fs::path in = root / kNewFolder, tmp = in / "tmp"; std::error_code e; std::vector<Pinned> files; std::vector<Loose> got; const std::string id = kCatalogue[i].id;
        std::string why = Resolve(kCatalogue[i], now, files, facts.arch); std::erase_if(files, [](const Pinned& f) { return !f.copy.empty(); }); Near(p);
        if (why.empty()) why = Bring(root, tmp, { root }, files, fsys, fetch, [&](const char* s, const std::string& rel) { if (step) step(s, id, rel); }, got);
        if (why.empty()) for (const Loose& g : got) if (g.at != in / Upper(g.sha256)) if (!fsys.RemoveFile(in / Upper(g.sha256)) || !fsys.Move(g.at, in / Upper(g.sha256))) why = "a file of it could not be kept";
        fs::remove_all(tmp, e); return why;
    }
    // what this PC holds of the rows' files: loaded ones, and those of the version before
    void Near(const Package& p) {
        std::error_code e; fetch.holds.clear();
        for (fs::directory_iterator i(root / kNewFolder, e), end; !e && i != end; i.increment(e)) if (i->is_regular_file(e)) fetch.holds[Upper(i->path().filename().string())] = { i->path(), true };
        for (int i : p.here) { const fs::path was = root / (kPrevious + std::string(kCatalogue[i].id)); for (const fs::path& f : update::FilesBelow(was)) fetch.holds.try_emplace(Upper(fsys.Hash(was / f)), Fetch::Held{ was / f }); }
    }
    const On& With(const std::string& card) const { const auto c = std::find_if(cards.begin(), cards.end(), [&](const On& x) { return x.card == card; }); return c == cards.end() ? cards.front() : *c; }   // a word that names no card is the first one's
    // of the package's waiting rows: all of them lie here already; and how many trials of them broke off
    bool In(const Package& p, const State& s, const Newest& n, const JValue& now) const { return p.entry && std::all_of(p.here.begin(), p.here.end(), [&](int i) { const std::string key = Key(i, now); return !Of(p, n, key) || SameVersion(s.at(kCatalogue[i].id), n.waiting.at(key)); }); }
    int Began(const Package& p, const Newest& n, const JValue& now) const { int most = 0; for (int i : p.rows) if (const std::string key = Key(i, now); Of(p, n, key)) if (const JValue* b = n.waiting.at(key).get(kBegan)) most = (std::max)(most, int(b->n)); return most; }
    // the verdict against these rows: this core, driver and card do not get them again
    void Refuse(State& t, const Package& p, const JValue& next, const On& on, const std::string& why) {
        for (int i : p.here) { const std::string id = kCatalogue[i].id; const JValue& row = Row(i, next); t[id].refused.push_back({ FilesId(FilesOf(row)), row.str("version"), on.core, on.driver, Today(), why, {}, {}, {}, on.card }); }
        failed = true;
    }
    void Tell(Newest& m, const Package& p, const JValue& next, Told told, bool ok) { for (int i : p.here) { const std::string id = kCatalogue[i].id; told.version = Row(i, next).str("version"); if (p.entry) m.found[id] = told; Line(id, told, ok); } }
    static void Leave(Newest& m, const Package& p, const std::function<std::string(int)>& key) { for (int i : p.rows) if (Of(p, m, key(i))) m.waiting.erase(key(i)); }
    JValue Next(const Newest& m, const JValue& now) const { JValue next = now; for (auto& [key, row] : next.o) if (const auto w = m.waiting.find(key); w != m.waiting.end()) row = w->second; return next; }
    // the PC, or this program, ended while the package was tried: the old files are back (operations.h Finish). Once is no answer
    void Broke(const Package& p, const JValue& now, int began) {
        State t = components::Load(root); Newest m = NewestOf(t); const JValue next = Next(m, now); const std::string why = "the test was cut off, by the PC or the program ending"; const bool no = began >= kBroken;
        if (no) { On on = cards.front(); on.card.clear(); Refuse(t, p, next, on, why + ", " + std::to_string(began) + " times in a row"); }
        Tell(m, p, next, { "", kTold[no ? kUnfinished : kLater], why + (no ? ", " + std::to_string(began) + " times in a row" : "") }, !no);
        if (no) Leave(m, p, [&](int i) { return Key(i, now); });
        Put(t, m); Save(root, t);
    }
    // who plays with PushMPC: the records of what plays each time, every running program once a run, and once more right before a move
    update::Users Plays(bool move) {
        if (const update::Users film = fsys.Films()) return film;
        if (!plays || (move && !*plays)) plays = fsys.Playing();
        return *plays;
    }
    void Exchange(const Package& p, const JValue& now) {
        State t = components::Load(root); Newest m = NewestOf(t); std::vector<std::string> ids; for (int i : p.here) ids.push_back(kCatalogue[i].id);
        const bool first = !p.entry, back = std::any_of(ids.begin(), ids.end(), [&](const std::string& id) { return Failed(Find(t, id)); }), judged = !m.off && !back && !first;   // a version that ran here before is not tried again
        const JValue next = Next(m, now); const Store at{ root, kCatalogue, &next, facts }; const auto key = [&](int i) { return Key(i, now); };
        const auto save = [&] { Put(t, m); return Save(root, t); }; const auto again = [&] { t = components::Load(root); m = NewestOf(t); };
        update::Mover mover{ root, fsys, [&](const std::vector<std::string>& moved, bool moving, std::optional<bool> trying) { return !Mark(t, at, moved, moving, trying) || Save(root, t); } };
        std::string why; const auto busy = [&](bool move) { const update::Users who = Plays(move); if (who) why = who.Why(); return bool(who); };
        bool use = busy(first), in = false, tries = false; update::Word ran; PinRows was; std::map<std::string, Record> had; std::vector<Coming> rows;   // use: asked before the test, it must not run beside a film; in: the new files lie in their places; was, had: what is here now
        Near(p);
        if (first && !use) {
            if (const Result r = Execute(root, { Op::Install, ids[0], By::Auto }, kCatalogue, JsonText(next), fsys, fetch, step, verb, facts); !r.ok) why = r.why, use = r.inUse;
            again();
        } else if (!use) {
            std::optional<JValue> before;
            for (int i : p.here) {
                const std::string id = kCatalogue[i].id; const Record& r = t.at(id); Coming c{ &kCatalogue[i], {}, {}, kPrevious + id }; had[id] = r;
                if (!r.files.empty()) was[key(i)] = RowOf(r, key(i), pins, m, root, before);
                if (why.empty()) why = Resolve(*c.it, next, c.files, facts.arch);
                if (why.empty()) why = Blocked(root, kCatalogue, *c.it);
                if (why.empty()) why = Bring(root, root / kTemp / id, { root }, c.files, fsys, fetch, [&](const char* s, const std::string& rel) { if (step) step(s, id, rel); }, c.got);
                rows.push_back(std::move(c));
            }
            if (why.empty()) why = Legs(mover.legs, at, t, rows, fsys);
            tries = why.empty() && judged && !mover.legs.empty();
            if (tries) { test.before = 0; for (int i : p.here) test.before = (std::max)(test.before, CutsBefore(m, kCatalogue[i].id, Row(i, next).str("version"), Now())); why = test.Waits(); if (why.empty()) test.Before(ids), why = test.Waits(); use = !why.empty(); }
            if (why.empty() && !mover.legs.empty() && !(use = busy(true))) {   // asked before anything is marked: what is marked no player loads
                const Newest calm = m; std::string err;
                for (const std::string& id : ids) JsonParse(RecordText(had[id]), m.trial[id], err);
                for (const auto& [part, names] : Served(ids)) if (const Record* r = Find(t, part)) JsonParse(RecordText(*r), m.trial[part], err);   // what is known of the engine's methods goes with the files they run on
                if (tries) { const int began = Began(p, m, now); for (int i : p.rows) if (Of(p, m, key(i))) Set(m.waiting[key(i)], kBegan, Num(began + 1)); for (update::Leg& l : mover.legs) l.way = update::Way::Try; }
                mover.unkept = !save(); const update::Went went = mover.unkept ? update::Went::Back : mover.Go(false); in = went == update::Went::Done;
                if (!in) use = went == update::Went::Held, why = WhyNot(mover, went), m = calm;
                else if (tries) ran = test.After(ids), again();
                else m = NewestOf(t);
            }
        }
        int evenings = 0; if (ran.cut) for (int i : p.here) evenings = (std::max)(evenings, NoteCut(m, kCatalogue[i].id, Row(i, next).str("version"), Now()));
        else if (tries && ran.said != update::Said::Silent) for (int i : p.here) ForgetCut(m, kCatalogue[i].id, Row(i, next).str("version"));
        const bool ends = evenings >= update::kCutEvenings, no = ran.said == update::Said::Lost || ends, silent = ran.said == update::Said::Silent && !ends;
        if (silent && !ran.cut && !(why = test.Waits()).empty()) use = true;   // it stood aside: nothing is known of the version
        if (no) why = ends ? std::string(update::kSayCut) + ", on " + std::to_string(evenings) + " days" : ran.why;
        if (why.empty() && update::Stays(ran)) {
            for (const Coming& c : rows) Describe(t[c.it->id], Pins(root, c.files, Row(CatalogueIndex(c.it->id, facts.os, facts.arch), next)), false);   // also of a part whose files are the same in this version
            for (const auto& [card, words] : ran.words) TakeWords(t, With(card), words, Today());
            for (const std::string& id : ids) {   // each part for itself: one that no test opened is not "passed" because another of its package is
                Record& r = t[id]; bool passed = false;
                for (const auto& [part, names] : Served({ id })) for (const std::string& name : names) for (const auto& [card, words] : ran.words) if (const auto said = words.find(name); said != words.end() && update::Passes(said->second)) Pass(r.passed, With(card), Today(), { name }), passed = true;
                if (passed || !(judged || first)) r.trying = false;
                if (const JValue& row = Row(CatalogueIndex(id, facts.os, facts.arch), next); true) std::erase_if(r.refused, [&](const Refusal& q) { return Against(q, row); });   // it is in: what an earlier trial said of it is over
            }
            // neither this version nor the one before it has passed here: the way back stays the one that has
            const auto passed = [](const Passed& x) { return !x.date.empty(); };
            const bool older = tries && std::any_of(mover.legs.begin(), mover.legs.end(), [&](const update::Leg& l) { const Record& h = had[l.id]; return !passed(t[l.id].passed) && !passed(h.passed) && h.was && passed(h.was->passed); });
            if (older) for (update::Leg& l : mover.legs) if (const Record& h = had[l.id]; h.was) l.older = true, t[l.id].was = h.was;
            for (int i : p.here) if (const Record& r = t[kCatalogue[i].id]; back) m.was[key(i)] = Row(i, next); else if (!judged) m.was.erase(key(i));
                else if (in && !older && was.count(key(i))) m.was[key(i)] = was[key(i)];
                else if (!in && r.was) { std::optional<JValue> before; m.was[key(i)] = RowOf(*r.was, key(i), pins, m, root, before); }   // it lay here already: an exchange that broke off had ended with it
            for (int i : p.rows) if (Of(p, m, key(i))) {
                JValue row = m.waiting[key(i)]; Drop(row, kFirst); Drop(row, kBegan); Drop(row, kListed); const JValue* list = pins.get(key(i).c_str()); const auto h = had.find(kCatalogue[i].id);
                if (list && (SameRow(row, *list) || (back && h != had.end() && SameVersion(h->second, *list)))) m.taken.erase(key(i)); else m.taken[key(i)] = Based(row, key(i));   // what comes back for the list's own row is no version beyond it
                m.waiting.erase(key(i));
            }
            for (int i : p.here) { const std::string id = kCatalogue[i].id; if (!back) m.found.erase(id); else t[id].was.reset(); Line(id, { Row(i, next).str("version"), "in", "" }, true); }   // what failed is no way back
            m.trial.clear(); if (in) mover.Keep();   // from here on the new files stand
            save(); if (in) mover.End();
            if (back) for (const std::string& id : ids) fsys.Remove(root / (kPrevious + id));
            return;
        }
        // all of the old files stay or come back; where a player opened the new ones meanwhile, the next run brings them
        if (no) Refuse(t, p, next, With(ran.card), why);
        if (silent) for (int i : p.rows) if (Of(p, m, key(i))) Drop(m.waiting[key(i)], kBegan);
        if (!use && !silent) Leave(m, p, key);
        Tell(m, p, next, { "", use ? kTold[kReady] : ends ? kTold[kUnfinished] : no ? kTold[kDidNotPass] : silent ? kTold[kLater] : kTold[kClick], why }, use || silent);
        (use || silent ? held : failed) = true;
        save();
        if (std::vector<std::string> moved; in) { for (const update::Leg& l : mover.legs) moved.push_back(l.id); if (mover.Back(moved) == update::Went::Done) mover.End(); }
    }
};
} }  // namespace pm::components
