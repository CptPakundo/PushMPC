// PushMpcUpdater.exe: PushMPC's auto-updater (per user, no administrator rights).
//
//   --check      fetch the release feed, verify its signature, compare the component versions, write the status
//   --download   --check, then stage the changed components in staging\ (SHA-256 checked, resumable)
//   --apply      swap the staged components in when no process has them loaded (else they stay pending);
//                previous\ keeps the old ones; the new filter is registered and self-tested, a failure rolls back
//   --auto       apply what is loaded, then check, download and apply (else pending) at most once per 24 h; low priority; quiet. --put: what is loaded alone, nothing is looked for
//                --beside: what waits for a free graphics card (logic/update/card_wait.h) is tried now, beside whoever uses it: a person's word
//   --status     print the update status and the installed versions
//   --register-task / --unregister-task   the per-user logon task "\PushMPC\Apply pending update" (runs --apply)
//   --holders <folder>   the programs that run from this folder, "<name> (pid <n>), ..."; exit 0 = none, 2 = these, 1 = Windows did not say (Setup's script asks)
//   --sync-task  the logon task follows the automatic-updates setting: registered while Enabled is on, removed when off
//                (Setup, the installer script and the filter's settings page call it whenever the setting is written)
//   --give-back <pid> <start time>   a player's helper (platform/os/keeper.h): waits for its end, then gives back what it lent from the system
//   --parent-pid <pid>   (the filter passes its player's process) stop when that process exits: a download is cancelled
//                (it resumes next time), no install starts; nothing keeps running once the player is closed
//
// Status for the filter's About tab: HKCU\Software\PushMPC\Update
//   LastCheck (UTC ISO 8601), Status (UpToDate | Available | Downloaded | Error), AvailableVersion, Message,
//   plus LatestVersion, InstalledVersion, LastApply, FailedVersion.
// Settings (same key, all optional): Enabled (DWORD, 1), Channel (Stable | Beta), FeedUrl, BetaFeedUrl,
//   AllowUnsigned (DWORD; default 0 in release builds, 1 in developer builds).
// Log: <install dir>\logs\updater.log
#include "win_host.h"
#include "../../../platform/display/vrr_writers.h"   // --nv-gate: the elevated G-SYNC step (vrr::NvGateMain); --vrr-off: every back end of the switch
#include "../../../platform/os/keeper.h"                     // --give-back: the helper that outlives a player
#include "../../../platform/display/hdr_lent.h"              // and what it gives back
#include "../../../platform/os/pc_arch.h"
#include "../../../logic/players/install.h"
#include "../../../platform/os/players_pc.h"               // the players of this PC
#include "../../../platform/gpu/adapter.h"                  // the card and its driver, for the parts' records
#include "../../../platform/os/live_table.h"                // what plays
#include "../../../logic/components/tested.h"   // Laid
#include "../../components/measure.h"   // Leaving
#include <shellapi.h>

