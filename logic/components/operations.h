// logic/components/operations.h: the operations on one catalogue row (design notes-dr-cm read.md (3)): Install, Repair, Uninstall,
// Reinstall, Fresh. Pure apart from what the host injects: the file system (pm::update::Fs, the update loop's: Hash "" = missing, RemoveFile:
// one file, never a folder) and the fetch of pinned files (files.h).
//   Blocked   a row whose files lie in a release row's folder (the runtime's) needs that row there: its manifest lists them (manifest.h). A file
//             not removed (a folder, a held file) stops the operation; its record stays.
//   An override row (its files stand in for a release row's own, at that row's paths) is taken out by putting the owner's own bytes back,
//             from the package the installed owner came from (bundle.h OwnPackage): those paths are never empty.
//   Execute   the executor: runs the request on <root> and writes the outcome through the store's one writer (Save):
//     Install   fetch each file whose hash differs (one that fails: none is changed); then installed/<by> (a by:user record stays by:user). A user's act wins over an older removal by the user (the way
//               back from a Setup No); an Auto act never does (refused). Rows it requires that the user removed come back with it, and its
//               dependency rows that are not there come too (of "a/b" the last where none is installed).
//     Repair    hash every file, re-fetch ONLY the bad or missing ones; a row the user removed (a Repair holds a No) or with no installed /
//               failed record (Repair never installs) is refused.
//     Uninstall lists the installed rows that require it; a required row is refused (Repair only); a dependency row is refused by
//               name while rows installed or wanted on this PC require it ("Still needed by: A, B"); listed dependants refuse it unless
//               withDependants (then they go first); an Auto act on a by:user row is refused; files removed, record removed/<by>.
//     Reinstall every file is brought anew, then the old ones go, then the new ones take their places: one that cannot be brought leaves the part
//               and its record as they were. Fresh = Reinstall: no row names a data folder of its own yet.
//   A script row (source script:<file>) has no pinned files: the host's Verb runs its script's install / uninstall. Uninstall runs it
//   only on an installed or failed record: a part somebody else put there (a package manager, the user) is never touched.
//   A release row with a step (one of Setup's steps sets it up) runs through the same Verb: the host asks Setup's own step, a new one from the
//   installed release's own package (Ready brings it before anything is taken out). What lies on the disk says whether it is there (components.h Seen).
//   A row's pin data may name a file that a change of its files makes out of date (resets: a measurement): it goes with the change.
//   A file still wrong after its fetch -> the row's record failed/<by> with the why. Nothing changes before every file is resolved.
//   Provision  the requests that bring a PC to its plan, for the rows this executor can run (Resolve finds their pins and Blocked lets
//             them in; the other rows are Setup's named executors'): skipped rows first, dependants before what they require (a row the user
//             removed whose files are still there, or one Auto installed), then the wanted rows in apply order (Repair when installed, else
//             Install by Auto: a by:user record stays the user's; a script row: Install each run, its script brings the files it came with); a
//             dependency row nothing pulls any more goes last, once what takes its place is there.
//   Along, KeptBy  who goes or comes along with an operation, and who keeps a dependency row here: the one answer for Execute and the list.
//   ListJson   this system's rows for a user's list: the state each is in and the operations allowed on it now, the main one first.
//   ProgressJson / ResultJson  one JSON line per file step ("fetch" | "keep", then "got" | "bad" | "remove") and the outcome (the updater's --components
//             run --json).
#pragma once
#include "bundle.h"
#include "manifest.h"

