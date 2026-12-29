// logic/components/commands.h: the component engine's commands (design notes-dr-cm read.md (3) hosts), one body for every host: the
// updater (--components, Windows) and app/components (Linux, macOS) parse their command line into Args and inject Io. Pure: std only.
//   plan        PlanJson for the adapter, with the store's records and the user's choices over them; save = that state is written first, with the units that lie here
//   run         one operation on one row (operations.h Execute)
//   list        ListJson: this system's rows with their records; no status = not set up by PushMPC (a part a package manager owns stays its own)
//   provision   the user's choices are saved (a No to a row a script or a Setup step sets up runs that first: the record still says the part is ours), then the
//               requests that bring the PC to its plan (operations.h Provision). ids: only these rows (adopt: the rows it is about).
//               dryRun: the requests only, nothing written. setup: a person runs Setup, so what failed here before is tried again
//   fetch       the pinned files of these rows (ids) into one folder of the install root that is being built (into: a release row's, or the rows'
//               own), all or none; no lock and no record: Setup's steps, which the engine may be running itself
//   adopt       rows an older installer set up without this store (ids): installed by Auto, where the store has no record yet
//   remove-all  every row of this system (ids: only these) with an installed or failed record goes, dependants first (keep: left as it is, the
//               user's own from now on); with the last one the store's files go too, and what forget takes
//   forget      what was measured on this PC goes (Io forget), the user's own figures stay: for an uninstall that takes the parts out itself (Windows' Setup)
//   newest      the makers' newer versions (newest.h), of the installed rows (ids: only of these): found, loaded and checked, then put in their places, tried and
//               kept or put back; with the adapter (plan's arguments) also what the list names for this PC and is not here. look: only found; put: only what is loaded already
//   tested      back to the signed list's versions, and no newer ones until off (= newer versions again)
//   keep        row id's version stays until off (= it follows its maker again)
// Exit codes: 0 done, 1 refused or failed (provision, remove-all, newest: one part or more; the others are done), 2 in use, 64 bad arguments.
#pragma once
#include "newest.h"
#include <memory>

