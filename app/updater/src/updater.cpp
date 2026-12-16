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
#include "common/pm_common.h"
#include "version.h"
#include "../../../engine/include/pushmpc/pm_names_c.h"   // PM_DATA_FOLDER_W (the data folder leaf)
#include "../../../engine/include/pushmpc/pushcore_abi.h"   // the core's start-up check (SelfTestCore with a runtime root)
#include "../../../platform/os/signed.h"                     // a vendor's signature on a fetched program file
#include "../../../platform/gpu/nvidia/drs_profile.h"   // --nv-gate: the elevated G-SYNC step (vrr::NvGateMain)
#include "../../../platform/os/keeper.h"                     // --give-back: the helper that outlives a player
#include "../../../platform/display/hdr_lent.h"              // and what it gives back
#include "../../../logic/update/update.h"                   // the one update loop over the component list
#include "../../../platform/os/pc_arch.h"
#include "../../../logic/players/install.h"
#include "../../../platform/os/players_pc.h"               // the players of this PC
#include "../../../logic/components/commands.h"           // --components plan | run: the component engine's plan (Setup reads it), its executor

#include <objbase.h>
#include <shellapi.h>
#include <taskschd.h>
#include <comdef.h>
#include <lmcons.h>
#define SECURITY_WIN32
#include <security.h>
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "secur32.lib")

using namespace pm;

namespace {

const std::wstring PN = names::kProductName;   // the one product name (names table)

// ------------------------------------------------------------------ options and output
struct Options {
    std::wstring command;
    std::wstring installDir, regKey = UpdateKeyDefault(), feed, channel, releasesApi = kRepoApiReleases;
    std::wstring arg1, arg2, gpu, package, unlocksOff, user, pins, op, id, ids, into;   // gpu .. pins: --components plan, provision; op, id: --components run; ids, into: fetch
    bool save = false, dryRun = false, withDependants = false;   // --components plan --save: the --user choices are written into --install-dir's state; provision --dry-run
    bool machine = false, noRegister = false, allowUnsigned = false, force = false, fromTask = false, testLoopback = false, quiet = false, setup = false;   // setup: Setup's own install (--setup: nothing staged = check all)
    std::string supersededBy;   // Setup's own units (id=version|...): --apply drops a waiting unit not newer; --kept names the kept ones (logic/update)
    DWORD parentPid = 0;
} g;

// ------------------------------------------------------------------ the player that started this updater (--parent-pid)
// When it exits, g_parentGone is set and g_cancelEvent signalled: downloads stop (Progress.cancel), a running script is
// ended (RunHidden's cancel event), and no install starts. Cooperative on purpose: a swap in progress always finishes.
std::atomic<bool> g_parentGone{ false };
HANDLE g_cancelEvent = nullptr;
void WatchParent(DWORD pid) {
    g_cancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) { g_parentGone = true; if (g_cancelEvent) SetEvent(g_cancelEvent); return; }
    HANDLE t = CreateThread(nullptr, 0, [](void* p) -> DWORD {
        WaitForSingleObject(static_cast<HANDLE>(p), INFINITE);
        CloseHandle(static_cast<HANDLE>(p));
        g_parentGone = true;
        if (g_cancelEvent) SetEvent(g_cancelEvent);
        return 0;
    }, h, 0, nullptr);
    if (t) CloseHandle(t); else CloseHandle(h);
}
bool ParentGone() { return g_parentGone.load(); }
constexpr DWORD kSettleMs = 20000;   // --auto: this long after the video that asked for it started

HANDLE g_out = nullptr;
bool g_outIsConsole = false;
void InitOutput() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN) { g_out = h; }
    else if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        g_out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (g_out == INVALID_HANDLE_VALUE) g_out = nullptr;
    }
    DWORD mode = 0;
    g_outIsConsole = g_out && GetConsoleMode(g_out, &mode);
}
void Out(const std::wstring& s) {
    if (!g_out) return;
    std::wstring line = s + L"\r\n";
    if (g_outIsConsole) { DWORD n = 0; WriteConsoleW(g_out, line.c_str(), DWORD(line.size()), &n, nullptr); return; }
    std::string u = Narrow(line); DWORD n = 0; WriteFile(g_out, u.data(), DWORD(u.size()), &n, nullptr);
}
// machine-readable progress for PushMPC-Setup.exe (--machine)
void Prog(int pct, const std::wstring& text) { if (g.machine) Out(Format(L"@@progress|%d|", pct) + text); }
void Say(const std::wstring& s) { Log::Write(s); if (!g.machine && !g.quiet) Out(s); else if (g.machine) Out(L"@@info|" + s); }

// ------------------------------------------------------------------ status in the registry
std::wstring g_late;   // what this run could not fetch, in words: every status after it ends with them, and the run is not done (logic/update LateStatus, LateExit)
void SetStatus(const wchar_t* status, std::wstring message, const std::wstring* available = nullptr) {
    if (!g_late.empty()) {
        message += (message.empty() ? L"" : L" ") + g_late;
        if (status) status = update::LateStatus(status, true);
        if (g.machine) Out(L"@@late|" + g_late);
    }
    if (status) RegSetStr(HKEY_CURRENT_USER, g.regKey, L"Status", status);
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"Message", message);
    if (available) RegSetStr(HKEY_CURRENT_USER, g.regKey, L"AvailableVersion", *available);
    Log::Writef(L"status %s: %s", status ? status : L"(unchanged)", message.c_str());
    if (g.machine) Out(Format(L"@@status|%s|", status ? status : L"") + message);
}
std::wstring Setting(const wchar_t* name) { return RegGetStr(HKEY_CURRENT_USER, g.regKey, name); }

// ------------------------------------------------------------------ paths
std::wstring InstallDir() {
    return g.installDir.empty() ? pm::InstallRoot() : g.installDir;
}
std::wstring Dir(const wchar_t* sub) { return JoinPath(InstallDir(), sub); }

// ------------------------------------------------------------------ the release key
std::string ReleaseKey() {
    HRSRC r = FindResourceW(nullptr, L"RELEASEKEY", RT_RCDATA);
    if (r) {
        HGLOBAL h = LoadResource(nullptr, r);
        DWORD n = SizeofResource(nullptr, r);
        if (h && n > 32) return std::string(static_cast<const char*>(LockResource(h)), n);
    }
    for (auto p : { JoinPath(ParentDir(ModulePath()), L"release-key.xml"), JoinPath(Dir(L"filter"), L"release-key.xml") }) {
        std::string s; if (ReadFileBytes(p, s) && s.find("<Modulus>") != std::string::npos) return s;
    }
    return {};
}
bool AllowUnsigned() {
    if (g.allowUnsigned) return true;
    return RegGetDword(HKEY_CURRENT_USER, g.regKey, L"AllowUnsigned", PUSHMPC_UPDATER_DEV ? 1 : 0) != 0;
}

// ------------------------------------------------------------------ the feed
struct Feed { std::wstring url, sigUrl; };
bool ResolveFeed(Feed& f, std::wstring& err) {
    if (!g.feed.empty()) { f.url = g.feed; }
    else if (!Setting(L"FeedUrl").empty()) { f.url = Setting(L"FeedUrl"); }
    else {
        std::wstring ch = g.channel.empty() ? Setting(L"Channel") : g.channel;
        if (_wcsicmp(ch.c_str(), L"Beta") == 0) {
            if (!Setting(L"BetaFeedUrl").empty()) f.url = Setting(L"BetaFeedUrl");
            else {
                // the newest release, pre-release or not, that carries a release.json (GitHub lists newest first)
                std::string body;
                JValue arr; std::string jerr;
                if (!Fetch(g.releasesApi, body, err) || !JsonParse(body, arr, jerr) || arr.type != JValue::Array) {
                    // GitHub's API limits anonymous calls (60 an hour per address): the stable feed still works
                    Log::Write(L"beta channel: the release list is not available (" + (err.empty() ? Widen(jerr) : err) + L"); using the stable feed");
                    err.clear();
                    f.url = kDefaultFeed;
                    f.sigUrl = f.url + L".sig";
                    return true;
                }
                for (auto& r : arr.a) {
                    if (r.boolean("draft")) continue;
                    const JValue* assets = r.get("assets");
                    if (!assets || assets->type != JValue::Array) continue;
                    std::wstring json, sig;
                    for (auto& a : assets->a) {
                        if (a.str("name") == "release.json") json = Widen(a.str("browser_download_url"));
                        if (a.str("name") == "release.json.sig") sig = Widen(a.str("browser_download_url"));
                    }
                    if (!json.empty()) { f.url = json; f.sigUrl = sig; break; }
                }
                if (f.url.empty()) { err = L"no release with a release.json found"; return false; }
            }
        } else f.url = kDefaultFeed;
    }
    if (f.sigUrl.empty()) f.sigUrl = f.url + L".sig";
    if (!IsHttpUrl(f.url) && !IsFileUrl(f.url) && DirExists(f.url)) { f.url = JoinPath(f.url, L"release.json"); f.sigUrl = f.url + L".sig"; }
    return true;
}

