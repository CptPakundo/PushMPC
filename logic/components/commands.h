// logic/components/commands.h: the component engine's commands (design notes-dr-cm read.md (3) hosts), one body for every host: the
// updater (--components, Windows) and app/components (Linux, macOS) parse their command line into Args and inject Io. Pure: std only.
//   plan        PlanJson for the adapter, with the store's records and the user's choices over them; save = that state is written first
//   run         one operation on one row (operations.h Execute)
//   list        ListJson: this system's rows with their records; no status = not set up by PushMPC (a part a package manager owns stays its own)
//   provision   the user's choices are saved (a No to a script row runs its script first: the record still says the part is ours), then the
//               requests that bring the PC to its plan (operations.h Provision). ids: only these rows (adopt: the rows it is about).
//               dryRun: the requests only, nothing written
//   fetch       the pinned files of these rows (ids) into one folder of the install root that is being built (into: a release row's, or the rows'
//               own), all or none; no lock and no record: Setup's steps, which the engine may be running itself
//   adopt       rows an older installer set up without this store (ids): installed by Auto, where the store has no record yet
//   remove-all  every row of this system (ids: only these) with an installed or failed record goes, dependants first (keep: left as it is, the
//               user's own from now on); with the last one the store's files go too
// Exit codes: 0 done, 1 refused or failed (provision, remove-all: one part or more; the others are done), 2 in use, 64 bad arguments.
#pragma once
#include "operations.h"
#include <memory>

