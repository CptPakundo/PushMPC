// logic/components/operations.h: the operations on one catalogue row (design notes-dr-cm read.md (3)): Install, Repair, Uninstall,
// Reinstall, Fresh. Pure apart from what the host injects: the file system (pm::update::Fs, the update loop's: Hash "" = missing,
// RemoveFile: one file, never a folder) and ONE pinned fetch (Fetch::Get: a pinned file -> its path; every pinned download has the one shape Pinned).
//   Resolve   the ONE pin parser: a row's pinned files from the generated pin data {"<id>": {"files": [{rel, url, sha256, size}]}}
//             (rels install-root relative), by the row's source: a release row is refused (it comes through the update loop's verified
//             release.json), a row with no pin source is refused. SafePin: a file's rel lies strictly below the row's bound (its folder,
//             or the folder of the release row it overrides) by path parts; an absolute rel, a "." or ".." part, or a pin without its
//             sha256 is refused. Gap rule until the release row's manifest has its writer (design notes-dr-cm2 read.md D6): a row
//             whose bound lies inside a release row's folder is refused by name before any change. A file not removed (a folder, a
//             held file) stops the operation; its record stays.
//   Execute   the executor: runs the request on <root> and writes the outcome through the store's one writer (Save):
//     Install   fetch each file whose hash differs; then installed/<by> (a by:user record stays by:user). A user's act wins over an older removal by the user (the way
//               back from a Setup No); an Auto act never does (refused). Rows it requires that the user removed come back with it.
//     Repair    hash every file, re-fetch ONLY the bad or missing ones; a row the user removed (a Repair holds a No) or with no installed /
//               failed record (Repair never installs) is refused.
//     Uninstall lists the installed rows that require it; a required row is refused (Repair only); a dependency row is refused by
//               name while rows installed or wanted on this PC require it ("Still needed by: A, B"); listed dependants refuse it unless
//               withDependants (then they go first); an Auto act on a by:user row is refused; files removed, record removed/<by>.
//     Reinstall remove the files, then Install. Fresh = Reinstall: no row names a data folder of its own yet.
//   A file still wrong after its fetch -> the row's record failed/<by> with the why. Nothing changes before every file is resolved.
//   ProgressJson / ResultJson  one JSON line per file step ("fetch" | "keep" | "remove") and the outcome (the updater's --components
//             run --json).
#pragma once
#include "components.h"
#include "../update/update.h"
#include <functional>
#include <span>

