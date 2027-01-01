// logic/components/own_parts.h: the parts a script sets up (Linux, macOS) as units of their own: what lies in parts/<name> of the install folder is
// a part's package with its manifest, as packaging/parts.py made it; players get their files from there by the part's script. One signed list,
// one plan, one exchange, one way back: Offered, Plan (logic/update), Open (files.h), Apply over the mover. Pure: the host gives the files, the
// download, the scripts and who holds a folder (platform/os/holders.h).
//   OwnRows      the rows of this system as the update module takes them
//   KeepOwn      a part's package into the install folder before its script runs: from the unpacked download, else from the installed release's list
//   UpdateOwn    the update: looks (nothing changes) or takes what changed, part by part; a part whose script fails goes back to what was there
//                and is not taken again in that version; a part somebody holds waits for the next run. Its last line is one JSON object
#pragma once
#include "bundle.h"
#include "operations.h"

namespace pm { namespace components {
inline constexpr const char* kSetupPart = "setup";   // the part that brings this program and the scripts

struct OwnTable {
    std::deque<std::string> text; std::vector<Row> rows;
    OwnTable() = default; OwnTable(OwnTable&&) = default;
};
inline OwnTable OwnRows(std::span<const Item> cat, const std::string& os, const std::string& arch) {
    OwnTable t;
    const auto mine = [&](const Item& it) { return IsScript(it) && Unit(it) && RowOf(cat, it.id, os, arch) == int(&it - cat.data()); };
    const auto keep = [&](const std::string& s) { return t.text.emplace_back(s).c_str(); };
    for (const Item& it : cat) {
        if (!mine(it)) continue;
        std::string needs; for (const Row& r : t.rows) if (update::Needs(it, r.id)) needs += (needs.empty() ? "" : "|") + std::string(r.id);
        t.rows.push_back({ it.id, Kind::Built, it.folder, keep("previous/" + std::string(it.id)), keep(needs),
                           it.provision == Provision::Required ? Install::Required : Install::IfPresent, Check::Setup, Signature::Release, false });
    }
    return t;
}
// is the package in this folder complete, to the byte
inline bool WholeOwn(const fs::path& root, const std::string& folder, update::Fs& fsys) {
    std::string version; const std::vector<File> files = Listed(root, folder, version);
    return !files.empty() && std::all_of(files.begin(), files.end(), [&](const File& f) { return SameText(fsys.Hash(root / f.path), f.sha256); });
}
inline update::Installed InstalledOwn(const fs::path& root, const Row& r, update::Fs& fsys, const State& s) {
    update::Installed in; const auto had = s.find(r.id);
    const std::vector<File> files = Listed(root, r.folder, in.version);
    in.present = !files.empty() && had != s.end() && (had->second.status == Status::Installed || had->second.status == Status::Failed);
    if (!in.present) return in;
    in.identity = fsys.Hash(root / r.folder / kManifestFile); in.filesOk = WholeOwn(root, r.folder, fsys);
    JValue said; std::string err;
    if (JsonParse(ManifestValue(root / r.folder, "contract"), said, err)) in.part = PartOf(said, r.folder);
    in.part.version = in.version;
    in.files.push_back({ kManifestFile, "" });
    for (const File& f : files) { in.part.files[update::Rel(f.path)] = f.sha256; in.files.push_back({ stored::Path(f.path.substr(std::string_view(r.folder).size() + 1)), f.sha256 }); }
    return in;
}
// from: the folder the scripts run in, the unpacked download or the install folder itself. "" = the package lies in root (or the row has none)
inline std::string KeepOwn(const fs::path& root, const fs::path& from, const Item& it, update::Fs& fsys, Fetch& fetch, const std::string& os, const std::string& arch) {
    if (!*it.folder) return "";
    std::error_code e; const fs::path to = root / it.folder, tmp = root / kTemp; fs::path at = tmp / (std::string(it.id) + ".copy");
    if (fs::equivalent(from, root, e)) {
        if (WholeOwn(root, it.folder, fsys)) return "";
        fs::path stage; if (const std::string why = BringUnit(root, kCatalogue, it, tmp, fsys, fetch, stage, arch, os); !why.empty()) return why;
        at = stage / it.folder;
    } else {
        if (!fs::exists(from / it.folder / kManifestFile)) return "";   // this download has no such part: its script says so
        if (WholeOwn(root, it.folder, fsys) && SameText(fsys.Hash(root / it.folder / kManifestFile), fsys.Hash(from / it.folder / kManifestFile))) return "";
        fsys.Remove(at); fs::create_directories(at.parent_path(), e); fs::copy(from / it.folder, at, fs::copy_options::recursive, e);
        if (e) return "its files could not be copied";
    }
    fsys.Remove(to);
    return fsys.Move(at, to) ? "" : "its files could not be put in their place";
}

inline std::string OwnJson(const std::string& state, const std::string& release, const std::vector<std::string>& parts, const std::string& why) {
    return "{\"update\": \"" + state + "\", \"release\": \"" + JsonEscape(release) + "\", \"parts\": " + JsonList(parts) + ", \"why\": \"" + JsonEscape(why) + "\"}"; }
// what a run for the makers' files (newest.h) left undone, for the last line: the parts and why. said: the run's own lines, the last one of each part; ok = false: it failed in this run
struct Heard { Told told; bool ok = true; };
inline std::string Undone(const std::map<std::string, Heard>& said, const std::string& os) {
    std::map<std::string, std::string> parts;   // by the reason
    for (const auto& [id, h] : said) {
        const bool here = h.told.state == kTold[kReady] || h.told.state == kTold[kLater] || (h.told.state == kTold[kClick] && !h.told.why.empty()) || !h.ok; if (!here) continue;
        const int i = CatalogueIndex(id, os); std::string& names = parts[h.told.why]; names += (names.empty() ? "" : ", ") + (i < 0 ? id : std::string(kCatalogue[i].name));
    }
    std::string t; for (const auto& [why, names] : parts) t += (t.empty() ? "newer files are not in yet: " : "; ") + names + (why.empty() ? "" : " (" + why + ")");
    return t;
}
inline std::string OwnedBy(const std::string& owner) { return "PushMPC came with " + owner + ", which keeps it up to date"; }
struct UpdateAsk { fs::path root; std::string os, arch, feed, owner; bool look = false; };   // owner: who else keeps this copy up to date (Homebrew)
struct UpdateHost { update::Fs& fsys; Fetch& fetch; Verb& verb; std::function<void(const std::string&)> out; };
inline int UpdateOwn(const UpdateAsk& a, const UpdateHost& io) {
    const fs::path tmp = a.root / kTemp, waiting = a.root / kWorkFolders[0]; std::error_code e; std::string release;
    struct Clean { fs::path d; ~Clean() { std::error_code x; fs::remove_all(d, x); fs::remove(d.parent_path(), x); } } clean{ tmp };
    const auto say = [&](const char* state, const std::vector<std::string>& parts, const std::string& why, int rc) {
        io.out(OwnJson(state, release, parts, why)); return rc; };
    const OwnTable own = OwnRows(kCatalogue, a.os, a.arch); const Facts here = [&] { Facts f; f.os = a.os; f.arch = a.arch; return f; }();
    const auto item = [&](int row) -> const Item& { return kCatalogue[RowOf(kCatalogue, own.rows[row].id, a.os, a.arch)]; };
    const auto there = [&](const Row& r) { return InstalledOwn(a.root, r, io.fsys, Load(a.root)); };
    const auto ready = [&](int row) { const State s = Load(a.root); return Is(s, item(row), Status::Installed) || Is(s, item(row), Status::Failed); };
    struct Steps : update::Checks {   // the part's own script, from the files that are in their places now: what it says is the check
        std::function<std::optional<std::string>(const Row&)> run;
        std::optional<std::string> After(const Row& r) override { return run(r); }
    } steps;
    steps.run = [&](const Row& r) -> std::optional<std::string> {
        if (!ready(update::IndexOf(own.rows, r.id))) return {};
        std::vector<const Item*> set{ &item(update::IndexOf(own.rows, r.id)) }; const State s = Load(a.root);   // and the parts without files of their own that stand on it
        for (int i = 0; i < int(std::size(kCatalogue)); i++) if (const Item& it = kCatalogue[i]; IsScript(it) && !Unit(it) && Here(kCatalogue, i, here) && update::Needs(it, r.id) && Is(s, it, Status::Installed)) set.push_back(&it);
        for (const Item* it : set) if (const int x = io.verb.Run(kInstallVerb, *it); x != 0 && x != kNothingHere) return std::string(it->id) + ": its script failed (exit " + std::to_string(x) + ")";
        return "";
    };
    std::map<std::string, std::string> takes;   // part -> its manifest's hash: what a refusal remembers
    const auto exchange = [&](std::vector<update::Staged> staged) {
        const update::ApplyResult r = update::Apply(own.rows, a.root, std::move(staged), there, io.fsys, steps, [&](const update::Record& f) {
            State s = Load(a.root);
            for (const auto& [id, version] : f.versions) if (const auto t = takes.find(id); t != takes.end() && s.count(id)) s[id].refused.push_back({ t->second, version, "", "", "", "its script failed here", {} });
            Save(a.root, s);
        }, [&](const std::vector<std::string>& ids, bool moving, std::optional<bool> trying) { State s = Load(a.root); return !Mark(s, { a.root, kCatalogue, nullptr, here }, ids, moving, trying) || Save(a.root, s); });
        std::vector<int> again;   // what went back is set up again from its old files, and what stands on it
        for (int i = 0; i < int(own.rows.size()); i++) { const auto q = update::Requires(update::Rows(own.rows), i); if (std::any_of(r.rolledBack.begin(), r.rolledBack.end(), [&](int k) { return k == i || q[k]; })) again.push_back(i); }
        for (int i : r.rolledBack) io.fsys.Remove(waiting / own.rows[i].id);   // refused: not kept for the next run
        for (int i : again) steps.run(own.rows[i]);
        return r;
    };
    if (fs::exists(a.root / install_root::kMovingJsonA) && !a.look)   // an update broke off: finished or taken back first
        if (const auto r = exchange({}); r.outcome == update::Outcome::Held) return say("held", {}, r.why, 2);
    if (a.feed.empty()) return 0;
    if (!a.owner.empty()) return say("owned", {}, OwnedBy(a.owner), 0);

    bool key = false; const std::string keyXml = ReadText(a.root / kKeyFile, key);
    if (!key) return say("error", {}, "this copy has no release key; set it up again from a download", 1);
    fs::create_directories(tmp, e);
    const auto get = [&](const std::string& url, const char* to, std::string& bytes) { Pinned p; p.url = url; bool came = false; if (io.fetch.Get(p, tmp / to)) bytes = ReadText(tmp / to, came); return came; };
    std::string list, sig, err; Release rel;
    if (!get(a.feed, "newest", list) || !get(a.feed + ".sig", "newest.sig", sig)) {
        std::string all; if (a.feed == names::kDefaultFeedA && io.fetch.Page(names::kRepoApiReleasesA, all)) if (const auto out = Releases(all, false, err); out && out->empty()) return say("none", {}, "", 0);
        return say("error", {}, "the list of the newest release could not be fetched", 1);
    }
    if (const std::string why = CheckSignature(list, sig, keyXml, io.fetch.rsa); !why.empty()) return say("error", {}, "the list of the newest release is refused: " + why, 1);
    if (!ParseRelease(list, rel, err)) return say("error", {}, "the list of the newest release is not valid: " + err, 1);
    release = rel.release; rel.For(a.arch, a.os);
    Offer offer = Offered(rel, own.rows, { a.os, a.arch, "", ManifestValue(a.root / own.rows[0].folder, "version"), kSetupPart }, [](const ReleaseComponent& c) { return c.manifestSha256; });
    const State now = Load(a.root); std::vector<std::string> names, refused;
    std::erase_if(offer.entries, [&](const update::Entry& x) {
        const auto r = now.find(x.unit); const bool no = r != now.end() && std::any_of(r->second.refused.begin(), r->second.refused.end(), [&](const Refusal& f) { return SameText(f.files, x.identity); });
        if (no) refused.push_back(x.unit);
        return no; });
    const update::PlanResult plan = update::Plan(own.rows, offer.entries, there);
    std::string waits; for (const update::Wait& w : plan.waits) waits += (waits.empty() ? "" : " ") + w.why;
    for (const std::string& id : refused) waits += (waits.empty() ? "" : " ") + update::Say(kSayFailedHere, { { "part", id }, { "version", release } });
    for (const update::Change& c : plan.changes) names.push_back(own.rows[c.row].id);
    if (names.empty() && waits.empty()) { if (!a.look) { io.fsys.Write(a.root / install_root::kReleaseJsonSigA, sig); io.fsys.Write(a.root / install_root::kReleaseJsonA, list); } return say("uptodate", {}, "", 0); }
    if (names.empty()) return say("waits", {}, waits, 0);
    if (a.look) return say("available", names, waits, 0);
    std::vector<update::Staged> staged;
    for (const update::Change& c : plan.changes) {
        const Row& r = own.rows[c.row]; const ReleaseComponent* x = rel.find(r.id); const fs::path at = waiting / r.id;
        if (!x || x->manifestSha256.empty()) return say("error", { r.id }, "the list does not say what its package holds", 1);
        if (!SameText(io.fsys.Hash(at / kManifestFile), x->manifestSha256)) {   // not there from a run that had to wait
            fs::path opened; const std::string why = Open(tmp, ResolveUrl(a.feed, rel, x->url), x->sha256, {}, io.fsys, io.fetch, opened);
            if (!why.empty()) return say("error", { r.id }, why, 1);
            if (!SameText(io.fsys.Hash(opened / kManifestFile), x->manifestSha256)) return say("error", { r.id }, "its archive is not the one the list names", 1);
            io.fsys.Remove(at); if (!io.fsys.Move(opened, at)) return say("error", { r.id }, "its files could not be put aside", 1);
        }
        std::string version; staged.push_back({ c.row, x->version, at, {} });
        for (const File& f : Listed(waiting, r.id, version)) staged.back().files.push_back({ stored::Path(f.path.substr(std::string_view(r.id).size() + 1)), f.sha256 });
        takes[r.id] = x->manifestSha256;
    }
    const update::ApplyResult r = exchange(std::move(staged)); fs::remove(waiting, e);   // (only when empty)
    std::vector<std::string> done; for (int i : r.cleared) if (takes.count(own.rows[i].id)) done.push_back(own.rows[i].id);
    if (r.outcome == update::Outcome::RolledBack) return say("back", { r.unit }, r.why, 1);
    if (!r.waits.empty() || r.outcome == update::Outcome::Held) return say("held", done, r.waitsFor ? r.waitsFor.Why() : r.why, 2);
    if (r.outcome == update::Outcome::Restage) return say("error", { r.unit }, "its files were damaged (" + r.why + "); the next update fetches them again", 1);
    if (r.outcome != update::Outcome::Done) return say("error", { r.unit }, r.why, 1);
    if (done.size() == names.size() && waits.empty()) { io.fsys.Write(a.root / install_root::kReleaseJsonSigA, sig); io.fsys.Write(a.root / install_root::kReleaseJsonA, list); }
    return say("done", done, waits, 0);
}
inline int EndOwn(UpdateAsk a, const UpdateHost& io) { a.feed.clear(); a.look = false; return UpdateOwn(a, io); }   // only what an update left behind
} }  // namespace pm::components
