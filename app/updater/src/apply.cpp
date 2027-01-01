// Apply: who holds the files, the checks each unit's row names, the swap (logic/update), what is said of it; and what Setup asks before it (--kept).
#include "win_host.h"
#include "../../../logic/update/trial.h"   // a part's methods, before and after
#include "../../../platform/os/pc_arch.h"
#include <algorithm>
#include <map>
#include <optional>

namespace pm::updater {

namespace {
constexpr int kRuntimeCheckS = 120, kLogonS = 25 * 60;   // kLogonS: what the logon task's children may take together, a few minutes less than the task itself may run (task.cpp)
bool Regsvr(const std::wstring& ax, bool unregister) {
    std::wstring cmd = QuoteArg(SystemExe(L"regsvr32.exe")) + L" /s " + (unregister ? L"/u " : L"") + QuoteArg(ax);
    int rc = RunHidden(cmd, nullptr);
    Log::Writef(L"regsvr32%s %s -> %d", unregister ? L" /u" : L"", ax.c_str(), rc);
    return rc == 0;
}
bool RegisteredAt(const std::wstring& ax) {
    std::wstring v = RegGetStr(HKEY_CURRENT_USER, std::wstring(L"Software\\Classes\\CLSID\\") + kFilterClsid + L"\\InprocServer32", L"");
    return !_wcsicmp(v.c_str(), ax.c_str());
}

// ------------------------------------------------------------------ apply (logic/update: verify, swap in row order, the checks each row names, rollback)
// the check each row's check type names; Before runs on the installed unit (its own result is the baseline)
struct WinChecks : update::Checks {
    std::map<std::string, Ran> baseline;   // by row: the installed core's start-up check: its GPU step (26 or a timeout) then fails the new version only
                         // when the installed one passes it here, so a busy or absent GPU, a driver mid-update or a remote
                         // session never rolls back a good release; a caught crash (28) fails it unless the installed one
                         // crashes there too; a core that does not load or does not match (21-25) always fails
    Ran rtOldRan;        // its load check
    Manifest rtOld;      // the installed runtime: its load list tells which files cannot load on this PC at all
    const std::wstring oldList, newList;
    explicit WinChecks(const std::wstring& of = L"runtime") : oldList(JoinPath(Dir(L"staging"), of + L"-check-installed.txt")), newList(JoinPath(Dir(L"staging"), of + L"-check-new.txt")) {}
    static const cl::Row& Unit(const std::string& id, cl::Check else_) {   // by its id, else the first of this check
        for (auto& u : kUnits) if (u.id == id && u.check == else_) return u;
        return *std::find_if(std::begin(kUnits), std::end(kUnits), [&](const cl::Row& u) { return u.check == else_; });
    }
    static const cl::Row& Core() { return Unit("", cl::Check::CoreStartup); }
    static bool OfCard(int code) { return code == kCoreGpuFailed || code == kTimedOut || code == kStoodAside; }   // the start-up check's step on the graphics card
    // the card is somebody else's (card_wait.h). Where nothing that works could be lost (spare: Setup's first install, its repair of the version that is here) the files go in, and only their test on it waits
    bool spare = false; std::vector<std::string> after;   // after: the units whose test follows
    static bool OnCard(const cl::Row& r) { return r.check == cl::Check::CoreStartup || r.check == cl::Check::PartMethods; }
    bool Card() override { return CardFree("") || spare; }
    std::string Cut(const Ran& ran, const std::string& unproven = "") { (ran.cut ? cut : later) = true; both = ran.cut ? unproven : ""; return ran.code == kTimedOut ? update::kSayCut : update::kSayCutHad; }   // a clock ended the child of a check
    int CutBefore(const cl::Row& r, const std::string& version) override { return cl::CutsBefore(cl::NewestOf(cl::Load(InstallDir())), r.id, version, now); }
    void CutNow(const cl::Row& r, const std::string& version) override { cl::NoteCut(InstallDir(), r.id, version, now); }
    const cl::When now = cl::Now();   // one run is one evening
    mutable Ran start;   // the core's start-up check, asked last
    static inline const std::string kFirstCard;   // "": the core's own choice
    update::Start Start(const cl::Row& r, bool installed = false) const {
        return update::AskStart([&] { start = RunChild(L"core", L"--selftest-core " + CoreArgs(), r.checkSeconds, &kFirstCard, before, installed); const int rc = start.code; const bool others = start.aside() || CardUsed(kFirstCard);
            Log::Writef(L"core start-up check -> %d%s", rc, others ? L", beside other programs on the graphics card" : L""); return std::pair(rc, others); }, OfCard);
    }
    static std::wstring CoreArgs() { return QuoteArg(JoinPath(UnitDir(Core()), L"pushcore.dll")) + L" " + QuoteArg(Dir(Widen(Core().needs).c_str())); }   // the core's requirement is its runtime root
    // a part of the engine, its own methods alone, tried by the core (a unit, or a table in the core itself: XeSS)
    static update::Methods Trial(const std::string& card, const std::string& part, const std::set<std::string>& methods, int before, bool installed = false) {   // none named = all of the part's
        Ran ran;
        const update::Methods m = AskCore(card, part, methods, [&](const std::vector<std::string>& words) {
            std::wstring args; for (const std::string& w : words) args += (args.empty() ? L"" : L" ") + QuoteArg(Widen(w));
            return ran = RunChild(L"methods", args, Unit(part, cl::Check::PartMethods).checkSeconds, &card, before, installed); });
        for (const auto& [id, word] : m) Log::Write(L"  " + Widen(id) + L": " + Widen(word));
        Log::Writef(L"methods of %s on %s -> %d, %d said", Widen(part).c_str(), Widen(card).c_str(), ran.code, int(m.size()));
        return m;
    }
    static update::Cards Cards() { update::Cards all; for (const cl::On& on : Here()) all.push_back(on.card); return all; }
    void Before(const cl::Row& r) override {
        if (r.check == cl::Check::CoreStartup && FileExists(JoinPath(UnitDir(r), L"pushcore.dll"))) {
            Log::Write(L"the installed core:"); const int rc = Start(r, true).code; if (rc != kStoodAside) baseline[r.id] = { rc, start.cut };
        }
        later = OnCard(r) && StoodAside() && !spare;
    }
    Ran LoadCheck(const wchar_t* what, const std::wstring& dir, const std::wstring& list, bool installed = false) const {   // the child asks this install's records too
        return RunChild(what, L"--selftest-runtime " + QuoteArg(dir) + L" " + QuoteArg(list) + L" --install-dir " + QuoteArg(InstallDir()), kRuntimeCheckS, nullptr, before, installed);
    }
    void Installed(const std::wstring& dir) {
        EnsureDir(ParentDir(oldList)); DeleteFileW(oldList.c_str()); DeleteFileW(newList.c_str());
        rtOld = ReadManifest(dir);
        rtOldRan = LoadCheck(L"runtime-installed", dir, oldList, true);
        Log::Writef(L"installed runtime load check -> %d", rtOldRan.code);
    }
    // the program files of a parts' folder: they need only that folder and System32
    update::Word Runtime(const std::wstring& dir) {
        const Ran ran = LoadCheck(L"runtime", dir, newList);
        Log::Writef(L"runtime load check -> %d", ran.code);
        const update::Word said = RuntimeVerdict(rtOld, ReadManifest(dir), oldList, newList, rtOldRan, ran);
        DeleteFileW(oldList.c_str()); DeleteFileW(newList.c_str());
        return said;
    }
    std::optional<std::string> After(const cl::Row& r) override {
        std::wstring fail;
        if (spare && OnCard(r) && DirExists(UnitDir(r)) && !CardFree(kFirstCard)) {   // what needs no card is asked now: is it a program of ours at all
            const int rc = r.check == cl::Check::CoreStartup ? RunChild(L"core-image", L"--selftest-core " + QuoteArg(JoinPath(UnitDir(r), L"pushcore.dll")), r.checkSeconds).code : 0;
            if (rc == kCoreNoImage || rc == kCoreNoEntry) return "the core is not a valid pushcore.dll";
            after.push_back(r.id); Log::Write(Widen(r.id) + L": its test follows when the graphics card is free"); return {};
        }
        if (r.check == cl::Check::FilterRegister) {
            const std::wstring ax = JoinPath(UnitDir(r), L"PushMpcFilter.ax");
            if (!g.noRegister && (!Regsvr(ax, false) || !RegisteredAt(ax))) return "the filter did not register";
            const Ran ran = RunChild(L"filter", L"--selftest-filter " + QuoteArg(ax) + L" " + kFilterClsid, r.checkSeconds, nullptr, before); const int rc = ran.code;
            Log::Writef(L"filter self-test -> %d", rc);
            if (rc == kTimedOut) return Cut(ran);
            if (rc != 0) fail = Format(L"the filter did not load (self-test %d)", rc);
        } else if (r.check == cl::Check::CoreStartup) {
            const auto [rc, busy] = Start(r); const Ran was = baseline.count(r.id) ? baseline[r.id] : Ran{ -1 }; const int had = was.code;
            if (rc == kStoodAside) { if (spare) return WinChecks::After(r); later = true; return update::kSayBusy; }   // somebody took the card while it ran
            const bool gpuStep = OfCard(rc), hadCut = had == kTimedOut, inconclusive = rc == kCoreNoAdapter || (rc == kCoreGpuFailed && had != 0 && !hadCut) || (rc == kCoreCrashed && had == kCoreCrashed);
            if (inconclusive) { Log::Writef(L"core self-test %d not counted (no GPU adapter, or the installed core's own check did not pass here: %d, -1 = not run)", rc, had); return {}; }
            if (rc == kTimedOut || (gpuStep && hadCut)) return Cut({ rc, rc == kTimedOut ? start.cut : was.cut }, update::Unproven(rc == kTimedOut, hadCut, had > 0));   // whoever was beside it
            if (busy) { later = true; return update::kSayBusy; }   // the installed one passed: no verdict, the new one is tried again
            if (rc != 0) {
                const wchar_t* what = rc == kCoreNoImage || rc == kCoreNoEntry ? L"is not a valid pushcore.dll" : rc == kCoreNoLoad ? L"does not load (a missing or broken file it needs)"
                                    : rc == kCoreAbi ? L"does not match this release" : rc == kCoreCrashed ? L"crashed in its start-up check" : L"failed its start-up check";
                fail = Format(L"the core %s (self-test %d)", what, rc);
            } else if (had >= 0) baseline[r.id] = { rc };
        }
        return Narrow(fail);
    }
};

// of a release of PushMPC's: the methods too. A part of the engine answers for its own, the core, once it starts, for those that the maker's files here run on and no such part
// brings (DLSS, RTX Video, the upscalers). Not the core's in Setup's own run: somebody waits for that one, and it puts in a release that was tried as a whole
struct UnitChecks : WinChecks {
    std::map<std::string, update::ReleaseTrial> methods; const update::Cards cards = Cards();   // by unit; on these cards
    update::ReleaseTrial::Ask Ask(const cl::Row& r, bool installed = false) const { return [id = std::string(r.id), before = before, installed](const std::string& card, const std::set<std::string>& names) { return Trial(card, id, names, before, installed); }; }
    static std::set<std::string> OfCore() {
        const cl::State s = cl::Load(InstallDir()); std::vector<std::string> here; std::set<std::string> names;
        for (const cl::Item& it : cl::kCatalogue) if (cl::Is(s, it, cl::Status::Installed)) here.emplace_back(it.id);
        for (const auto& [part, of] : cl::Served(here)) if (const int i = update::IndexOf(kUnits, part); i < 0 || kUnits[i].check != cl::Check::PartMethods) for (const std::string& n : of) names.insert(update::MethodOf(n));
        return names;
    }
    std::set<std::string> without;   // units that Before found with no method to try. Where it was not asked (an exchange that is resumed, Setup's check of everything), or Setup left the core's out, they were not tried
    bool Tried(const cl::Row& r) const { const auto m = methods.find(r.id); return m == methods.end() ? without.count(r.id) != 0 : !m->second.HadCut(); }
    void Passed(const cl::Row& r) const { cl::ForgetUntested(InstallDir(), r.id, InstalledUnit(r).version, Tried(r)); }   // the version that is there now
    void Before(const cl::Row& r) override {
        WinChecks::Before(r);
        if (r.check == cl::Check::PartMethods && DirExists(UnitDir(r))) methods.try_emplace(r.id, cards).first->second.Before({}, Ask(r, true));
        const auto start = baseline.find(r.id); const bool starts = start != baseline.end() && start->second.code == 0;
        if (!g.setup && starts) {
            if (const auto names = OfCore(); names.empty()) without.insert(r.id); else methods.try_emplace(r.id, cards).first->second.Before(names, Ask(r, true));
        }
        if (OnCard(r) && StoodAside()) { methods.erase(r.id); later = !spare; return; }
        if (const auto m = methods.find(r.id); starts && (m == methods.end() || !m->second.HadCut())) Passed(r);
    }
    bool owed = false;   // what went in before its test is tested now: nothing is exchanged, so nobody else takes the answer down
    std::optional<std::string> After(const cl::Row& r) override {
        const auto v = Verdict(r);
        if (owed && OnCard(r) && !(v && v->empty()) && !later && (!cut || cl::NoteCut(InstallDir(), r.id, InstalledUnit(r).version, now) >= update::kCutEvenings)) cl::ForgetUntested(InstallDir(), r.id, InstalledUnit(r).version, true);   // a verdict, or nobody here can say: it is not asked again
        return v;
    }
    std::optional<std::string> Verdict(const cl::Row& r) {
        const auto v = WinChecks::After(r); const auto m = methods.find(r.id);
        if (!v || !v->empty() || m == methods.end()) { if (v && v->empty()) Passed(r); return v; }
        const auto said = m->second.After(Ask(r)); later = m->second.Later(); cut = m->second.Cut(); both = m->second.Both();
        if (later && spare && StoodAside()) { later = false; after.push_back(r.id); return {}; }
        if (said && said->empty()) Passed(r);
        return said;
    }
};

// parts are tried as an update is: every program file of the folder they lie in loads (the runtime's: the whole of it), and the engine runs on them as on
// its own new parts: the core's start-up check, then the methods that run on these files (the catalogue's `methods`), and no other; what failed before
// they came does not count
struct Parts : cl::Try {
    struct Folder { fs::path dir; std::unique_ptr<WinChecks> checks; }; std::vector<Folder> folders; WinChecks engine;
    update::Trials trials{ WinChecks::Cards() }; bool tried = false;   // of the methods that run on the files
    update::Trials::Run Ask(bool installed = false) const { return [this, installed](const std::string& card, const std::string& part, const std::set<std::string>& methods) { return WinChecks::Trial(card, part, methods, before, installed); }; }
    std::string Waits() override { if (CardFree("")) return ""; WaitForCard(update::kWaitsParts); return update::kSayTaken; }
    void Before(const std::vector<std::string>& ids) override {
        engine.before = before;
        if (!engine.baseline.count(WinChecks::Core().id)) engine.Before(WinChecks::Core());   // once per run: what passes with one package is the next one's baseline
        if (DirExists(UnitDir(WinChecks::Core())))
            trials.Before(cl::Served(ids), Ask(true)), tried = true;
        folders.clear();
        for (const std::string& id : ids) {
            const cl::Item& it = cl::kCatalogue[cl::CatalogueIndex(id)]; const cl::Item* own = cl::Owner(cl::kCatalogue, std::string(it.folder)); const fs::path dir = fs::path(InstallDir()) / (own ? own->folder : it.folder);
            if (std::any_of(folders.begin(), folders.end(), [&](const Folder& f) { return f.dir == dir; })) continue;
            folders.push_back({ dir, std::make_unique<WinChecks>(L"part-" + Widen(std::to_string(folders.size()))) });
            folders.back().checks->before = before; folders.back().checks->Installed(W(dir));
        }
    }
    update::Word After(const std::vector<std::string>& ids) override {
        const cl::State s = cl::Load(InstallDir()); bool program = false;
        for (const std::string& id : ids) if (const auto r = s.find(id); r != s.end()) for (const cl::File& f : r->second.files) program = program || update::Program(f.path);
        update::Word w;
        if (program) for (Folder& f : folders) if (w = f.checks->Runtime(W(f.dir)); !update::Stays(w)) return w;
        const auto baseline = engine.baseline;
        engine.later = engine.cut = false;
        if (baseline.count(WinChecks::Core().id)) if (const auto v = engine.After(WinChecks::Core()); v && !v->empty()) w = { .said = engine.later || engine.cut ? update::Said::Silent : update::Said::Lost, .why = *v, .cut = engine.cut };
        if (tried && w.said != update::Said::Lost) w = update::Worst(std::move(w), trials.After(cl::Served(ids), Ask()));
        if (!update::Stays(w)) engine.baseline = baseline;   // the old files come back, and with them what they could do
        return w;
    }
};

// Setup's own units, id=version|... (--superseded-by, --kept)
std::vector<update::Unit> ParseUnits(const std::string& list) {
    std::vector<update::Unit> by;
    for (size_t s = 0; s < list.size();) {
        size_t e = list.find('|', s); if (e == std::string::npos) e = list.size();
        const std::string u = list.substr(s, e - s); const size_t q = u.find('=');
        by.push_back({ u.substr(0, q), q == std::string::npos ? "" : u.substr(q + 1) }); s = e + 1;
    }
    return by;
}
}

// does a version of unit i that works go when `version` comes: a whole one of another version, which the card's tests are about
static bool TakesOver(int i, const std::string& version) { const Manifest had = ReadManifest(UnitDir(kUnits[i])); return update::UsesCard(kUnits, i) && had.valid && had.get("version") != version && CheckManifestFiles(UnitDir(kUnits[i]), had, false).empty(); }

std::unique_ptr<cl::Try> PartChecks() { return std::make_unique<Parts>(); }

// --kept: before Setup fetches anything, the module's one keep-or-take rule (Verdicts, as Plan) names each of Setup's own
// units whose installed one stays (one id per line): Setup neither downloads nor installs those. Exit code kCardExit: the others will wait for the graphics card, so the makers' parts that come with them
// wait too: the ones that are here go on with each other
int Kept() {
    std::vector<std::string> offered(kUnits.size()); std::vector<update::Installed> ins;
    for (auto& [id, v] : ParseUnits(g.supersededBy)) if (const int i = update::IndexOf(kUnits, id); i >= 0) offered[i] = v;
    for (auto& r : kUnits) ins.push_back(InstalledUnit(r));
    const std::vector<int> v = update::Verdicts(kUnits, offered, ins);
    for (size_t i = 0; i < v.size(); i++) if (v[i] < 0) {
        Log::Write((kUnits[i].kind == cl::Kind::Built ? L"kept the newer " : L"kept with what requires it ") + Widen(kUnits[i].id) + L" " + Widen(ins[i].version));
        Out(Widen(kUnits[i].id));
    }
    bool over = false; for (size_t i = 0; i < v.size(); i++) over = over || (v[i] >= 0 && !offered[i].empty() && TakesOver(int(i), offered[i]));
    return over && !CardFree("") ? update::kCardExit : 0;
}

namespace {
// the units that stay staged and who holds them: a player that never closes, said to the app (Update\\Waits, WaitsFor, WaitsSince)
void SayWaits(const std::vector<Pending>& pend, const update::Users& held) {
    if (!pend.empty() && held.Nameless()) return;   // nobody could say who holds them: what was said before, and since when, stays
    const std::string& who = held.who;
    std::wstring ids; for (auto& p : pend) ids += (ids.empty() ? L"" : L"|") + Widen(p.name);
    if (ids.empty() || who.empty()) { for (auto n : { L"Waits", L"WaitsFor", L"WaitsSince" }) RegDeleteKeyValueW(HKEY_CURRENT_USER, g.regKey.c_str(), n); return; }
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"Waits", ids); RegSetStr(HKEY_CURRENT_USER, g.regKey, L"WaitsFor", Widen(who));
    if (RegGetStr(HKEY_CURRENT_USER, g.regKey, L"WaitsSince").empty()) RegSetStr(HKEY_CURRENT_USER, g.regKey, L"WaitsSince", UtcNowIso());
}
}