namespace pm { namespace components {
struct Args { std::string command, unlocksOff, user, op, id, ids, keep; std::wstring gpu; std::string os = kThisOs, arch; fs::path root, into; By by = By::User; bool setup = false, save = false, dryRun = false, withDependants = false, json = false, look = false, put = false, off = false; };
inline bool Leaves(const Args& a) { return a.command == "forget" || (a.command == "remove-all" && a.ids.empty()); }   // PushMPC goes from here: the host asks a run that measures to end before anything waits for it
struct Io {
    update::Fs& fsys; Fetch& fetch; Verb* verb;
    std::function<std::shared_ptr<void>(const fs::path& root)> lock;   // the writer lock on <root>/<kLockFile>, held while it lives; null = not locked
    std::function<bool(const fs::path& root, std::string& text)> pins;  // the generated pin data
    std::function<void(const std::string&)> out;                        // one line
    std::function<void(const fs::path& root)> notes = {};               // the players' notes into the records (operations.h TakeNotes), under the lock
    Try* test = nullptr;                                                // newest, tested: the test of parts in a child process; none = the players' notes alone judge
    std::function<std::vector<On>(Facts&)> here = {};                   // newest: this PC's first card into the facts, and the core and driver the parts run with on each card
    std::function<std::string()> forget = {};                           // forget; remove-all, once no part is left: what was measured on this PC goes; "" = done, else why not
};
inline constexpr const char* kCommandUsage =
    "plan --json --gpu <vendor hex:device hex:name> [--unlocks-off a,b] [--install-dir <dir>] [--user id=removed|wanted|auto,...] [--save]\n"
    "provision (plan's arguments, --install-dir) [--ids a,b] [--pins <file>] [--dry-run] [--by auto]\n"
    "run --op install|repair|uninstall|reinstall|fresh --id <id> --json --install-dir <dir> [--with-dependants] [--by auto]\n"
    "fetch --ids a,b --into <the runtime folder being built> --install-dir <dir> [--pins <file>]\n"
    "list --install-dir <dir>\n"
    "newest --install-dir <dir> [--ids a,b] [--look | --put] [plan's arguments: what is missing comes too] | tested --install-dir <dir> [--off] | keep --id <id> --install-dir <dir> [--off]\n"
    "forget --install-dir <dir>\n"
    "player --op connect|repair|disconnect|install --id <player> --install-dir <dir>   (the host's: logic/players/players.h Run)";

inline int Command(const Args& a, const Io& io) {
    const auto bad = [&] { io.out(kCommandUsage); return 64; };
    const auto forget = [&] { const std::string why = io.forget ? io.forget() : ""; if (!why.empty()) io.out("What was measured on this PC stays: " + why); return why.empty(); };
    if (a.command == "forget") return forget() ? 0 : 1;
    const bool plan = a.command == "plan", provision = a.command == "provision", fetch = a.command == "fetch", writes = !(plan && !a.save) && !(provision && a.dryRun) && a.command != "list" && !fetch;
    const bool makers = a.command == "newest", tested = a.command == "tested", keeps = a.command == "keep";   // newest.h
    Facts f; f.os = a.os; f.arch = a.arch;
    for (std::string_view u : ListArg(a.unlocksOff)) f.unlocksOff.emplace_back(u);
    if ((plan || !a.gpu.empty()) && !AdapterFacts(a.gpu, f)) return bad();
    if (a.root.empty() && (writes || !plan)) return bad();
    State choices;
    if (!UserChoices(a.user, choices, a.os)) return bad();
    int op = -1;
    for (int i = 0; i < int(std::size(kOps)); i++) if (a.op == kOps[i]) op = i;
    if ((a.command == "run" && op < 0) || ((a.command == "run" || keeps) && a.id.empty()) || (a.look && a.put)) return bad();
    std::string pins = "{}", err; JValue pinData;
    if (fetch && (a.ids.empty() || a.into.empty())) return bad();
    if ((a.command == "run" || a.command == "remove-all" || provision || fetch || makers || tested || keeps) && !io.pins(a.root, pins)) { io.out(kNoList); return 1; }
    const bool read = JsonParse(pins, pinData, err) && pinData.type == JValue::Object;
    if ((provision || fetch || makers || tested || keeps) && !read) { io.out(kBadList); return 1; }
    Try none; Pipeline flow{ a.root, io.fsys, io.fetch, io.verb, io.test ? *io.test : none, pinData, f };
    if (makers || tested || keeps) {
        if (io.here) flow.cards = io.here(flow.facts);
        flow.plan = !a.gpu.empty(); flow.lock = [&] { return io.lock(a.root); }; flow.say = io.out; flow.step = [&](const char* step, const std::string& id, const std::string& rel) { if (a.json) io.out(ProgressJson(step, id, rel)); };
        for (std::string_view id : ListArg(a.ids)) { if (CatalogueIndex(id, a.os, a.arch) < 0) return bad(); flow.only.emplace_back(id); }
        if (makers && !a.put) flow.Load(a.look);   // before the lock: a long download holds nobody up
        if (makers && a.look) return 0;
    }
    const auto seen = [&](State s) { if (pinData.type == JValue::Object) Split(s, pinData, kCatalogue, f); return s; };   // for what only reads: the records with each file at the row the list gives it to
    const Asker asker = a.by == By::Auto && !a.setup ? Asker::Auto : Asker::Person;   // a repair nobody asked for moves no part to another version: only a trial does
    const auto standing = [&] { if (read) pinData = Standing(flow.pins, seen(Load(a.root)), a.root, f, asker), pins = JsonText(pinData); };   // with what counts for the parts that are here
    if (fetch || (provision && a.dryRun)) standing();
    struct Clean { fs::path d, journal; ~Clean() { std::error_code e; if (d.empty() || fs::exists(journal, e)) return; fs::remove_all(d, e); fs::remove(d.parent_path(), e); } };   // (the parent: only when empty); journal: an exchange that waits has its new files there; the run that ends it, or the next, clears up
    if (fetch) {
        std::vector<Pinned> files; std::string why, own;
        for (std::string_view id : ListArg(a.ids)) {
            const int row = CatalogueIndex(id, a.os, a.arch);
            if (row < 0) return bad();
            const std::string bound = kCatalogue[row].folder; const Item* o = Owner(kCatalogue, bound);
            const std::string in = o ? o->folder : bound.substr(0, bound.find('/'));
            if (why.empty()) why = in.empty() || (!own.empty() && in != own) ? std::string(id) + " lies in no such folder" : Resolve(kCatalogue[row], pinData, files, a.arch);
            own = in;
        }
        const Clean temp{ fs::path(a.into).concat(".parts"), {} }; std::string file; std::vector<Loose> got; const Place to{ a.into, own.size() + 1 };
        if (why.empty()) why = Bring(a.root, temp.d, to, files, io.fsys, io.fetch, [&](const char* step, const std::string& rel) { if (*step == 'b') file = rel; }, got);
        if (why.empty()) for (const Loose& g : got) if (!io.fsys.RemoveFile(to.of(g.rel)) || !io.fsys.Move(g.at, to.of(g.rel))) { why = "a file of it could not be put in its place"; file = g.rel; break; }   // a folder being built: nobody's install yet
        if (!why.empty()) io.out(why + (file.empty() ? "" : " (" + file + ")"));
        return why.empty() ? 0 : 1;
    }
    std::shared_ptr<void> lock;
    if (writes && !(lock = io.lock(a.root))) { io.out(kListBusy); return 1; }
    if (writes && io.notes) io.notes(a.root);
    bool units = false;   // a part whose exchange waits for a program to close holds up no other part's work: Execute refuses that one alone
    if (const Result r = writes ? Finish(a.root, io.fsys, &units) : Result{ true }; !r.ok && (units || !(a.command == "run" || a.command == "remove-all" || provision))) {
        io.out(a.command == "run" && a.json ? ResultJson({ Op(op), a.id }, r) : r.why); return 2;
    }
    if (writes && read) { if (State s = Load(a.root); Split(s, flow.pins, kCatalogue, f) && !Save(a.root, s)) { io.out(kNotKept); return 1; } standing(); }
    const Clean temp{ writes ? a.root / kTemp : fs::path(), a.root / install_root::kMovingJsonA };   // one archive serves every row of a run; gone before the lock is
    const auto save = [&](const State& s) { if (Save(a.root, s)) return true; io.out(kNotKept); return false; };
    const auto exec = [&](const Request& rq) {
        Result r; r.ok = rq.unlisted.empty(); r.absent = !r.ok; r.why = r.ok ? "dry run" : rq.unlisted;
        io.fetch.onBytes = [&](uint64_t done, uint64_t total) { if (a.json) io.out(BytesJson(rq.id, done, total)); };
        if (r.ok && !a.dryRun) r = Execute(a.root, rq, kCatalogue, pins, io.fsys, io.fetch, [&](const char* step, const std::string& id, const std::string& rel) { if (a.json) io.out(ProgressJson(step, id, rel)); }, io.verb, f);
        io.fetch.onBytes = nullptr;   // it speaks of this request, and the fetch outlives it
        if (a.json) io.out(ResultJson(rq, r)); else if (!r.ok) io.out(r.why + (r.file.empty() ? "" : " (" + r.file + ")"));
        return r;
    };
    if (a.command == "run") { const Result r = exec({ Op(op), a.id, a.by, a.withDependants }); return r.ok ? 0 : r.inUse ? 2 : 1; }
    if (makers || tested || keeps) {
        if (tested && !flow.Tested(!a.off)) return 1;
        if (keeps) return flow.Keep(a.id, !a.off) ? 0 : 1;
        flow.Settle();
        return flow.failed ? 1 : flow.held ? 2 : 0;
    }
    State s = a.root.empty() ? State{} : Load(a.root);
    if (a.command == "list") { if (io.pins(a.root, pins)) JsonParse(pins, pinData, err); io.out(ListJson(a.root, f, seen(LoadSeen(a.root)), pinData)); return 0; }
    if (plan) {
        UserChoices(a.user, s, a.os);
        if (a.save) { Lying(s, { a.root, kCatalogue, nullptr, f }); if (!save(s)) return 1; }
        io.out(PlanJson(f, PlanProvision(f, s)));
        return 0;
    }
    if (a.command == "adopt") {
        for (std::string_view id : ListArg(a.ids)) { if (CatalogueIndex(id, a.os) < 0) return bad(); s.try_emplace(std::string(id), Status::Installed, By::Auto, "set up by an earlier Setup"); }
        return save(s) ? 0 : 1;
    }
    const auto ids = ListArg(a.ids), keep = ListArg(a.keep);
    const auto in = [](const std::vector<std::string_view>& l, std::string_view id) { return std::find(l.begin(), l.end(), id) != l.end(); };
    const auto mine = [&](int row) { return ids.empty() || in(ids, kCatalogue[row].id); };
    if (provision) {
        std::vector<std::string> done, failed, used, unsaid, unlisted;
        const auto part = [&](const Request& rq) { const Result r = exec(rq); if (r.why == kStopped) return false; if (!r.ok) (!rq.unlisted.empty() ? unlisted : !r.inUse ? failed : r.nameless ? unsaid : used).push_back(rq.id); else if (!r.fetched.empty() || !r.removed.empty()) done.push_back(rq.id); return r.ok; };
        const auto whole = [&](int rc) { if (a.json && !a.dryRun) io.out(RunJson("provision", done, failed, used, unsaid, io.fetch.stopped)); return rc; };
        for (const auto& [id, r] : choices) if (r.status == Status::Removed && IsHosted(kCatalogue[CatalogueIndex(id, a.os)]) && !part({ Op::Uninstall, id, By::User, true })) return whole(1);
        s = Load(a.root);
        UserChoices(a.user, s, a.os);
        if (a.setup) for (auto& [id, r] : s) std::erase_if(r.refused, [](const Refusal& y) { return !y.judged(); });
        Lying(s, { a.root, kCatalogue, &pinData, f });
        if (!a.dryRun && !save(s)) return 1;
        for (const Request& rq : Provision(a.root, PlanProvision(f, s), s, kCatalogue, pinData, io.fsys, a.arch)) {
            if (io.fetch.stopped) break;   // the user ended the run: the parts after this one are not begun
            if (mine(CatalogueIndex(rq.id, a.os, a.arch))) part(rq);
        }
        const bool no = !failed.empty() || io.fetch.stopped || (!unlisted.empty() && asker == Asker::Person);   // where nobody asked it is no failure: running again brings no other list
        failed.insert(failed.end(), unlisted.begin(), unlisted.end());
        return whole(no ? 1 : !used.empty() || !unsaid.empty() ? 2 : 0);
    }
    if (a.command == "remove-all") {
        bool ok = true, left = false;
        for (int i = int(std::size(kCatalogue)); i-- > 0;) {
            const Item& it = kCatalogue[i]; const auto r = s.find(it.id);
            if (!Here(kCatalogue, i, f) || in(keep, it.id) || it.provision == Provision::Required || r == s.end() || (r->second.status != Status::Installed && r->second.status != Status::Failed)) continue;
            if (!mine(i)) left = true;
            else ok = exec({ Op::Uninstall, it.id, By::User, true }).ok && ok;
        }
        if (!ok || left) return ok ? 0 : 1;   // the records of what is still there stay
        std::error_code e; const fs::path file = a.root / kStateFile;
        for (const char* x : { "", ".new", ".bak" }) fs::remove(fs::path(file).concat(x), e);
        lock.reset();   // whoever waits for it goes on, and ends
        forget();   // it can't: that is said, and is no part that stayed
        fs::remove(a.root / kLockFile, e);   // last: one that waited may have made it anew
        return 0;
    }
    return bad();
}
} }  // namespace pm::components