namespace pm::updater {
// this PC for the trials, the makers' newer versions and the self-test's word: its first card into the facts; the core and the driver a part runs with on each card, as its record keeps them
std::vector<cl::On> Here(cl::Facts& f) {
    const std::vector<GpuAdapter> cards = PlayingGpus();
    if (const GpuAdapter a = cards.empty() ? GpuAdapter{} : cards.front(); !f.vendor) { f.vendor = a.vendor; f.device = a.device; f.name = a.name; }
    std::vector<cl::On> all; std::string core; for (auto& r : kUnits) if (r.check == cl::Check::CoreStartup) core = ReadManifest(UnitDir(r)).get("version");
    const auto add = [&](const GpuAdapter& a) { const cl::On on{ core, DriverText(a.driver), CardText(a) }; if (std::none_of(all.begin(), all.end(), [&](const cl::On& x) { return x.card == on.card; })) all.push_back(on); };   // two of one kind are one
    for (const GpuAdapter& a : cards) add(a);
    if (all.empty()) add({});
    return all;
}
std::vector<cl::On> Here() { cl::Facts f; return Here(f); }
namespace {
constexpr DWORD kSettleMs = 20000;   // --auto: this long after the video that asked for it started

// every file set that lies here: PushMPC's own parts by their manifests, the makers' by the record
std::map<std::string, std::string> LaidHere() {
    std::map<std::string, std::string> r = cl::Laid(cl::Load(InstallDir())); bool there = false;
    for (auto& u : kUnits) r[u.id] = cl::ReadText(fs::path(UnitDir(u)) / cl::kManifestFile, there);
    return r;
}
std::string UpdateWaits(const fs::path& root) { return FileExists(JoinPath(W(root), pm::install_root::kPendingJson)) ? "a downloaded update is waiting: it goes first" : ""; }
// a row one of Setup's steps sets up (schema/components.json step): the installed Setup script runs that step alone, a new one from the
// installed release's own package; the row's marks say what came of it
struct SetupStep : pm::components::Verb {
    WinFs& files; WinFetch& fetch; fs::path root, stage;
    SetupStep(WinFs& f, WinFetch& d, const std::wstring& dir) : files(f), fetch(d), root(dir) {}
    std::string Ready(const pm::components::Item& it) override { const std::string waits = UpdateWaits(root); return !waits.empty() ? waits : pm::components::BringUnit(root, pm::components::kCatalogue, it, root / pm::components::kTemp, files, fetch, stage, pm::PcArch()); }
    int Run(const char* verb, const pm::components::Item& it, bool) override {
        if (std::string_view(verb) == pm::components::kAskVerb) return 0;
        const bool in = std::string_view(verb) == pm::components::kInstallVerb;
        const int rc = RunSetupStep(in ? L"step-install" : L"step-uninstall", Widen(it.step), in ? W(stage) : L"");
        return rc ? rc : pm::components::Marked(root, it) == in ? 0 : in ? pm::components::kNothingHere : 1;
    }
};
// --components plan | provision | run | fetch | list | newest | tested | keep | forget: the component engine's commands (logic/components/commands.h), by the user, on --install-dir; the
// rows' pins: --pins, else the generated pin data <install-dir>/<kPinsFolder>/<kPinsFile> (shipped there: names.json ship). A program that
// runs from an acted row's folder refuses it (WinFs::Holders). stdout: JSON lines. No log; of the registry only what waits for the graphics card (WaitForCard).
int Components(cl::Args a, const std::function<void(const std::string&)>& out) {
    namespace pc = pm::components;
    a.arch = pm::PcArch(); const std::wstring dir = W(a.root);
    if (a.command != "list" && a.command != "plan" && a.command != "forget" && FileExists(JoinPath(dir, pm::install_root::kMovingJson))) Apply();   // an update that broke off: its checks are the update loop's
    WinFs fsys; WinFetch fetch; SetupStep steps(fsys, fetch, dir); const auto tries = PartChecks();
    fsys.looking = [&] { out(pc::LooksJson()); };
    if (g.parentPid) { WatchParent(g.parentPid); fetch.pr.cancel = &g_parentGone; }   // the caller is gone: nothing more is loaded
    std::optional<pm::measure_run::Leaving> leaving; if (pc::Leaves(a)) leaving.emplace();
    const pc::Io io{ fsys, fetch, &steps,
        [](const fs::path& root) -> std::shared_ptr<void> { auto l = std::make_shared<StoreLock>(W(root)); return *l ? l : nullptr; },
        [](const fs::path& root, std::string& text) { return ReadFileBytes(g.pins.empty() ? W(root / pc::kPinsFolder / pc::kPinsFile) : g.pins, text); },
        out, PlayersNotes, tries.get(), [](cl::Facts& f) { return Here(f); }, [&] { if (!leaving) leaving.emplace(); return leaving->Forget(); } };
    if (a.command != "player") {
        const update::CardWait waited = CardWaiting(); const int rc = pc::Command(a, io);
        if (a.command == "newest" && a.by == cl::By::User && !a.look && !rc && waited.what == update::kWaitsParts && cl::NewestOf(cl::Load(a.root)).waiting.empty()) CardWaitOver(waited.last);   // a person got them by hand
        // Microsoft's Visual C++ files beside what came, and gone with what went, are Setup's (it asks for them itself: --setup)
        const std::wstring script = JoinPath(dir, pm::install_root::kSetupScript);
        if (!a.setup && !a.dryRun && (a.command == "provision" || a.command == "run") && FileExists(script))
            RunHidden(QuoteArg(PowerShellExe()) + L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + QuoteArg(script) + L" vc-files -Machine -InstallDir " + QuoteArg(dir), nullptr);
        return rc;
    }
    if (a.op == "install") {   // from its one offered source, checked first (logic/players/install.h)
        namespace pp = pm::players;
        const pp::Row* r = pp::Find(a.id);
        return pp::Install(pp::WinPc(), a.root, r, r ? pp::WayOf(*r) : pp::Way{}, { JoinPath(Dir(L"download"), L"player-" + Widen(r ? r->player : "")),
            [](const pp::Tool& t, const std::string& args, std::string& said) { const auto at = pp::ExpandDetectPath(t.program); said.clear(); return at.empty() ? -1 : RunHidden(QuoteArg(at[0]) + L" " + Widen(args), [&](const std::string& l) { said += l + "\n"; }); },
            [](const fs::path& p) { std::string h; return Sha256File(W(p), h) ? pp::Lower(h) : std::string(); },
            [](const fs::path& p, const char* signer, std::string& who) { return pm::SignedBy(p, signer, who); }, io.out });
    }
    // one player: a step with a component row is that row's operation; any other is Setup's step alone, its files the installed copies
    return pm::players::Run(pm::players::WinPc(), a.root, a.op, a.id, {
        [&](const pc::Item& part, const char* op) { pc::Args one = a; one.command = "run"; one.op = op; one.id = part.id; return pc::Command(one, io); },
        [&](const pm::players::Step& s, bool in, std::string& why) {
            const auto held = io.lock(a.root);
            why = held ? UpdateWaits(a.root) : "another change is being made";
            return why.empty() ? RunSetupStep(in ? L"step-install" : L"step-uninstall", Widen(s.id), W(a.root), &why) : 1; },
        io.out });
}

int Components() {
    if (g.arg1 == L"measure") {   // what this PC can do, without a film
        if (g.parentPid) WatchParent(g.parentPid);
        return Measure(g.again, !g.methods, [](const std::string& line) { Out(Widen(line)); });
    }
    cl::Args a;
    a.command = Narrow(g.arg1); a.gpu = g.gpu; a.unlocksOff = Narrow(g.unlocksOff); a.user = Narrow(g.user);
    a.op = Narrow(g.op); a.id = Narrow(g.id); a.ids = Narrow(g.ids); a.root = g.installDir; a.into = g.into; a.setup = g.setup; a.by = g.byAuto ? cl::By::Auto : cl::By::User; a.save = g.save; a.dryRun = g.dryRun; a.withDependants = g.withDependants; a.json = true; a.look = g.look; a.put = g.put; a.off = g.off; a.along = g.along;
    if (g.byAuto && a.command == "newest") {   // BringParts: its tests speak in the one log, and beside a film it keeps out of the way
        Log::Open(JoinPath(Dir(L"logs"), L"updater.log"));
        if (g.parentPid) SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
    }
    return Components(a, [](const std::string& line) { Out(Widen(line)); });
}

// ------------------------------------------------------------------ CLI
void Usage() {
    Out(L"PushMpcUpdater " + ProductVersion() + L" - " + PN + L"'s updater\r\n"
        L"  --check | --download | --apply | --auto | --status | --register-task | --unregister-task | --sync-task | --kept <id=version|...>\r\n"
        L"  options: --force (ignore the 24 h limit and a failed version), --channel Stable|Beta, --feed <url|file|folder>,\r\n"
        L"           --install-dir <dir>, --no-register, --allow-unsigned, --machine, --parent-pid <pid>\r\n"
        L"  --components <command>, one of:\r\n" + Widen(pm::components::kCommandUsage) + L"\r\n"
        L"measure --install-dir <dir> [--again | --methods] [--parent-pid <pid>]   (what this PC can do, without a film; --methods: which methods work, nothing is timed)\r\n"
        L"  status:  HKCU\\" + RegKey(names::kRegSubUpdate) + L" (LastCheck, Status, AvailableVersion, Message)");
}
bool Parse(int argc, wchar_t** argv) {
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        auto next = [&](std::wstring& v) { if (i + 1 < argc) { v = argv[++i]; return true; } return false; };
        if (a == L"--check" || a == L"--download" || a == L"--apply" || a == L"--auto" || a == L"--status" || a == L"--register-task" ||
            a == L"--unregister-task" || a == L"--sync-task" || a == L"--selftest-set" || a == L"--version" || a == L"--help" || a == L"/?") g.command = a;
        else if (a == L"--selftest-filter" || a == L"--selftest-runtime") { g.command = a; next(g.arg1); next(g.arg2); }
        else if (a == L"--selftest-core") { g.command = a; next(g.arg1); for (std::wstring* o : { &g.arg2, &g.arg3, &g.arg4 }) if (i + 1 < argc && std::wstring(argv[i + 1]).rfind(L"--", 0) != 0) next(*o); }
        else if (a == L"--components") { g.command = a; next(g.arg1); }
        else if (a == L"--holders") { g.command = a; next(g.arg1); }
        else if (a == L"--trial") { g.command = a; next(g.arg1); next(g.arg2); }
        else if (a == L"--again") g.again = true;
        else if (a == L"--methods") g.methods = true;
        else if (a == L"--json") {}   // --components plan: JSON is its one form
        else if (a == L"--gpu") next(g.gpu);
        else if (a == L"--unlocks-off") next(g.unlocksOff);
        else if (a == L"--user") next(g.user);
        else if (a == L"--save") g.save = true;
        else if (a == L"--pins") next(g.pins);
        else if (a == L"--from") next(g.from);
        else if (a == L"--dry-run") g.dryRun = true;
        else if (a == L"--op") next(g.op);
        else if (a == L"--id") next(g.id);
        else if (a == L"--ids") next(g.ids);
        else if (a == L"--module") next(g.module);
        else if (a == L"--into") next(g.into);
        else if (a == L"--stop-event") next(g.stopEvent);
        else if (a == L"--with-dependants") g.withDependants = true;
        else if (a == L"--by") { std::wstring who; next(who); g.byAuto = who == L"auto"; }
        else if (a == L"--look") g.look = true;
        else if (a == L"--put") g.put = true;
        else if (a == L"--off") g.off = true;
        else if (a == L"--along") g.along = true;
        else if (a == L"--install-dir") next(g.installDir);
        else if (a == L"--feed") next(g.feed);
        else if (a == L"--channel") next(g.channel);
        else if (a == L"--no-register") g.noRegister = true;
        else if (a == L"--setup") g.setup = true;   // --apply: Setup's own install: nothing staged = check every installed unit
        else if (a == L"--entries") next(g.entries);   // --apply: the installer script's list, in pending.json's form
        else if (a == L"--beside") g.beside = true;   // --apply: the app's "Try them now"
        else if (a == L"--now") g.now = true;   // ... in use = nothing of it is left waiting
        else if (a == L"--alone") g.alone = true;   // ... never over an update that waits (exit 3)
        else if (a == L"--superseded-by" || a == L"--kept") { if (a == L"--kept") g.command = a; std::wstring v; next(v); g.supersededBy = Narrow(v); }   // Setup's own units
        else if (a == L"--allow-unsigned") g.allowUnsigned = true;
        else if (a == L"--machine") g.machine = true;
        else if (a == L"--force") g.force = true;
        else if (a == L"--from-task") g.fromTask = true;
        else if (a == L"--quiet") g.quiet = true;
        else if (a == L"--parent-pid") { std::wstring v; next(v); g.parentPid = DWORD(NumberArg(v)); }
        else if (a == L"--test-check" && i + 1 < argc) g.testCheck = argv[++i];
        else if (a == L"--within" && i + 1 < argc) EndsBy(_wtoi(argv[++i]));
        else if (a == L"--test-loopback") g.testLoopback = true;   // developer tests: a feed or a part on 127.0.0.1 / file://
        else if (a == L"--releases-api") next(g.releasesApi);      // developer tests: a stand-in for GitHub's release list
        else { Out(L"unknown argument " + a); return false; }
    }
    return true;
}

// --nv-gate apply|restore <exe>: the elevated G-SYNC step, started by the app with "runas" after the user's OK; exit
// code = the step's result (vrr::NvElevText words it). Writes only NVIDIA's gated profile of that player; no log, HKCU or feed.
int NvGate(const std::vector<std::wstring>& args)
{
    const nvp::Api a = RealPc() ? nvp::Load() : nvp::Api{};   // in a settings root of its own (a test, a trial): no driver
    return vrr::NvGateMain(args, [&] { return NvSession::Open(a); });
}

// --vrr-off: what the variable-refresh switch changed for the players goes back, in every back end (Setup's removal, with or without the
// filter); exit code 1 = something is left, its record kept
int VrrOff()
{
    WinVrrWriters writers;
    const vrr::Did d = vrr::Follow({ {}, [&](const std::string& id) { return writers(id); }, {} }, vrr::SwitchMode::Off);
    Log::Open(JoinPath(Dir(L"logs"), L"updater.log"));
    Log::Writef(L"variable refresh for the players: %s", d.say.c_str());
    return d.ok ? 0 : 1;
}

// --give-back <pid> <start time>: started by a player that lends something from the system; waits for its end, gives back what is still lent
int GiveBack(const std::vector<std::wstring>& args)
{
    const auto opened = [] { Log::Open(JoinPath(Dir(L"logs"), L"updater.log")); };
    return keeper::Run(args, { [opened] {
        WinFilmWriters film;
        const auto back = [&] { return vrr::GiveBackFilms([&](const std::string& id) { return film(id); }, true); };
        vrr::Did d = back();
        for (int looks = 1; d.again && looks < vrr::FilmSwitch::kLooks; ++looks) { Sleep(DWORD(display::kDebounceMs)); d = back(); }   // killed right behind the switch: the screen is dark still
        if (d.say.empty()) return;
        opened(); Log::Writef(L"a player ended while its film's screen was in variable refresh: %s", d.say.c_str());
    }, [opened] {
        const hdr::GivenBack n = hdr::GiveBackLent();
        if (!n.back && !n.left) return;
        opened();
        Log::Writef(L"a player ended with HDR10+ Gaming on: %d screen(s) put back, %d not (away, or the driver refused: the next player start tries again)", n.back, n.left);
    } });
}
}

