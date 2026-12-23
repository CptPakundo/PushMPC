// logic/components/newest.h: a maker's newest version on this PC, from its page to its place and, where it does not pass, back. Pure: the host brings
// the pages, the bytes, the signatures and the test (Fetch, Try). What is found is discover.h's, who is trusted trust.h's, what fits update.h's, the exchange operations.h's
// (the one mover), the notes installed.h's; this is their order, and what stands in the record afterwards (taken.h).
//   Package   one upstream entry with its rows: what a maker releases together moves together, all of its installed rows or none
//   Load      page -> the newest version that may be taken (accepts, the block list, what failed here) -> fetched into <kNewFolder>, measured, trusted, asked
//             again by its measured hashes -> its rows wait. A version that is no good is out for this run and the next older one is asked. A file a part here knows by its
//             bytes stays as it is, with those that move together with it. The list's own newer row waits the same way: its hashes are known, no maker is asked.
//             What the list names for this PC and is not here (Missing) comes the same way, each part alone: a first install has nothing to be compared with or to go
//             back to, so it goes in without a test. The store's lock is held for the one write at the end only: a long download holds nobody up.
//   Settle    under the store's lock: a part a player's note says failed gets the version before it, else the list's; then every waiting package: in use = it goes on
//             waiting (a test runs the core on the graphics card, so a package that is tried asks for the core's folder too); else the files, the test in a child process, and kept or put back. Going back takes the files from previous/<id>, else loads them. A test without
//             an answer (trial.h Silent) puts them back too, says nothing against the version, and the next check tries it again.
//   Tested, Keep   back to the list's versions, and no newer ones until that is undone; one part's version stays until that is undone
#pragma once
#include "tested.h"
#include <chrono>

namespace pm { namespace components {
inline constexpr const char* kNewFolder = "staging/parts";   // what waits, each file under its SHA-256
inline constexpr const char* kFirst = "first";   // in a waiting row: nothing of the part is here

struct Try {   // the host's test of parts that lie in their places, in a child process
    virtual void Before(const std::vector<std::string>&) {}   // on the files that are about to go: what fails with them already is not the new ones' fault
    virtual update::Word After(const std::vector<std::string>&) { return {}; }
    virtual ~Try() = default;
};
inline std::string Today() {   // ISO, UTC
    using namespace std::chrono; const auto now = floor<seconds>(system_clock::now()); const auto day = floor<days>(now); const year_month_day d{ day }; const hh_mm_ss t{ now - day };
    const auto two = [](auto n) { const std::string s = std::to_string(n); return s.size() < 2 ? "0" + s : s; };
    return std::to_string(int(d.year())) + "-" + two(unsigned(d.month())) + "-" + two(unsigned(d.day())) + "T" + two(t.hours().count()) + ":" + two(t.minutes().count()) + ":" + two(t.seconds().count()) + "Z";
}

inline update::Part AsPart(const std::string& id, const JValue& row) {
    update::Part p = PartOf(row, ""); p.id = id; p.files.clear();
    for (const File& f : FilesOf(row)) if (!f.sha256.empty()) p.files[update::Rel(f.path)] = f.sha256;
    return p;
}

struct Package { const JValue* entry = nullptr; std::vector<int> rows, here; };   // catalogue rows in apply order: all of this system and processor, and those that are installed. No entry: one part that is not here
inline std::vector<Package> Packages(const JValue& pins, const State& s, const Facts& f) {
    std::vector<Package> r;
    if (const JValue* l = pins.get("upstream")) for (const JValue& e : l->a) {
        Package p{ &e };
        if (const JValue* ids = e.get("rows")) for (const JValue& id : ids->a) if (const int i = CatalogueIndex(id.s, f.os, f.arch); i >= 0 && OnArch(kCatalogue[i], f.arch) && !IsHosted(kCatalogue[i]) && PinRow(kCatalogue[i], pins, f.arch)) p.rows.push_back(i);
        std::sort(p.rows.begin(), p.rows.end());
        for (int i : p.rows) if (Is(s, kCatalogue[i], Status::Installed)) p.here.push_back(i);
        if (!p.here.empty()) r.push_back(std::move(p));
    }
    return r;
}

struct Pipeline {
    fs::path root; update::Fs& fsys; Fetch& fetch; Verb* verb; Try& test; JValue pins; Facts facts; std::vector<On> cards{ On{} };   // pins: pins.json as the release has it; cards: what the parts run with on each card a video can play on, the first one first
    std::function<std::shared_ptr<void>()> lock; std::function<void(const std::string&)> say; Progress step;   // lock: the store's
    std::vector<std::string> only;   // ids; empty = every part
    bool plan = false;   // facts say which parts this PC is to have: those that are not here come too
    bool failed = false, held = false, looked = false;   // a version did not pass; one waits: somebody holds its part, or its test gave no answer; this run is a check

