// PushMpcUpdater.exe: PushMPC's auto-updater (per user, no administrator rights).
//
//   --check      fetch the release feed, verify its signature, compare the component versions, write the status
//   --download   --check, then stage the changed components in staging\ (SHA-256 checked, resumable)
//   --apply      swap the staged components in when no process has them loaded (else they stay pending);
//                previous\ keeps the old ones; the new filter is registered and self-tested, a failure rolls back
//   --auto       check, download and apply (else pending); at most once per 24 h; low priority; quiet
//   --status     print the update status and the installed versions
//   --register-task / --unregister-task   the per-user logon task "\PushMPC\Apply pending update" (runs --apply)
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
#include "../../../platform/os/metered.h"
#include "../../../platform/gpu/adapter.h"                  // the card and its driver, for the parts' records
#include <shellapi.h>

namespace pm::updater {
namespace {
constexpr DWORD kSettleMs = 20000;   // --auto: this long after the video that asked for it started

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
// this PC for the makers' newer versions: its card into the facts; the core and the driver a part runs with, as its record keeps them
cl::On Here(cl::Facts& f) {
    const GpuAdapter a = FirstGpu(); cl::On on; on.driver = DriverText(a.driver);
    if (!f.vendor) { f.vendor = a.vendor; f.device = a.device; f.name = a.name; }
    for (auto& r : kUnits) if (r.check == cl::Check::CoreStartup) on.core = ReadManifest(UnitDir(r)).get("version");
    return on;
}
// --components plan | provision | run | fetch | list | newest | tested | keep: the component engine's commands (logic/components/commands.h), by the user, on --install-dir; the
// rows' pins: --pins, else the generated pin data <install-dir>/<kPinsFolder>/<kPinsFile> (shipped there: names.json ship). A process holding
// a module in an acted row's folder refuses it (WinFs::Holders). stdout: JSON lines. No log or registry change.
int Components(cl::Args a, const std::function<void(const std::string&)>& out) {
    namespace pc = pm::components;
    a.arch = pm::PcArch(); const std::wstring dir = W(a.root);
    if (a.command != "list" && a.command != "plan" && FileExists(JoinPath(dir, pm::install_root::kMovingJson))) Apply();   // an update that broke off: its checks are the update loop's
    WinFs fsys; WinFetch fetch; SetupStep steps(fsys, fetch, dir); const auto tries = PartChecks();
    if (g.parentPid) { WatchParent(g.parentPid); fetch.pr.cancel = &g_parentGone; }   // the caller is gone: nothing more is loaded
    const pc::Io io{ fsys, fetch, &steps,
        [](const fs::path& root) -> std::shared_ptr<void> { auto l = std::make_shared<StoreLock>(W(root)); return *l ? l : nullptr; },
        [](const fs::path& root, std::string& text) { return ReadFileBytes(g.pins.empty() ? W(root / pc::kPinsFolder / pc::kPinsFile) : g.pins, text); },
        out, PlayersNotes, tries.get(), Here };
    if (a.command != "player") {
        const int rc = pc::Command(a, io);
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
    cl::Args a;
    a.command = Narrow(g.arg1); a.gpu = g.gpu; a.unlocksOff = Narrow(g.unlocksOff); a.user = Narrow(g.user);
    a.op = Narrow(g.op); a.id = Narrow(g.id); a.ids = Narrow(g.ids); a.root = g.installDir; a.into = g.into; a.setup = g.setup; a.by = g.byAuto ? cl::By::Auto : cl::By::User; a.save = g.save; a.dryRun = g.dryRun; a.withDependants = g.withDependants; a.json = true; a.look = g.look; a.put = g.put; a.off = g.off;
    return Components(a, [](const std::string& line) { Out(Widen(line)); });
}
// the makers' newer versions, with nobody asking: put = only what was loaded before and waited for its place
void Makers(bool put) {
    if (ParentGone()) return;
    cl::Args a; a.command = "newest"; a.root = InstallDir(); a.by = cl::By::Auto; a.put = put;
    Log::Writef(L"the parts' newer versions%s: %d", put ? L" that wait" : L"", Components(a, [](const std::string& line) { Log::Write(L"  " + Widen(line)); }));
}

// ------------------------------------------------------------------ CLI
void Usage() {
    Out(L"PushMpcUpdater " + ProductVersion() + L" - " + PN + L"'s updater\r\n"
        L"  --check | --download | --apply | --auto | --status | --register-task | --unregister-task | --sync-task | --kept <id=version|...>\r\n"
        L"  options: --force (ignore the 24 h limit and a failed version), --channel Stable|Beta, --feed <url|file|folder>,\r\n"
        L"           --install-dir <dir>, --no-register, --allow-unsigned, --machine, --parent-pid <pid>\r\n"
        L"  --components <command>, one of:\r\n" + Widen(pm::components::kCommandUsage) + L"\r\n"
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
        else if (a == L"--into") next(g.into);
        else if (a == L"--stop-event") next(g.stopEvent);
        else if (a == L"--with-dependants") g.withDependants = true;
        else if (a == L"--by") { std::wstring who; next(who); g.byAuto = who == L"auto"; }
        else if (a == L"--look") g.look = true;
        else if (a == L"--put") g.put = true;
        else if (a == L"--off") g.off = true;
        else if (a == L"--install-dir") next(g.installDir);
        else if (a == L"--feed") next(g.feed);
        else if (a == L"--channel") next(g.channel);
        else if (a == L"--no-register") g.noRegister = true;
        else if (a == L"--setup") g.setup = true;   // --apply: Setup's own install: nothing staged = check every installed unit
        else if (a == L"--superseded-by" || a == L"--kept") { if (a == L"--kept") g.command = a; std::wstring v; next(v); g.supersededBy = Narrow(v); }   // Setup's own units
        else if (a == L"--allow-unsigned") g.allowUnsigned = true;
        else if (a == L"--machine") g.machine = true;
        else if (a == L"--force") g.force = true;
        else if (a == L"--from-task") g.fromTask = true;
        else if (a == L"--quiet") g.quiet = true;
        else if (a == L"--parent-pid") { std::wstring v; next(v); g.parentPid = DWORD(NumberArg(v)); }
        else if (a == L"--test-loopback") g.testLoopback = true;   // developer tests: a feed or a part on 127.0.0.1 / file://
        else if (a == L"--test-metered") g.testMetered = true;     // developer tests: the user pays for this connection by the byte
        else if (a == L"--releases-api") next(g.releasesApi);      // developer tests: a stand-in for GitHub's release list
        else { Out(L"unknown argument " + a); return false; }
    }
    return true;
}

// --nv-gate apply|restore <exe>: the elevated G-SYNC step, started by the app with "runas" after the user's OK; exit
// code = the step's result (vrr::NvElevText words it). Writes only NVIDIA's gated profile of that player; no log, HKCU or feed.
int NvGate(const std::vector<std::wstring>& args)
{
    const nvp::Api a = nvp::Load();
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
    return keeper::Run(args, { [] {
        const hdr::GivenBack n = hdr::GiveBackLent();
        if (!n.back && !n.left) return;
        Log::Open(JoinPath(Dir(L"logs"), L"updater.log"));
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
    if (g.command == L"--register-task") return RegisterTask(false);
    if (g.command == L"--unregister-task") return RegisterTask(true);
    // the task exists only while automatic updates are on
    if (g.command == L"--sync-task") {
        const bool on = RegGetDword(HKEY_CURRENT_USER, g.regKey, L"Enabled", 1) != 0;
        Log::Write(on ? L"automatic updates on: the logon task is registered" : L"automatic updates off: the logon task is removed");
        return RegisterTask(!on);
    }
    if (g.parentPid) WatchParent(g.parentPid);

    // the automatic check waits until the video runs steadily (its start is no moment for a download); a player that closes first asks again at its next video
    if (g.command == L"--auto" && g.parentPid && WaitForSingleObject(g_cancelEvent, kSettleMs) == WAIT_OBJECT_0) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, g.regKey.c_str(), L"LastAutoLaunch");
        Log::Write(L"the player closed before the check"); return 0;
    }

    // one updater at a time per install
    std::wstring mtx = names::kUpdaterMutexPrefixWin + Widen(Sha256Hex(Narrow(Lower(InstallDir())).data(), Narrow(Lower(InstallDir())).size()).substr(0, 16));
    HANDLE mutex = CreateMutexW(nullptr, FALSE, mtx.c_str());
    DWORD w = WaitForSingleObject(mutex, g.command == L"--auto" ? 0 : 120000);
    if (w == WAIT_TIMEOUT) { Log::Write(L"another updater is running; " + g.command + L" skipped"); return 0; }

    Log::Write(L"PushMpcUpdater " + ProductVersion() + L" " + g.command + L" (install " + InstallDir() + L")");
    const bool enabled = RegGetDword(HKEY_CURRENT_USER, g.regKey, L"Enabled", 1) != 0;
    int rc = 0;
    if (g.command == L"--check") {
        Plan p; rc = Check(p) ? 0 : 1;
    } else if (g.command == L"--download") {
        Plan p; rc = Check(p) && Download(p) ? 0 : 1;
    } else if (g.command == L"--apply") {
        if (g.fromTask && !enabled) { Log::Write(L"automatic updates are off: the task removes itself"); RegisterTask(true); rc = 0; }
        else { rc = Apply(); if (!g.setup) Makers(true); }
        if (g.parentPid && FileExists(Dir(pm::install_root::kMovingJson))) {   // this player found a half exchange and holds a part of it: it is ended once the player closes
            ReleaseMutex(mutex); WaitForSingleObject(g_cancelEvent, INFINITE); WaitForSingleObject(mutex, INFINITE); rc = Apply();
        }
    } else if (g.command == L"--auto") {
        if (!enabled) { Log::Write(L"automatic updates are off (Enabled=0)"); rc = 0; }
        else {
            SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
            if (FileExists(Dir(pm::install_root::kPendingJson)) || FileExists(Dir(pm::install_root::kMovingJson))) rc = Apply();
            Makers(true);
            std::wstring last = RegGetStr(HKEY_CURRENT_USER, g.regKey, L"LastCheck");
            bool due = g.force || last.empty();
            if (!due) {
                SYSTEMTIME st{}; FILETIME lf{}, nf{};
                if (swscanf_s(last.c_str(), L"%hu-%hu-%huT%hu:%hu:%hu", &st.wYear, &st.wMonth, &st.wDay, &st.wHour, &st.wMinute, &st.wSecond) == 6 && SystemTimeToFileTime(&st, &lf)) {
                    GetSystemTimeAsFileTime(&nf);
                    ULARGE_INTEGER a{ { lf.dwLowDateTime, lf.dwHighDateTime } }, b{ { nf.dwLowDateTime, nf.dwHighDateTime } };
                    due = b.QuadPart < a.QuadPart || (b.QuadPart - a.QuadPart) >= 24ull * 3600 * 10000000;
                } else due = true;
            }
            if (!due) Log::Write(L"last check " + last + L": not due yet");
            else if (!FileExists(Dir(pm::install_root::kPendingJson))) {
                Plan p; const bool checked = Check(p);
                if (!checked) rc = 1;
                if (g.testMetered || Metered()) Log::Write(L"this connection is paid for by the byte: only the release list was read, the rest waits for a click");
                else {
                    if (checked && !Download(p)) rc = 1;
                    else if (checked && !p.upToDate) rc = Apply();
                    Makers(false);
                }
            }
        }
    }
    if ((g.command == L"--auto" && enabled) || (g.command == L"--apply" && !g.machine && !g.setup)) BringParts();   // Setup brings the parts itself
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    rc = update::LateExit(rc, !g_late.empty());
    Log::Writef(L"exit %d", rc);
    return rc;
}
}  // namespace pm::updater

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) { return pm::updater::Main(); }