namespace pm { namespace components {
struct Pinned { std::string rel, url, sha256; uint64_t size = 0; };
struct Fetch { virtual bool Get(const Pinned& p, const fs::path& to) = 0; virtual ~Fetch() = default; };
using Progress = std::function<void(const char* step, const std::string& id, const std::string& rel)>;
enum class Op { Install, Repair, Uninstall, Reinstall, Fresh };
inline constexpr const char* kOps[] = { "install", "repair", "uninstall", "reinstall", "fresh" };
struct Request { Op op = Op::Install; std::string id; By by = By::User; bool withDependants = false; };
struct Result { bool ok = false, inUse = false; std::string why; std::vector<std::string> fetched, removed, dependants; };

// rel strictly below folder, by path parts ("a/b2/x" is not below "a/b")
inline bool Below(const fs::path& rel, const fs::path& folder) {
    auto r = rel.begin();
    for (const auto& f : folder) { if (r == rel.end() || *r != f) return false; ++r; }
    return !folder.empty() && r != rel.end();
}
inline bool SafePin(const Pinned& p, const fs::path& bound) {
    const fs::path r(p.rel);
    if (!r.has_filename() || p.sha256.empty() || r.has_root_name() || r.has_root_directory()) return false;
    for (const auto& c : r) if (c == ".." || c == ".") return false;
    return Below(r, bound);
}
// the row's bound: its folder, or the folder of the release row it overrides
inline std::string Bound(std::span<const Item> cat, const Item& it) {
    if (!*it.overrides) return it.folder;
    for (const Item& o : cat) if (std::string_view(o.id) == it.overrides) return o.folder;
    return "";
}
// "" = resolved into out, else why not; fetch: the op fetches (an archive member has no url to fetch until the archive
// executor; removing one needs none)
inline std::string Resolve(const Item& it, const JValue& pins, std::vector<Pinned>& out, bool fetch) {
    const std::string_view src(it.source);
    if (src == "release") return "release rows come through the update loop";
    if (src.rfind("pin:", 0) != 0) return std::string(it.id) + " has no pin source";
    const JValue* row = pins.get(it.id);
    const JValue* fl = row ? row->get("files") : nullptr;
    if (!fl || fl->type != JValue::Array) return std::string("no pinned files for ") + it.id;
    for (const JValue& p : fl->a) { if (fetch && p.str("url").empty()) return std::string(it.id) + ": archive members wait for the archive executor"; const JValue* n = p.get("size"); out.push_back({ p.str("rel"), p.str("url"), p.str("sha256"), n ? uint64_t(n->n) : 0 }); }
    return "";
}
inline Result Execute(const fs::path& root, const Request& rq, std::span<const Item> cat, const std::string& pinsText, update::Fs& fsys, Fetch& fetch, const Progress& say) {
    Result r;
    int row = -1;
    for (size_t i = 0; i < cat.size(); i++) if (rq.id == cat[i].id) row = int(i);
    if (row < 0) { r.why = "no catalogue row " + rq.id; return r; }
    JValue pinData; std::string err;
    if (!JsonParse(pinsText, pinData, err) || pinData.type != JValue::Object) { r.why = "the pin data is not readable"; return r; }
    State s = Load(root);
    const auto is = [&](int j, Status st, bool byUser) { const auto f = s.find(cat[j].id); return f != s.end() && f->second.status == st && (!byUser || f->second.by == By::User); };
    std::vector<int> rows;   // the rows to act on, in order
    if (rq.op == Op::Uninstall) {
        for (int k = int(cat.size()) - 1; k > row; k--)
            if (update::Requires(cat, k)[row] && is(k, Status::Installed, false)) { r.dependants.push_back(cat[k].id); rows.push_back(k); }
        if (cat[row].provision == Provision::Required) { r.why = "required: repair only"; return r; }
        if (cat[row].provision == Provision::Dependency) {   // never removed while a row installed or wanted on this PC requires it
            std::vector<std::string> need;
            for (int k = row + 1; k < int(cat.size()); k++) if (update::Requires(cat, k)[row] && (is(k, Status::Installed, false) || is(k, Status::Wanted, false))) need.push_back(cat[k].name);
            if (!need.empty()) { r.why = "Still needed by: "; for (size_t i = 0; i < need.size(); i++) r.why += (i ? ", " : "") + need[i]; return r; }
        }
        if (!r.dependants.empty() && !rq.withDependants) { r.why = "required by installed components"; return r; }
        if (rq.by == By::Auto && !is(row, Status::Removed, true) && s.count(cat[row].id) && s.at(cat[row].id).by == By::User) { r.why = "wanted by the user"; return r; }
    } else {
        if (is(row, Status::Removed, true) && (rq.op == Op::Repair || rq.by == By::Auto)) { r.why = "removed by the user"; return r; }
        if (rq.op == Op::Repair && !is(row, Status::Installed, false) && !is(row, Status::Failed, false)) { r.why = "not installed: install it first"; return r; }
        if (rq.op != Op::Repair) { const auto q = update::Requires(cat, row); for (int j = 0; j < row; j++) if (q[j] && is(j, Status::Removed, true)) rows.push_back(j); }
    }
    rows.push_back(row);
    std::vector<std::vector<Pinned>> pins(rows.size());
    for (size_t i = 0; i < rows.size(); i++) {
        if (const std::string why = Resolve(cat[rows[i]], pinData, pins[i], rq.op != Op::Uninstall); !why.empty()) { r.why = why; return r; }
        const std::string bound = Bound(cat, cat[rows[i]]);
        for (const Pinned& p : pins[i]) if (!SafePin(p, bound)) { r.why = "a pinned file outside its folder or without its sha256: " + p.rel; return r; }
        for (const Item& o : cat)   // the gap rule (read.md D6): no file change inside a release row's folder before its manifest writer
            if (std::string_view(o.source) == "release" && (bound == o.folder || Below(bound, o.folder))) { r.why = std::string(cat[rows[i]].id) + ": the " + o.id + " manifest is not updated yet"; return r; }
    }
    for (int k : rows)   // in use: a process holding a module in an acted row's folder (another row's folder does not count)
        if (const std::string who = fsys.Holders(root / Bound(cat, cat[k])); !who.empty()) { r.inUse = true; r.why = "in use by " + who; return r; }
    r.ok = true;
    for (size_t i = 0; i < rows.size(); i++) {
        const Item& it = cat[rows[i]];
        bool gone = true;
        if (rq.op == Op::Uninstall || rq.op == Op::Reinstall || rq.op == Op::Fresh)
            for (const Pinned& p : pins[i]) {
                if (!(gone = fsys.RemoveFile(root / p.rel))) { r.ok = false; r.why = std::string(it.id) + ": could not remove " + p.rel; break; }
                say("remove", it.id, p.rel); r.removed.push_back(p.rel);
            }
        if (!gone) break;   // a file still there (a folder, a file a player holds): its record stays as it was
        Record& rec = s[it.id];
        const By by = rq.op != Op::Uninstall && (rq.op == Op::Repair || rec.by == By::User) ? rec.by : rq.by;
        if (rq.op == Op::Uninstall) { rec = { Status::Removed, by, by == By::User ? "removed by the user" : "removed by Auto" }; continue; }
        std::string bad;
        for (const Pinned& p : pins[i]) {
            const fs::path dst = root / p.rel;
            const bool whole = update::EqI(fsys.Hash(dst), p.sha256);
            if (whole) { say("keep", it.id, p.rel); continue; }
            say("fetch", it.id, p.rel); r.fetched.push_back(p.rel);
            if ((!fetch.Get(p, dst) || !update::EqI(fsys.Hash(dst), p.sha256)) && bad.empty()) bad = p.rel;
        }
        rec = bad.empty() ? Record{ Status::Installed, by, rq.op == Op::Repair ? "repaired" : by == By::User ? "installed by the user" : "installed by Auto" }
                          : Record{ Status::Failed, by, "could not fetch " + bad };
        if (!bad.empty()) { r.ok = false; r.why = it.id + std::string(": could not fetch ") + bad; }
    }
    if (!Save(root, s)) { r.ok = false; r.why = std::string(kStateFile) + " could not be written"; }
    return r;
}
inline std::string ProgressJson(const char* step, const std::string& id, const std::string& rel) {
    return std::string("{\"step\": \"") + step + "\", \"id\": \"" + JsonEscape(id) + "\", \"file\": \"" + JsonEscape(rel) + "\"}";
}
inline std::string ResultJson(const Request& rq, const Result& r) {
    const auto list = [](const std::vector<std::string>& v) { std::string t = "["; for (const auto& x : v) t += (t.size() > 1 ? ", \"" : "\"") + JsonEscape(x) + "\""; return t + "]"; };
    return "{\"op\": \"" + std::string(kOps[int(rq.op)]) + "\", \"id\": \"" + JsonEscape(rq.id) + "\", \"ok\": " + (r.ok ? "true" : "false") + ", \"why\": \"" +
           JsonEscape(r.why) + "\", \"fetched\": " + list(r.fetched) + ", \"removed\": " + list(r.removed) + ", \"dependants\": " + list(r.dependants) + "}";
}
} }  // namespace pm::components