int Main() {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc >= 2 && wcscmp(argv[1], L"--nv-gate") == 0) return NvGate({ argv + 2, argv + argc });   // first: the elevated step
    if (argc >= 2 && wcscmp(argv[1], L"--vrr-off") == 0) return VrrOff();
    if (argc >= 2 && wcscmp(argv[1], keeper::kArg) == 0) return GiveBack({ argv + 2, argv + argc });   // no option, log or updater lock: it may wait for hours
    InitOutput();
    if (!Parse(argc, argv)) { Usage(); return 64; }
    if (g.command.empty() || g.command == L"--help" || g.command == L"/?") { Usage(); return g.command.empty() ? 64 : 0; }
    if (g.command == L"--version") { Out(ProductVersion()); return 0; }
    if (g.command == L"--selftest-filter") return SelfTestFilter(g.arg1, g.arg2.empty() ? kFilterClsid : g.arg2);
    if (g.command == L"--selftest-core") return SelfTestCore(g.arg1, g.arg2, g.arg3, g.arg4);
    if (g.command == L"--selftest-runtime") return SelfTestRuntime(g.arg1, g.arg2);
    if (!g.installDir.empty()) { wchar_t full[MAX_PATH * 4]; if (GetFullPathNameW(g.installDir.c_str(), MAX_PATH * 4, full, nullptr)) g.installDir = full; }
    if (g.command == L"--selftest-set") return SelfTestSet();
    if (g.command == L"--trial") return Trial();
    if (g.command == L"--holders") { const update::Users who = WinFs().Holders({ fs::path(g.arg1) }); Out(Widen(who.who)); return !who ? 0 : who.unsaid ? 1 : 2; }
    if (g.command == L"--components") {
        if (const HANDLE stop = g.stopEvent.empty() ? nullptr : OpenEventW(SYNCHRONIZE, FALSE, g.stopEvent.c_str())) StopWith(stop);   // the window that started this is gone: nobody stops it any more
        return Components();
    }


    SetUserAgent(L"PushMpcUpdater/" + ProductVersion());
    Log::Open(JoinPath(Dir(L"logs"), L"updater.log"));
    DropOldRootCopies();

    if (g.command == L"--status") {
        for (auto n : { L"Status", L"Message", L"AvailableVersion", L"LatestVersion", L"InstalledVersion", L"LastCheck", L"LastApply", L"Channel", L"FeedUrl" })
            Out(Format(L"%-17s %s", n, RegGetStr(HKEY_CURRENT_USER, g.regKey, n).c_str()));
        Out(Format(L"%-17s %lu", L"Enabled", RegGetDword(HKEY_CURRENT_USER, g.regKey, L"Enabled", 1)));
        for (auto& r : kUnits) Out(Format(L"%-17s ", Widen(r.id).c_str()) + Widen(ReadManifest(UnitDir(r)).get("version")));
        Out(L"pending           " + std::wstring(FileExists(Dir(pm::install_root::kPendingJson)) ? L"yes" : L"no"));
        return 0;
    }
    if (g.command == L"--kept") return Kept();
    if (g.command == L"--register-task") return RegisterTask(Task::On);
    if (g.command == L"--unregister-task") return RegisterTask(Task::Off);
    // the task exists only while automatic updates are on, or what a person asked for waits for the graphics card (RegisterTask)
    if (g.command == L"--sync-task") {
        const bool on = RegGetDword(HKEY_CURRENT_USER, g.regKey, L"Enabled", 1) != 0;
        Log::Write(on ? L"automatic updates on: the logon task is registered" : L"automatic updates off: the logon task is removed");
        return RegisterTask(Task::Sync);
    }
    if (g.parentPid) WatchParent(g.parentPid);

    // the automatic check waits until the video runs steadily (its start is no moment for a download), and --put until the last player has let go of its files
    if (g.command == L"--auto" && (g.parentPid || g.put) && WaitForSingleObject(g.parentPid ? g_cancelEvent : GetCurrentProcess(), kSettleMs) == WAIT_OBJECT_0) { Log::Write(L"the player closed before the check"); return 0; }

    // a film runs in the program that started this: what its methods can do is asked once that program has closed
    const std::string player = std::to_string(g.parentPid) + "-"; bool playing = false; if (g.parentPid) for (const live::Seen& s : live::List()) playing = playing || s.file.starts_with(player);

    // one updater at a time per install
    std::wstring mtx = names::kUpdaterMutexPrefixWin + Widen(Sha256Hex(Narrow(Lower(InstallDir())).data(), Narrow(Lower(InstallDir())).size()).substr(0, 16));
    HANDLE mutex = CreateMutexW(nullptr, FALSE, mtx.c_str());
    constexpr int kWaitS = 120; const bool asked = g.command != L"--auto";   // --auto: the next start of a player comes here again
    DWORD w = WaitForSingleObject(mutex, !asked ? 0 : DWORD(SecondsLeft() ? std::min(SecondsLeft(), kWaitS) : kWaitS) * 1000);
    if (w == WAIT_TIMEOUT) {   // the status in the registry is the other one's
        Log::Write(L"another updater is running; " + g.command + L" skipped");
        if (asked && !g.quiet) Out((g.machine ? Format(L"@@status|%s|", update::kBusyStatus) : L"") + std::wstring(names::kSayNoTurn));
        return asked ? update::kBusyExit : 0;
    }

    Log::Write(L"PushMpcUpdater " + ProductVersion() + L" " + g.command + L" (install " + InstallDir() + L")");
    const bool enabled = RegGetDword(HKEY_CURRENT_USER, g.regKey, L"Enabled", 1) != 0;
    const auto laid = LaidHere(); const update::CardWait waited = CardWaiting(); const bool goes = enabled || waited.asked;   // what a person asked for goes on with automatic updates off
    int rc = 0;
    if (g.command == L"--check") {
        Plan p; rc = Check(p) ? 0 : 1;
    } else if (g.command == L"--download") {
        Plan p; rc = Check(p) && Download(p) ? 0 : 1;
    } else if (g.command == L"--apply") {
        if (g.fromTask && !goes) { Log::Write(L"automatic updates are off: the task removes itself"); RegisterTask(Task::Off); rc = 0; }
        else {
            std::vector<Pending> own, had; rc = TakeEntries(own, had); if (!rc) rc = Apply(); else own.clear();
            if ((rc == 2 || (rc == update::kCardExit && !g.setup)) && g.now) { for (const Pending& p : own) RemoveTree(Widen(p.staging)); if (had.empty() || !WritePending(had)) DeleteFileW(Dir(pm::install_root::kPendingJson).c_str()); if (waited) RegSetStr(HKEY_CURRENT_USER, g.regKey, kCardWaits, Widen(update::WaitText(waited))); else CardWaitOver(INT64_MAX); }   // in use: not left for later, and what waited before goes on
            if (!g.setup && rc != update::kWaitsExit) BringParts(false);   // a list that was not taken: nothing else is begun either
        }
        if (g.parentPid && FileExists(Dir(pm::install_root::kMovingJson))) {   // this player found a half exchange and holds a part of it: it is ended once the player closes
            ReleaseMutex(mutex); WaitForSingleObject(g_cancelEvent, INFINITE); WaitForSingleObject(mutex, INFINITE); rc = Apply();
        }
    } else if (g.command == L"--auto") {
        if (!goes) { Log::Write(L"automatic updates are off (Enabled=0)"); rc = 0; }
        else {
            SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
            if (FileExists(Dir(pm::install_root::kPendingJson)) || FileExists(Dir(pm::install_root::kMovingJson)) || waited.what == update::kWaitsMethods) rc = Apply();
            bool look = false;   // the parts' makers are asked with the release list
            std::wstring last = RegGetStr(HKEY_CURRENT_USER, g.regKey, L"LastCheck");
            bool due = enabled && !g.put && (g.force || last.empty());
            if (enabled && !due && !g.put) {
                SYSTEMTIME st{}; FILETIME lf{}, nf{};
                if (swscanf_s(last.c_str(), L"%hu-%hu-%huT%hu:%hu:%hu", &st.wYear, &st.wMonth, &st.wDay, &st.wHour, &st.wMinute, &st.wSecond) == 6 && SystemTimeToFileTime(&st, &lf)) {
                    GetSystemTimeAsFileTime(&nf);
                    ULARGE_INTEGER a{ { lf.dwLowDateTime, lf.dwHighDateTime } }, b{ { nf.dwLowDateTime, nf.dwHighDateTime } };
                    due = b.QuadPart < a.QuadPart || (b.QuadPart - a.QuadPart) >= 24ull * 3600 * 10000000;
                } else due = true;
            }
            if (!due) Log::Write(g.put || !enabled ? L"what is loaded goes in, nothing is looked for" : L"last check " + last + L": not due yet");
            else if (!FileExists(Dir(pm::install_root::kPendingJson))) {
                Plan p; const bool checked = Check(p);
                if (!checked) rc = 1;
                if (checked && !Download(p)) rc = 1;
                else if (checked && !p.upToDate) rc = Apply();
                look = true;
            }
            BringParts(look);
        }
    }
    const bool putIn = LaidHere() != laid; playing = playing && enabled && g.command == L"--auto";
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    const bool tries = !g.setup && (g.command == L"--apply" || g.command == L"--auto");
    const bool allAsked = g.setup || AskMethods(putIn, playing, tries && waited);   // it may take minutes: another updater need not wait
    // it ends when nothing is left that waited: no update, no makers' version, no test owed of what went in before it (Apply), no method unasked. What could not be asked now, on a battery or while this PC is measured, waits on
    if (tries && waited && live::List().empty() && !FileExists(Dir(pm::install_root::kPendingJson))) {
        const cl::Newest left = cl::NewestOf(cl::Load(InstallDir())); const bool owed = std::any_of(left.untested.begin(), left.untested.end(), [](const auto& u) { return u.second.why == update::kAfter; });
        if (waited.what == update::kWaitsParts && !left.waiting.empty()) Log::Write(L"newer parts still wait");
        else if (owed || !allAsked) { if (CardWaiting().last == waited.last) WaitForCard(update::kWaitsMethods); }
        else CardWaitOver(waited.last);
    }
    rc = update::LateExit(rc, !g_late.empty());
    Log::Writef(L"exit %d", rc);
    return rc;
}
}  // namespace pm::updater

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) { return pm::updater::Main(); }