// ------------------------------------------------------------------ the component list (logic/update plans, swaps, checks, rolls back)
namespace cl = pm::components;
namespace fs = std::filesystem;
const update::Rows kUnits(cl::kRows);
std::wstring UnitDir(const cl::Row& r) { return Dir(Widen(r.folder).c_str()); }
std::wstring ProductVersion() { return Widen(ReadManifest(Dir(L"filter")).get("version")); }   // PushMPC's own version = the filter's
// a unit's build identity as the release names it: built = SHA-256 of manifest.txt; fetched = the package's SHA-256 (+ subset,
// + the upstream overlay pins the runtime carries: a new overlay on an unchanged package is an update; prepare-runtime lays it)
std::string Identity(const std::string& sha, const std::string& subset, const std::string& overlay) {
    return (subset.empty() ? sha : sha + "|" + subset) + (overlay.empty() ? "" : "|" + overlay);
}
update::Installed InstalledUnit(const cl::Row& r) {
    const std::wstring dir = UnitDir(r);
    const Manifest m = ReadManifest(dir);
    update::Installed in{ m.valid, m.get("version") };
    if (!m.valid) return in;
    if (r.kind == cl::Kind::Built) Sha256File(JoinPath(dir, L"manifest.txt"), in.identity);
    else in.identity = Identity(m.get("package-sha256"), m.get("subset"), m.get("overlay"));
    in.filesOk = CheckManifestFiles(dir, m, false).empty();
    return in;
}
std::string InstalledVendor() {   // the vendor-variant unit's installed vendor= (NVIDIA when it names none)
    for (auto& r : kUnits) if (r.variant == cl::Variant::Vendor) { const std::string v = ReadManifest(UnitDir(r)).get("vendor"); if (!v.empty()) return v; }
    return "NVIDIA";
}
// failure records: Update\Failed\<unit> = "<unit>=<version>|<other blamed unit>=<version>..." (the combination that failed)
std::wstring FailedKey() { return g.regKey + L"\\Failed"; }
std::vector<update::Record> ReadFailed() {
    std::vector<update::Record> out;
    for (auto& r : kUnits) {
        const std::string s = Narrow(RegGetStr(HKEY_CURRENT_USER, FailedKey(), Widen(r.id)));
        update::Record rec{ r.id };
        for (size_t p = 0; p < s.size();) {
            size_t e = s.find('|', p); if (e == std::string::npos) e = s.size();
            const std::string t = s.substr(p, e - p); const size_t q = t.find('=');
            if (q != std::string::npos) rec.versions.push_back({ t.substr(0, q), t.substr(q + 1) });
            p = e + 1;
        }
        if (!rec.versions.empty()) out.push_back(rec);
    }
    return out;
}

struct Plan {
    Feed feed;
    std::string releaseBytes, sigBytes;
    Release rel;
    struct Unit { const cl::Row* row; ReleaseComponent c; };
    std::vector<Unit> changes;               // in row order = apply order
    bool upToDate = true;
    std::string vendor;                      // the runtime package's GPU vendor for this PC (RuntimeVendor)
};

int RunScript(const std::wstring& script, const std::wstring& args, std::map<std::string, std::string>& kv);
// The runtime package's GPU vendor: the installed script decides (pushmpc-install.ps1 gpu-vendor), so a graphics card swapped
// to the other vendor takes that vendor's runtime and a PC with both keeps the installed one; one rule for the updater, Setup
// and Repair. The installed runtime's vendor= when the script cannot say (an older script without the action).
std::string RuntimeVendor(const std::string& installed) {
    const std::wstring script = JoinPath(Dir(L"filter"), L"pushmpc-install.ps1");
    std::map<std::string, std::string> kv;
    const int rc = FileExists(script) ? RunScript(script, L"gpu-vendor", kv) : -1;
    const std::string v = kv["vendor"];
    if (rc != 0 || (v != "NVIDIA" && v != "AMD")) {
        Log::Writef(L"runtime vendor: the installer script did not say (exit %d): the installed %s runtime's vendor stays", rc, Widen(installed).c_str());
        return installed;
    }
    if (v != installed) {
        // the cards present now (the script's cards=, known vendor names only; an older script does not send it)
        // shown as the script writes them ("AMD + Intel"); AMD's package also serves Intel and others
        const std::string cards = kv["cards"];
        bool known = !cards.empty(), amdCard = false;
        std::string shown;
        for (size_t s = 0; known && s <= cards.size();) {
            size_t e = cards.find('+', s);
            if (e == std::string::npos) e = cards.size();
            const std::string t = cards.substr(s, e - s);
            known = t == "NVIDIA" || t == "AMD" || t == "Intel";
            amdCard = amdCard || t == "AMD";
            shown += (shown.empty() ? "" : " + ") + t;
            s = e + 1;
        }
        if (known) {
            const std::string serves = v == "AMD" && !amdCard ? "; the AMD package also serves " + shown + " graphics cards" : "";
            Log::Writef(L"graphics card changed (now %s): the update looks for the %s runtime package instead of the %s one%s", Widen(shown).c_str(), Widen(v).c_str(), Widen(installed).c_str(), Widen(serves).c_str());
        } else
            Log::Writef(L"runtime package for this PC's graphics card: the update looks for the %s one instead of the %s one", Widen(v).c_str(), Widen(installed).c_str());
    }
    return v;
}

bool ReleaseRuntimeUrlOk(const std::wstring& u) {
    if (StartsWithI(u, L"https://github.com/")) {
        size_t p = u.find(L"/releases/download/");
        return p != std::wstring::npos && std::count(u.begin(), u.begin() + p, L'/') == 4;   // https://github.com/<owner>/<repo>
    }
    if (g.testLoopback) return StartsWithI(u, L"http://127.0.0.1:") || StartsWithI(u, L"http://localhost:") || IsFileUrl(u);
    return false;
}

// fetch + verify + compare; writes LastCheck and the status. false = error (status Error written)
bool Check(Plan& plan) {
    std::wstring err;
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"LastCheck", UtcNowIso());
    Prog(2, L"Checking for updates");
    if (!ResolveFeed(plan.feed, err)) { SetStatus(L"Error", L"Update check failed: " + err); return false; }
    Log::Write(L"feed " + plan.feed.url);
    if (!Fetch(plan.feed.url, plan.releaseBytes, err)) { SetStatus(L"Error", L"Update check failed: " + err); return false; }
    // signature
    std::string key = ReleaseKey();
    std::wstring sigErr;
    bool haveSig = Fetch(plan.feed.sigUrl, plan.sigBytes, sigErr, 64 << 10) && !Trim(plan.sigBytes).empty();
    if (!key.empty() && haveSig) {
        if (const std::string why = CheckSignature(plan.releaseBytes, plan.sigBytes, key, WindowsRsa); !why.empty()) { SetStatus(L"Error", L"The update was refused: " + Widen(why) + L"."); return false; }
        Log::Write(L"release manifest signature verified");
    } else if (!AllowUnsigned()) {
        SetStatus(L"Error", key.empty() ? L"The update was refused: this build has no release key and unsigned updates are off."
                                        : L"The update was refused: the release manifest is not signed (" + sigErr + L").");
        return false;
    } else Log::Write(key.empty() ? L"no release key: unsigned manifest accepted (AllowUnsigned)" : L"manifest not signed: accepted (AllowUnsigned)");
    std::string perr;
    if (!ParseRelease(plan.releaseBytes, plan.rel, perr)) { SetStatus(L"Error", L"Update check failed: the release manifest is not valid (" + Widen(perr) + L")."); return false; }
    const std::wstring relV = Widen(plan.rel.release);
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"LatestVersion", relV);
    // compare: one plan over the component list
    for (auto& r : kUnits)
        if (r.kind == cl::Kind::Built && r.install == cl::Install::Required && !ReadManifest(UnitDir(r)).valid) { SetStatus(L"Error", PN + L" is not installed completely: run " + PN + L" setup (Repair)."); return false; }
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"InstalledVersion", ProductVersion());
    plan.vendor = RuntimeVendor(InstalledVendor());
    std::vector<update::Entry> entries;
    for (auto& c : plan.rel.components) {
        const int i = update::IndexOf(kUnits, c.name);
        entries.push_back({ c.name, c.version, c.vendor, i >= 0 && kUnits[i].kind == cl::Kind::Fetched ? Identity(c.sha256, c.subset, c.overlay) : c.manifestSha256 });
    }
    const update::PlanResult pr = update::Plan(kUnits, entries, InstalledUnit, plan.vendor, g.force ? std::vector<update::Record>{} : ReadFailed());
    for (auto& ch : pr.changes) {
        const cl::Row& r = kUnits[ch.row];
        const ReleaseComponent* c = plan.rel.find(r.id, ch.entry.vendor);
        if (!c) continue;
        if (r.kind == cl::Kind::Fetched && (c->format != "veyra-package" || !ReleaseRuntimeUrlOk(Widen(c->url)))) {
            SetStatus(L"Error", L"The update was refused: its runtime is not a reference to Veyra's package on GitHub."); return false;
        }
        plan.changes.push_back({ &r, *c });
    }
    std::wstring noRuntime;   // the release has the unit, none for this PC's graphics card (e.g. after a swap to the other vendor): said once
    for (int i : pr.noVendorEntry) noRuntime += Format(L" This release has no %s %s package for this PC's graphics card, so the installed one stays.", Widen(plan.vendor).c_str(), Widen(kUnits[i].id).c_str());
    if (!noRuntime.empty()) Log::Write(noRuntime.substr(1));
    for (int i : pr.held) Log::Write(Widen(kUnits[i].id) + L": the same combination failed its check here before; it waits for a new version of a unit it was blamed with");
    // keep the verified manifest for the download step and for prepare-runtime
    EnsureDir(Dir(L"staging"));
    WriteFileBytes(JoinPath(Dir(L"staging"), L"release.json"), plan.releaseBytes);
    if (haveSig) WriteFileBytes(JoinPath(Dir(L"staging"), L"release.json.sig"), plan.sigBytes);
    plan.upToDate = plan.changes.empty();
    if (plan.upToDate && !pr.held.empty()) {
        SetStatus(L"Error", PN + L" " + relV + L" failed its self-test here and was rolled back; waiting for a newer release.", &relV);
        return true;
    }
    if (plan.upToDate) {
        std::wstring none;
        SetStatus(L"UpToDate", Format(L"%s %s is up to date.", PN.c_str(), ProductVersion().c_str()) + noRuntime, &none);
        return true;
    }
    std::wstring list;
    for (auto& [row, c] : plan.changes) list += (list.empty() ? L"" : L", ") + Widen(c.name) + L" " + Widen(c.version);
    Log::Write(L"available: " + list);
    SetStatus(L"Available", PN + L" " + relV + L" is available (" + list + L")." + noRuntime, &relV);
    return true;
}