namespace pm { namespace components {
struct Verb {
    virtual int Run(const char* verb, const Item& it, bool agreed = false) = 0;   // a script row's verb; its exit code. agreed: the user's answer is in already (kAskVerb)
    virtual std::string Ready(const Item&) { return ""; }   // "" = the row's script has the files it sets the part up from (an installed copy fetches them: bundle.h), else why not
    virtual ~Verb() = default;
};
inline constexpr const char* kInstallVerb = "install", * kUninstallVerb = "uninstall", * kAskVerb = "ask";   // ask: what the part asks before it can be set up, asked before it is taken out; 0 = go on (most ask nothing)
inline constexpr int kNothingHere = 3, kDeclined = 4;   // exit codes of a script's install: nothing for it on this PC; the user said no at its question
using Progress = std::function<void(const char* step, const std::string& id, const std::string& rel)>;
enum class Op { Install, Repair, Uninstall, Reinstall, Fresh };
inline constexpr const char* kOps[] = { "install", "repair", "uninstall", "reinstall", "fresh" };
struct Request { Op op = Op::Install; std::string id; By by = By::User; bool withDependants = false; };
struct Result { bool ok = false, inUse = false, absent = false; std::string why, file; std::vector<std::string> fetched, removed, dependants; };   // why: about the part, for the user; file: the one that stopped it, for the log

inline std::string JsonList(const std::vector<std::string>& v) { std::string t = "["; for (const auto& x : v) t += (t.size() > 1 ? ", \"" : "\"") + JsonEscape(x) + "\""; return t + "]"; }
// the release row whose folder holds bound; nullptr = none
inline const Item* Owner(std::span<const Item> cat, const std::string& bound) {
    for (const Item& o : cat) if (std::string_view(o.source) == "release" && (bound == o.folder || Below(bound, o.folder))) return &o;
    return nullptr;
}
// "" = the executor may change this row's files on root, else why not
inline std::string Blocked(const fs::path& root, std::span<const Item> cat, const Item& it) {
    const Item* o = Owner(cat, Bound(cat, it));
    if (!o || std::string_view(it.source) == "release") return "";
    return fs::exists(root / o->folder / kManifestFile) ? "" : std::string(it.id) + ": the " + o->id + " is not installed";
}
inline bool Is(const State& s, const Item& it, Status st, bool byUser = false) { const auto f = s.find(it.id); return f != s.end() && f->second.status == st && (!byUser || f->second.by == By::User); }
// the rows that go before row itself: taken out, the installed rows that require it (dependants first); set up, the rows it requires that the
// user removed, and for the user its dependency rows that are not there
inline std::vector<int> Along(std::span<const Item> cat, const State& s, int row, Op op, By by, const std::string& os) {
    std::vector<int> r;
    if (op == Op::Repair) return r;
    if (op == Op::Uninstall) { for (int k = int(cat.size()) - 1; k > row; k--) if (update::Requires(cat, k)[row] && Is(s, cat[k], Status::Installed)) r.push_back(k); return r; }
    const auto there = [&](int j) { return Is(s, cat[j], Status::Installed); };
    std::vector<bool> q(cat.size()); q[row] = true;
    for (int i = row; i >= 0; i--) if (q[i]) for (std::string_view one : ListArg(cat[i].needs, '|')) if (const auto g = AnyOf(cat, one, os); !g.empty() && (g.size() == 1 || std::none_of(g.begin(), g.end(), there))) q[g.back()] = true;
    for (int j = 0; j < row; j++) if (q[j] && (Is(s, cat[j], Status::Removed, true) || (by == By::User && cat[j].provision == Provision::Dependency && !there(j)))) r.push_back(j);
    return r;
}
// the rows installed or wanted on this PC that keep a dependency row: they need it, or any of a few of which it is the one that is there
inline std::vector<int> KeptBy(std::span<const Item> cat, const State& s, int row, const std::string& os) {
    std::vector<int> r;
    if (cat[row].provision != Provision::Dependency) return r;
    const auto leans = [&](int k) {
        for (std::string_view q : ListArg(cat[k].needs, '|')) if (const auto g = AnyOf(cat, q, os); g.size() > 1 && std::count(g.begin(), g.end(), row)) return std::none_of(g.begin(), g.end(), [&](int j) { return j != row && Is(s, cat[j], Status::Installed); });
        return bool(update::Requires(cat, k)[row]);
    };
    for (int k = row + 1; k < int(cat.size()); k++) if (leans(k) && (Is(s, cat[k], Status::Installed) || Is(s, cat[k], Status::Wanted))) r.push_back(k);
    return r;
}
inline std::vector<Request> Provision(const fs::path& root, const Plan& p, const State& s, std::span<const Item> cat, const JValue& pinData, update::Fs& fsys, const std::string& arch = "") {
    std::vector<Request> r, last; std::vector<Pinned> pins, owners;
    const auto mine = [&](const Action& a) { pins.clear(); return Blocked(root, cat, cat[a.row]).empty() && Resolve(cat, cat[a.row], pinData, pins, arch).empty(); };
    const auto there = [&](const Action& a) {   // a file of the row is in its place; an override row's: its own bytes, not the owner's
        owners.clear(); if (*cat[a.row].overrides && !Resolve(cat, cat[a.row], pinData, owners, arch, kRestore).empty()) return false;
        for (size_t i = 0; i < pins.size(); i++) if (const std::string h = fsys.Hash(root / pins[i].rel); owners.empty() ? !h.empty() : update::EqI(h, pins[i].sha256) && !update::EqI(h, owners[i].sha256)) return true;
        return false;
    };
    for (size_t i = p.skipped.size(); i-- > 0;) {
        const Action& a = p.skipped[i];
        const auto f = s.find(cat[a.row].id);
        if (!mine(a) || f == s.end()) continue;
        const bool user = f->second.by == By::User && f->second.status == Status::Removed;
        if (a.act || (user && there(a))) (cat[a.row].provision == Provision::Dependency ? last : r).push_back({ Op::Uninstall, cat[a.row].id, user ? By::User : By::Auto });
    }
    for (const Action& a : p.want) if (mine(a)) r.push_back({ a.act || IsScript(cat[a.row]) ? Op::Install : Op::Repair, cat[a.row].id, By::Auto });
    r.insert(r.end(), last.begin(), last.end());
    return r;
}
inline Result Execute(const fs::path& root, const Request& rq, std::span<const Item> cat, const std::string& pinsText, update::Fs& fsys, Fetch& fetch, const Progress& say, Verb* verb = nullptr, const Facts& here = {}) {   // here: the system and processor of root
    Result r;
    int row = -1;
    for (size_t i = 0; i < cat.size(); i++) if (rq.id == cat[i].id) row = int(i);
    if (row < 0) { r.why = "no catalogue row " + rq.id; return r; }
    JValue pinData; std::string err;
    if (!JsonParse(pinsText, pinData, err) || pinData.type != JValue::Object) { r.why = "the pin data is not readable"; return r; }
    State s = Load(root);
    Seen(root, cat[row], s);
    const Item& asked = cat[row];
    std::vector<int> rows = Along(cat, s, row, rq.op, rq.by, here.os);   // the rows to act on, in order
    if (rq.op == Op::Uninstall) {
        for (int k : rows) r.dependants.push_back(cat[k].id);
        if (asked.provision == Provision::Required) { r.why = "required: repair only"; return r; }
        if (const auto need = KeptBy(cat, s, row, here.os); !need.empty()) { r.why = "Still needed by: "; for (int k : need) r.why += std::string(k == need[0] ? "" : ", ") + cat[k].name; return r; }   // never removed while a row requires it
        if (!r.dependants.empty() && !rq.withDependants) { r.why = "required by installed components"; return r; }
        if (rq.by == By::Auto && !Is(s, asked, Status::Removed, true) && s.count(asked.id) && s.at(asked.id).by == By::User) { r.why = "wanted by the user"; return r; }
    } else {
        if (Is(s, asked, Status::Removed, true) && (rq.op == Op::Repair || rq.by == By::Auto)) { r.why = "removed by the user"; return r; }
        if (rq.op == Op::Repair && !Is(s, asked, Status::Installed) && !Is(s, asked, Status::Failed)) { r.why = "not installed: install it first"; return r; }
    }
    rows.push_back(row);
    std::vector<std::vector<Pinned>> pins(rows.size());
    for (size_t i = 0; i < rows.size(); i++) {
        std::string why = IsHosted(cat[rows[i]]) ? "" : Resolve(cat, cat[rows[i]], pinData, pins[i], here.arch);
        if (why.empty()) why = Blocked(root, cat, cat[rows[i]]);
        if (!why.empty()) { r.why = why; return r; }
    }
    const auto lacks = [&] { return std::any_of(pins.back().begin(), pins.back().end(), [&](const Pinned& p) { return fsys.Hash(root / p.rel).empty(); }); };   // a file of the asked row is not there, in no version
    for (int k : rows) if (IsHosted(cat[k]) && !verb) { r.why = std::string(cat[k].id) + ": no script executor here"; return r; }
    for (int k : rows)   // in use: a process holding a module in an acted row's folder (another row's folder does not count)
        if (const std::string who = IsScript(cat[k]) ? std::string() : fsys.Holders(root / Bound(cat, cat[k])); !who.empty()) { r.inUse = true; r.why = "in use by " + who; r.absent = lacks(); return r; }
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
            if (rq.op == Op::Uninstall) { s[it.id] = { Status::Removed, who, who == By::User ? "removed by the user" : "removed by Auto" }; continue; }
            if (out) s.erase(it.id);
            const int x = verb->Run(kInstallVerb, it, anew);
            if (x == kNothingHere) {   // what the record said stays; asked to renew a part we set up, that is a failure (taken out already: failed, so the next run sets it up)
                r.why = "nothing for it here";
                if (!ours || rq.op == Op::Install) continue;
                r.ok = false; r.why = std::string(it.name) + ": nothing here to set it up from (its player or the unpacked download is missing)";
                if (out) s[it.id] = { Status::Failed, who, r.why };
                continue;
            }
            if (x == kDeclined) { s[it.id] = { Status::Removed, By::User, "declined by the user" }; continue; }
            if (x) { r.ok = false; r.why = std::string(it.name) + ": its script failed (exit " + std::to_string(x) + ")"; }
            else r.fetched.push_back(it.id);
            s[it.id] = { x ? Status::Failed : Status::Installed, who, x ? r.why : who == By::User ? "installed by the user" : "installed by Auto" };
            continue;
        }
        const std::string stale = PinRow(it, pinData, here.arch)->str("resets");
        const auto changed = [&] { if (PlainRel(stale)) fsys.RemoveFile(root / stale); };
        const Item* own = Owner(cat, Bound(cat, it));   // its manifest names what is there: a file leaves the list before it goes and joins it once it is there
        const auto list = [&](const std::vector<Pinned>& f, bool here) { return !own || Relist(root, own->folder, f, here); };
        const std::string unlisted = std::string(it.id) + ": the " + (own ? own->id : "") + " manifest could not be written";
        const auto went = [&](const std::string& rel) { say("remove", it.id, rel); r.removed.push_back(rel); };
        bool gone = false;   // what was there is no longer as it was
        const std::function<std::string()> takeOut = [&]() -> std::string {   // "" = the row's files are gone, else which one is still there (a folder, a file a player holds)
            if (*it.overrides) { gone = true; return ""; }   // the new bytes take the place of the old
            if (!list(pins[i], false)) return unlisted;
            for (const Pinned& p : pins[i]) {
                if (!fsys.RemoveFile(root / p.rel)) {
                    std::vector<Pinned> left; for (const Pinned& x : pins[i]) if (!fsys.Hash(root / x.rel).empty()) left.push_back(x);
                    list(left, true); return std::string(it.id) + ": could not remove " + p.rel;
                }
                went(p.rel);
                std::error_code e; for (fs::path d = fs::path(p.rel).parent_path(); !d.empty() && fs::remove(root / d, e); d = d.parent_path()) {}   // the folders it leaves empty
            }
            changed(); gone = true;
            return "";
        };
        const auto ownersBack = [&]() -> std::string {
            std::vector<Pinned> was;
            std::string why = Resolve(cat, it, pinData, was, here.arch, kRestore);
            if (why.empty() && !std::all_of(was.begin(), was.end(), [&](const Pinned& p) { return update::EqI(fsys.Hash(root / p.rel), p.sha256); })) why = OwnPackage(root, cat, *own, root / kTemp, fetch, was);
            if (why.empty()) why = Bring(root, root / kTemp, { root }, was, fsys, fetch, [&](const char* step, const std::string& rel) { if (*step == 'f') went(rel); if (*step == 'b') r.file = rel; });
            return !why.empty() ? std::string(it.id) + ": " + why : list(was, true) ? "" : unlisted;
        };
        const auto had = s.find(it.id);
        const By by = had != s.end() && (rq.op == Op::Repair || (rq.op != Op::Uninstall && had->second.by == By::User)) ? had->second.by : rows[i] != row && it.provision == Provision::Dependency ? By::Auto : rq.by;
        if (rq.op == Op::Uninstall) {
            if (const std::string why = *it.overrides ? ownersBack() : takeOut(); !why.empty()) { r.ok = false; r.why = why; if (*it.overrides) r.removed.clear(); break; }   // its record stays as it was
            s[it.id] = { Status::Removed, by, by == By::User ? "removed by the user" : "removed by Auto" }; continue;
        }
        const size_t before = r.fetched.size();
        const bool anew = rq.op == Op::Reinstall || rq.op == Op::Fresh;
        std::string bad = Bring(root, root / kTemp, { root }, pins[i], fsys, fetch, [&](const char* step, const std::string& rel) { say(step, it.id, rel); if (*step == 'f') r.fetched.push_back(rel); if (*step == 'b') r.file = rel; }, anew ? takeOut : nullptr);
        if (anew && !gone && !bad.empty()) { r.ok = false; r.why = bad.rfind(it.id, 0) == 0 ? bad : it.id + std::string(": ") + bad; r.fetched.resize(before); break; }   // nothing was taken out: its record stays
        Record& rec = s[it.id];
        if (bad.empty() && r.fetched.size() > before) changed();
        if (bad.empty() && !list(pins[i], true)) bad = unlisted;
        rec = bad.empty() ? Record{ Status::Installed, by, rq.op == Op::Repair ? "repaired" : by == By::User ? "installed by the user" : "installed by Auto" } : Record{ Status::Failed, by, bad };
        if (bad.empty()) rec.version = PinRow(it, pinData, here.arch)->str("version");
        if (!bad.empty()) { r.ok = false; r.why = it.id + std::string(": ") + bad; }
    }
    if (!Save(root, s)) { r.ok = false; r.why = std::string(kStateFile) + " could not be written"; }
    if (!r.ok) r.absent = lacks();
    return r;
}
// this system's rows for a user's list, in apply order: {"rows": [{id, name, type, provision, community, wanted (the plan's verdict) and its why, the
// record: status ("" = none), by, note; state (Shown), ops (allowed now, the main one first), version (what is there, else what would come), newer (the
// pinned one, where the record says an older one is there), files and size (bytes) of the download, neededBy, goes (out with it), comes (parts
// the user removed, back with it)}]}. A row the user removed is in it (the way back); pins: not an object = not known, nothing is judged by it
inline std::string ListJson(const fs::path& root, const Facts& f, const State& s, const JValue& pins, std::span<const Item> cat = kCatalogue) {
    const Plan p = PlanProvision(f, s, cat);
    std::vector<const Action*> at(cat.size()); std::vector<bool> want(cat.size());
    for (const auto* list : { &p.want, &p.skipped }) for (const Action& a : *list) { at[a.row] = &a; want[a.row] = list == &p.want; }
    Facts on = f; on.unlocksOff.clear();   // as if no unlock were switched off
    std::string t = "{\"rows\": [";
    for (int i = 0; i < int(cat.size()); i++) {
        if (!at[i]) continue;   // another system's row
        const Item& it = cat[i]; const auto r = s.find(it.id); const bool has = r != s.end(), there = Is(s, it, Status::Installed), bad = Is(s, it, Status::Failed);
        const JValue* pin = PinRow(it, pins, f.arch); std::vector<Pinned> files; std::string why;
        const bool pinned = Resolve(cat, it, pins, files, f.arch).empty(), ours = IsHosted(it) || (std::string_view(it.source) != "release" && (pins.o.empty() || pinned));
        const std::string offered = pin ? pin->str("version") : "", had = !there ? "" : !r->second.version.empty() ? r->second.version : std::string_view(it.source) == "release" ? ManifestValue(root / it.folder, "version") : "";
        const bool older = there && pin && !r->second.version.empty() && !offered.empty() && offered != had;
        const Shown st = there ? (older ? Shown::Update : Shown::Installed) : bad ? Shown::Failed : Is(s, it, Status::Removed, true) ? Shown::Removed : Is(s, it, Status::Wanted) ? Shown::Absent
                       : !Applies(it, on, why) ? Shown::Unfit : !Applies(it, f, why) ? Shown::Off : !ours ? Shown::Outside : !want[i] && it.provision == Provision::Dependency ? Shown::Unneeded : Shown::Absent;
        const auto names = [&](const std::vector<int>& l) { std::vector<std::string> n; for (int k : l) n.push_back(cat[k].name); return n; };
        const auto kept = KeptBy(cat, s, i, f.os); std::vector<int> back = Along(cat, s, i, Op::Install, By::User, f.os); std::erase_if(back, [&](int k) { return !Is(s, cat[k], Status::Removed, true); });
        std::vector<std::string> ops;
        if (ours && (there || bad)) { ops = { kOps[int(Op::Repair)], kOps[int(Op::Reinstall)] }; if (kept.empty()) ops.push_back(kOps[int(Op::Uninstall)]); }
        else if (ours && (st == Shown::Absent || st == Shown::Removed)) ops = { kOps[int(Op::Install)] };
        uint64_t size = 0; if (const JValue* z = pin ? pin->get("size") : nullptr) size = uint64_t(z->n); else for (const Pinned& x : files) size += x.size;
        const auto text = [&](const char* key, const std::string& v) { t += std::string(", \"") + key + "\": \"" + JsonEscape(v) + "\""; };
        const auto list = [&](const char* key, const std::vector<std::string>& v) { t += std::string(", \"") + key + "\": " + JsonList(v); };
        t += std::string(t.back() == '[' ? "" : ", ") + "{\"id\": \"" + JsonEscape(it.id) + "\"";
        text("name", it.name); text("type", kTypes[int(it.type)]); text("provision", kProvisions[int(it.provision)]);
        t += std::string(", \"community\": ") + (it.community ? "true" : "false") + ", \"wanted\": " + (want[i] ? "true" : "false");
        text("why", at[i]->why); text("status", has ? kStatus[int(r->second.status)] : ""); text("by", has ? kBy[int(r->second.by)] : ""); text("note", has ? r->second.why : "");
        text("state", kShown[int(st)]); list("ops", ops); const bool commit = pin && pin->get("commit");   // a commit id is no version a user can read: the row says none
        text("version", commit ? "" : there ? had : offered); text("newer", older && !commit ? offered : "");
        t += ", \"files\": " + std::to_string(files.size()) + ", \"size\": " + std::to_string(size);
        list("neededBy", names(kept)); list("goes", names(Along(cat, s, i, Op::Uninstall, By::User, f.os))); list("comes", names(back));
        t += "}";
    }
    return t + "]}";
}
inline std::string ProgressJson(const char* step, const std::string& id, const std::string& rel) {
    return std::string("{\"step\": \"") + step + "\", \"id\": \"" + JsonEscape(id) + "\", \"file\": \"" + JsonEscape(rel) + "\"}";
}
inline std::string ResultJson(const Request& rq, const Result& r) {
    return "{\"op\": \"" + std::string(kOps[int(rq.op)]) + "\", \"id\": \"" + JsonEscape(rq.id) + "\", \"ok\": " + (r.ok ? "true" : "false") + (r.absent ? ", \"absent\": true" : "") + (r.inUse ? ", \"inUse\": true" : "") + ", \"why\": \"" +
           JsonEscape(r.why) + (r.file.empty() ? "" : "\", \"file\": \"" + JsonEscape(r.file)) + "\", \"fetched\": " + JsonList(r.fetched) + ", \"removed\": " + JsonList(r.removed) + ", \"dependants\": " + JsonList(r.dependants) + "}";
}
} }  // namespace pm::components