    // ------------------------------------------------------------------ Load
    void Load(bool lookOnly) {
        const State s = LoadSeen(root); const Newest n = NewestOf(s);
        const JValue now = Standing(pins, s);
        std::map<std::string, discover::Answer> pages;
        const discover::Get get = [&](const std::string& url) {
            if (const auto i = pages.find(url); i != pages.end()) return i->second;
            const std::string host = discover::Host(url); discover::Answer a;
            if (fetch.shut.count(host)) a.status = kTooOften; else if (!fetch.Dead(url)) { a.status = fetch.Page(url, a.body); fetch.Answered(url, a.status != 0); }
            if (discover::Status(a.status) == discover::End::TooOften) fetch.shut.insert(host);
            return pages[url] = a;
        };
        const std::vector<update::Installed> parts = Parts(now, s);
        PinRows waiting; std::map<std::string, Told> told; std::set<std::string> asked;
        std::vector<Package> packages = Packages(now, s, facts); for (Package& p : Missing(now, s)) packages.push_back(std::move(p));
        for (const Package& p : packages) {
            bool ready = false; const auto along = [&](const std::string& key) { const auto w = n.waiting.find(key); return waiting.count(key) || (w != n.waiting.end() && !w->second.boolean(kFirst)); };
            if (!p.entry && along(Key(p.here[0], now))) continue;   // its maker's package moves: once that is in, the list's row is that version's
            if (fetch.stopped || !Wanted(p) || std::any_of(p.rows.begin(), p.rows.end(), [&](int i) { return n.keeps(kCatalogue[i].id); })) continue;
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
                if (f.end == discover::End::Read) { looked = true; for (int i : p.here) asked.insert(kCatalogue[i].id); }
                if (!f.waits.empty()) all(out.at(f.newest.v), &f.newest);
                PinRows rows; const bool take = !f.take.v.empty(); bool refused = false; std::string why;
                if (!take) {   // no maker has a newer one: the list's own row, where it is not the one that is here
                    for (int i : p.here) { const Record* r = Find(s, kCatalogue[i].id); const JValue& row = Row(i, now); if ((!p.entry || Moved(n, Key(i, now), *r, row)) && !(r && RefusedHere(*r, row))) rows[Key(i, now)] = row; }
                    if (rows.empty()) break;
                    if (!lookOnly && !waits(rows)) for (int i : p.here) if (why.empty() && rows.count(Key(i, now))) why = Stage(i, now);
                    all({ "", lookOnly || !why.empty() ? kTold[kClick] : kTold[kReady], why });
                    if (!p.entry) for (auto& [key, row] : rows) Set(row, kFirst, Yes());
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
        for (const auto& [id, x] : told) { m.found[id] = x; Line(id, x, true); }
        for (auto& [key, row] : waiting) m.waiting[key] = row;
        Put(t, m); Save(root, t);
    }

    // ------------------------------------------------------------------ Settle. The caller holds the store's lock, and what an earlier run left is ended (operations.h Finish)
    void Settle() {
        {
            State s = components::Load(root); Newest n = NewestOf(s); const JValue now = Standing(pins, s); bool any = false;
            for (const Package& p : Packages(now, s, facts)) {   // it failed in a player: the version before it, else the list's
                const auto fails = [&](int i) { return Failed(&s.at(kCatalogue[i].id)); };
                if (std::none_of(p.here.begin(), p.here.end(), fails) || std::any_of(p.here.begin(), p.here.end(), [&](int i) { return n.waiting.count(Key(i, now)) > 0 || n.keeps(kCatalogue[i].id); })) continue;
                for (const bool before : { true, false }) {
                    PinRows back;
                    for (int i : p.here) { const std::string key = Key(i, now); const auto w = n.was.find(key); const JValue* row = before ? w == n.was.end() ? nullptr : &w->second : pins.get(key.c_str());
                        if (row && Blocked(pins, *row).empty() && !RefusedHere(s.at(kCatalogue[i].id), *row)) back[key] = *row; }
                    if (back.size() != p.here.size()) continue;
                    const std::string why = s.at(kCatalogue[*std::find_if(p.here.begin(), p.here.end(), fails)].id).refused.back().why;
                    for (int i : p.here) n.found[kCatalogue[i].id] = { s.at(kCatalogue[i].id).version, kTold[kDidNotPass], why };   // one of them failed, all of them go
                    n.waiting.insert(back.begin(), back.end()); any = true; break;
                }
            }
            if (any) { Put(s, n); Save(root, s); }
        }
        const State s = LoadSeen(root); const JValue now = Standing(pins, s); Newest n = NewestOf(s); std::set<std::string> known;
        std::vector<Package> packages = Packages(now, s, facts);
        for (const auto& [key, row] : n.waiting) if (const int i = CatalogueIndex(IdOf(key), facts.os, facts.arch); i >= 0 && row.boolean(kFirst) && !Is(s, kCatalogue[i], Status::Installed) && !Is(s, kCatalogue[i], Status::Removed, true)) packages.push_back({ nullptr, { i }, { i } });
        for (const Package& p : packages) {
            bool waits = false; for (int i : p.rows) waits = (Of(p, n, Key(i, now)) && known.insert(Key(i, now)).second) || waits;
            const bool later = !looked && only.empty() && std::any_of(p.here.begin(), p.here.end(), [&](int i) { const auto t = n.found.find(kCatalogue[i].id); return t != n.found.end() && t->second.state == kTold[kLater]; });   // its test gave no answer: the next check's turn, or the user's
            if (waits && !later && !fetch.stopped) Exchange(p, now);
        }
        State t = components::Load(root); n = NewestOf(t);   // what waits for a part that went meanwhile waits for nothing
        if (std::erase_if(n.waiting, [&](const auto& kv) { return !known.count(kv.first); })) { Put(t, n); Save(root, t); }
        if (n.waiting.empty()) { std::error_code e; for (fs::directory_iterator i(root / kNewFolder, e), end; !e && i != end; i.increment(e)) if (i->is_regular_file(e) && i->path().filename().string().size() == kHash) fs::remove(i->path(), e); }
    }
    // back to the tested set, or (off = false) newer versions again
    bool Tested(bool off) {
        State s = components::Load(root); Newest n = NewestOf(s); const JValue now = Standing(pins, s);
        n.off = off; n.waiting.clear();
        if (off) { n.keep.clear(); n.found.clear(); for (const auto& [key, row] : n.taken) if (const JValue* list = pins.get(key.c_str())) n.waiting[key] = *list; }
        Put(s, n); return Save(root, s);
    }
    // this part's version stays, or (stay = false) follows its maker again; false = no such part is here
    bool Keep(const std::string& id, bool stay) {
        State s = components::Load(root); Newest n = NewestOf(s); const JValue now = Standing(pins, s); const int i = CatalogueIndex(id, facts.os, facts.arch);
        if (i < 0 || (stay && !Is(s, kCatalogue[i], Status::Installed)) || Key(i, now).empty()) return false;
        std::erase(n.keep, id);
        if (stay) {
            n.keep.push_back(id); const std::string key = Key(i, now); const JValue& row = Row(i, now);
            for (const Package& p : Packages(now, s, facts)) if (std::count(p.rows.begin(), p.rows.end(), i)) for (int k : p.rows) n.waiting.erase(Key(k, now));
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
    static JValue Text(const std::string& s) { JValue v; v.type = JValue::String; v.s = s; return v; }
    static JValue Yes() { JValue v; v.type = JValue::Bool; v.b = true; return v; }
    static JValue Num(uint64_t n) { JValue v; v.type = JValue::Number; v.n = double(n); return v; }
    static void Set(JValue& o, const std::string& key, JValue v) { for (auto& [k, x] : o.o) if (k == key) { x = std::move(v); return; } o.o.push_back({ key, std::move(v) }); }
    JValue Based(JValue row, const std::string& key) const { if (const JValue* list = pins.get(key.c_str())) Set(row, "base", Text(list->str("version"))); return row; }
    void Line(const std::string& id, const Told& t, bool ok) const { say("{\"op\": \"newest\", \"id\": \"" + JsonEscape(id) + "\", \"ok\": " + (ok ? "true" : "false") + ", \"version\": \"" + JsonEscape(t.version) + "\", \"state\": \"" + t.state + "\", \"why\": \"" + JsonEscape(t.why) + "\"}"); }

    bool Failed(const Record* r) const { return std::any_of(cards.begin(), cards.end(), [&](const On& on) { return Judge(r, on).use == Use::Refused; }); }   // on one of the cards
    // this version, or exactly these files, failed here with this core and driver
    bool RefusedHere(const Record& r, const JValue& row) const {
        Record x; x.files = FilesOf(row); const std::string id = FilesId(x), version = row.str("version");
        return std::any_of(cards.begin(), cards.end(), [&](const On& on) { return std::any_of(r.refused.begin(), r.refused.end(), [&](const Refusal& q) { return Covers(q, id, on) || (!version.empty() && q.version == version && Covers(q, q.files, on)); }); });
    }
    // what is here and what each says of the others: the units by their manifests, the parts by their rows
    std::vector<update::Installed> Parts(const JValue& now, const State& s) const {
        std::vector<update::Installed> r;
        for (int i = 0; i < int(std::size(kCatalogue)); i++) if (Here(kCatalogue, i, facts)) {
            const Item& it = kCatalogue[i]; update::Installed x; x.present = true; JValue v; std::string err;
            if (std::string_view(it.source) == "release") { if (!JsonParse(ManifestValue(root / it.folder, "contract"), v, err)) continue; x.part = PartOf(v, it.folder); x.part.id = it.id; }
            else if (const JValue* row = PinRow(it, now, facts.arch); row && Is(s, it, Status::Installed)) x.part = AsPart(it.id, *row);
            else continue;
            r.push_back(std::move(x));
        }
        return r;
    }
    // the package's rows at version v, before anything is fetched; "" = it may be taken, else why it waits
    std::string Next(const Package& p, const discover::Version& v, const JValue& now, const State& s, const std::vector<update::Installed>& parts, PinRows& rows, bool& refused) const {
        for (const discover::File& f : v.files) if (f.digest.kind == "sha256") if (const std::string why = Blocked(pins, f.digest.hex); !why.empty()) return update::Say(kSayBlocked, { { "part", kCatalogue[p.here[0]].name }, { "version", v.v }, { "why", why } });
        for (int i : p.rows) {
            const Item& it = kCatalogue[i]; const JValue& row = Row(i, now); JValue next;
            const auto words = [&](const char* say) { return update::Say(say, { { "part", it.name }, { "version", v.v } }); };
            if (!InRange(row.str("accepts"), v.v)) return words(kSayNotTaken);
            if (const std::string why = discover::Offer(*p.entry, row, v, next); !why.empty()) return why;
            const auto r = s.find(it.id); if (r != s.end() && RefusedHere(r->second, next)) { refused = true; return words(kSayFailedHere); }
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
        std::vector<discover::Member> members; std::map<std::string, fs::path> whole;
        for (const bool mine : { true, false }) for (int i : p.rows) if ((std::count(p.here.begin(), p.here.end(), i) > 0) == mine) {
            const std::string key = Key(i, now); JValue& row = rows.at(key); const std::string url = row.str("url"); size_t k = 0;
            if (!mine && !by.count(url)) { rows.erase(key); continue; }   // a part that is not here, in a download of its own: it stays the list's
            if (!url.empty()) {
                if (!load(url, row.str("digest"), k)) return Got::Later;
                if (!open.count(url)) {
                    std::vector<std::string> names; for (const auto& [other, r] : rows) if (r.str("url") == url) for (const JValue& f : r.get(kFiles)->a) if (!f.str("from").empty()) names.push_back(f.str("from"));
                    open[url] = tmp / ("x" + std::to_string(k)); fs::create_directories(open[url], e);
                    if (!fetch.Unpack(at[k], names, open[url])) return bad("version " + version + " could not be unpacked, or lacks a file of it");
                }
                const std::string sha = fsys.Hash(at[k]); if (const std::string w = Blocked(pins, sha); !w.empty()) return bad(w);
                Set(row, "sha256", Text(sha)); Set(row, "size", Num(fs::file_size(at[k], e))); std::erase_if(row.o, [](const auto& kv) { return kv.first == "digest"; });
            }
            for (JValue& f : List(row)->a) {
                if (!f.str("sha256").empty() || !f.str("copy").empty()) continue;   // it stays as it is, or is whatever another part's is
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
                if (discover::EndsAs(rel, { ".dll", ".exe", ".pyd" })) m.sign = fetch.Signer(file, m.signer);
                members.push_back(m);
            }
        }
        if (const std::string w = discover::Trust(p.entry->str("trust"), p.entry->str("signer"), downs, members); !w.empty()) return bad(w);
        for (int i : p.here) {
            const JValue& row = rows.at(Key(i, now)); const update::Part a = AsPart(kCatalogue[i].id, row);
            if (RefusedHere(s.at(kCatalogue[i].id), row)) return refused = true, bad(update::Say(kSayFailedHere, { { "part", kCatalogue[i].name }, { "version", version } }));
            for (const update::Installed& x : parts) if (x.part.id != a.id) if (const std::string w = update::Fits(a, x.part, CardOf(facts)); !w.empty()) return bad(w);
        }
        for (const auto& [sha, file] : whole) { fs::rename(file, in / sha, e); if (e) { why = "a file of it could not be kept"; return Got::Later; } }
        fs::remove_all(tmp, e);
        return Got::Yes;
    }
    // the list's own row: what of it is not in its place, loaded and checked, under its hashes as a maker's files are; "" = all of it. A copy of another part's file is made when it goes in
    std::string Stage(int i, const JValue& now) {
        const fs::path in = root / kNewFolder, tmp = in / "tmp"; std::error_code e; std::vector<Pinned> files; std::vector<Loose> got; const std::string id = kCatalogue[i].id;
        std::string why = Resolve(kCatalogue[i], now, files, facts.arch); std::erase_if(files, [](const Pinned& p) { return !p.copy.empty(); }); Near({});
        if (why.empty()) why = Bring(root, tmp, { root }, files, fsys, fetch, [&](const char* s, const std::string& rel) { if (step) step(s, id, rel); }, got);
        if (why.empty()) for (const Loose& g : got) if (!fsys.RemoveFile(in / Upper(g.sha256)) || !fsys.Move(g.at, in / Upper(g.sha256))) why = "a file of it could not be kept";
        fs::remove_all(tmp, e); return why;
    }
    // what this PC holds of the rows' files: loaded ones, and those of the version before
    void Near(const Package& p) {
        std::error_code e; fetch.holds.clear();
        for (fs::directory_iterator i(root / kNewFolder, e), end; !e && i != end; i.increment(e)) if (i->is_regular_file(e)) fetch.holds[Upper(i->path().filename().string())] = i->path();
        for (int i : p.here) { const fs::path was = root / (kPrevious + std::string(kCatalogue[i].id)); for (const fs::path& f : update::FilesBelow(was)) fetch.holds[Upper(fsys.Hash(was / f))] = was / f; }
    }
    const On& With(const std::string& card) const { const auto c = std::find_if(cards.begin(), cards.end(), [&](const On& x) { return x.card == card; }); return c == cards.end() ? cards.front() : *c; }   // a word that names no card is the first one's
    void Exchange(const Package& p, const JValue& now) {
        const State s = LoadSeen(root); const Newest n = NewestOf(s);
        const bool first = !p.entry, back = std::any_of(p.here.begin(), p.here.end(), [&](int i) { return Failed(Find(s, kCatalogue[i].id)); }), judged = !n.off && !back && !first;   // a version that ran here before is not tried again
        JValue next = now; std::vector<std::string> ids; std::string why; bool use = false;
        const auto holder = [&] {
            std::set<std::string> asks; for (int i : p.here) if (n.waiting.count(Key(i, now))) for (const std::string& folder : Asks(kCatalogue, kCatalogue[i])) asks.insert(folder);
            if (judged) for (const auto& r : kRows) if (r.check == Check::CoreStartup) asks.insert(r.folder);
            for (const std::string& folder : asks) if (const std::string who = fsys.Holders(root / folder); !who.empty()) return "in use by " + who;
            return std::string(); };
        for (auto& [key, row] : next.o) if (const auto w = n.waiting.find(key); w != n.waiting.end()) row = w->second;
        for (int i : p.here) ids.push_back(kCatalogue[i].id);
        const auto bring = [&](const std::string& id, const JValue& to) { Near(p); return Execute(root, { first ? Op::Install : Op::Repair, id, By::Auto }, kCatalogue, JsonText(to), fsys, fetch, step, verb, facts); };
        size_t done = 0; why = holder(); use = !why.empty();   // asked before the test: it must not run beside a film
        if (judged && !use) test.Before(ids);
        for (; done < ids.size() && !use; done++) { const Result r = bring(ids[done], next); if (!r.ok) { why = r.why; use = r.inUse; break; } }
        const update::Word ran = why.empty() && judged ? test.After(ids) : update::Word{}; const bool no = ran.said == update::Said::Lost, silent = ran.said == update::Said::Silent;
        if (no) why = ran.why;
        if (why.empty() && update::Stays(ran)) {
            State t = components::Load(root); Newest m = NewestOf(t);
            for (const auto& [card, words] : ran.words) TakeWords(t, With(card), words, Today());
            for (const std::string& id : ids) {   // each part for itself: one that no test opened is not "passed" because another of its package is
                Record& r = t[id]; bool passed = false;
                for (const auto& [part, names] : Served({ id })) for (const std::string& name : names) for (const auto& [card, words] : ran.words) if (const auto said = words.find(name); said != words.end() && update::Passes(said->second)) Pass(r.passed, With(card), Today(), { name }), passed = true;
                if (passed || !(judged || first)) r.trying = false;
            }
            for (int i : p.rows) if (const std::string key = Key(i, now); Of(p, m, key)) {
                JValue row = m.waiting[key]; std::erase_if(row.o, [](const auto& kv) { return kv.first == kFirst; }); const JValue* list = pins.get(key.c_str());
                if (judged) m.was[key] = Row(i, now); else m.was.erase(key);
                if (list && SameRow(row, *list)) m.taken.erase(key); else m.taken[key] = Based(row, key);
                m.waiting.erase(key);
            }
            for (int i : p.here) { const std::string id = kCatalogue[i].id; if (!back) m.found.erase(id); Line(id, { Row(i, next).str("version"), "in", "" }, true); }
            Put(t, m); Save(root, t); return;
        }
        // all of it goes back; a file a player opened meanwhile keeps the rest waiting too
        Told told{ "", use ? kTold[kReady] : no ? kTold[kDidNotPass] : silent ? kTold[kLater] : kTold[kClick], why };
        for (size_t k = 0; !first && k < (std::min)(done + !use, ids.size()); k++) if (const Result r = bring(ids[k], now); !r.ok) told.why += "; " + r.why;
        State t = components::Load(root); Newest m = NewestOf(t);
        if (!first) for (const auto& [part, names] : Served(ids)) if (const Record* had = Find(s, part); had && !std::count(ids.begin(), ids.end(), part)) t[part] = *had;   // the files its methods run on are the old ones again: so is what is known of them
        for (int i : p.here) {
            const std::string id = kCatalogue[i].id; told.version = Row(i, next).str("version"); if (first) { Line(id, told, use); continue; }
            Record& r = t[id]; if (!use) r.trying = false;
            if (no) { const On on = With(ran.card); Record x; x.files = FilesOf(Row(i, next)); r.refused.push_back({ FilesId(x), Row(i, next).str("version"), on.core, on.driver, Today(), why, {}, {}, {}, on.card }); }
            m.found[id] = told; Line(id, told, use || silent);
            if (!use && !silent && Is(t, kCatalogue[i], Status::Installed)) fsys.Remove(root / (kPrevious + id));   // it holds what just failed
        }
        if (!use && !silent) for (int i : p.rows) if (Of(p, m, Key(i, now))) m.waiting.erase(Key(i, now));
        (use || silent ? held : failed) = true;
        Put(t, m); Save(root, t);
    }
};
} }  // namespace pm::components