// ------------------------------------------------------------------ pending.json (pushmpc-install.ps1 update writes it too; its apply-pending and rollback run --apply)
struct Pending { std::string name, version, staging, release; };
std::vector<Pending> ReadPending() {
    std::vector<Pending> out;
    std::string text, err;
    if (!ReadFileBytes(Dir(pm::install_root::kPendingJson), text)) return out;
    JValue v;
    if (!JsonParse(text, v, err)) { Log::Write(L"pending.json unreadable: " + Widen(err)); return out; }
    auto add = [&](const JValue& o) { out.push_back({ o.str("name"), o.str("version"), o.str("staging"), o.str("release") }); };
    if (v.type == JValue::Array) for (auto& o : v.a) add(o); else if (v.type == JValue::Object) add(v);
    return out;
}
bool WritePending(const std::vector<Pending>& p) {
    std::string s = "[\r\n";
    for (size_t i = 0; i < p.size(); i++) {
        s += "  { \"name\": \"" + JsonEscape(p[i].name) + "\", \"version\": \"" + JsonEscape(p[i].version) + "\", \"staging\": \"" +
             JsonEscape(p[i].staging) + "\", \"release\": \"" + JsonEscape(p[i].release) + "\" }" + (i + 1 < p.size() ? ",\r\n" : "\r\n");
    }
    s += "]\r\n";
    return WriteFileBytes(Dir(pm::install_root::kPendingJson), s);
}

// ------------------------------------------------------------------ the bundled installer script (runtime: plan, prepare-runtime)
int RunScript(const std::wstring& script, const std::wstring& args, std::map<std::string, std::string>& kv) {
    std::wstring cmd = QuoteArg(PowerShellExe()) + L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + QuoteArg(script) + L" " + args +
                       L" -Machine -InstallDir " + QuoteArg(InstallDir());
    Log::Write(L"run " + cmd);
    return RunHidden(cmd, [&](const std::string& line) {   // ended when the player that started this updater exits
        Log::Write(L"  script: " + Widen(line));
        if (line.rfind("@@plan|", 0) == 0 || line.rfind("@@result|", 0) == 0) {
            std::string kvs = line.substr(line.find('|') + 1);
            size_t e = kvs.find('=');
            if (e != std::string::npos) kv[kvs.substr(0, e)] = kvs.substr(e + 1);
        } else if (line.rfind("@@progress|", 0) == 0) {
            // the script's own 0..100 inside the runtime preparation step (30..85 here)
            int p = atoi(line.c_str() + 11);
            size_t bar = line.find('|', 11);
            Prog(30 + p * 55 / 100, bar == std::string::npos ? L"Preparing the runtime" : Widen(line.substr(bar + 1)));
        }
    }, g_cancelEvent);
}

// members: only these (their paths in the archive); none = all
bool Extract(const std::wstring& zip, const std::wstring& to, std::wstring& err, const std::vector<std::string>& members = {}) {
    RemoveTree(to);
    EnsureDir(to);
    std::wstring cmd = QuoteArg(SystemExe(L"tar.exe")) + L" -xf " + QuoteArg(zip) + L" -C " + QuoteArg(to);
    for (const std::string& m : members) cmd += L" " + QuoteArg(Widen(m));
    std::string out;
    int rc = RunHidden(cmd, [&](const std::string& l) { out += l + "\n"; });
    if (rc != 0) { err = Format(L"unpacking %s failed (tar exit %d): ", zip.c_str(), rc) + Widen(out); return false; }
    return true;
}

// After a check with nothing to install: a runtime whose manifest still names files Microsoft's server did not deliver (unfetched=)
// gets another try, in place (files are only added). No offer and no version: the status stays the check's. Costs a manifest read.
void CompleteInstalled() {
    const std::wstring script = JoinPath(Dir(L"filter"), L"pushmpc-install.ps1");
    std::map<std::string, std::string> kv;
    for (auto& r : kUnits) if (r.kind == cl::Kind::Fetched && !ReadManifest(UnitDir(r)).get("unfetched").empty() && FileExists(script)) RunScript(script, L"prepare-runtime", kv);
}

// staging\ keeps the units pending.json names: an older release's, left there while Microsoft's server was unreachable, go.
// <unit>-<version> folders with a manifest only: one without is being filled (Setup), and the script has folders of its own there
void DropStaged() {
    const std::vector<Pending> waiting = ReadPending();
    std::vector<std::wstring> old;
    std::error_code ec;
    for (fs::directory_iterator d(Dir(L"staging"), ec), end; !ec && d != end; d.increment(ec)) {
        const std::wstring dir = d->path().wstring(), name = FileName(dir);
        if (std::any_of(std::begin(cl::kRows), std::end(cl::kRows), [&](auto& r) { return StartsWithI(name, Widen(r.id) + L"-"); }) && ReadManifest(dir).valid &&
            std::none_of(waiting.begin(), waiting.end(), [&](auto& p) { return _wcsicmp(FileName(Widen(p.staging)).c_str(), name.c_str()) == 0; })) old.push_back(dir);
    }
    for (auto& dir : old) { Log::Write(L"no longer needed: " + dir); RemoveTree(dir); }
}

std::wstring W(const fs::path& p) { return p.lexically_normal().wstring(); }
struct WinFs : update::Fs {
    bool Move(const fs::path& a, const fs::path& b) override { EnsureDir(ParentDir(W(b))); return MoveDir(W(a), W(b)); }
    bool Exists(const fs::path& p) override { return DirExists(W(p)); }
    void Remove(const fs::path& p) override { RemoveTree(W(p)); }
    bool RemoveFile(const fs::path& p) override { const DWORD e = DeleteFileW(W(p).c_str()) ? 0 : GetLastError(); return !e || e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND; }
    std::string Hash(const fs::path& p) override { std::string h; return Sha256File(W(p), h) ? h : std::string(); }
    std::string Holders(const fs::path& d) override {
        std::wstring who;
        for (auto& h : FindHolders({ W(d) })) who += (who.empty() ? L"" : L", ") + h.name + Format(L" (pid %lu)", h.pid);
        return Narrow(who);
    }
};
// what the component engine and the update loop fetch, through the one download (SHA-256 checked). A pin's or a list's address: https;
// file:// and loopback only for developer tests (--test-loopback). feed: the update loop's own list names it, whatever the feed is
struct WinFetch : pm::components::Fetch {
    Progress pr; bool feed = false, stopped = false; std::wstring err;
    WinFetch() { rsa = WindowsRsa; }
    bool Get(const pm::components::Pinned& p, const fs::path& to) override {
        const std::wstring u = Widen(p.url);
        if (!feed && !StartsWithI(u, L"https://") && !(g.testLoopback && (IsFileUrl(u) || StartsWithI(u, L"http://127.0.0.1:")))) return false;
        EnsureDir(ParentDir(W(to)));
        if (!p.sha256.empty() && !FileExists(W(to))) CreateHardLinkW(W(to).c_str(), JoinPath(Dir(L"download"), FileName(u)).c_str(), nullptr);   // Setup keeps the runtime's package there
        const DlResult r = pm::Download(u, W(to), p.sha256, pr, err);
        stopped = r == DlResult::Cancelled;
        return r == DlResult::Ok;
    }
    bool Unpack(const fs::path& archive, const std::vector<std::string>& members, const fs::path& to) override { return Extract(W(archive), W(to), err, members); }
    bool Signed(const fs::path& file, const std::string& name) override { std::string who; return pm::SignedBy(file, name, who); }
};

