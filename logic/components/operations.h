// logic/components/operations.h: the operations on one catalogue row (design notes-dr-cm read.md (3)): Install, Repair, Uninstall,
// Reinstall, Fresh. Pure apart from what the host injects: the file system (pm::update::Fs, the update loop's: Hash "" = missing, RemoveFile:
// one file, never a folder) and the fetch of pinned files (files.h).
//   Blocked   a row whose files lie in a release row's folder (the runtime's) needs that row there: its manifest lists them (manifest.h). A file
//             not removed (a folder, a held file) stops the operation; its record stays.
//   Execute   the executor: runs the request on <root> and writes the outcome through the store's one writer (Save):
//     Install   fetch each file whose hash differs (one that fails: none is changed); then installed/<by> (a by:user record stays by:user). A user's act wins over an older removal by the user (the way
//               back from a Setup No); an Auto act never does (refused). Rows it requires that the user removed come back with it, and its
//               dependency rows that are not there come too (of "a/b" the last where none is installed).
//     Repair    hash every file, re-fetch ONLY the bad or missing ones; a row the user removed (a Repair holds a No) or with no installed /
//               failed record (Repair never installs) is refused.
//     Uninstall lists the installed rows that require it; a required row is refused (Repair only); a dependency row is refused by
//               name while rows installed or wanted on this PC require it ("Still needed by: A, B"); listed dependants refuse it unless
//               withDependants (then they go first); an Auto act on a by:user row is refused; files removed, record removed/<by>.
//     Reinstall every file is brought anew, then they take the old ones' places: one that cannot be brought leaves the part and its record as they were.
//               Fresh = Reinstall: no row names a data folder of its own yet.
//   New files take their places through the one mover (logic/update/mover.h), the owner's manifest as one of them: whatever breaks off, a part is whole, old or
//   new. A change of version keeps the old files in previous/<id>. Legs makes the exchange of any number of rows, all of them or none. Finish ends what an earlier run left, before anything else is done.
//   A script row (source script:<file>) has no pinned files: the host's Verb runs its script's install / uninstall. Uninstall runs it
//   only on an installed or failed record: a part somebody else put there (a package manager, the user) is never touched.
//   A release row with a step (one of Setup's steps sets it up) runs through the same Verb: the host asks Setup's own step, a new one from the
//   installed release's own package (Ready brings it before anything is taken out). What lies on the disk says whether it is there (components.h Seen).
//   A row's pin data may name a file that a change of its files makes out of date (resets: a measurement): it goes with the change.
//   A file still wrong after its fetch -> the row's record failed/<by> with the why. Nothing changes before every file is resolved.
//   Provision  the requests that bring a PC to its plan, for the rows this executor can run (Resolve finds their pins and Blocked lets
//             them in; the other rows are Setup's named executors'): skipped rows first, dependants before what they require (a row the user
//             removed whose files are still there, or one Auto installed), then the wanted rows in apply order (Repair when installed, else
//             Install by Auto: a by:user record stays the user's; a script row: Install each run, its script brings the files it came with; a
//             part that is not here and that a list older than the program does not name is among them, with the words for it: Request::unlisted); a
//             dependency row nothing pulls any more goes last, once what takes its place is there.
//   Standing   the one answer to "which version of a part": what is here, as it was, or the list's row (Asker)
//   Along, KeptBy  who goes or comes along with an operation, and who keeps a dependency row here: the one answer for Execute and the list.
//   ListJson   this system's rows for a user's list: the state each is in and the operations allowed on it now, the main one first.
//   ProgressJson / ResultJson  one JSON line per file step ("fetch" | "keep", then "got" | "bad" | "remove"; "load": the bytes that came; "look": kLooks) and the outcome (the updater's --components
//             run --json); RunJson = the whole run's, after its parts'.
#pragma once
#include "bundle.h"
#include "manifest.h"
#include "taken.h"
#include "../update/trial.h"