namespace pm { namespace components {
struct Args { std::string command, package, unlocksOff, user, op, id, ids, keep; std::wstring gpu; std::string os = kThisOs, arch; fs::path root, into; By by = By::User; bool save = false, dryRun = false, withDependants = false, json = false; };
struct Io {
    update::Fs& fsys; Fetch& fetch; Verb* verb;
    std::function<std::shared_ptr<void>(const fs::path& root)> lock;   // the writer lock on <root>/<kLockFile>, held while it lives; null = not locked
    std::function<bool(const fs::path& root, std::string& text)> pins;  // the generated pin data
    std::function<void(const std::string&)> out;                        // one line
};
inline constexpr const char* kCommandUsage =
    "plan --json --gpu <vendor hex:device hex:name> [--package NVIDIA|AMD] [--unlocks-off a,b] [--install-dir <dir>] [--user id=removed|wanted|auto,...] [--save]\n"
    "provision (plan's arguments, --install-dir) [--ids a,b] [--pins <file>] [--dry-run]\n"
    "run --op install|repair|uninstall|reinstall|fresh --id <id> --json --install-dir <dir> [--with-dependants] [--by auto]\n"
    "fetch --ids a,b --into <the runtime folder being built> --install-dir <dir> [--pins <file>]\n"
    "list --install-dir <dir>\n"
    "player --op connect|repair|disconnect|install --id <player> --install-dir <dir>   (the host's: logic/players/players.h Run)";

inline int Command(const Args& a, const Io& io) {
    const auto bad = [&] { io.out(kCommandUsage); return 64; };
    const bool plan = a.command == "plan", provision = a.command == "provision", fetch = a.command == "fetch", writes = !(plan && !a.save) && !(provision && a.dryRun) && a.command != "list" && !fetch;
    Facts f; f.package = a.package; f.os = a.os; f.arch = a.arch;
    for (std::string_view u : ListArg(a.unlocksOff)) f.unlocksOff.emplace_back(u);
    if ((plan || !a.gpu.empty()) && !AdapterFacts(a.gpu, f)) return bad();
    if (a.root.empty() && (writes || !plan)) return bad();
    State choices;
    if (!UserChoices(a.user, choices, a.os)) return bad();
    int op = -1;
    for (int i = 0; i < int(std::size(kOps)); i++) if (a.op == kOps[i]) op = i;
    if (a.command == "run" && (op < 0 || a.id.empty())) return bad();
    std::string pins = "{}", err; JValue pinData;
    if (fetch && (a.ids.empty() || a.into.empty())) return bad();
    if ((a.command == "run" || a.command == "remove-all" || provision || fetch) && !io.pins(a.root, pins)) { io.out("no pin data: " + (a.root / kPinsFolder / kPinsFile).string()); return 1; }
    if ((provision || fetch) && (!JsonParse(pins, pinData, err) || pinData.type != JValue::Object)) { io.out("the pin data is not readable"); return 1; }
    struct Clean { fs::path d; ~Clean() { std::error_code e; if (!d.empty()) { fs::remove_all(d, e); fs::remove(d.parent_path(), e); } } };   // (the parent: only when empty)
    if (fetch) {
        std::vector<Pinned> files; std::string why, own;
        for (std::string_view id : ListArg(a.ids)) {
            const int row = CatalogueIndex(id, a.os);
            if (row < 0) return bad();
            const std::string bound = Bound(kCatalogue, kCatalogue[row]); const Item* o = Owner(kCatalogue, bound);
            const std::string in = o ? o->folder : bound.substr(0, bound.find('/'));
            if (why.empty()) why = in.empty() || (!own.empty() && in != own) ? std::string(id) + " lies in no such folder" : Resolve(kCatalogue, kCatalogue[row], pinData, files, a.arch);
            own = in;
        }
        const Clean temp{ fs::path(a.into).concat(".parts") }; std::string file;
        if (why.empty()) why = Bring(a.root, temp.d, { a.into, own.size() + 1 }, files, io.fsys, io.fetch, [&](const char* step, const std::string& rel) { if (*step == 'b') file = rel; });
        if (!why.empty()) io.out(why + (file.empty() ? "" : " (" + file + ")"));
        return why.empty() ? 0 : 1;
    }
    std::shared_ptr<void> lock;
    if (writes && !(lock = io.lock(a.root))) { io.out(std::string(kLockFile) + " in " + a.root.string() + " could not be locked"); return 1; }
    const Clean temp{ writes ? a.root / kTemp : fs::path() };   // one archive serves every row of a run; gone before the lock is
    const auto save = [&](const State& s) { if (Save(a.root, s)) return true; io.out(std::string(kStateFile) + " in " + a.root.string() + " could not be written"); return false; };
    const auto exec = [&](const Request& rq) {
        Result r; r.ok = true; r.why = "dry run";
        if (!a.dryRun) r = Execute(a.root, rq, kCatalogue, pins, io.fsys, io.fetch, [&](const char* step, const std::string& id, const std::string& rel) { if (a.json) io.out(ProgressJson(step, id, rel)); }, io.verb, f);
        if (a.json) io.out(ResultJson(rq, r)); else if (!r.ok) io.out(r.why + (r.file.empty() ? "" : " (" + r.file + ")"));
        return r;
    };
    if (a.command == "run") { const Result r = exec({ Op(op), a.id, a.by, a.withDependants }); return r.ok ? 0 : r.inUse ? 2 : 1; }
    State s = a.root.empty() ? State{} : Load(a.root);
    if (a.command == "list") { if (io.pins(a.root, pins)) JsonParse(pins, pinData, err); io.out(ListJson(a.root, f, LoadSeen(a.root), pinData)); return 0; }
    if (plan) {
        UserChoices(a.user, s, a.os);
        if (a.save && !save(s)) return 1;
        io.out(PlanJson(f, PlanProvision(f, s)));
        return 0;
    }
    if (a.command == "adopt") {
        for (std::string_view id : ListArg(a.ids)) { if (CatalogueIndex(id, a.os) < 0) return bad(); s.try_emplace(std::string(id), Record{ Status::Installed, By::Auto, "set up by an earlier Setup" }); }
        return save(s) ? 0 : 1;
    }
    const auto ids = ListArg(a.ids), keep = ListArg(a.keep);
    const auto in = [](const std::vector<std::string_view>& l, std::string_view id) { return std::find(l.begin(), l.end(), id) != l.end(); };
    const auto mine = [&](int row) { return ids.empty() || in(ids, kCatalogue[row].id); };
    if (provision) {
        for (const auto& [id, r] : choices) if (r.status == Status::Removed && IsScript(kCatalogue[CatalogueIndex(id, a.os)]) && !exec({ Op::Uninstall, id, By::User, true }).ok) return 1;
        s = Load(a.root);
        UserChoices(a.user, s, a.os);
        if (!a.dryRun && !save(s)) return 1;
        bool failed = false, used = false;
        for (const Request& rq : Provision(a.root, PlanProvision(f, s), s, kCatalogue, pinData, io.fsys, a.arch)) {
            if (!mine(CatalogueIndex(rq.id, a.os))) continue;
            const Result r = exec(rq);
            (r.inUse ? used : failed) |= !r.ok;
        }
        return failed ? 1 : used ? 2 : 0;
    }
    if (a.command == "remove-all") {
        bool ok = true, left = false;
        for (int i = int(std::size(kCatalogue)); i-- > 0;) {
            const Item& it = kCatalogue[i]; const auto r = s.find(it.id);
            if (!OnOs(it, a.os) || in(keep, it.id) || r == s.end() || (r->second.status != Status::Installed && r->second.status != Status::Failed)) continue;
            if (!mine(i)) left = true;
            else ok = exec({ Op::Uninstall, it.id, By::User, true }).ok && ok;
        }
        if (!ok || left) return ok ? 0 : 1;   // the records of what is still there stay
        std::error_code e; const fs::path file = a.root / kStateFile;
        for (const char* x : { "", ".new", ".bak" }) fs::remove(fs::path(file).concat(x), e);
        lock.reset(); fs::remove(a.root / kLockFile, e);
        return 0;
    }
    return bad();
}
} }  // namespace pm::components