bool Download(Plan& plan) {
    if (plan.upToDate) { CompleteInstalled(); DropStaged(); return true; }
    const std::wstring dl = Dir(L"download"), st = Dir(L"staging");
    EnsureDir(dl); EnsureDir(st);
    std::vector<Pending> pend;
    // the player that started this updater closed (--parent-pid): stop here, without an error status (resumes next time)
    auto stopped = [](const wchar_t* where) { Log::Write(std::wstring(L"the player closed: stopped ") + where + L" (it continues the next time)"); return false; };
    if (ParentGone()) return stopped(L"before the download");
    int idx = 0;
    for (auto& [row, c] : plan.changes) {
        idx++;
        const std::wstring name = Widen(c.name), ver = Widen(c.version);
        const std::wstring target = JoinPath(st, name + L"-" + ver);
        if (row->kind == cl::Kind::Fetched) continue;   // below, after the zips (it may need the new installer script)
        Manifest have = ReadManifest(target);
        std::string haveSha;
        const bool stagedBuild = c.manifestSha256.empty() || (Sha256File(JoinPath(target, L"manifest.txt"), haveSha) && _stricmp(haveSha.c_str(), c.manifestSha256.c_str()) == 0);
        if (have.valid && have.get("version") == c.version && stagedBuild && CheckManifestFiles(target, have, true).empty()) {
            Say(L"Already staged: " + name + L" " + ver);
            pend.push_back({ c.name, c.version, Narrow(target), plan.rel.release });
            continue;
        }
        const std::wstring url = ResolveUrl(plan.feed.url, plan.rel, c.url);
        Say(L"Downloading " + name + L" " + ver + L" from " + url);
        WinFs files; WinFetch fetch;
        fetch.feed = true; fetch.pr.cancel = &g_parentGone;
        fetch.pr.onBytes = [&](uint64_t d, uint64_t t) { if (t) Prog(5 + int(20.0 * d / t), Format(L"Downloading %s (%s of %s)", name.c_str(), HumanBytes(d).c_str(), HumanBytes(t).c_str())); };
        fs::path unpacked;
        const std::string why = cl::Open(dl, Narrow(url), c.sha256, {}, files, fetch, unpacked);   // as the component engine opens the installed release's package
        if (fetch.stopped || ParentGone()) return stopped(L"the download");
        if (!why.empty()) { SetStatus(L"Error", L"Download of " + name + L" " + ver + L" failed: " + (fetch.err.empty() ? Widen(why) : fetch.err)); return false; }
        const std::wstring tmp = unpacked.wstring();
        Manifest m = ReadManifest(tmp);
        std::wstring bad = CheckManifestFiles(tmp, m, true);
        std::string gotSha;
        if (bad.empty() && !c.manifestSha256.empty() && (!Sha256File(JoinPath(tmp, L"manifest.txt"), gotSha) || _stricmp(gotSha.c_str(), c.manifestSha256.c_str()) != 0))
            bad = L"manifest.txt does not match manifestSha256 in the release manifest";
        if (!m.valid || m.get("component") != c.name || m.get("version") != c.version || !bad.empty()) {
            RemoveTree(tmp);
            SetStatus(L"Error", L"The " + name + L" package does not match its manifest: " + (bad.empty() ? L"wrong component or version" : bad)); return false;
        }
        RemoveTree(target);
        if (!MoveDir(tmp, target)) { SetStatus(L"Error", L"Cannot stage " + target + L": " + ErrorText(GetLastError())); return false; }
        DeleteFileW((tmp + L".archive").c_str());
        pend.push_back({ c.name, c.version, Narrow(target), plan.rel.release });
        Say(L"Staged " + name + L" " + ver);
    }
    // the runtime: Veyra's package, prepared by the installer script of the release (it holds the file list and the pins)
    for (auto& [row, c] : plan.changes) {
        if (row->kind != cl::Kind::Fetched) continue;
        std::wstring script = JoinPath(Dir(L"filter"), L"pushmpc-install.ps1");
        for (auto& p : pend) if (FileExists(JoinPath(Widen(p.staging), L"pushmpc-install.ps1"))) script = JoinPath(Widen(p.staging), L"pushmpc-install.ps1");
        if (!FileExists(script)) { SetStatus(L"Error", L"The installer script is missing: " + script); return false; }
        const std::wstring relJson = JoinPath(st, L"release.json");
        const std::wstring vendorArg = L" -Gpu " + Widen(plan.vendor.empty() ? InstalledVendor() : plan.vendor);
        std::map<std::string, std::string> kv;
        Prog(26, L"Looking for the runtime package");
        int rc = RunScript(script, L"plan -ReleaseManifest " + QuoteArg(relJson) + vendorArg, kv);
        if (ParentGone()) return stopped(L"the runtime check");
        if (rc != 0 || kv["runtime"].empty()) { SetStatus(L"Error", Format(L"The runtime check failed (script exit %d); see the log.", rc)); return false; }
        if (kv["runtime"] == "download") {
            std::wstring url = Widen(kv["runtime-url"]), file = Widen(kv["runtime-file"]), err;
            if (!ReleaseRuntimeUrlOk(url)) { SetStatus(L"Error", L"Refused runtime URL " + url); return false; }
            Say(L"Downloading Veyra's runtime package " + url);
            Progress pr; pr.cancel = &g_parentGone;
            pr.onBytes = [&](uint64_t d, uint64_t t) { if (t) Prog(5 + int(25.0 * d / t), Format(L"Downloading Veyra's runtime package (%s of %s)", HumanBytes(d).c_str(), HumanBytes(t).c_str())); };
            const DlResult dr = pm::Download(url, file, kv["runtime-sha256"], pr, err);
            if (dr == DlResult::Cancelled || ParentGone()) return stopped(L"the runtime download");
            if (dr != DlResult::Ok) { SetStatus(L"Error", L"Download of Veyra's runtime package failed: " + err); return false; }
        }
        if (kv["pushflow"] == "download") {
            std::wstring url = Widen(kv["pushflow-url"]), file = Widen(kv["pushflow-file"]), err;
            Say(L"Downloading PushFPS's release for PushFlow " + url);
            Progress pr; pr.cancel = &g_parentGone;
            if (pm::Download(url, file, kv["pushflow-sha256"], pr, err) != DlResult::Ok && !ParentGone()) Say(L"PushFlow download failed (" + err + L"): PushFlow stays unavailable");
            if (ParentGone()) return stopped(L"the PushFlow download");
        }
        kv.clear();
        Prog(30, L"Preparing the runtime");
        rc = RunScript(script, L"prepare-runtime -ReleaseManifest " + QuoteArg(relJson) + vendorArg + L" -PackageCache " + QuoteArg(dl), kv);
        if (ParentGone()) return stopped(L"preparing the runtime");
        if (rc != 0) { SetStatus(L"Error", Format(L"Preparing the runtime failed (script exit %d); see the log.", rc)); return false; }
        if (kv["overlay"] == "failed") g_late = L"A newer file of the runtime could not be fetched; it is tried again at the next check.";
        if (kv["staging"].empty()) { if (g_late.empty()) Say(L"runtime " + Widen(c.version) + L" is already installed"); continue; }
        std::wstring staged = Widen(kv["staging"]);
        Manifest m = ReadManifest(staged);
        if (!m.valid || !CheckManifestFiles(staged, m, false).empty()) { SetStatus(L"Error", L"The prepared runtime is incomplete: " + staged); return false; }
        pend.push_back({ c.name, c.version, Narrow(staged), plan.rel.release });
        Say(L"Staged runtime " + Widen(c.version));
    }
    if (pend.empty()) { DropStaged(); SetStatus(L"UpToDate", g_late.empty() ? L"Nothing to install." : L""); return true; }
    // pending.json in row order (Apply names the installed and restored units in this order)
    std::stable_sort(pend.begin(), pend.end(), [](const Pending& a, const Pending& b) { return update::IndexOf(kUnits, a.name) < update::IndexOf(kUnits, b.name); });
    if (WritePending(pend)) DropStaged();
    std::wstring rv = Widen(plan.rel.release);
    SetStatus(L"Downloaded", PN + L" " + rv + L" is downloaded and installs when no player uses it.", &rv);
    Prog(88, L"Downloaded");
    return true;
}