namespace pm { namespace components {
struct Verb {
    virtual int Run(const char* verb, const Item& it, bool agreed = false) = 0;   // a script row's verb; its exit code. agreed: the user's answer is in already (kAskVerb)
    virtual std::string Ready(const Item&) { return ""; }   // "" = the row's script has the files it sets the part up from (an installed copy fetches them: bundle.h), else why not
    virtual ~Verb() = default;
};
inline constexpr const char* kInstallVerb = "install", * kUninstallVerb = "uninstall", * kAskVerb = "ask";   // ask: what the part asks before it can be set up, asked before it is taken out; 0 = go on (most ask nothing)
inline constexpr int kNothingHere = 3, kDeclined = 4;   // exit codes of a script's install: nothing for it on this PC; the user said no at its question
using Progress = std::function<void(const char* step, const std::string& id, const std::string& rel)>;
inline constexpr const char* kPrevious = "previous/";   // what a part was before its last change of version, one version deep
enum class Op { Install, Repair, Uninstall, Reinstall, Fresh };
inline constexpr const char* kOps[] = { "install", "repair", "uninstall", "reinstall", "fresh" };
struct Request { Op op = Op::Install; std::string id; By by = By::User; bool withDependants = false; std::string unlisted = {}; };   // unlisted: it cannot be done, the list does not name the part (the words)
struct Result { bool ok = false, inUse = false, nameless = false, absent = false; std::string why, file; std::vector<std::string> fetched, removed, dependants; };   // nameless: in use as far as anybody knows, nobody could say by whom; why: about the part, for the user; file: the one that stopped it, for the log

inline constexpr const char* kStopped = "stopped";   // Result::why of a run the user ended while it loaded
// what can go wrong with PushMPC's own lists, as the user reads it
inline constexpr const char* kNoList = "PushMPC's list of parts is missing. Run Setup to repair PushMPC", * kBadList = "PushMPC's list of parts is damaged. Run Setup to repair PushMPC",
    * kListBusy = "another change to PushMPC's parts is still running. Try again when it is done", * kNotKept = "the list of installed parts could not be saved. Another program has it open, or the disk is full. Try again in a moment";
inline std::string JsonList(const std::vector<std::string>& v) { std::string t = "["; for (const auto& x : v) t += (t.size() > 1 ? ", \"" : "\"") + JsonEscape(x) + "\""; return t + "]"; }
inline bool Is(const State& s, const Item& it, Status st, bool byUser = false) { const auto f = s.find(it.id); return f != s.end() && f->second.status == st && (!byUser || f->second.by == By::User); }
inline bool Unit(const Item& it) { return std::string_view(it.source) == "release" || (IsScript(it) && *it.folder); }   // a folder of its own with a manifest, exchanged as a whole: a release row, or what a script sets a part up from
// the release row whose folder holds bound; nullptr = none
inline const Item* Owner(std::span<const Item> cat, const std::string& bound) {
    for (const Item& o : cat) if (Unit(o) && (bound == o.folder || Below(bound, o.folder))) return &o;
    return nullptr;
}
// "" = the executor may change this row's files on root, else why not
inline std::string Blocked(const fs::path& root, std::span<const Item> cat, const Item& it) {
    const Item* o = Owner(cat, std::string(it.folder));
    if (!o || Unit(it)) return "";
    return fs::exists(root / o->folder / kManifestFile) ? "" : std::string(it.id) + ": the " + o->id + " is not installed";
}
// what a part consists of now, into its record. went: its files were just exchanged, so what the record said is what lies in previous/. A test passed with other files does not count for these
inline void Describe(Record& r, Before now, bool went) {
    if (FilesId(r.files) != FilesId(now.files)) {
        Before old{ r.version, r.source, std::move(r.files), std::move(r.passed), {} };
        r.passed = std::move(now.passed); r.lost.clear();   // a set that comes back starts its count anew
        r.was.reset(); if (went && !old.files.empty()) r.was = std::move(old);   // back again: previous/ holds an older set, of which nothing is known here
    }
    r.version = std::move(now.version); r.source = std::move(now.source); r.files = std::move(now.files);
}
inline Before Pins(const fs::path& root, const std::vector<Pinned>& files, const JValue& pinRow) {
    Before b{ pinRow.str("version"), !pinRow.str("url").empty() ? pinRow.str("url") : files.empty() ? "" : files[0].url }; std::error_code e;
    for (const Pinned& p : files) b.files.push_back({ p.rel, uint64_t(fs::file_size(root / p.rel, e)), p.sha256, {} });
    return b;
}
// the methods that run on the files of these rows (the catalogue's `methods`), by the part of the engine that brings them
inline std::map<std::string, std::set<std::string>> Served(const std::vector<std::string>& ids, std::span<const Item> cat = kCatalogue) {
    std::map<std::string, std::set<std::string>> r;
    for (const std::string& id : ids) for (const Item& it : cat) if (id == it.id) for (std::string_view m : ListArg(it.methods, '|')) r[std::string(m.substr(0, m.find('/')))].emplace(m);
    return r;
}
// other files of this row, or a person who wants what failed in a player tried again: what players found of the methods that run on them goes. The self-test's word stays until it
// says another one of these files (tested.h)
inline void Anew(State& s, const std::string& id, std::span<const Item> cat) {
    for (const auto& [part, names] : Served({ id }, cat)) if (const auto r = s.find(part); r != s.end() && part != id) for (const std::string& name : names) {
        const std::string method = update::MethodOf(name);
        for (auto* l : { &r->second.lost, &r->second.refused }) std::erase_if(*l, [&](const Refusal& y) { return !y.method.empty() && !y.judged() && part + "/" + y.method == method; });
        Forget(r->second.passed, "", method);
    }
}
inline std::string HashAt(const fs::path& file) {   // "" = not there
    std::ifstream in(file, std::ios::binary); if (!in) return "";
    Sha256 h; std::vector<char> part(size_t(1) << 16); while (in.read(part.data(), std::streamsize(part.size())), in.gcount() > 0) h.Update(part.data(), size_t(in.gcount()));
    return h.HexUpper();
}
// The records go with the files: a unit's says what its manifest lists, and a part inside the exchanged unit (XeSS in the runtime) what of it lies there now. That is told by
// the files, never by which way the exchange went: of the record, the set before it and the pins, the one with the most files that all lie there
struct Store { const fs::path& root; std::span<const Item> cat; const JValue* pins; const Facts& here; };   // pins: null = the installed copy
inline void Settle(State& s, const Store& at, const Item& part, bool went) {
    JValue read; std::string err, version; bool any = false;
    if (!at.pins) JsonParse(ReadText(at.root / kPinsFolder / kPinsFile, any), read, err);
    const JValue& pins = at.pins ? *at.pins : read;
    const Item* own = Unit(part) ? &part : Owner(at.cat, std::string(part.folder));
    const std::vector<File> there = own ? Listed(at.root, own->folder, version) : std::vector<File>{};
    const auto low = [](std::string t) { for (char& c : t) c = char(std::tolower(uint8_t(c))); return t; };
    std::map<std::string, const File*> by; for (const File& f : there) by[low(f.path)] = &f;
    const auto lies = [&](const std::string& path) { const auto f = by.find(low(path)); return f == by.end() ? nullptr : f->second; };
    const auto put = [&](const std::string& id, Record& r, Before now) { const std::string had = FilesId(r); Describe(r, std::move(now), went); if (had != FilesId(r)) Anew(s, id, at.cat); };
    const auto fits = [&](const Before& b) { return !b.files.empty() && std::all_of(b.files.begin(), b.files.end(), [&](const File& f) { const File* x = lies(f.path); return own ? x && SameText(x->sha256, f.sha256) : SameText(HashAt(at.root / stored::Path(f.path)), f.sha256); }); };
    for (auto& [id, r] : s) {
        const int row = RowOf(at.cat, id, at.here.os, at.here.arch); if (row < 0) continue;
        const Item& it = at.cat[row];
        if (&it == &part && own == &part) {
            Before now{ version, "", there }; if (r.was && FilesId(r.was->files) == FilesId(there)) now.passed = r.was->passed;
            put(id, r, std::move(now));
            continue;
        }
        if (Unit(it) || IsScript(it) || (r.status != Status::Installed && r.status != Status::Failed) || (own == &part ? Owner(at.cat, std::string(it.folder)) != own : &it != &part)) continue;
        Before pinned, now; std::vector<Pinned> files; const Before is{ r.version, r.source, r.files, r.passed };
        if (Resolve(it, pins, files, at.here.arch).empty()) {
            for (Pinned& p : files) if (const File* x = p.copy.empty() ? nullptr : lies(p.rel)) p.sha256 = x->sha256;   // a copy is what lies there
            pinned = Pins(at.root, files, *PinRow(it, pins, at.here.arch));
        }
        if (!own && went && at.pins && !pinned.files.empty()) { now = std::move(pinned); if (r.was && FilesId(r.was->files) == FilesId(now.files)) now.passed = r.was->passed; }   // outside every unit no manifest tells what lies there: the exchange that just ended brought this row's files
        else for (const Before* b : std::initializer_list<const Before*>{ &is, r.was ? &*r.was : nullptr, &pinned }) if (b && fits(*b) && b->files.size() > now.files.size()) now = *b;
        if (!own && now.files.empty()) continue;
        if (now.files.empty()) for (const File& f : r.files) if (const File* x = lies(f.path)) now.files.push_back(*x);   // none does: its own paths with what came, the version not known
        put(id, r, std::move(now));
    }
}
// the units that lie here without an exchange having said so (an install from before the records, one whose files are this Setup's already), into the records as their
// manifests list them. What the user removed and what is being moved stays as it is
inline void Lying(State& s, const Store& at) {
    for (const Item& it : at.cat) {
        std::string version; if (!Unit(it) || RowOf(at.cat, it.id, at.here.os, at.here.arch) != int(&it - at.cat.data())) continue;
        const std::vector<File> there = Listed(at.root, it.folder, version); const auto had = s.find(it.id);
        if (there.empty() || (had != s.end() && (had->second.moving || had->second.status == Status::Unknown || Is(s, it, Status::Removed, true) || (Is(s, it, Status::Installed) && FilesId(had->second) == FilesId(there))))) continue;
        Record& r = s[it.id]; r.Set(Status::Installed, r.by, "set up by Setup");
        Settle(s, at, it, false);
    }
}
// The old files of these parts are back after a trial (taken.h trial): so are the records of all it touched, as they were before it, the engine's parts that run on them too; what is
// held against the new files by now stays known. false = this was no trial
inline bool Undone(State& s, const std::vector<std::string>& ids) {
    Newest n = NewestOf(s); if (std::none_of(ids.begin(), ids.end(), [&](const std::string& id) { return n.trial.count(id) > 0; })) return false;
    for (const auto& [id, text] : n.trial) {
        Record was = RecordFrom(text), &is = s[id]; const bool moved = std::find(ids.begin(), ids.end(), id) != ids.end();
        if (!moved && FilesId(was) != FilesId(is)) continue;   // an update of its own changed that one meanwhile
        if (moved) for (const Refusal& x : is.refused) if (std::none_of(was.refused.begin(), was.refused.end(), [&](const Refusal& y) { return RefusalText(x) == RefusalText(y); })) was.refused.push_back(x);
        is = std::move(was);
    }
    n.trial.clear(); Put(s, n); return true;
}
// the mover's marks in the records. A part without one: an update's unit is installed; a row is only wanted until its files are in. true = something changed.
// A part leaves `moving` with trying = its new files are in, with not trying = the old ones are back, with neither = nothing was moved. What a maker's part was before, on trial or
// not, only its own record says: it came back with Undone, or never changed
inline bool Mark(State& s, const Store& at, const std::vector<std::string>& ids, bool moving, std::optional<bool> trying) {
    if (!moving && trying == false && Undone(s, ids)) return true;   // the way back from a trial: all of its records at once
    bool any = false;
    for (const std::string& id : ids) {
        const int row = RowOf(at.cat, id, at.here.os, at.here.arch); const bool unit = row >= 0 && Unit(at.cat[row]);
        auto r = s.find(id);
        if (r == s.end()) {
            if (!moving && !trying.value_or(false)) continue;
            r = s.try_emplace(id).first; any = true;
            r->second.Set(unit ? Status::Installed : Status::Wanted, By::Auto, unit ? "installed by the updater" : "its files are being put in their places");
        }
        Record& x = r->second; const bool tries = unit || trying == true ? trying.value_or(x.trying) : x.trying, starts = moving && !x.moving && unit, ends = !moving && x.moving && trying;
        any = any || x.moving != moving || x.trying != tries; x.moving = moving; x.trying = tries;
        if (ends && *trying && x.status == Status::Wanted) x.status = Status::Installed;
        if (row >= 0 && (starts || ends)) Settle(s, at, at.cat[row], ends && *trying);   // before the first move: what an older updater left out
    }
    return any;
}
inline update::Marker Marks(const fs::path& root) {
    return [root](const std::vector<std::string>& ids, bool moving, std::optional<bool> trying) { State s = Load(root); const Facts here; return !Mark(s, { root, kCatalogue, nullptr, here }, ids, moving, trying) || Save(root, s); };
}
inline std::vector<File> FilesOf(const JValue& row) {
    std::vector<File> r;
    if (const JValue* l = row.get(kFiles)) for (const JValue& f : l->a) { const JValue* n = f.get("size"); r.push_back({ f.str("rel"), n ? uint64_t(n->n) : 0, f.str("sha256"), {} }); }
    return r;
}
// ------------------------------------------------------------------ what should be here: the list with the makers' versions this PC took (taken.h)
inline update::Part AsPart(const std::string& id, const JValue& row) {
    update::Part p = PartOf(row, ""); p.id = id; p.files.clear();
    for (const File& f : FilesOf(row)) if (!f.sha256.empty()) p.files[update::Rel(f.path)] = f.sha256;
    return p;
}
// what is here and what each says of the others: the units by their manifests, the parts by their rows
inline std::vector<update::Installed> PartsHere(const fs::path& root, const JValue& pins, const State& s, const Facts& on) {
    std::vector<update::Installed> r;
    for (int i = 0; i < int(std::size(kCatalogue)); i++) if (Here(kCatalogue, i, on)) {
        const Item& it = kCatalogue[i]; update::Installed x; x.present = true; JValue v; std::string err;
        if (std::string_view(it.source) == "release") { if (!JsonParse(ManifestValue(root / it.folder, "contract"), v, err)) continue; x.part = PartOf(v, it.folder); x.part.id = it.id; }
        else if (const JValue* row = PinRow(it, pins, on.arch); row && Is(s, it, Status::Installed)) x.part = AsPart(it.id, *row);
        else continue;
        r.push_back(std::move(x));
    }
    return r;
}
inline std::string CardOf(const Facts& f) { std::string r; if (f.vendor) for (const wchar_t* c = FamilyRow(FamilyOf(f.vendor, f.name)).name; *c; ++c) r += char(*c); return r; }   // as the list says cards: gpu.json's names
// one of the files that both name is another one
inline bool OtherBytes(const update::Part& a, const update::Part& b) {
    return std::any_of(a.files.begin(), a.files.end(), [&](const auto& f) { const auto x = b.files.find(f.first); return x != b.files.end() && !SameText(f.second, x->second); });
}
// the record holds this version of the row: each of its files, whatever number the list gives them now; or its number, where the bytes do not say otherwise
inline bool Summed(const JValue& row) { const std::vector<File> l = FilesOf(row); return !l.empty() && std::none_of(l.begin(), l.end(), [](const File& f) { return f.sha256.empty(); }); }   // it says every file's hash
template <class Set> bool SameVersion(const Set& r, const JValue& row) {
    const std::vector<File> l = FilesOf(row); std::map<std::string, std::string> has; for (const File& f : r.files) has[update::Rel(f.path)] = f.sha256;
    const bool same = std::all_of(l.begin(), l.end(), [&](const File& f) { const auto h = has.find(update::Rel(f.path)); return f.sha256.empty() || (h != has.end() && SameText(h->second, f.sha256)); });
    if (std::any_of(l.begin(), l.end(), [&](const File& f) { const auto h = has.find(update::Rel(f.path)); return h != has.end() && !f.sha256.empty() && !h->second.empty() && !SameText(h->second, f.sha256); })) return false;
    const std::string now = row.str("version");
    return (same && (Summed(row) || r.version.empty() || now.empty())) || (!now.empty() && r.version == now);
}
// the row is another version than the one that is here. The list has parts without a version, and of some records nobody knows it: then the files alone say so, and a record that names
// none with its hash claims nothing
inline bool Moved(const Record& r, const JValue& row) {
    const bool named = !r.version.empty() && !row.str("version").empty(), bytes = !r.files.empty() && std::none_of(r.files.begin(), r.files.end(), [](const File& f) { return f.sha256.empty(); });
    return (named || bytes) && !SameVersion(r, row);
}
// this set of files (a record's, or the one before it) as a row of the list: the one that is known, for its addresses, among them the list's of before its last update; else
// what the set says of itself, which is enough as long as the files lie here. list: that older list, read once
template <class Set> JValue RowOf(const Set& is, const std::string& key, const JValue& pins, const Newest& n, const fs::path& root, std::optional<JValue>& list) {
    for (const PinRows* m : { &n.taken, &n.was, &n.waiting }) if (const auto r = m->find(key); r != m->end() && SameVersion(is, r->second)) return r->second;
    if (const JValue* r = pins.get(key.c_str()); r && SameVersion(is, *r)) return *r;
    bool there = false; std::string err; if (!list) JsonParse(ReadText(root / kPrevious / kPinsFolder / kPinsFile, there), list.emplace(), err);
    if (const JValue* r = list->get(key.c_str()); r && SameVersion(is, *r)) return *r;
    using namespace record_text; JValue row;
    JsonParse(Out().text("version", is.version).raw(kFiles, List(is.files, [](const File& f) { return Out().text("rel", f.path, true).text("sha256", f.sha256, true).raw("size", std::to_string(f.size)).end({}); })).end({}), row, err);
    return row;
}
inline bool Addressed(const JValue& row) { const JValue* l = row.get(kFiles); return !row.str("url").empty() || (l && std::any_of(l->a.begin(), l->a.end(), [](const JValue& f) { return !f.str("url").empty(); })); }
// what is held against the whole part is held against this row: exactly its files, or its version, where the row does not say yet what its files are
inline bool Against(const Refusal& x, const JValue& row) { const std::string v = row.str("version"); return x.method.empty() && (SameText(x.files, FilesId(FilesOf(row))) || (!v.empty() && x.version == v && !Summed(row))); }
// pins.json with the row that counts for every part of this PC. For a part that is here that is what is here, not the list's row, while
//   it is a maker's version beyond the list's (n.taken; of a commit, which has no order, until the list names another), or its user keeps it;
//   the list would change a file that a part here knows by its bytes and can use as it is. The other way round, where only the list's file can be used, the list's row counts;
//   it may not be moved by this asker: a version that waits for its trial or failed here comes by no repair, and a run nobody asked for (Auto) leaves every whole part that the trial moves (Moved) to the trial.
// Check asks what would be here if every trial passed: what is to be loaded, and tried (newest.h, by Moved: every part the list has other files for). A version that is blocked, or outside the list's `accepts`, never counts
enum class Asker { Auto, Person, Check };
inline JValue Standing(JValue pins, const State& s, const fs::path& root, const Facts& on, Asker who = Asker::Person) {
    const Newest n = NewestOf(s); const std::string card = CardOf(on); std::optional<std::vector<update::Installed>> here; std::optional<JValue> before;
    for (auto& [key, list] : pins.o) {
        const std::string id = IdOf(key); const auto t = n.taken.find(key); const int i = CatalogueIndex(id, on.os, on.arch); const Record* r = i < 0 || PinKey(kCatalogue[i], pins, on.arch) != key ? nullptr : Find(s, id);
        if (r && (Unit(kCatalogue[i]) || IsHosted(kCatalogue[i]) || (r->status != Status::Installed && r->status != Status::Failed) || r->files.empty())) r = nullptr;   // one that needs repair is here too: a verdict stands for it
        const bool took = t != n.taken.end() && (!r || SameVersion(*r, t->second));
        if (!took && (!r || SameVersion(*r, list))) continue;
        const JValue row = took ? t->second : RowOf(*r, key, pins, n, root, before); const bool commit = list.boolean("commit");
        const std::string mine = commit ? "" : SourceVersion(pins, id, row), theirs = commit ? list.str("version") : SourceVersion(pins, id, list);
        if (!Blocked(pins, row).empty() || !(commit || !Addressed(row) || InRange(list.str("accepts"), mine))) continue;
        if (!here) here = PartsHere(root, pins, s, on);
        const update::Part is = AsPart(id, row), next = AsPart(id, list);
        const bool known = !update::Stays(is, next, *here, card).empty(), unknown = !update::Stays(next, is, *here, card).empty();
        const bool beyond = took && !(commit ? row.str("base") != theirs : discover::Later(theirs, mine) || (!discover::Later(mine, theirs) && OtherBytes(is, next)));
        const bool judged = r && (n.waiting.count(key) || std::any_of(r->refused.begin(), r->refused.end(), [&l = list](const Refusal& x) { return Against(x, l); }));   // it is before its trial, or the trial's word stands against it
        const bool moves = !r || who == Asker::Check || (!judged && (who == Asker::Person || r->status == Status::Failed || !Moved(*r, list)));
        if (n.keeps(id) || known || !moves || (beyond && !unknown)) list = row;
    }
    return pins;
}
// A list that gives a file to another row than the one whose operation brought it (one part became two): the file leaves that record, and the row it belongs to now gets
// one, of what came with the old part: nothing is loaded again, and what is known of the old part's files is known of them. Other bytes than the list's: the version is
// not known, and the next repair exchanges them; one that did not come: it needs repair. A set the updater keeps (taken.h) loses what is another row's too. A part the user removed, or that has its own record, stays as it is. true = something changed
inline bool Split(State& s, const JValue& pins, std::span<const Item> cat, const Facts& here) {
    std::map<std::string, const Item*> whose;
    for (const Item& it : cat) if (!Unit(it) && RowOf(cat, it.id, here.os, here.arch) == int(&it - cat.data())) if (const JValue* row = PinRow(it, pins, here.arch)) for (const File& f : FilesOf(*row)) whose[update::Rel(f.path)] = &it;
    const auto moved = [&](const std::string& id, const std::string& path) { const auto w = whose.find(update::Rel(path)); return w == whose.end() || id == w->second->id ? nullptr : w->second; };
    Newest n = NewestOf(s); bool sets = false;
    for (auto* rows : { &n.taken, &n.waiting, &n.was }) for (auto& [key, row] : *rows) for (auto& [k, v] : row.o) if (k == kFiles) { const std::string id = IdOf(key); sets = std::erase_if(v.a, [&](const JValue& f) { return moved(id, f.str("rel")) != nullptr; }) > 0 || sets; }
    if (sets) Put(s, n);
    const auto holds = [](Record& r, std::vector<File> files) {   // these alone are its files now: what was said of the whole set was said of them
        const std::string old = FilesId(r); r.files = std::move(files);
        for (auto* l : { &r.lost, &r.refused }) for (Refusal& y : *l) if (SameText(y.files, old)) y.files = FilesId(r);
    };
    std::map<std::string, Record> made;
    for (auto& [id, r] : s) {
        const int own = RowOf(cat, id, here.os, here.arch); if (own < 0 || Unit(cat[own]) || r.moving) continue;
        std::map<const Item*, std::map<std::string, File>> gone; std::vector<File> stay;
        for (const File& f : r.files) if (const Item* to = moved(id, f.path)) gone[to][update::Rel(f.path)] = f; else stay.push_back(f);
        for (const auto& [to, files] : gone) {
            const JValue& row = *PinRow(*to, pins, here.arch); const size_t wants = FilesOf(row).size(); std::vector<File> all; for (const auto& [rel, f] : files) all.push_back(f);
            if (s.count(to->id)) continue;
            Record x = r; holds(x, std::move(all)); x.version.clear(); x.was.reset(); if (SameVersion(x, row)) x.version = row.str("version");
            if (x.files.size() < wants) x.Set(Status::Failed, x.by, "some of its files are not here yet");
            made[to->id] = std::move(x);
        }
        if (!gone.empty()) { if (r.was) std::erase_if(r.was->files, [&, id = id](const File& f) { return moved(id, f.path) != nullptr; }); holds(r, std::move(stay)); sets = true; }
    }
    s.merge(made);
    return sets;
}
// the players' own words on the parts they ran (installed.h Fold) go into the records before any file is exchanged; a part that passed is no longer on trial, and what a method
// says it says of each maker's part whose files it lives on. A method that ran here with the version before and does not with the new one (trial.h TakenAway: a lost start or a plain
// "failed", two in a row from two players, as Fold counts) sends that version back, the whole of it. Only the part that changed last and is on trial can be to blame; with two
// such nobody knows which, with none it is not known that the method ever ran here: then it is barred alone, as Fold does with lost starts
inline void TakeNotes(const fs::path& root, const fs::path& dataRoot, const std::function<bool(const std::string& process)>& alive, std::span<const Item> cat = kCatalogue) {
    State s = Load(root); const std::vector<NoteFile> done = Fold(s, ReadNotes(dataRoot), alive);
    if (done.empty()) return;
    for (const auto& [at, n] : done) {
        if (const Record* by = Find(s, n.part); !by || n.method.empty() || !SameText(n.files, FilesId(*by))) continue;
        const bool ran = n.state == kPassed || !n.passed.empty(); std::vector<std::pair<Record*, std::string>> blamed;
        for (auto& [id, r] : s) { const auto serves = Served({ id }, cat); const auto names = serves.find(n.part); if (names != serves.end() && !r.files.empty()) for (const std::string& name : names->second) {
            if (update::MethodOf(name) != n.part + "/" + n.method) continue;
            if (ran && update::RunsOn(name, n.why)) { Pass(r.passed, { n.core, n.driver, n.card }, n.state == kPassed ? n.date : n.passed, { name }); std::erase_if(r.lost, [&](const Refusal& y) { return y.method == name; }); }
            if (r.trying && r.was && update::TakenAway(RanOn(r.was->passed, { n.core, n.driver, n.card }, name), ran)) blamed.push_back({ &r, name });
        } }
        if (blamed.size() != 1 || (n.state != kFailed && n.state != kStarted)) continue;
        auto& [r, name] = blamed[0];
        Refusal one{ FilesId(*r), r->version, n.core, n.driver, n.date, n.method + " ran with the version before: " + (n.state == kFailed && !n.why.empty() ? n.why : "the player ended while it was starting"), n.process, name, {} };
        const auto last = std::find_if(r->lost.begin(), r->lost.end(), [&, name = name](const Refusal& y) { return y.method == name && Covers(y, one.files, { n.core, n.driver }); });
        if (last == r->lost.end()) { r->lost.push_back(std::move(one)); continue; }
        if (last->process == n.process || n.date <= last->date) continue;   // not a later start
        r->lost.erase(last); one.method.clear(); r->refused.push_back(std::move(one));
    }
    for (auto& [id, r] : s) if (!r.passed.date.empty()) r.trying = false;
    if (Save(root, s)) for (const NoteFile& f : done) { std::error_code e; fs::remove(f.at, e); }
}
// Not ok = why what an earlier run left cannot be ended now. Other parts may go on beside it (Execute), but not beside an update (units): that is the update loop's, which runs its checks.
// The caller holds the store's lock
inline Result Finish(const fs::path& root, update::Fs& f, bool* units = nullptr) {
    Result r; r.ok = true; const auto held = [&](const std::string& why, bool nameless) { r.ok = false; r.inUse = true; r.nameless = nameless; r.why = why; return r; };
    update::Mover later{ root, f, Marks(root) }; const bool one = later.Later() == update::Went::Held;   // an exchange that began beside the first one waits too
    update::Mover m{ root, f, Marks(root) };
    const auto ended = [&] { State s = Load(root); Newest n = NewestOf(s); if (!n.trial.empty()) { n.trial.clear(); Put(s, n); Save(root, s); } };   // no journal, no trial: an updater from before knows nothing of it
    if (!m.Open()) { std::vector<std::string> ids; for (const auto& [id, r] : Load(root)) ids.push_back(id); m.mark(ids, false, {}); ended(); return r; }   // a mark without a journal: nothing is being moved
    for (const update::Leg& l : m.legs) if (const int i = CatalogueIndex(l.id); i >= 0 && Unit(kCatalogue[i])) { if (units) *units = true; return held("an update is being installed", false); }
    const update::Went w = m.Go(true);
    if (w == update::Went::Done) m.End(), ended();
    return w == update::Went::Held ? held(m.why, m.who.Nameless()) : one ? held(later.why, later.who.Nameless()) : r;
}
// the folders whose programs in use hold a row: its own; where it lies below a unit (the runtime), those of the units that name it as theirs too: a loaded core holds all of it
inline std::vector<std::string> Asks(std::span<const Item> cat, const Item& it) {
    std::vector<std::string> a{ std::string(it.folder) };
    if (const Item* own = Unit(it) ? nullptr : Owner(cat, a[0]))
        for (int k = int(own - cat.data()) + 1; k < int(cat.size()); k++) if (Unit(cat[k]) && update::Needs(cat[k], own->id)) a.push_back(cat[k].folder);
    return a;
}
// the folders players load program files from, on this system: whoever runs from one of them plays with PushMPC (update::Fs::Playing). The app and Setup's own part are none; one without programs (the lists) names nobody
inline std::vector<std::string> PlayersFolders(const Facts& on, std::span<const Item> cat = kCatalogue) {
    std::vector<std::string> r;
    for (int i = 0; i < int(cat.size()); i++) if (const Item& it = cat[i]; Here(cat, i, on) && Unit(it) && (it.type == Type::Core || it.type == Type::Engine || it.type == Type::Route)) r.push_back(it.folder);
    return r;
}
// why an exchange did not end, as the user reads it
inline std::string WhyNot(const update::Mover& m, update::Went w) { return w == update::Went::Held ? m.why : m.unkept ? kNotKept : "a file of it could not be put in its place"; }
// One exchange of any number of rows: what was brought for each (Bring) takes its place, what lies there of its own goes to its slot, also a file that this version has no more, and the list of
// the folder it shares goes in once, with all of them in it. "" = legs are they (a row that changes nothing has none), else why not
struct Coming { const Item* it; std::vector<Pinned> files; std::vector<Loose> got; std::string slot; };
// the files its record names that this version has no more, and that no other part has, by its record or by the list
inline std::vector<Pinned> Dropped(const Store& at, const State& s, const Coming& c) {
    std::vector<Pinned> r; const Record* had = Find(s, c.it->id); if (!had) return r;
    std::set<std::string> theirs; for (const Pinned& p : c.files) theirs.insert(update::Rel(p.rel));
    for (const auto& [id, x] : s) if (id != c.it->id) for (const File& f : x.files) theirs.insert(update::Rel(f.path));
    for (const Item& it : at.cat) if (std::string_view(it.id) != c.it->id) if (const JValue* row = PinRow(it, *at.pins, at.here.arch)) for (const File& f : FilesOf(*row)) theirs.insert(update::Rel(f.path));
    for (const File& f : had->files) if (!theirs.count(update::Rel(f.path))) { r.emplace_back(); r.back().rel = f.path; r.back().sha256 = f.sha256; }
    return r;
}
inline std::string Legs(std::vector<update::Leg>& legs, const Store& at, const State& s, const std::vector<Coming>& rows, update::Fs& fsys, const fs::path& temp = kTemp) {
    const fs::path tmp = at.root / temp; std::error_code e; std::map<const Item*, fs::path> lists; fs::create_directories(tmp, e);
    const auto owner = [&](const Coming& c) { return Owner(at.cat, std::string(c.it->folder)); };
    std::map<const Item*, std::vector<Pinned>> dropped; for (const Coming& c : rows) dropped[c.it] = Dropped(at, s, c);
    for (const Coming& c : rows) if (const Item* own = owner(c)) {
        const auto [now, fresh] = lists.try_emplace(own, tmp / (std::string(own->id) + ".list")); if (fresh) fs::remove(now->second, e);
        if (!Relist(at.root, own->folder, c.files, true, now->second) || !Relist(at.root, own->folder, dropped[c.it], false, now->second)) return std::string(c.it->id) + ": " + kNotKept;
    }
    for (const Coming& c : rows) {
        const Item& it = *c.it; const Item* own = owner(c); update::Leg l{ it.id, "", "", c.slot, "", Asks(at.cat, it) };
        const auto add = [&](const std::string& rel, const std::string& sha, const fs::path& from) { l.in.push_back({ stored::Path(rel), sha, from.lexically_relative(at.root) }); };
        for (const Loose& g : c.got) add(g.rel, g.sha256, g.at);
        std::set<std::string> goes; for (const Pinned& p : dropped[&it]) if (fsys.Exists(at.root / stored::Path(p.rel))) goes.insert(update::Key(stored::Path(p.rel)));
        const auto moves = [&](const Coming& x) { return !x.got.empty() || !dropped[x.it].empty(); };
        const bool carries = moves(c) || std::none_of(rows.begin(), rows.end(), [&](const Coming& x) { return owner(x) == own && moves(x); });
        if (const auto now = lists.find(own); carries && now != lists.end()) { if (fs::exists(now->second, e)) add(std::string(own->folder) + "/" + kManifestFile, fsys.Hash(now->second), now->second); lists.erase(now); }
        if (l.in.empty() && goes.empty()) continue;
        std::vector<update::OwnFile> had; std::string version;   // what is the row's there: the owner's list, its record, and where a record from before names no files, its pins
        if (own) { had.push_back({ stored::Path(std::string(own->folder) + "/" + kManifestFile), "" }); for (const File& f : Listed(at.root, own->folder, version)) had.push_back({ stored::Path(f.path), f.sha256 }); }
        if (const Record* r = Find(s, it.id)) {
            for (const File& f : r->files) had.push_back({ stored::Path(f.path), f.sha256 });
            if (r->files.empty() && (r->status == Status::Installed || r->status == Status::Failed)) for (const Pinned& p : c.files) had.push_back({ stored::Path(p.rel), "" });
        }
        update::Leaves(l, at.root, had, false, fsys, goes);
        if (const std::string stale = PinRow(it, *at.pins, at.here.arch)->str("resets"); PlainRel(stale)) l.drop.push_back(stored::Path(stale));
        legs.push_back(std::move(l));
    }
    return "";
}
// the rows that go before row itself: taken out, the installed rows that require it (dependants first); set up, the rows it requires that the
// user removed, and for the user those that are not there, as one whose download failed (a unit comes with a release, not here)
inline std::vector<int> Along(std::span<const Item> cat, const State& s, int row, Op op, By by, const Facts& on) {
    std::vector<int> r;
    if (op == Op::Repair) return r;
    if (op == Op::Uninstall) { for (int k = int(cat.size()) - 1; k > row; k--) if (update::Requires(cat, k)[row] && Is(s, cat[k], Status::Installed)) r.push_back(k); return r; }
    const auto there = [&](int j) { return Is(s, cat[j], Status::Installed); };
    std::vector<bool> q(cat.size()); q[row] = true;
    for (int i = row; i >= 0; i--) if (q[i]) for (std::string_view one : ListArg(cat[i].needs, '|')) if (const auto g = AnyOf(cat, one, on); !g.empty() && (g.size() == 1 || std::none_of(g.begin(), g.end(), there))) q[g.back()] = true;
    for (int j = 0; j < row; j++) if (q[j] && (Is(s, cat[j], Status::Removed, true) || (by == By::User && !Unit(cat[j]) && !there(j)))) r.push_back(j);
    return r;
}
// the rows installed or wanted on this PC that keep a dependency row: they need it, or any of a few of which it is the one that is there
inline std::vector<int> KeptBy(std::span<const Item> cat, const State& s, int row, const Facts& on) {
    std::vector<int> r;
    if (cat[row].provision != Provision::Dependency) return r;
    const auto leans = [&](int k) {
        for (std::string_view q : ListArg(cat[k].needs, '|')) if (const auto g = AnyOf(cat, q, on); g.size() > 1 && std::count(g.begin(), g.end(), row)) return std::none_of(g.begin(), g.end(), [&](int j) { return j != row && Is(s, cat[j], Status::Installed); });
        return bool(update::Requires(cat, k)[row]);
    };
    for (int k = row + 1; k < int(cat.size()); k++) if (leans(k) && (Is(s, cat[k], Status::Installed) || Is(s, cat[k], Status::Wanted))) r.push_back(k);
    return r;
}
inline std::vector<Request> Provision(const fs::path& root, const Plan& p, const State& s, std::span<const Item> cat, const JValue& pinData, update::Fs& fsys, const std::string& arch = "") {
    std::vector<Request> r, last; std::vector<Pinned> pins;
    const auto mine = [&](const Action& a) { pins.clear(); return Blocked(root, cat, cat[a.row]).empty() && Resolve(cat[a.row], pinData, pins, arch).empty(); };
    const auto there = [&] { return std::any_of(pins.begin(), pins.end(), [&](const Pinned& p) { return !fsys.Hash(root / p.rel).empty(); }); };   // a file of the row mine() read is in its place
    for (size_t i = p.skipped.size(); i-- > 0;) {
        const Action& a = p.skipped[i];
        const auto f = s.find(cat[a.row].id);
        if (!mine(a) || f == s.end()) continue;
        const bool user = f->second.by == By::User && f->second.status == Status::Removed;
        if (a.act || (user && there())) (cat[a.row].provision == Provision::Dependency ? last : r).push_back({ Op::Uninstall, cat[a.row].id, user ? By::User : By::Auto });
    }
    for (const Action& a : p.want) {
        const Item& it = cat[a.row];
        if (mine(a)) r.push_back({ a.act || IsScript(it) ? Op::Install : Op::Repair, it.id, By::Auto });
        else if (a.act && OnList(it) && !pinData.o.empty() && !PinRow(it, pinData, arch) && Blocked(root, cat, it).empty()) r.push_back({ Op::Install, it.id, By::Auto, false, NotListed(it) });   // an empty list says nothing of any part
    }
    r.insert(r.end(), last.begin(), last.end());
    return r;
}
inline Result Execute(const fs::path& root, const Request& rq, std::span<const Item> cat, const std::string& pinsText, update::Fs& fsys, Fetch& fetch, const Progress& say, Verb* verb = nullptr, const Facts& here = {}) {   // here: the system and processor of root
    Result r;
    const int row = RowOf(cat, rq.id, here.os, here.arch);
    if (row < 0) { r.why = "no catalogue row " + rq.id; return r; }
    JValue pinData; std::string err;
    if (!JsonParse(pinsText, pinData, err) || pinData.type != JValue::Object) { r.why = kBadList; return r; }
    State s = Load(root);
    Seen(root, cat[row], s);
    const Item& asked = cat[row];
    std::vector<int> rows = Along(cat, s, row, rq.op, rq.by, here);   // the rows to act on, in order
    if (rq.op == Op::Uninstall) {
        for (int k : rows) r.dependants.push_back(cat[k].id);
        if (asked.provision == Provision::Required) { r.why = "required: repair only"; return r; }
        if (const auto need = KeptBy(cat, s, row, here); !need.empty()) { r.why = "Still needed by: "; for (int k : need) r.why += std::string(k == need[0] ? "" : ", ") + cat[k].name; return r; }   // never removed while a row requires it
        if (!r.dependants.empty() && !rq.withDependants) { r.why = "required by installed components"; return r; }
        if (rq.by == By::Auto && !Is(s, asked, Status::Removed, true) && s.count(asked.id) && s.at(asked.id).by == By::User) { r.why = "wanted by the user"; return r; }
    } else {
        if (Is(s, asked, Status::Removed, true) && (rq.op == Op::Repair || rq.by == By::Auto)) { r.why = "removed by the user"; return r; }
        if (rq.op == Op::Repair && !Is(s, asked, Status::Installed) && !Is(s, asked, Status::Failed)) { r.why = "not installed: install it first"; return r; }
    }
    rows.push_back(row);
    update::Mover other{ root, fsys, {} }; std::set<std::string> mine;   // an earlier exchange that waits for a program to close: these parts' own, or it has the list of their folder, which it would put back over what is done now
    for (int k : rows) { mine.insert(cat[k].id); if (const Item* own = Unit(cat[k]) ? nullptr : Owner(cat, std::string(cat[k].folder))) mine.insert(update::Key(stored::Path(own->folder) / kManifestFile)); }
    if (const update::Users who = other.Waits(mine)) { r.inUse = true; r.nameless = who.Nameless(); r.why = who.Why(); return r; }
    const fs::path temp = other.rest.empty() ? fs::path(kTemp) : fs::path(kTemp) / (kSecond + std::to_string(other.Next()));
    std::vector<std::vector<Pinned>> pins(rows.size());
    for (size_t i = 0; i < rows.size(); i++) {
        std::string why = IsHosted(cat[rows[i]]) ? "" : Resolve(cat[rows[i]], pinData, pins[i], here.arch);
        if (why.empty()) why = Blocked(root, cat, cat[rows[i]]);
        if (!why.empty()) { r.why = why; return r; }
    }
    const auto lacks = [&] { return std::any_of(pins.back().begin(), pins.back().end(), [&](const Pinned& p) { return fsys.Hash(root / p.rel).empty(); }); };   // a file of the asked row is not there, in no version
    for (int k : rows) if (IsHosted(cat[k]) && !verb) { r.why = std::string(cat[k].id) + ": no script executor here"; return r; }
    std::vector<fs::path> at;   // in use: a program that runs from an acted row's folder (another row's does not count), and where files are only taken out, one that has such a file; an exchange asks for its files itself
    for (size_t i = 0; i < rows.size(); i++) if (!IsScript(cat[rows[i]])) {
        for (const std::string& a : Asks(cat, cat[rows[i]])) at.push_back(root / a);
        if (rq.op == Op::Uninstall) for (const Pinned& p : pins[i]) if (fsys.Exists(root / p.rel)) at.push_back(root / p.rel);
    }
    if (const update::Users who = at.empty() ? update::Users{} : fsys.Holders(at)) { r.inUse = true; r.nameless = who.Nameless(); r.why = who.Why(); r.absent = lacks(); return r; }
    r.ok = true;
    for (size_t i = 0; i < rows.size(); i++) {
        const Item& it = cat[rows[i]];
        if (IsHosted(it)) {
            const auto had = s.find(it.id);
            const bool ours = had != s.end() && (had->second.status == Status::Installed || had->second.status == Status::Failed);
            const By who = rq.op != Op::Uninstall && had != s.end() && had->second.by == By::User ? By::User : rq.by;
            const bool out = rq.op == Op::Uninstall || rq.op == Op::Reinstall || rq.op == Op::Fresh;
            if (const std::string why = rq.op == Op::Uninstall ? "" : verb->Ready(it); !why.empty()) { r.ok = false; r.why = std::string(it.name) + ": " + why; break; }   // before anything is taken out: its record stays
            const bool anew = out && ours && rq.op != Op::Uninstall;
            if (const int x = anew ? verb->Run(kAskVerb, it) : 0) { r.ok = false; r.why = std::string(it.name) + (x == kDeclined ? ": declined at its question, left as it is" : ": cannot be set up anew now (exit " + std::to_string(x) + "), left as it is"); break; }
            if (const int x = out && ours ? verb->Run(kUninstallVerb, it) : 0) { r.ok = false; r.why = std::string(it.name) + " could not be removed (exit " + std::to_string(x) + ")"; break; }   // its record stays
            if (out && ours) r.removed.push_back(it.id);
            if (rq.op == Op::Uninstall) { s[it.id].Set(Status::Removed, who, who == By::User ? "removed by the user" : "removed by Auto"); continue; }
            const int x = verb->Run(kInstallVerb, it, anew);
            if (x == kNothingHere) {   // what the record said stays; asked to renew a part we set up, that is a failure (taken out already: failed, so the next run sets it up)
                r.why = "nothing for it here";
                if (!ours || rq.op == Op::Install) { if (out) s.erase(it.id); continue; }
                r.ok = false; r.why = std::string(it.name) + ": nothing here to set it up from (its player or the unpacked download is missing)";
                if (out) s[it.id].Set(Status::Failed, who, r.why);
                continue;
            }
            if (x == kDeclined) { s[it.id].Set(Status::Removed, By::User, "declined by the user"); continue; }
            if (x) { r.ok = false; r.why = std::string(it.name) + ": its script failed (exit " + std::to_string(x) + ")"; }
            else r.fetched.push_back(it.id);
            s[it.id].Set(x ? Status::Failed : Status::Installed, who, x ? r.why : who == By::User ? "installed by the user" : "installed by Auto");
            if (!x && IsScript(it) && Unit(it)) Settle(s, { root, cat, &pinData, here }, it, false);
            continue;
        }
        const std::string stale = PinRow(it, pinData, here.arch)->str("resets");
        const Item* own = Owner(cat, std::string(it.folder));   // its manifest names what is there: a file leaves the list before it goes and joins it once it is there
        const auto list = [&](const std::vector<Pinned>& f, bool here) { return !own || Relist(root, own->folder, f, here); };
        const std::string unlisted = std::string(it.id) + ": " + kNotKept;
        const auto went = [&](const std::string& rel) { say("remove", it.id, rel); r.removed.push_back(rel); };
        // the staged files take their places and the old ones go, the owner's list with them
        const auto exchange = [&](const std::vector<Loose>& got, const std::vector<Pinned>& files, bool sameVersion) -> std::string {
            const Store at{ root, cat, &pinData, here }; std::vector<update::Leg> legs;
            if (const std::string why = Legs(legs, at, s, { { &it, files, got, sameVersion ? std::string(kTemp) + "/" + it.id + ".was" : kPrevious + std::string(it.id) } }, fsys, temp); !why.empty() || legs.empty()) return why;
            update::Mover m{ root, fsys, [&](const std::vector<std::string>& ids, bool moving, std::optional<bool> trying) { return !Mark(s, at, ids, moving, trying) || Save(root, s); }, legs };
            const update::Went w = m.Go(false);
            if (w == update::Went::Done) { m.End(); return ""; }
            r.inUse = w == update::Went::Held; r.nameless = r.inUse && m.who.Nameless(); r.file = m.stuck;
            return WhyNot(m, w);
        };
        const auto takeOut = [&]() -> std::string {   // "" = the row's files are gone, else which one is still there (a folder, a file a player holds)
            if (!list(pins[i], false)) return unlisted;
            for (const Pinned& p : pins[i]) {
                if (!fsys.RemoveFile(root / p.rel)) {
                    std::vector<Pinned> left; for (const Pinned& x : pins[i]) if (!fsys.Hash(root / x.rel).empty()) left.push_back(x);
                    list(left, true); return std::string(it.id) + ": could not remove " + p.rel;
                }
                went(p.rel);
                std::error_code e; for (fs::path d = fs::path(p.rel).parent_path(); !d.empty() && fs::remove(root / d, e); d = d.parent_path()) {}   // the folders it leaves empty
            }
            if (PlainRel(stale)) fsys.RemoveFile(root / stale);
            fsys.Remove(root / (kPrevious + std::string(it.id)));
            return "";
        };
        const auto had = s.find(it.id);
        const By by = had != s.end() && (rq.op == Op::Repair || (rq.op != Op::Uninstall && had->second.by == By::User)) ? had->second.by : rows[i] != row && (rq.op != Op::Uninstall || it.provision == Provision::Dependency) ? By::Auto : rq.by;   // what comes along was asked for by nobody; what goes along with a part the user removes is their No too
        if (rq.op == Op::Uninstall) {
            if (const std::string why = takeOut(); !why.empty()) { r.ok = false; r.why = why; break; }   // its record stays as it was
            s[it.id].Set(Status::Removed, by, by == By::User ? "removed by the user" : "removed by Auto"); continue;
        }
        const size_t before = r.fetched.size(); std::vector<Loose> got;
        const bool anew = rq.op == Op::Reinstall || rq.op == Op::Fresh; const JValue& pin = *PinRow(it, pinData, here.arch);
        std::string bad = Bring(root, root / temp, { root }, pins[i], fsys, fetch, [&](const char* step, const std::string& rel) { say(step, it.id, rel); if (*step == 'f') r.fetched.push_back(rel); if (*step == 'b') r.file = rel; }, got, anew);
        if (bad.empty()) {
            const bool known = had != s.end();
            bad = exchange(got, pins[i], known && SameVersion(had->second, pin));
            if (r.inUse && !known) s.erase(it.id);   // only its mark made the record
        }
        if (!bad.empty() && fetch.stopped) { r.ok = false; r.why = kStopped; r.file.clear(); r.fetched.resize(before); break; }   // the user's doing is no failure: nothing was changed, its record stays
        if (!bad.empty() && (anew || r.inUse)) { r.ok = false; r.why = it.id + std::string(": ") + bad; r.fetched.resize(before); break; }   // nothing was changed: its record stays
        if (anew) for (const Pinned& p : pins[i]) went(p.rel);
        Record& rec = s[it.id];
        rec.Set(bad.empty() ? Status::Installed : Status::Failed, by, !bad.empty() ? bad : rq.op == Op::Repair ? "repaired" : by == By::User ? "installed by the user" : "installed by Auto");
        if (bad.empty() && rq.by == By::User) { std::erase_if(rec.refused, [](const Refusal& y) { return !y.judged(); }); Anew(s, it.id, cat); }   // a person asked for it: what failed here is tried again
        if (bad.empty()) Describe(rec, Pins(root, pins[i], pin), false);
        else { r.ok = false; r.why = it.id + std::string(": ") + bad; }
    }
    if (!Save(root, s)) { r.ok = false; r.why = kNotKept; }
    if (!r.ok) r.absent = lacks();
    return r;
}
// this system's rows for a user's list, in apply order: {"rows": [{id, row (its place in the catalogue), name, type, provision, community, choice (the user's to have or not; false = the app or other parts need it), wanted (the plan's verdict) and its why, the
// record: status ("" = none), by, note; state (Shown), ops (allowed now, the main one first), version (what is there, else what would come), newer (the
// pinned one, where the record says an older one is there), files and size (bytes) of the download, neededBy, goes (out with it), comes (parts
// the user removed, back with it), follows (its maker has a page: newer versions are looked for), listed (the signed list's version), taken (a newer one than that is here),
// keep (its version stays), found {version, state (taken.h kTold), why} = a newer one, only where there is one, tested (the listed version, on this PC's card: yes | no | "" = nobody
// said), proven (when it passed here, "" = not yet), trying (it is on trial: the next player says), behind (an older one than the list's stays: that one has not passed here, or a part here needs
// this one), rest (the version is right, some of its files are still to come), moving (its files are being exchanged: a player held them, or the PC went off)}], newest: {on (false = the tested set), looked (ISO, UTC)}}. A row the user removed is in it (the way back); pins: not an object = not known, nothing is judged by it
inline std::string ListJson(const fs::path& root, const Facts& f, const State& s, const JValue& listed, std::span<const Item> cat = kCatalogue) {
    const JValue pins = Standing(listed, s, root, f); const Newest newest = NewestOf(s); std::set<std::string> follows; const std::string card = CardOf(f);
    if (const JValue* l = pins.get("upstream")) for (const JValue& e : l->a) if (const JValue* ids = e.get("rows"); ids && e.get("feed")) for (const JValue& id : ids->a) follows.insert(id.s);
    const Plan p = PlanProvision(f, s, cat);
    std::vector<const Action*> at(cat.size()); std::vector<bool> want(cat.size());
    for (const auto* list : { &p.want, &p.skipped }) for (const Action& a : *list) { at[a.row] = &a; want[a.row] = list == &p.want; }
    Facts on = f; on.unlocksOff.clear();   // as if no unlock were switched off
    std::string t = "{\"rows\": [";
    for (int i = 0; i < int(cat.size()); i++) {
        if (!at[i]) continue;   // another system's or processor's row
        const Item& it = cat[i]; const auto r = s.find(it.id); const bool has = r != s.end(), there = Is(s, it, Status::Installed), bad = Is(s, it, Status::Failed);
        const JValue* pin = PinRow(it, pins, f.arch); std::vector<Pinned> files; std::string why;
        const bool pinned = Resolve(it, pins, files, f.arch).empty(), ours = IsHosted(it) || (OnList(it) && (!pin || pinned));   // a part the list does not name is missing here, and Install says why
        const std::string offered = pin ? pin->str("version") : "", had = !there ? "" : pin && !offered.empty() && !r->second.version.empty() && SameVersion(r->second, *pin) ? offered : !r->second.version.empty() ? r->second.version : std::string_view(it.source) == "release" ? ManifestValue(root / it.folder, "version") : "";
        const bool older = there && pin && Moved(r->second, *pin), whole = !older || offered.empty() || had != offered;   // whole: of its version, not some files of it alone
        const Shown st = std::string_view(it.source) == "release" && !IsHosted(it) ? Shown::Outside : there ? (older ? Shown::Update : Shown::Installed) : bad ? Shown::Failed : Is(s, it, Status::Removed, true) ? Shown::Removed : Is(s, it, Status::Wanted) ? Shown::Absent
                       : !Applies(it, on, why) ? Shown::Unfit : !Applies(it, f, why) ? Shown::Off : !ours ? Shown::Outside : !want[i] && it.provision == Provision::Dependency ? Shown::Unneeded : Shown::Absent;
        const auto names = [&](const std::vector<int>& l) { std::vector<std::string> n; for (int k : l) n.push_back(cat[k].name); return n; };
        const auto kept = KeptBy(cat, s, i, f); std::vector<int> back = Along(cat, s, i, Op::Install, By::User, f); std::erase_if(back, [&](int k) { return !Is(s, cat[k], Status::Removed, true); });
        std::vector<std::string> ops;
        const bool choice = it.provision == Provision::Auto || it.provision == Provision::Offer;
        if (ours && (there || bad)) { ops = { kOps[int(Op::Repair)], kOps[int(Op::Reinstall)] }; if (choice && kept.empty()) ops.push_back(kOps[int(Op::Uninstall)]); }
        else if (ours && ((choice && st == Shown::Absent) || st == Shown::Removed)) ops = { kOps[int(Op::Install)] };
        uint64_t size = 0; if (const JValue* z = pin ? pin->get("size") : nullptr) size = uint64_t(z->n); else for (const Pinned& x : files) size += x.size;
        const auto text = [&](const char* key, const std::string& v) { t += std::string(", \"") + key + "\": \"" + JsonEscape(v) + "\""; };
        const auto list = [&](const char* key, const std::vector<std::string>& v) { t += std::string(", \"") + key + "\": " + JsonList(v); };
        t += std::string(t.back() == '[' ? "" : ", ") + "{\"id\": \"" + JsonEscape(it.id) + "\", \"row\": " + std::to_string(i);
        text("name", it.name); text("type", kTypes[int(it.type)]); text("provision", kProvisions[int(it.provision)]);
        t += std::string(", \"community\": ") + (it.community ? "true" : "false") + ", \"choice\": " + (choice ? "true" : "false") + ", \"wanted\": " + (want[i] ? "true" : "false");
        text("why", at[i]->why); text("status", has ? Word(r->second) : ""); text("by", has ? ByWord(r->second) : ""); text("note", has ? r->second.why : "");
        text("state", kShown[int(st)]); list("ops", ops); const bool commit = pin && pin->get("commit");   // a commit id is no version a user can read: the row says none
        text("version", commit ? "" : there ? had : offered); text("newer", older && !commit && whole ? offered : "");
        t += ", \"files\": " + std::to_string(files.size()) + ", \"size\": " + std::to_string(size);
        list("neededBy", names(kept)); list("goes", names(Along(cat, s, i, Op::Uninstall, By::User, f))); list("comes", names(back));
        const auto yes = [&](const char* key, bool v) { t += std::string(", \"") + key + "\": " + (v ? "true" : "false"); };
        const JValue* row = PinRow(it, listed, f.arch); const std::string mine = row ? row->str("version") : "";
        yes("follows", follows.count(it.id) > 0); const bool other = there && pin && row && !SameRow(*pin, *row), beyond = other && newest.taken.count(PinKey(it, pins, f.arch)) > 0; yes("taken", beyond); yes("behind", other && !beyond); yes("rest", !whole); yes("moving", has && r->second.moving); yes("keep", newest.keeps(it.id)); yes("trying", has && r->second.trying);
        text("listed", commit ? "" : mine); text("proven", has ? r->second.passed.date : "");
        const JValue* cards = row ? row->get("tested") : nullptr;
        text("tested", !cards || card.empty() || (other && !beyond) ? "" : std::any_of(cards->a.begin(), cards->a.end(), [&](const JValue& c) { return c.s == card; }) ? "yes" : "no");
        if (const auto n = newest.found.find(it.id); there && n != newest.found.end()) { t += ", \"found\": {\"version\": \"" + JsonEscape(commit ? "" : n->second.version) + "\""; text("state", n->second.state); text("why", n->second.why); t += "}"; }
        t += "}";
    }
    return t + "], \"newest\": {\"on\": " + (newest.off ? "false" : "true") + ", \"looked\": \"" + JsonEscape(newest.looked) + "\"}}";
}
inline constexpr const char* kLooks = "look";   // a step of a run: the question who uses the files takes long
inline std::string LooksJson() { return std::string("{\"step\": \"") + kLooks + "\"}"; }
inline std::string ProgressJson(const char* step, const std::string& id, const std::string& rel) {
    return std::string("{\"step\": \"") + step + "\", \"id\": \"" + JsonEscape(id) + "\", \"file\": \"" + JsonEscape(rel) + "\"}";
}
inline std::string BytesJson(const std::string& id, uint64_t done, uint64_t total) {   // what was loaded so far of what this takes
    return "{\"step\": \"load\", \"id\": \"" + JsonEscape(id) + "\", \"done\": " + std::to_string(done) + ", \"total\": " + std::to_string(total) + "}";
}
inline std::string ResultJson(const Request& rq, const Result& r) {
    return "{\"op\": \"" + std::string(kOps[int(rq.op)]) + "\", \"id\": \"" + JsonEscape(rq.id) + "\", \"ok\": " + (r.ok ? "true" : "false") + (r.absent ? ", \"absent\": true" : "") + (r.nameless ? ", \"unsaid\": true" : "") + (r.inUse ? ", \"inUse\": true" : "") + ", \"why\": \"" +
           JsonEscape(r.why) + (r.file.empty() ? "" : "\", \"file\": \"" + JsonEscape(r.file)) + "\", \"fetched\": " + JsonList(r.fetched) + ", \"removed\": " + JsonList(r.removed) + ", \"dependants\": " + JsonList(r.dependants) + "}";
}
// a whole run (commands.h provision), its last line: the parts done, not done and in use, by id, and those nobody could say it of; stopped = the user ended it, the parts done stay
inline std::string RunJson(const char* op, const std::vector<std::string>& done, const std::vector<std::string>& failed, const std::vector<std::string>& used, const std::vector<std::string>& unsaid = {}, bool stopped = false) {
    return std::string("{\"op\": \"") + op + "\", \"ok\": " + (failed.empty() && used.empty() && unsaid.empty() && !stopped ? "true" : "false") + (stopped ? std::string(", \"why\": \"") + kStopped + "\"" : "") + ", \"done\": " + JsonList(done) + ", \"failed\": " + JsonList(failed) + ", \"inUse\": " + JsonList(used) + (unsaid.empty() ? "" : ", \"unsaid\": " + JsonList(unsaid)) + "}";
}
} }  // namespace pm::components