int Apply() {
    if (g.fromTask) EndsBy(kLogonS);
    const StoreLock lock(InstallDir());   // the records are written (the marks), and no component run moves files meanwhile
    if (!lock) { Log::Write(L"the component store could not be locked: nothing is installed now"); return 2; }
    PlayersNotes(InstallDir());
    std::vector<Pending> pend = ReadPending();
    const std::wstring pending = Dir(pm::install_root::kPendingJson), productBefore = ProductVersion();
    const std::wstring rv = pend.empty() ? productBefore : Widen(pend.front().release.empty() ? pend.front().version : pend.front().release);
    WinFs wfs; UnitChecks checks; wfs.looking = [] { Prog(kInstallPct, L"Looking which programs use " + PN + L"'s files"); };
    std::vector<Pending> parts;   // the makers' parts that go in with the core, in its exchange (logic/components/commands.h StageAlong)
    std::erase_if(pend, [&](const Pending& p) { if (update::IndexOf(kUnits, p.name) >= 0 || cl::CatalogueIndex(p.name) < 0) return false; if (ReadManifest(Widen(p.staging)).valid) parts.push_back(p); return true; });
    const auto along = [&](std::vector<update::Leg>& legs) { WinFetch fetch; cl::Facts f; Here(f); f.arch = pm::PcArch(); std::vector<std::pair<std::string, fs::path>> at; for (const Pending& p : parts) at.push_back({ p.name, Widen(p.staging) }); return cl::AlongLegs(legs, InstallDir(), at, wfs, fetch, f); };
    const auto exchange = [&](std::vector<update::Staged> staged) {
        return update::Apply(kUnits, fs::path(InstallDir()), std::move(staged), InstalledUnit, wfs, checks, [&](const update::Record& f) {
            std::wstring combo;   // the failure record, keyed on the combination of every blamed unit's version
            // the whole changed set the failing check requires is marked, not only the failing unit: a filter failure can come from its pairing with a new core or runtime
            for (auto& [u, v] : f.versions) combo += (combo.empty() ? L"" : L"|") + Widen(u) + L"=" + Widen(v);
            RegSetStr(HKEY_CURRENT_USER, FailedKey(), Widen(f.unit), combo);
            RegSetStr(HKEY_CURRENT_USER, g.regKey, L"FailedVersion", rv);   // older About tabs read this one
        }, cl::Marks(InstallDir()), g.setup, along); };
    const auto keep = [&] { std::vector<Pending> all = pend; all.insert(all.end(), parts.begin(), parts.end()); return pend.empty() ? false : WritePending(all); };   // they wait as long as a unit does
    const auto partsOver = [&] { if (!pend.empty()) return; for (const Pending& p : parts) RemoveTree(Widen(p.staging)); parts.clear(); };
    const auto drop = [&](const auto& gone) {
        const bool any = std::erase_if(pend, gone) > 0;
        if (pend.empty()) DeleteFileW(pending.c_str()), partsOver(); else if (any) keep(); };
    update::ApplyResult res; bool ended = false;   // ended: an update that broke off is in (or out) now, with its checks
    if (FileExists(Dir(pm::install_root::kMovingJson))) {
        res = exchange({}); ended = res.outcome != update::Outcome::Retry;
        Log::Write(std::wstring(L"an update had broken off: ") + (ended ? L"finished" : L"all as it was before it") + Widen(res.why.empty() ? "" : " (" + res.why + ")"));
    }
    if (!ended && g.command == L"--components") return 0;
    drop([&](const Pending& p) { const int i = update::IndexOf(kUnits, p.name); return i >= 0 && !DirExists(Widen(p.staging)) && InstalledUnit(kUnits[i]).version == p.version; });   // in already: the run ended before it said so
    // before Setup (--superseded-by): the module's Superseded drops a waiting unit Setup carries the same or a newer version of
    if (const auto by = ParseUnits(g.supersededBy); !by.empty()) {
        std::vector<update::Unit> w;
        for (auto& p : pend) w.push_back({ p.name, p.version });
        const auto d = update::Superseded(w, by);
        for (auto it = d.rbegin(); it != d.rend(); ++it) {
            Log::Write(L"superseded " + Widen(pend[*it].name) + L" " + Widen(pend[*it].version) + L": Setup installs its own");
            RemoveTree(Widen(pend[*it].staging)); pend.erase(pend.begin() + *it);
        }
        if (pend.empty()) DeleteFileW(pending.c_str()), partsOver(); else if (!d.empty()) keep();
    }
    const cl::Newest noted = cl::NewestOf(cl::Load(InstallDir()));   // owed: what went in before its test waits for that alone
    const bool owed = std::any_of(noted.untested.begin(), noted.untested.end(), [](const auto& u) { const int i = update::IndexOf(kUnits, u.first); return i >= 0 && u.second.why == update::kAfter && InstalledUnit(kUnits[i]).version == u.second.version; });
    std::set<int> fresh;   // units that were not here before
    std::vector<std::wstring> lost(kUnits.size());   // what was gone from an installed unit of the version that is staged
    if (!ended) {
        if (pend.empty() && !parts.empty()) { DeleteFileW(pending.c_str()); partsOver(); }   // the core they were for is in, or gone
        if (pend.empty() && !g.setup && !owed) { SayWaits(pend, {}); Say(L"Nothing pending."); return 0; }
        // started by a player that has closed since (--parent-pid): no install starts now (the logon task or the next
        // player start does it); once begun, a swap always finishes
        if (ParentGone()) { Log::Write(L"the player closed: the pending update is not installed now"); return 2; }
        // the staged units with every file's SHA-256 from their manifest (the module checks them all before anything moves)
        std::vector<update::Staged> staged;
        for (auto& p : pend) {
            const int i = update::IndexOf(kUnits, p.name);
            const Manifest m = ReadManifest(Widen(p.staging));
            if (i < 0 || !m.valid) { DeleteFileW(pending.c_str()); SetStatus(L"Error", L"The staged " + Widen(p.name) + L" is incomplete; it will be downloaded again."); return 1; }
            staged.push_back({ i, p.version, fs::path(Widen(p.staging)) });
            for (auto& f : m.files) staged.back().files.push_back({ fs::path(f.rel), f.sha });
            if (const Manifest had = ReadManifest(UnitDir(kUnits[i])); had.valid && had.get("version") == p.version) lost[i] = CheckManifestFiles(UnitDir(kUnits[i]), had, false);
        }
        // does nothing that works go: no whole version of a unit that the card's tests are about lies here, or it is this one
        checks.spare = g.setup && std::none_of(staged.begin(), staged.end(), [](const update::Staged& s) { return TakesOver(s.row, s.version); });
        checks.owed = pend.empty() && owed;
        if (checks.owed && !CardFree("")) { WaitForCard(update::kWaitsMethods); return update::kCardExit; }
        for (const update::Staged& s : staged) if (!InstalledUnit(kUnits[s.row]).present) fresh.insert(s.row);
        Prog(kInstallPct, kInstalling);
        res = exchange(std::move(staged));
    }
    const std::vector<update::Staged>& staged = res.staged;
    for (const std::string& id : checks.after) { cl::NoteUntested(InstallDir(), id, { InstalledUnit(kUnits[update::IndexOf(kUnits, id)]).version, update::kAfter }); WaitForCard(update::kWaitsMethods); }
    // what stays staged until the card is free: nothing of it was moved, or all of it went back
    const auto waits = [&](const std::wstring& which) { SayWaits(pend, res.waitsFor); WaitForCard(update::kWaitsUpdate); SetStatus(L"Downloaded", PN + L" " + rv + L" waits to be tried" + (which.empty() ? L"" : L" (" + which + L")") + L" until nothing else uses the graphics card. What you have goes on working until then.", &rv); return update::kCardExit; };
    if (!checks.owed && res.outcome == update::Outcome::Held && res.card && !res.waitsFor) return waits(L"");
    for (const auto& [i, why] : res.untested) cl::NoteUntested(InstallDir(), kUnits[i].id, { InstalledUnit(kUnits[i]).version, why });   // each status says it from here on (SetStatus)
    if (res.outcome == update::Outcome::Held && pend.empty() && staged.empty()) { Log::Write(L"a part's files wait for a player to close: " + Widen(res.waitsFor.Why())); return 2; }   // no update of PushMPC's: the page of the parts says it
    if (res.outcome == update::Outcome::Held && !res.blamed.empty()) {   // a check failed, and what has to go back is still held, by a player that came meanwhile or by a self-test that stands: the next run ends it
        drop([&](const Pending& p) { return std::any_of(res.refused.begin(), res.refused.end(), [&](int i) { return p.name == kUnits[i].id; }); });   // a verdict stands: it is not tried again
        SayWaits(pend, {});
        if (res.refused.empty()) SetStatus(L"Downloaded", PN + L" " + rv + L" could not be installed yet (" + Widen(res.why) + L"); it is tried again later.", &rv);
        else SetStatus(L"Error", PN + L" " + rv + L" was not installed: " + Widen(res.why) + L". The previous version comes back when its files are free (" + Widen(res.waitsFor.Why()) + L").");
        return 2;
    }
    if (res.outcome == update::Outcome::Held) {
        SayWaits(pend, res.waitsFor);
        SetStatus(L"Downloaded", PN + L" " + rv + (res.waitsFor.who.empty() ? L" could not be installed yet (" + Widen(res.why) + L"); it is tried again later." : L" installs when the player is closed (" + Widen(res.waitsFor.Why()) + L")."), &rv);
        return 2;
    }
    for (const std::string& y : res.yours) Log::Write(L"a file that is not " + PN + L"'s stays: " + Widen(y));
    for (int i : res.rolledBack) Log::Write(L"rolled back " + Widen(kUnits[i].id));
    if (!res.rolledBack.empty() && !g.noRegister)   // the old filter is registered again
        for (auto& r : kUnits) if (r.check == cl::Check::FilterRegister && FileExists(JoinPath(UnitDir(r), L"PushMpcFilter.ax"))) Regsvr(JoinPath(UnitDir(r), L"PushMpcFilter.ax"), false);
    // the failing check names its unit; "with" names the changed units it blamed (the only ones called new)
    std::wstring with;
    for (int j : res.blamed) for (auto& s : staged) if (s.row == j) with += (with.empty() ? L" with the new " : L" and ") + Widen(kUnits[j].id) + L" " + Widen(s.version);
    const std::wstring unit = Widen(res.unit), why = Widen(res.why) + with;
    auto dropPackage = [&](const std::wstring& dir) {   // the downloaded package a unit was made from (Veyra's is ~760 MB NVIDIA, ~960 MB AMD)
        const std::string pkg = ReadManifest(dir).get("package");
        if (!pkg.empty()) DeleteFileW(JoinPath(Dir(L"download"), Widen(pkg)).c_str());
    };
    if (res.outcome == update::Outcome::Restage) {
        DeleteFileW(pending.c_str()); SetStatus(L"Error", L"The staged " + unit + L" is incomplete (" + why + L"); it will be downloaded again."); return 1;
    }
    if (res.outcome == update::Outcome::Retry) { SetStatus(L"Downloaded", PN + L" " + rv + L" could not be installed yet (" + why + L" " + unit + L"); it is tried again later.", &rv); return 2; }
    drop([&](const Pending& p) { return std::any_of(staged.begin(), staged.end(), [&](auto& s) { return p.name == kUnits[s.row].id && !(res.later && std::count(res.rolledBack.begin(), res.rolledBack.end(), s.row)); }); });   // what stays in the list waits
    SayWaits(pend, res.waitsFor);
    // one per-unit step for every staged unit that stays swapped in (all of them on Done, the unblamed ones after a rollback)
    std::wstring kept, restored;
    for (auto& s : staged) {
        if (std::find(res.rolledBack.begin(), res.rolledBack.end(), s.row) != res.rolledBack.end()) { restored += (restored.empty() ? L"" : L" and ") + Widen(kUnits[s.row].id); continue; }
        const cl::Row& r = kUnits[s.row];
        const std::wstring dir = UnitDir(r);
        kept += (kept.empty() ? L"" : L" and ") + Widen(r.id) + (res.outcome == update::Outcome::RolledBack ? L" " + Widen(s.version) : L"");
        Log::Write(L"installed " + Widen(r.id) + L" " + Widen(s.version));
        if (!lost[s.row].empty()) RegSetStr(HKEY_CURRENT_USER, VanishedKey(), Widen(r.id), Widen(s.version) + L"|" + lost[s.row]);   // gone once more = not fetched again by itself (Vanished)
        dropPackage(dir);
    }
    SyncRootCopies();   // every apply that got here, a repair with nothing staged too
    std::vector<std::pair<std::string, std::string>> through; for (int i : res.cleared) RegDeleteKeyValueW(HKEY_CURRENT_USER, FailedKey().c_str(), Widen(kUnits[i].id).c_str()), through.push_back({ kUnits[i].id, InstalledUnit(kUnits[i]).version });   // what passed here is no longer held
    cl::ForgetCuts(InstallDir(), through);
    if (res.outcome == update::Outcome::RolledBack && res.later && StoodAside()) return waits(L"");
    if (checks.owed && res.later) { if (StoodAside()) { WaitForCard(update::kWaitsMethods); return update::kCardExit; } return 2; }
    if (res.outcome == update::Outcome::RolledBack && res.later) { SetStatus(L"Downloaded", PN + L" " + rv + L" could not be installed yet (" + Widen(res.why) + L"); it is tried again later.", &rv); return 2; }
    if (res.outcome == update::Outcome::RolledBack) {
        SetStatus(L"Error", PN + L" " + rv + L" was not installed: " + why + L". The previous version of " + restored + L" was restored" +
                  (kept.empty() ? L"." : L"; " + kept + L" stayed installed."));
        return 1;
    }
    KeepList(pend.empty() ? "" : pend.front().release);
    // a part one of Setup's steps set up: the step looks whether its player needs the new files (it asks for no permission here); where the part was not here before, a player that Setup was
    // told to connect waited with it, and the step is done whole. Setup runs its steps itself
    if (!g.setup)
        for (auto& s : staged) if (const char* step = cl::kCatalogue[cl::CatalogueIndex(kUnits[s.row].id)].step; *step) { const bool first = fresh.count(s.row) != 0; RunSetupStep(first ? L"step-install" : L"recheck -NoElevate", Widen(step), first ? InstallDir() : L""); }
    // the Windows Apps entry shows the new version
    const std::wstring product = ProductVersion();
    if (const std::wstring apps = update::AppsKey(pm::Root()); !g.noRegister && RegHasValue(HKEY_CURRENT_USER, apps, L"DisplayName")) {
        RegSetStr(HKEY_CURRENT_USER, apps, L"DisplayVersion", product);
        RegSetDword(HKEY_CURRENT_USER, apps, L"EstimatedSize", DWORD(TreeSize(InstallDir()) / 1024));
    }
    if (why.empty()) RegDeleteKeyValueW(HKEY_CURRENT_USER, g.regKey.c_str(), L"FailedVersion");   // a kept failed unit stays visible (About tab)
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"InstalledVersion", product);
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"LastApply", UtcNowIso());
    std::wstring none;
    // a rollback of one part leaves the release's number: it says what it swapped instead
    // a check failed with nothing installed before (first install): the unit stays (module rule), recorded; reported, not fatal
    if (!why.empty()) SetStatus(L"Error", PN + L" " + rv + L" is installed, but " + why + (with.empty() ? L"." : L"; nothing was installed before, so it stays."), &none);
    else if (staged.empty()) SetStatus(L"UpToDate", PN + L" " + product + (res.untested.empty() && checks.after.empty() ? L" is installed and passed its checks." : L" is installed."), &none);
    else if (product != productBefore) SetStatus(L"UpToDate", L"Updated to " + PN + L" " + rv + L".", &none);
    else SetStatus(L"UpToDate", PN + L" " + product + L": its " + kept + L" updated to release " + rv + L".", &none);
    Prog(100, L"Updated");
    if (pend.empty()) return 0;
    std::wstring rest; for (auto& p : pend) rest += (rest.empty() ? L"" : L" and ") + Widen(p.name);
    if (res.card && !res.waitsFor) return waits(rest);
    SetStatus(L"Downloaded", PN + L" " + rv + (kept.empty() ? L": " : L": its " + kept + L" installed; ") + rest + (res.waitsFor.who.empty() ? L" is tried again later (" : L" installs when the player is closed (") + Widen(res.waitsFor.Why()) + L").", &rv);
    return 2;
}
}  // namespace pm::updater