// ------------------------------------------------------------------ self-tests (in a child process, so a crash cannot take the updater down)
int RunChild(const std::wstring& args, DWORD timeoutMs) {
    std::wstring cmd = QuoteArg(ModulePath()) + L" " + args;
    STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    CloseHandle(pi.hThread);
    DWORD code = 0;
    if (WaitForSingleObject(pi.hProcess, timeoutMs) != WAIT_OBJECT_0) { TerminateProcess(pi.hProcess, 258); code = 258; }
    else GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return int(code);
}
int SelfTestFilter(const std::wstring& ax, const std::wstring& clsidStr) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CLSID clsid{};
    if (FAILED(CLSIDFromString(clsidStr.c_str(), &clsid))) return 10;
    HMODULE m = LoadLibraryExW(ax.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) return 11;
    using GetClassObjectFn = HRESULT(__stdcall*)(REFCLSID, REFIID, void**);
    auto fn = reinterpret_cast<GetClassObjectFn>(GetProcAddress(m, "DllGetClassObject"));
    if (!fn) return 12;
    IClassFactory* cf = nullptr;
    HRESULT hr = fn(clsid, IID_IClassFactory, reinterpret_cast<void**>(&cf));
    if (FAILED(hr) || !cf) return 13;
    cf->Release();
    FreeLibrary(m);
    return 0;
}
// The core's start-up check. Without a runtime root: the image only (mapped without running its code or resolving its
// imports: a valid image with the C ABI entry point). With the runtime root (what Apply runs): then loaded the way the
// filter loads it (its imports resolved from its own folder, the runtime root and System32), the filter's ABI conditions,
// and the core's own self-test entry point: its D3D11 + D3D12 devices and the bridge round trip, pixels compared
// (flags 0: nothing recorded). 0 passed; 21/22 image; 23 does not load (missing or broken dependency); 24 ABI;
// 25 no self-test export; 26 the GPU self-test failed; 27 no GPU adapter at all (inconclusive); 28 the self-test raised an
// exception on this thread (caught; counted unless the installed core crashes there too). A crash on another thread still
// ends the child with a raw code (counted). A new runtime also gets its own load check (29, SelfTestRuntime below).
// SEH may not share a function with C++ objects that need unwinding (C2712): plain arguments only.
static bool CallCoreSelfTest(PushCoreSelfTestFn fn, const wchar_t* root, char* report, uint32_t size, int* rc) {
    __try { *rc = fn(0, root, PUSHCORE_SELFTEST_BRIDGE, 0, report, size); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int SelfTestCore(const std::wstring& dll, const std::wstring& runtimeRoot = L"") {
    // a broken dependency must never raise a Windows error box (the logon task runs with nobody watching)
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | SEM_NOGPFAULTERRORBOX);
    HMODULE m = LoadLibraryExW(dll.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) return 21;
    bool ok = GetProcAddress(m, "pushcore_getApi") != nullptr;
    FreeLibrary(m);
    if (!ok) return 22;
    if (runtimeRoot.empty()) return 0;
    DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(runtimeRoot.c_str());
    HMODULE h = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (cookie) RemoveDllDirectory(cookie);
    if (!h) return 23;
    auto getApi = reinterpret_cast<PushCoreGetApiFn>(GetProcAddress(h, "pushcore_getApi"));
    const PushCoreApi* api = getApi ? getApi(PUSHCORE_ABI_VERSION) : nullptr;
    if (!api || api->structSize < sizeof(PushCoreApi) || !api->submit2 || !api->setSettings || !api->importChainSession) return 24;
    auto selfTest = reinterpret_cast<PushCoreSelfTestFn>(GetProcAddress(h, "pushcore_selfTest"));
    if (!selfTest) return 25;
    std::string report(8192, '\0');
    int rc = -1;
    const bool returned = CallCoreSelfTest(selfTest, runtimeRoot.c_str(), report.data(), uint32_t(report.size()), &rc);
    report.back() = '\0';
    report.resize(strlen(report.c_str()));
    Out(Widen(report));
    // after a caught crash the core's state is unknown: end here, without unloading it or running its detach code
    if (!returned) { Out(L"core self-test crashed"); TerminateProcess(GetCurrentProcess(), 28); }
    if (rc == PUSHCORE_OK) return 0;
    return report.find("\"adapter\": \"none") != std::string::npos ? 27 : 26;
}
// The runtime's load check (29): every DLL its manifest lists is opened as the engine opens it and freed: loaded with its imports from
// its own folder and System32 only (no PATH, no ML-runtime folder, no setting read). The runtime's root serves the core's own DLLs, which
// lie there: the engine has it on the search path only while the core loads (LoadApi), not for the DLLs of the other folders; a file
// of data-only= is mapped as an image, not loaded. One line per file into outFile, flushed as it goes, "done" at the end:
// "ok|<rel>"; "absent <DLLs>|<rel>" (all it lacks is a graphics driver's, driver-dlls=: not loadable on this PC, no fault of the
// runtime); "fail <error>[ needs <DLLs>]|<rel>"; "crash|<rel>" (an exception on this thread: the child ends there, the loader's state
// is unknown). 0 no fault; 29 one; 30 no manifest or no list file. Loaded, not exercised: a fault that shows only in a playback
// session is not seen here.
using Names = std::set<std::wstring>;
Names ManifestList(const Manifest& m, const char* key, bool lower = true) {   // a |-separated manifest key, lower case unless asked
    Names r;
    const std::wstring v = lower ? Lower(Widen(m.get(key))) : Widen(m.get(key));
    for (size_t p = 0; p <= v.size();) {
        const size_t e = (std::min)(v.find(L'|', p), v.size());
        if (e > p) r.insert(v.substr(p, e - p));
        p = e + 1;
    }
    return r;
}
// what the import tables of a DLL and of the DLLs beside it that it needs name and neither its folder nor System32 has (nothing of them runs)
void MissingImports(const std::wstring& path, Names& seen, Names& missing) {
    if (!seen.insert(Lower(path)).second) return;
    HMODULE h = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!h) return;
    const auto* base = reinterpret_cast<const char*>(uintptr_t(h) & ~uintptr_t(3));   // the low bits mark the mapping's kind
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    for (auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + rva); rva && d->Name; ++d) {
        const std::wstring n = Lower(Widen(base + d->Name)), own = JoinPath(ParentDir(path), n);
        if (FileExists(own)) MissingImports(own, seen, missing);
        else if (HMODULE s = LoadLibraryExW(n.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) FreeLibrary(s);
        else missing.insert(n);
    }
    FreeLibrary(h);
}
static bool OpenGuarded(const std::wstring& path, bool dataOnly, DWORD* err, Names* seen, Names* missing) {
    __try {
        HMODULE h = LoadLibraryExW(path.c_str(), nullptr, dataOnly ? LOAD_LIBRARY_AS_IMAGE_RESOURCE
                                   : LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        *err = h ? 0 : GetLastError();
        if (h) FreeLibrary(h);
        else if (*err == ERROR_MOD_NOT_FOUND) MissingImports(path, *seen, *missing);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool IsDll(const std::wstring& rel) { return rel.size() > 4 && _wcsicmp(rel.c_str() + rel.size() - 4, L".dll") == 0; }
int SelfTestRuntime(const std::wstring& dir, const std::wstring& outFile) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | SEM_NOGPFAULTERRORBOX);
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);   // a DLL's own LoadLibrary calls: System32 only, never PATH
    Manifest m = ReadManifest(dir);
    FILE* f = nullptr;
    if (!m.valid || _wfopen_s(&f, outFile.c_str(), L"wb") != 0 || !f) return 30;
    const Names dataOnly = ManifestList(m, "data-only"), driver = ManifestList(m, "driver-dlls");
    int rc = 0;
    for (auto& mf : m.files) {
        if (!IsDll(mf.rel)) continue;
        const std::string rel = Narrow(mf.rel);
        DWORD err = 0;
        Names seen, missing;
        if (!OpenGuarded(JoinPath(dir, mf.rel), dataOnly.count(Lower(mf.rel)) != 0, &err, &seen, &missing)) {
            fprintf(f, "crash|%s\n", rel.c_str()); fflush(f); fclose(f);
            TerminateProcess(GetCurrentProcess(), 29);
        }
        std::string ours, drivers;
        for (auto& n : missing) (driver.count(n) ? drivers : ours) += " " + Narrow(n);
        const bool absent = ours.empty() && !drivers.empty();
        if (!err) fprintf(f, "ok|%s\n", rel.c_str());
        else if (absent) fprintf(f, "absent%s|%s\n", drivers.c_str(), rel.c_str());
        else { fprintf(f, "fail %lu%s%s|%s\n", err, ours.empty() ? "" : " needs", ours.c_str(), rel.c_str()); rc = 29; }
        fflush(f);
    }
    fputs("done\n", f);
    fclose(f);
    return rc;
}
// a load-check list: lower-case relative path -> its verdict; done = the list is complete
std::map<std::wstring, std::string> ReadLoadList(const std::wstring& file, bool* done) {
    std::map<std::wstring, std::string> r;
    std::string text;
    *done = false;
    if (!ReadFileBytes(file, text)) return r;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        const std::string line = text.substr(pos, e - pos);
        pos = e + 1;
        if (line == "done") { *done = true; continue; }
        const size_t a = line.find('|');
        if (a != std::string::npos) r[Lower(Widen(line.substr(a + 1)))] = line.substr(0, a);
    }
    return r;
}
// what the runtime check counts (empty = passed): a DLL of the installed runtime that the new manifest lacks and does not name
// in its removed= key (|-separated relative paths); a fault of a DLL of the new runtime ("fail", "crash"). One rule for an update, a
// first install and a card change. Logged, not counted: "absent" (a graphics driver this PC does not have), and a fault this PC had
// before: the installed runtime's same file fails too, or one of its files needs the same missing DLL (e.g. a part of Windows).
// A fault whose every missing DLL is in the new manifest's unfetched= (Microsoft's download failed while it was prepared) sets later,
// unless another fault counts: not this release's fault, the next check tries again.
// A list cut short (a timeout or a crash on another thread) counts only through a line written before.
// The first rule compares manifests only (files on disk that the installed manifest does not list are never looked at) and holds only
// when the installed runtime's manifest is our packaging's own: a runtime taken over from an existing install (source "existing
// install ...", extras "... from an existing install") or one without a manifest has no shipped file list to compare against, so
// files it may lack are not checked for that update (one log line says so).
std::wstring RuntimeVerdict(const Manifest& oldM, const Manifest& newM, const std::wstring& oldList, const std::wstring& newList, bool& later) {
    Names have;
    for (auto& f : newM.files) have.insert(Lower(f.rel));
    // removed= (dropped on purpose) and optional= of either manifest (an add-on that may fail to download or be skipped here):
    // neither counts as dropped; a failed add-on is absent from the new manifest, so the installed one's optional= matters most
    Names removed = ManifestList(newM, "removed");
    removed.merge(ManifestList(newM, "optional")); removed.merge(ManifestList(oldM, "optional"));
    // a GPU vendor change swaps the installed runtime's vendor-only= DLLs on purpose: exempt them ONLY when the vendors differ
    // (both manifests name a vendor= and they differ); same vendor or a missing vendor= -> a vendor DLL that vanishes still
    // counts. A DLL every vendor's runtime has (not in vendor-only=) always counts.
    Names vendorSwap;
    {
        const std::string ov = oldM.get("vendor"), nv = newM.get("vendor");
        if (!ov.empty() && !nv.empty() && _stricmp(ov.c_str(), nv.c_str()) != 0) {
            vendorSwap = ManifestList(oldM, "vendor-only");
            Log::Writef(L"runtime load check: GPU vendor change (%s -> %s): the installed runtime's %zu vendor-only DLLs do not count as dropped",
                        Widen(ov).c_str(), Widen(nv).c_str(), vendorSwap.size());
        }
    }
    const bool shipped = oldM.valid && oldM.get("component") == "runtime" && oldM.get("source").rfind("existing install", 0) != 0 &&
                         oldM.get("extras").find("from an existing install") == std::string::npos;
    if (!shipped)
        Log::Write(L"runtime load check: the installed runtime was not packaged by " + PN + L" (no manifest of ours, or taken over from an existing install): files it may lack are not checked this time");
    else for (auto& f : oldM.files)
        if (IsDll(f.rel) && !have.count(Lower(f.rel)) && !removed.count(Lower(f.rel)) && !vendorSwap.count(Lower(f.rel))) return L"the runtime lacks " + f.rel + L" (self-test 29)";
    bool oldDone = false, newDone = false;
    auto o = ReadLoadList(oldList, &oldDone), n = ReadLoadList(newList, &newDone);
    if (!newDone) Log::Writef(L"runtime load check: the list of the new runtime is incomplete (%zu files)", n.size());
    const Names unfetched = ManifestList(newM, "unfetched");
    std::wstring waits;
    for (auto& [rel, v] : n) {
        if (v == "ok") continue;
        const std::string_view lacking = " needs ";   // SelfTestRuntime's word before the missing DLLs
        const size_t at = v.find(lacking);
        const bool needs = at != std::string::npos;
        const bool before = std::any_of(o.begin(), o.end(), [&, &rel = rel, &v = v](auto& i) { return i.second != "ok" && i.second.rfind("absent", 0) != 0 && (i.first == rel || (needs && i.second == v)); });
        if (before || v.rfind("absent", 0) == 0) { Log::Write(L"runtime load check: " + rel + L" is not loadable here (" + Widen(v) + (before ? L"; the installed runtime has the same fault)" : L": a graphics driver this PC does not have)") + L": not counted"); continue; }
        const std::wstring why = L"a file of the runtime does not load (self-test 29: " + rel + L", " + Widen(v) + L")";
        std::wistringstream lacks(needs ? Widen(v.substr(at + lacking.size())) : L"");
        if (!needs || !std::all_of(std::istream_iterator<std::wstring, wchar_t>(lacks), {}, [&](auto& d) { return unfetched.count(d) != 0; })) return why;
        if (waits.empty()) waits = why;
    }
    later = !waits.empty();
    return waits;
}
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
    int baseline = -1;   // the installed core's start-up check: its GPU step (26 or a timeout) then fails the new version only
                         // when the installed one passes it here, so a busy or absent GPU, a driver mid-update or a remote
                         // session never rolls back a good release; a caught crash (28) fails it unless the installed one
                         // crashes there too; a core that does not load or does not match (21-25) always fails
    Manifest rtOld;      // the installed runtime: its load list tells which files cannot load on this PC at all
    const std::wstring oldList = JoinPath(Dir(L"staging"), L"runtime-check-installed.txt"), newList = JoinPath(Dir(L"staging"), L"runtime-check-new.txt");
    static std::wstring CoreArgs(const cl::Row& r) { return QuoteArg(JoinPath(UnitDir(r), L"pushcore.dll")) + L" " + QuoteArg(Dir(Widen(r.needs).c_str())); }   // the core's requirement is its runtime root
    void Before(const cl::Row& r) override {
        if (r.check == cl::Check::CoreStartup && FileExists(JoinPath(UnitDir(r), L"pushcore.dll"))) {
            baseline = RunChild(L"--selftest-core " + CoreArgs(r), 60000);
            Log::Writef(L"installed core start-up check -> %d", baseline);
        }
        if (r.check == cl::Check::RuntimeLoad) {
            DeleteFileW(oldList.c_str()); DeleteFileW(newList.c_str());
            rtOld = ReadManifest(UnitDir(r));
            if (rtOld.valid) Log::Writef(L"installed runtime load check -> %d", RunChild(L"--selftest-runtime " + QuoteArg(UnitDir(r)) + L" " + QuoteArg(oldList), 120000));
        }
    }
    // the runtime needs only its own folder and System32: a staged one is judged where it lies, before anything moves
    std::string Runtime(const std::wstring& dir) {
        Log::Writef(L"runtime load check -> %d", RunChild(L"--selftest-runtime " + QuoteArg(dir) + L" " + QuoteArg(newList), 120000));
        const std::wstring fail = RuntimeVerdict(rtOld, ReadManifest(dir), oldList, newList, later);
        DeleteFileW(oldList.c_str()); DeleteFileW(newList.c_str());
        return Narrow(fail);
    }
    std::optional<std::string> Staged(const cl::Row& r, const fs::path& dir) override {
        if (r.check != cl::Check::RuntimeLoad) return {};
        return Runtime(W(dir));
    }
    std::optional<std::string> After(const cl::Row& r) override {
        std::wstring fail;
        if (r.check == cl::Check::FilterRegister) {
            const std::wstring ax = JoinPath(UnitDir(r), L"PushMpcFilter.ax");
            if (!g.noRegister && (!Regsvr(ax, false) || !RegisteredAt(ax))) return "the filter did not register";
            const int rc = RunChild(L"--selftest-filter " + QuoteArg(ax) + L" " + kFilterClsid, 30000);
            Log::Writef(L"filter self-test -> %d", rc);
            if (rc != 0) fail = Format(L"the filter did not load (self-test %d)", rc);
        } else if (r.check == cl::Check::CoreStartup) {
            const int rc = RunChild(L"--selftest-core " + CoreArgs(r), 60000);
            Log::Writef(L"core self-test -> %d", rc);
            const bool gpuStep = rc == 26 || rc == 258, inconclusive = rc == 27 || (gpuStep && baseline != 0) || (rc == 28 && baseline == 28);
            if (inconclusive) { Log::Writef(L"core self-test %d not counted (no GPU adapter, or the installed core's own check did not pass here: %d, -1 = not run)", rc, baseline); return {}; }
            else if (rc != 0) {
                const wchar_t* what = rc == 21 || rc == 22 ? L"is not a valid pushcore.dll" : rc == 23 ? L"does not load (a missing or broken file it needs)"
                                    : rc == 24 ? L"does not match this release" : rc == 28 ? L"crashed in its start-up check" : L"failed its start-up check";
                fail = Format(L"the core %s (self-test %d)", what, rc);
            }
        } else if (r.check == cl::Check::RuntimeLoad) return Runtime(UnitDir(r));
        return Narrow(fail);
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

// --kept: before Setup fetches anything, the module's one keep-or-take rule (Verdicts, as Plan) names each of Setup's own
// units whose installed one stays (one id per line): Setup neither downloads nor installs those
int Kept() {
    std::vector<std::string> offered(kUnits.size()); std::vector<update::Installed> ins;
    for (auto& [id, v] : ParseUnits(g.supersededBy)) if (const int i = update::IndexOf(kUnits, id); i >= 0) offered[i] = v;
    for (auto& r : kUnits) ins.push_back(InstalledUnit(r));
    const std::vector<int> v = update::Verdicts(kUnits, offered, ins);
    for (size_t i = 0; i < v.size(); i++) if (v[i] < 0) {
        Log::Write((kUnits[i].kind == cl::Kind::Built ? L"kept the newer " : L"kept with what requires it ") + Widen(kUnits[i].id) + L" " + Widen(ins[i].version));
        Out(Widen(kUnits[i].id));
    }
    return 0;
}

std::wstring OldName(const std::wstring& n) {   // <stem>.old<ext>: where an update moves a running root program
    const size_t dot = n.rfind(L'.');
    return dot == std::wstring::npos ? n + L".old" : n.substr(0, dot) + L".old" + n.substr(dot);
}
// The programs a unit runs from the install root (its installed manifest's root=: the updater, the companion app), so an open one
// never holds the unit's folder: each root copy is kept equal to the unit's (a missing one is made). A running exe can be renamed,
// not overwritten: the old one moves to OldName (deleted at the next start), the copy goes in, a failed copy moves it back.
void SyncRootCopies() {
    for (auto& r : kUnits) for (auto& n : ManifestList(ReadManifest(UnitDir(r)), "root", false)) {
        const std::wstring src = JoinPath(UnitDir(r), n), dst = JoinPath(InstallDir(), n), old = JoinPath(InstallDir(), OldName(n));
        if (!FileExists(src) || FilesEqual(src, dst)) continue;
        DeleteFileW(old.c_str());
        if (FileExists(dst)) MoveFileExW(dst.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) Log::Write(n + L" at the install root replaced by the " + Widen(r.id) + L" unit's copy");
        else { Log::Write(n + L" at the install root could not be replaced (" + Format(L"%lu", GetLastError()) + L")"); MoveFileExW(old.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING); }
    }
}

int Apply() {
    std::vector<Pending> pend = ReadPending();
    const std::wstring pending = Dir(pm::install_root::kPendingJson);
    // before Setup (--superseded-by): the module's Superseded drops a waiting unit Setup carries the same or a newer version of
    if (const auto by = ParseUnits(g.supersededBy); !by.empty()) {
        std::vector<update::Unit> w;
        for (auto& p : pend) w.push_back({ p.name, p.version });
        const auto d = update::Superseded(w, by);
        for (auto it = d.rbegin(); it != d.rend(); ++it) {
            Log::Write(L"superseded " + Widen(pend[*it].name) + L" " + Widen(pend[*it].version) + L": Setup installs its own");
            RemoveTree(Widen(pend[*it].staging)); pend.erase(pend.begin() + *it);
        }
        if (pend.empty()) DeleteFileW(pending.c_str()); else if (!d.empty()) WritePending(pend);
    }
    if (pend.empty() && !g.setup) { Say(L"Nothing pending."); return 0; }
    // started by a player that has closed since (--parent-pid): no install starts now (the logon task or the next
    // player start does it); once begun, a swap always finishes
    if (ParentGone()) { Log::Write(L"the player closed: the pending update is not installed now"); return 2; }
    const std::wstring rv = pend.empty() ? ProductVersion() : Widen(pend.front().release.empty() ? pend.front().version : pend.front().release);
    // in use? every unit's folder (the component list): a held file would fail its swap anyway (nothing to move: no swap)
    std::vector<std::wstring> dirs;
    for (auto& r : kUnits) dirs.push_back(UnitDir(r));
    auto holders = pend.empty() ? std::vector<Holder>{} : FindHolders(dirs);
    if (!holders.empty()) {
        std::wstring who;
        for (auto& h : holders) who += (who.empty() ? L"" : L", ") + h.name + Format(L" (pid %lu)", h.pid);
        SetStatus(L"Downloaded", PN + L" " + rv + L" installs when the player is closed (in use by " + who + L").", &rv);
        return 2;
    }
    // the staged units with every file's SHA-256 from their manifest (the module checks them all before anything moves)
    std::vector<update::Staged> staged;
    for (auto& p : pend) {
        const int i = update::IndexOf(kUnits, p.name);
        const Manifest m = ReadManifest(Widen(p.staging));
        if (i < 0 || !m.valid) { DeleteFileW(pending.c_str()); SetStatus(L"Error", L"The staged " + Widen(p.name) + L" is incomplete; it will be downloaded again."); return 1; }
        staged.push_back({ i, p.version, fs::path(Widen(p.staging)) });
        for (auto& f : m.files) staged.back().files.push_back({ fs::path(f.rel), f.sha });
    }
    const std::wstring productBefore = ProductVersion();
    Prog(90, L"Installing the update");
    WinFs wfs; WinChecks checks;
    const update::ApplyResult res = update::Apply(kUnits, fs::path(InstallDir()), staged, InstalledUnit, wfs, checks, [&](const update::Record& f) {
        std::wstring combo;   // the failure record, keyed on the combination of every blamed unit's version
        // the whole changed set the failing check requires is marked, not only the failing unit: a filter failure can come from its pairing with a new core or runtime
        for (auto& [u, v] : f.versions) combo += (combo.empty() ? L"" : L"|") + Widen(u) + L"=" + Widen(v);
        RegSetStr(HKEY_CURRENT_USER, FailedKey(), Widen(f.unit), combo);
        RegSetStr(HKEY_CURRENT_USER, g.regKey, L"FailedVersion", rv);   // older About tabs read this one
    });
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
    std::wstring lacks;   // Microsoft's files that did not come, by name
    if (res.later) {
        std::wstring dir = UnitDir(kUnits[update::IndexOf(kUnits, res.unit)]);
        for (auto& s : staged) if (res.outcome == update::Outcome::Later && kUnits[s.row].id == res.unit) dir = W(s.dir);
        for (auto& f : ManifestList(ReadManifest(dir), "unfetched")) lacks += (lacks.empty() ? L"" : L", ") + f;
        Log::Write(why + L": not held against this release (not downloaded from Microsoft: " + lacks + L")");
    }
    if (res.outcome == update::Outcome::Restage) {
        for (auto& s : staged) if (kUnits[s.row].id == res.unit) RemoveTree(W(s.dir));   // else a staged runtime of the right sizes would be taken again
        DeleteFileW(pending.c_str()); SetStatus(L"Error", L"The staged " + unit + L" is incomplete (" + why + L"); it will be downloaded again."); return 1;
    }
    if (res.outcome == update::Outcome::Later) {   // nothing moved; the staged folders stay: the next check completes them (Download)
        for (auto& s : staged) dropPackage(W(s.dir));
        DeleteFileW(pending.c_str());
        SetStatus(L"Error", PN + L" " + rv + L" is not installed yet: it needs " + lacks + L" from Microsoft, which could not be downloaded. Your previous version keeps working. " + PN +
                  L" tries again at its next update check; if this stays, check your internet connection.", &rv);
        return 1;
    }
    if (res.outcome == update::Outcome::Retry) { SetStatus(L"Downloaded", PN + L" " + rv + L" could not be installed yet (" + why + L" " + unit + L"); it is tried again later.", &rv); return 2; }
    // one per-unit step for every staged unit that stays swapped in (all of them on Done, the unblamed ones after a rollback)
    std::wstring kept, restored;
    for (auto& s : staged) {
        if (std::find(res.rolledBack.begin(), res.rolledBack.end(), s.row) != res.rolledBack.end()) { restored += (restored.empty() ? L"" : L" and ") + Widen(kUnits[s.row].id); continue; }
        const cl::Row& r = kUnits[s.row];
        const std::wstring dir = UnitDir(r);
        kept += (kept.empty() ? L"" : L" and ") + Widen(r.id) + (res.outcome == update::Outcome::RolledBack ? L" " + Widen(s.version) : L"");
        Log::Write(L"installed " + Widen(r.id) + L" " + Widen(s.version));
        dropPackage(dir);
    }
    SyncRootCopies();   // every apply that got here, a repair with nothing staged too
    for (int i : res.cleared) RegDeleteKeyValueW(HKEY_CURRENT_USER, FailedKey().c_str(), Widen(kUnits[i].id).c_str());   // what passed here is no longer held
    DeleteFileW(pending.c_str());
    if (res.outcome == update::Outcome::RolledBack) {
        SetStatus(L"Error", PN + L" " + rv + L" was not installed: " + why + L". The previous version of " + restored + L" was restored" +
                  (kept.empty() ? L"." : L"; " + kept + L" stayed installed."));
        return 1;
    }
    // the Windows Apps entry shows the new version
    const std::wstring product = ProductVersion();
    if (!g.noRegister && RegHasValue(HKEY_CURRENT_USER, kUninstallKey, L"DisplayName")) {
        RegSetStr(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion", product);
        RegSetDword(HKEY_CURRENT_USER, kUninstallKey, L"EstimatedSize", DWORD(TreeSize(InstallDir()) / 1024));
    }
    if (why.empty()) RegDeleteKeyValueW(HKEY_CURRENT_USER, g.regKey.c_str(), L"FailedVersion");   // a kept failed unit stays visible (About tab)
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"InstalledVersion", product);
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"LastApply", UtcNowIso());
    std::wstring none;
    // InstalledVersion is PushMPC's own (the filter's) version: an update that leaves it says what it swapped instead
    // a check failed with nothing installed before (first install): the unit stays (module rule), recorded; reported, not fatal
    if (res.later) SetStatus(L"Error", PN + L" " + rv + L" is installed, but " + lacks + L" from Microsoft could not be downloaded, so a few features may not work yet. Check your internet connection, then run Setup again (Repair).", &none);
    else if (!why.empty()) SetStatus(L"Error", PN + L" " + rv + L" is installed, but " + why + (with.empty() ? L"." : L"; nothing was installed before, so it stays."), &none);
    else if (staged.empty()) SetStatus(L"UpToDate", PN + L" " + product + L" is installed and passed its checks.", &none);
    else if (product != productBefore) SetStatus(L"UpToDate", L"Updated to " + PN + L" " + rv + L".", &none);
    else SetStatus(L"UpToDate", PN + L" " + product + L": its " + kept + L" updated to release " + rv + L".", &none);
    Prog(100, L"Updated");
    return 0;
}

// ------------------------------------------------------------------ the logon task (Task Scheduler 2.0, per user, least privilege)
std::wstring UserName() {
    wchar_t buf[512]; ULONG n = 512;
    if (GetUserNameExW(NameSamCompatible, buf, &n)) return buf;
    DWORD m = 512; GetUserNameW(buf, &m); return buf;
}
std::wstring XmlEsc(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) { if (c == L'&') o += L"&amp;"; else if (c == L'<') o += L"&lt;"; else if (c == L'>') o += L"&gt;"; else if (c == L'"') o += L"&quot;"; else o += c; }
    return o;
}
int RegisterTask(bool remove) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool coInit = SUCCEEDED(hr);
    ITaskService* svc = nullptr;
    int rc = 1;
    hr = CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskService, reinterpret_cast<void**>(&svc));
    if (SUCCEEDED(hr)) hr = svc->Connect(_variant_t(), _variant_t(), _variant_t(), _variant_t());
    if (SUCCEEDED(hr)) {
        ITaskFolder* root = nullptr; ITaskFolder* folder = nullptr;
        svc->GetFolder(_bstr_t(L"\\"), &root);
        if (root) {
            if (FAILED(root->GetFolder(_bstr_t(kTaskFolder), &folder)) && !remove) root->CreateFolder(_bstr_t(kTaskFolder), _variant_t(), &folder);
        }
        if (remove) {
            if (folder) {
                hr = folder->DeleteTask(_bstr_t(kTaskName), 0);
                Log::Writef(L"task removed (0x%08lx)", hr);
                IRegisteredTaskCollection* tasks = nullptr; LONG count = 1;
                if (SUCCEEDED(folder->GetTasks(TASK_ENUM_HIDDEN, &tasks)) && tasks) { tasks->get_Count(&count); tasks->Release(); }
                folder->Release(); folder = nullptr;
                if (count == 0 && root) root->DeleteFolder(_bstr_t(kTaskFolder), 0);
            }
            rc = 0;
        } else if (folder) {
            std::wstring user = XmlEsc(UserName());
            std::wstring exe = XmlEsc(JoinPath(InstallDir(), kUpdaterExe));
            std::wstring xml =
                L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
                L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
                L" <RegistrationInfo><Description>Installs a downloaded " + PN + L" update at logon, when MPC-HC or MPC-BE is not running. Registered only while " + PN + L"'s automatic updates are on.</Description><URI>" + XmlEsc(std::wstring(kTaskFolder) + L"\\" + kTaskName) + L"</URI></RegistrationInfo>\r\n"
                L" <Triggers><LogonTrigger><Enabled>true</Enabled><UserId>" + user + L"</UserId><Delay>PT1M</Delay></LogonTrigger></Triggers>\r\n"
                L" <Principals><Principal id=\"Author\"><UserId>" + user + L"</UserId><LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>\r\n"
                L" <Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
                L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><AllowHardTerminate>true</AllowHardTerminate><StartWhenAvailable>true</StartWhenAvailable>"
                L"<RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable><IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>"
                L"<AllowStartOnDemand>true</AllowStartOnDemand><Enabled>true</Enabled><Hidden>false</Hidden><RunOnlyIfIdle>false</RunOnlyIfIdle>"
                L"<ExecutionTimeLimit>PT30M</ExecutionTimeLimit><Priority>7</Priority></Settings>\r\n"
                L" <Actions Context=\"Author\"><Exec><Command>\"" + exe + L"\"</Command><Arguments>--apply --from-task</Arguments></Exec></Actions>\r\n"
                L"</Task>\r\n";
            IRegisteredTask* task = nullptr;
            hr = folder->RegisterTask(_bstr_t(kTaskName), _bstr_t(xml.c_str()), TASK_CREATE_OR_UPDATE, _variant_t(), _variant_t(),
                                      TASK_LOGON_INTERACTIVE_TOKEN, _variant_t(L""), &task);
            Log::Writef(L"task %s\\%s registered (0x%08lx)", kTaskFolder, kTaskName, hr);
            if (task) task->Release();
            rc = SUCCEEDED(hr) ? 0 : 1;
            if (FAILED(hr)) Say(Format(L"The logon task could not be registered (0x%08lx): pending updates then install when the filter next checks.", hr));
        }
        if (folder) folder->Release();
        if (root) root->Release();
    } else Log::Writef(L"Task Scheduler not available (0x%08lx)", hr);
    if (svc) svc->Release();
    if (coInit) CoUninitialize();
    return rc;
}

// the component store's lock (logic/components: held from Load to Save by every writer): LockFileEx on <dir>\<kLockFile> (Setup's
// uninstall removes it with the store); it waits for another holder and is released when the handle closes or the process ends (never stale)
struct StoreLock {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit StoreLock(const std::wstring& dir) {
        EnsureDir(dir);
        h = CreateFileW((dir + L"\\" + Widen(pm::components::kLockFile)).c_str(), GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        OVERLAPPED o{};
        if (h != INVALID_HANDLE_VALUE && !LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &o)) { CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    }
    ~StoreLock() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
};
// one of Setup's steps (schema/players.json setup) through the installed Setup script; stage: where its files come from; why: its last warning
int RunSetupStep(const std::wstring& id, bool in, const std::wstring& root, const std::wstring& stage, std::string* why = nullptr) {
    return RunHidden(QuoteArg(PowerShellExe()) + L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + QuoteArg(JoinPath(Dir(L"filter"), L"pushmpc-install.ps1")) + (in ? L" step-install" : L" step-uninstall") +
                     L" -Machine -Part " + id + L" -InstallDir " + QuoteArg(root) + (stage.empty() ? L"" : L" -StageDir " + QuoteArg(stage)),
                     [&](const std::string& l) { for (const char* said : { "@@warn|", "@@fail|" }) if (why && l.starts_with(said)) *why = l.substr(strlen(said)); });
}
std::string UpdateWaits(const fs::path& root) { return FileExists(JoinPath(W(root), pm::install_root::kPendingJson)) ? "a downloaded update is waiting: it goes first" : ""; }
// a row one of Setup's steps sets up (schema/components.json step): the installed Setup script runs that step alone, a new one from the
// installed release's own package; the row's marks say what came of it
struct SetupStep : pm::components::Verb {
    WinFs& files; WinFetch& fetch; fs::path root, stage;
    SetupStep(WinFs& f, WinFetch& d, const std::wstring& dir) : files(f), fetch(d), root(dir) {}
    std::string Ready(const pm::components::Item& it) override { const std::string waits = UpdateWaits(root); return !waits.empty() ? waits : pm::components::BringUnit(root, pm::components::kCatalogue, it, root / pm::components::kTemp, files, fetch, stage); }
    int Run(const char* verb, const pm::components::Item& it, bool) override {
        if (std::string_view(verb) == pm::components::kAskVerb) return 0;
        const bool in = std::string_view(verb) == pm::components::kInstallVerb;
        const int rc = RunSetupStep(Widen(it.step), in, W(root), in ? W(stage) : L"");
        return rc ? rc : pm::components::Marked(root, it) == in ? 0 : in ? pm::components::kNothingHere : 1;
    }
};
// --components plan | provision | run | fetch | list: the component engine's commands (logic/components/commands.h), by the user, on --install-dir; the
// rows' pins: --pins, else the generated pin data <install-dir>/<kPinsFolder>/<kPinsFile> (shipped there: names.json ship). A process holding
// a module in an acted row's folder refuses it (WinFs::Holders). stdout: JSON lines. No log or registry change.
int Components() {
    namespace pc = pm::components;
    pc::Args a;
    a.command = Narrow(g.arg1); a.gpu = g.gpu; a.package = Narrow(g.package); a.unlocksOff = Narrow(g.unlocksOff); a.user = Narrow(g.user);
    a.op = Narrow(g.op); a.id = Narrow(g.id); a.ids = Narrow(g.ids); a.root = g.installDir; a.into = g.into; a.save = g.save; a.dryRun = g.dryRun; a.withDependants = g.withDependants; a.json = true;
    a.arch = pm::PcArch();
    WinFs fsys; WinFetch fetch; SetupStep steps(fsys, fetch, g.installDir);
    const pc::Io io{ fsys, fetch, &steps,
        [](const fs::path& root) -> std::shared_ptr<void> { auto l = std::make_shared<StoreLock>(W(root)); return *l ? l : nullptr; },
        [](const fs::path& root, std::string& text) { return ReadFileBytes(g.pins.empty() ? W(root / pc::kPinsFolder / pc::kPinsFile) : g.pins, text); },
        [](const std::string& line) { Out(Widen(line)); } };
    if (a.command != "player") return pc::Command(a, io);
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
            return why.empty() ? RunSetupStep(Widen(s.id), in, W(a.root), W(a.root), &why) : 1; },
        io.out });
}

// ------------------------------------------------------------------ CLI
void Usage() {
    Out(L"PushMpcUpdater " PUSHMPC_UPDATER_VERSION_W L" - " + PN + L"'s updater\r\n"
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
            a == L"--unregister-task" || a == L"--sync-task" || a == L"--version" || a == L"--help" || a == L"/?") g.command = a;
        else if (a == L"--selftest-filter" || a == L"--selftest-runtime") { g.command = a; next(g.arg1); next(g.arg2); }
        else if (a == L"--selftest-core") { g.command = a; next(g.arg1); if (i + 1 < argc && std::wstring(argv[i + 1]).rfind(L"--", 0) != 0) next(g.arg2); }
        else if (a == L"--components") { g.command = a; next(g.arg1); }
        else if (a == L"--json") {}   // --components plan: JSON is its one form
        else if (a == L"--gpu") next(g.gpu);
        else if (a == L"--package") next(g.package);
        else if (a == L"--unlocks-off") next(g.unlocksOff);
        else if (a == L"--user") next(g.user);
        else if (a == L"--save") g.save = true;
        else if (a == L"--pins") next(g.pins);
        else if (a == L"--dry-run") g.dryRun = true;
        else if (a == L"--op") next(g.op);
        else if (a == L"--id") next(g.id);
        else if (a == L"--ids") next(g.ids);
        else if (a == L"--into") next(g.into);
        else if (a == L"--with-dependants") g.withDependants = true;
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
        else if (a == L"--test-loopback") g.testLoopback = true;   // developer tests: a runtime package on 127.0.0.1 / file://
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

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc >= 2 && wcscmp(argv[1], L"--nv-gate") == 0) return NvGate({ argv + 2, argv + argc });   // first: the elevated step
    if (argc >= 2 && wcscmp(argv[1], keeper::kArg) == 0) return GiveBack({ argv + 2, argv + argc });   // no option, log or updater lock: it may wait for hours
    InitOutput();
    if (!Parse(argc, argv)) { Usage(); return 64; }
    if (g.command.empty() || g.command == L"--help" || g.command == L"/?") { Usage(); return g.command.empty() ? 64 : 0; }
    if (g.command == L"--version") { Out(PUSHMPC_UPDATER_VERSION_W); return 0; }
    if (g.command == L"--selftest-filter") return SelfTestFilter(g.arg1, g.arg2.empty() ? kFilterClsid : g.arg2);
    if (g.command == L"--selftest-core") return SelfTestCore(g.arg1, g.arg2);
    if (g.command == L"--selftest-runtime") return SelfTestRuntime(g.arg1, g.arg2);
    if (!g.installDir.empty()) { wchar_t full[MAX_PATH * 4]; if (GetFullPathNameW(g.installDir.c_str(), MAX_PATH * 4, full, nullptr)) g.installDir = full; }
    if (g.command == L"--components") return Components();

    SetUserAgent(L"PushMpcUpdater/" PUSHMPC_UPDATER_VERSION_W);
    Log::Open(JoinPath(Dir(L"logs"), L"updater.log"));
    // leftovers of a root copy's update (the renamed old program, once it has closed)
    for (auto& r : kUnits) for (auto& n : ManifestList(ReadManifest(UnitDir(r)), "root", false)) DeleteFileW(JoinPath(InstallDir(), OldName(n)).c_str());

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

    Log::Write(L"PushMpcUpdater " PUSHMPC_UPDATER_VERSION_W L" " + g.command + L" (install " + InstallDir() + L")");
    const bool enabled = RegGetDword(HKEY_CURRENT_USER, g.regKey, L"Enabled", 1) != 0;
    int rc = 0;
    if (g.command == L"--check") {
        Plan p; rc = Check(p) ? 0 : 1;
    } else if (g.command == L"--download") {
        Plan p; rc = Check(p) && Download(p) ? 0 : 1;
    } else if (g.command == L"--apply") {
        if (g.fromTask && !enabled) { Log::Write(L"automatic updates are off: the task removes itself"); RegisterTask(true); rc = 0; }
        else rc = Apply();
    } else if (g.command == L"--auto") {
        if (!enabled) { Log::Write(L"automatic updates are off (Enabled=0)"); rc = 0; }
        else {
            SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
            if (FileExists(Dir(pm::install_root::kPendingJson))) rc = Apply();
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
                Plan p;
                if (!Check(p) || !Download(p)) rc = 1;
                else if (!p.upToDate) rc = Apply();
            }
        }
    }
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    rc = update::LateExit(rc, !g_late.empty());
    Log::Writef(L"exit %d", rc);
    return rc;
}
