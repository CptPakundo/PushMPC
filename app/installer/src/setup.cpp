// PushMPC-Setup.exe: PushMPC's single-file installer (per user, no administrator rights).
//
// It embeds a release's parts and its signed list (the payload "package" builds) and does what
// "pushmpc-install.ps1 install" does by running that script, from the payload, hidden, and reading its progress lines
// ("-Machine"): the script stays the one implementation of the install (the players, their settings; every part through the
// component engine, which loads, checks, repairs and removes it).
// What Setup adds: the wizard, closing MPC-HC, what the parts of this PC weigh, the stop while they load, the Windows Apps entry (HKCU ... Uninstall\PushMPC) and its maintenance copy <install dir>\PushMpcSetup.exe,
// which runs again as Repair / Update / Uninstall.
//
// Command line: [--uninstall | --repair | --update] [--quiet] [--install-dir <dir>] [--dry-run] [--package-cache <dir>]
//               [--no-existing] [--sandbox] [--mpv-build] [--no-mpv-build]
//   --sandbox: a test install that touches nothing outside the install folder (no regsvr32, no MPC-HC or MPC-VR or
//              NVIDIA settings, no logon task; registry root <root>-Sandbox with its Apps entry below it, inherited by the updater).
#include "../../../base/env.h"   // the one environment reader
#include "common/pm_common.h"
#include "resource.h"
#include "../../../engine/include/pushmpc/pm_names_c.h"   // PM_kProductName_W, PM_DATA_FOLDER_W (names table)
#include "../../../platform/os/players_pc.h"   // every player of the players table, and whether PushMPC is in it
#include "../../../platform/gpu/adapter.h"   // the graphics adapters (DXGI) and their family
#include "../../../logic/components/components.h"   // FactOf: the component rows' facts of an adapter
#include "../../../logic/components/files.h"   // the pinned files of a row: what they weigh
#include "../../../logic/update/update.h"   // AppsKey
#include "../../../platform/os/own_folder.h"   // RemoveBehind
#include "../../../platform/os/pc_arch.h"
#include "../../../engine/include/pushmpc/pm_components.h"   // kRows: the parts a release consists of

#include <windowsx.h>
#include <commctrl.h>
#include <algorithm>
#include <set>
#include <sstream>
#include <shellapi.h>
#include <thread>
#include <cwctype>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "version.lib")

using namespace pm;

namespace {

// ================================================================== options and state
enum class Op { Install, Repair, Update, Uninstall };
struct Options {
    bool uninstall = false, repair = false, update = false, quiet = false, dryRun = false, noExisting = false, sandbox = false, gpu = false;
    std::wstring installDir, packageCache;
} opt;

std::wstring g_installDir;
std::wstring AppsKey() { return update::AppsKey(pm::Root()); }

// ------------------------------------------------------------------ the payload: "PMPAYLD1", count, {len, path, size, bytes}...
struct Payload {
    const unsigned char* data = nullptr; size_t size = 0;
    Release list;                  // the signed list of the release Setup is of; a part it names and Setup has not inside is downloaded
    std::set<std::string> parts;   // the folders inside, one per part
    bool has(const char* folder) const { return parts.count(folder) != 0; }
    std::string pins;              // the parts' pin data (lists\pins.json): what they weigh
    bool load() {
        HRSRC r = FindResourceW(nullptr, L"PAYLOAD", RT_RCDATA);
        if (!r) return false;
        HGLOBAL h = LoadResource(nullptr, r);
        size = SizeofResource(nullptr, r);
        data = static_cast<const unsigned char*>(LockResource(h));
        if (!data || size < 12 || memcmp(data, "PMPAYLD1", 8) != 0) { data = nullptr; return false; }
        bool ok = each([&](const std::string& path, const unsigned char* p, uint64_t n) {
            if (const size_t at = path.find('\\'); at != std::string::npos) parts.insert(path.substr(0, at));
            if (path == "lists\\pins.json") pins.assign(reinterpret_cast<const char*>(p), size_t(n));
            std::string err;
            return path != install_root::kReleaseJsonA || ParseRelease(std::string(reinterpret_cast<const char*>(p), size_t(n)), list, err);
        });
        return ok && !list.release.empty();
    }
    template <class F> bool each(F f) const {
        size_t off = 8;
        uint32_t count; memcpy(&count, data + off, 4); off += 4;
        for (uint32_t i = 0; i < count; i++) {
            if (off + 4 > size) return false;
            uint32_t len; memcpy(&len, data + off, 4); off += 4;
            if (off + len + 8 > size) return false;
            std::string path(reinterpret_cast<const char*>(data + off), len); off += len;
            uint64_t n; memcpy(&n, data + off, 8); off += 8;
            if (off + n > size) return false;
            if (!f(path, data + off, n)) return false;
            off += size_t(n);
        }
        return true;
    }
    bool extract(const std::wstring& dir) const {
        return each([&](const std::string& path, const unsigned char* p, uint64_t n) {
            if (path.find("..") != std::string::npos || path.find(':') != std::string::npos) return false;
            std::wstring out = JoinPath(dir, Widen(path));
            return WriteFileBytes(out, std::string(reinterpret_cast<const char*>(p), size_t(n)));
        });
    }
} g_payload;
std::wstring SetupVersion() { return g_payload.data ? Widen(g_payload.list.release) : L"(developer build)"; }

// ------------------------------------------------------------------ what is on this PC
namespace pp = pm::players;   // every player from the players table: platform/os/player_files.h
// one entry per table row found here: its first hit and that file's version
struct Found { const pp::Row* row; std::wstring exe, version; };
std::vector<Found> DetectPlayers() {
    std::vector<Found> out;
    for (const pp::Row& r : pp::kRows) {
        if (strcmp(r.os, "win")) continue;
        const auto hits = pp::FindPlayerFiles(r);
        if (hits.empty()) continue;
        out.push_back({ &r, hits[0], pp::FileVersionOf(hits[0]) });
    }
    return out;
}
// the groups Setup shows: DirectShow players, the mpv family (mpv route, external-mpv hosts, libmpv hooks without a
// version floor), and the others (VLC, Plex, version-gated hosts, capture-only players)
enum class Group { Dshow, Mpv, Other };
Group GroupOf(const pp::Row& r) {
    const std::string route = r.route;
    if (route == "dshow") return Group::Dshow;
    if (!r.minVersion && (route == "mpv-vs" || route == "kodi" || route == "libmpv-hook")) return Group::Mpv;
    return Group::Other;
}
// dotted version >= floor (row.minVersion); an unknown version never is
bool VersionAtLeast(const std::wstring& v, const char* floor) {
    unsigned a[4]{}, b[4]{};
    if (swscanf_s(v.c_str(), L"%u.%u.%u.%u", &a[0], &a[1], &a[2], &a[3]) < 1) return false;
    sscanf_s(floor, "%u.%u.%u.%u", &b[0], &b[1], &b[2], &b[3]);
    return !std::lexicographical_compare(a, a + 4, b, b + 4);
}
// the row's name, plus "(needs X)" for each player it needs that is not here (Kodi and the shims need a plain mpv)
std::wstring Label(const Found& f, const std::vector<Found>& all, std::wstring* missing = nullptr) {
    std::wstring s = Widen(f.row->name);
    for (auto n = f.row->needs; n && *n; ++n)
        for (const pp::Row& r : pp::kRows)
            if (!strcmp(r.player, *n) && !strcmp(r.os, "win") && std::none_of(all.begin(), all.end(), [&](const Found& o) { return o.row == &r; })) {
                s += L" (needs " + Widen(r.name) + L")"; if (missing && missing->empty()) *missing = Widen(r.name);
            }
    return s;
}
// the log line of a group: every DirectShow row (found or not), or the mpv family found
std::wstring FoundLog(const std::vector<Found>& all, bool dshow) {
    std::wstring s;
    if (dshow) {
        for (const pp::Row& r : pp::kRows) {
            if (strcmp(r.os, "win") || GroupOf(r) != Group::Dshow) continue;
            auto f = std::find_if(all.begin(), all.end(), [&](const Found& o) { return o.row == &r; });
            s += (s.empty() ? L"" : L", ") + Widen(r.name) + L" " + (f == all.end() ? std::wstring(L"not found") : f->version + L" (" + f->exe + L")");
        }
        return L"players: " + s;
    }
    for (auto& f : all) if (GroupOf(*f.row) == Group::Mpv) s += (s.empty() ? L"" : L", ") + Label(f, all) + L" (" + f.exe + L")";
    return L"mpv-family players: " + (s.empty() ? std::wstring(L"none") : s) + (g_payload.has("vsplugin") ? L"" : L"; this setup has no mpv route component");
}
// what the parts weigh that the component engine loads for this card: every wanted one, or only those of ids; "" = not known (a developer build, a part
// that Windows itself brings). Each file from the address that costs least, as the engine takes it (logic/components/files.h Bring)
std::wstring PartsSize(const GpuAdapter& g, const std::vector<std::string>& ids = {}) {
    namespace pc = components;
    JValue pins; std::string err; uint64_t sum = 0;
    if (!JsonParse(g_payload.pins, pins, err) || pins.type != JValue::Object) return L"";
    pc::Facts f; f.vendor = g.vendor; f.device = g.device; f.name = g.name; f.arch = PcArch();
    for (const pc::Action& a : pc::PlanProvision(f, {}).want) {
        const pc::Item& it = pc::kCatalogue[a.row]; std::vector<pc::Pinned> files;
        if (pc::IsHosted(it) || (!ids.empty() && std::find(ids.begin(), ids.end(), it.id) == ids.end())) continue;
        if (!pc::Resolve(it, pins, files, f.arch).empty()) { if (ids.empty()) continue; return L""; }
        for (const pc::Pinned& p : files) if (p.copy.empty() && p.text.empty()) {
            uint64_t least = pc::Cost(p); for (const pc::Address& o : p.also) if (o.load) least = std::min(least, o.load);
            sum += least;
        }
    }
    return sum ? L"about " + HumanBytes(sum) : L"";
}
std::string InstalledVersion() { return InstalledRelease(g_installDir); }
bool IsInstalled() {
    if (DirExists(JoinPath(g_installDir, L"filter"))) return true;
    std::wstring loc = RegGetStr(HKEY_CURRENT_USER, AppsKey(), L"InstallLocation");
    return !loc.empty() && !_wcsicmp(loc.c_str(), g_installDir.c_str());
}

// ================================================================== the operation (worker thread)
enum { WM_APP_PROGRESS = WM_APP + 1, WM_APP_CANCEL, WM_APP_DONE };
HWND g_wnd = nullptr;
const HANDLE g_cancel = CreateEventW(nullptr, TRUE, FALSE, nullptr);   // the user stopped Setup while the parts load
std::atomic<bool> g_cancellable{ false };
struct Result { bool ok = false, cancelled = false, partly = false;   // partly: installed, but a part did not come; removed (ok), but something of it stays
    std::wstring message; };

void UiProgress(int pct, const std::wstring& text) {
    if (opt.quiet) { static int last = -10; if (pct >= last + 10 || pct == 100) { Log::Write(Format(L"%3d%% ", pct) + text); last = pct; } return; }
    PostMessageW(g_wnd, WM_APP_PROGRESS, WPARAM(pct), reinterpret_cast<LPARAM>(new std::wstring(text)));
}

// runs pushmpc-install.ps1 hidden; maps its 0..100 progress into [lo, hi]. Its lines are the log's: they hold paths and switches, no page shows them
int RunScript(const std::wstring& script, const std::wstring& args, int lo, int hi, std::map<std::string, std::string>* plan, std::wstring& failText) {
    std::wstring cmd = QuoteArg(PowerShellExe()) + L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + QuoteArg(script) + L" " + args +
                       L" -Machine -InstallDir " + QuoteArg(g_installDir);
    // S-ISO: a sandbox install changes nothing outside its own folder: no player entries (MPC-HC, MPC-BE, PotPlayer), no
    // mpv / VLC / Kodi routes, no Plex installer, Start menu entries in its own folder, no registration, task or settings
    if (opt.sandbox) {
        cmd += L" -NoMpcHc -NoMpcBe -NoPotPlayer -NoMpv -NoVlc -NoKodi -Capture Off -NoRegister -NoTask -KeepSettings";
        cmd += L" -StartMenu " + QuoteArg(JoinPath(g_installDir, L"start-menu"));   // never the real Start menu
        if (args.find(L"-PlexSwap") == std::wstring::npos) cmd += L" -PlexSwap No";
        if (args.find(L"-Pmml ") == std::wstring::npos) cmd += L" -Pmml No";   // its runtime would set the real MlRuntime value
    }
    if (opt.dryRun) cmd += L" -DryRun";
    if (opt.noExisting) cmd += L" -NoExisting";
    if (!opt.packageCache.empty()) cmd += L" -PackageCache " + QuoteArg(opt.packageCache);
    Log::Write(L"run " + cmd);
    return RunHidden(cmd, [&](const std::string& raw) {
        std::wstring line = Widen(raw);
        if (raw.rfind("@@progress|", 0) == 0) {
            int p = _wtoi(line.c_str() + 11);
            size_t bar = line.find(L'|', 11);
            UiProgress(lo + (hi - lo) * std::clamp(p, 0, 100) / 100, bar == std::wstring::npos ? L"" : line.substr(bar + 1));
            return;
        }
        if (raw.rfind("@@plan|", 0) == 0 && plan) {
            std::string kv = raw.substr(7); size_t e = kv.find('=');
            if (e != std::string::npos) (*plan)[kv.substr(0, e)] = kv.substr(e + 1);
            return;
        }
        if (raw.rfind("@@cancel|", 0) == 0) { g_cancellable = raw.back() == '1'; if (!opt.quiet) PostMessageW(g_wnd, WM_APP_CANCEL, 0, 0); return; }   // the parts load: Setup may be stopped
        if (raw.rfind("@@fail|", 0) == 0) { failText = line.substr(7); Log::Write(L"Error: " + failText); return; }
        if (raw.rfind("@@", 0) == 0) {
            size_t bar = line.find(L'|');
            std::wstring kind = line.substr(2, bar - 2), text = bar == std::wstring::npos ? L"" : line.substr(bar + 1);
            Log::Write(kind == L"warn" ? L"Note: " + text : kind == L"dry" ? L"[dry run] " + text : text);
            return;
        }
        if (!Trim(raw).empty()) Log::Write(line);
    }, g_cancel);
}

void WriteAppsEntry(const std::wstring& version) {
    std::wstring key = AppsKey(), setup = JoinPath(g_installDir, kSetupExe);
    RegSetStr(HKEY_CURRENT_USER, key, L"DisplayName", opt.sandbox ? PM_kProductName_W L" (sandbox test)" : PM_kProductName_W);
    RegSetStr(HKEY_CURRENT_USER, key, L"DisplayVersion", version);
    RegSetStr(HKEY_CURRENT_USER, key, L"Publisher", kPublisher);
    RegSetStr(HKEY_CURRENT_USER, key, L"DisplayIcon", setup + L",0");
    RegSetStr(HKEY_CURRENT_USER, key, L"InstallLocation", g_installDir);
    std::wstring extra = opt.sandbox ? L" --sandbox --install-dir " + QuoteArg(g_installDir) : L"";
    RegSetStr(HKEY_CURRENT_USER, key, L"UninstallString", QuoteArg(setup) + L" --uninstall" + extra);
    RegSetStr(HKEY_CURRENT_USER, key, L"QuietUninstallString", QuoteArg(setup) + L" --uninstall --quiet" + extra);
    RegSetStr(HKEY_CURRENT_USER, key, L"ModifyPath", QuoteArg(setup) + extra);
    RegSetStr(HKEY_CURRENT_USER, key, L"URLInfoAbout", kRepoUrl);
    RegSetStr(HKEY_CURRENT_USER, key, L"HelpLink", std::wstring(kRepoUrl) + L"/blob/main/docs/user-guide.md");
    RegSetStr(HKEY_CURRENT_USER, key, L"URLUpdateInfo", std::wstring(kRepoUrl) + L"/releases");
    SYSTEMTIME st; GetLocalTime(&st);
    RegSetStr(HKEY_CURRENT_USER, key, L"InstallDate", Format(L"%04u%02u%02u", st.wYear, st.wMonth, st.wDay));
    RegSetDword(HKEY_CURRENT_USER, key, L"EstimatedSize", DWORD(TreeSize(g_installDir) / 1024));
    RegSetDword(HKEY_CURRENT_USER, key, L"NoRepair", 1);
    RegSetDword(HKEY_CURRENT_USER, key, L"NoModify", 0);
    Log::Write(L"Windows Apps entry written (" + key + L")");
}

// the updater's logon task \PushMPC\Apply pending update exists only while automatic updates are on: after every write
// of Update\Enabled, "PushMpcUpdater.exe --sync-task" registers or removes it (never in a sandbox or a dry run)
void SyncUpdateTask() {
    if (opt.sandbox || opt.dryRun) return;
    std::wstring upd = JoinPath(g_installDir, kUpdaterExe);
    if (!FileExists(upd)) return;
    int rc = RunHidden(QuoteArg(upd) + L" --sync-task --install-dir " + QuoteArg(g_installDir), nullptr);
    Log::Writef(L"updater --sync-task -> %d (automatic updates %s)", rc, RegGetDword(HKEY_CURRENT_USER, UpdateKeyDefault(), L"Enabled", 1) ? L"on" : L"off");
}

// what this install has and has not, as a user reads it: from the parts' records and from each player found here, not from what the script said.
// absent = the parts that should be here and did not come, as the script names them: ids, or a word of its own when it knows no more
std::wstring Outcome(const std::string& absent) {
    namespace pc = components;
    const auto names = [](const std::vector<std::string>& l) { std::wstring t; for (const std::string& n : l) t += (t.empty() ? L"" : L", ") + Widen(n); return t; };
    std::vector<std::string> in, out, parts, left, late;
    for (const pp::On& x : pp::All(pp::WinPc(), g_installDir, pc::kThisOs)) if (x.s.state != pp::State::Absent) (x.s.state == pp::State::Connected ? in : out).push_back(x.r->name);
    const pc::State records = pc::Load(g_installDir);
    std::istringstream words(absent); std::set<std::string> gone;
    for (std::string w; std::getline(words, w, ',');) if (const std::string id = Trim(w); !id.empty() && gone.insert(id).second) {
        const int i = pc::CatalogueIndex(id, pc::kThisOs, PcArch()); late.push_back(i < 0 ? id : pc::kCatalogue[i].name);
    }
    for (int i = 0; i < int(std::size(pc::kCatalogue)); i++) {
        const pc::Item& it = pc::kCatalogue[i]; const auto r = records.find(it.id);
        if (pc::CatalogueIndex(it.id, pc::kThisOs, PcArch()) != i || !strcmp(it.source, "release")) continue;
        if (gone.count(it.id) || r == records.end() || it.provision == pc::Provision::Dependency) continue;   // a part only other parts need has no line of its own
        else if (r->second.status == pc::Status::Installed) parts.push_back(it.name);
        else if (r->second.status == pc::Status::Removed && r->second.by == pc::By::User) left.push_back(it.name);
    }
    std::wstring yes, no;
    const auto line = [&](std::wstring& to, const wchar_t* before, const std::vector<std::string>& l, const wchar_t* after = L"") { if (!l.empty()) to += std::wstring(L"\r\n- ") + before + names(l) + after; };
    line(yes, L"Players: ", in); line(yes, L"Parts: ", parts);
    line(no, L"Players: ", out, L". The " PM_kProductName_W L" app adds them, or says what they need.");
    line(no, L"Could not be installed: ", late, L". Choose Repair to try again."); line(no, L"Left out, as you chose: ", left);
    return (yes.empty() ? L"" : L"\r\n\r\nSet up:" + yes) + (no.empty() ? L"" : L"\r\n\r\nNot set up:" + no);
}

// why the script stopped, for a page: its own sentence, unless that names a path; the log has it whole
std::wstring Why(const std::wstring& fail, int rc) { Log::Writef(L"the script ended with exit code %d", rc); return (fail.empty() || fail.find(L'\\') != std::wstring::npos ? L"." : L": " + fail) + L"\r\nThe log has the details."; }

std::wstring ScratchDir() { return JoinPath(TempDir(), Format(PM_kProductName_W L"-Setup-%lu", GetCurrentProcessId())); }
std::wstring PartArgs();   // the welcome page's boxes of optional parts as the installer script's switches
// PushMPC's own mpv (a separate download): on by default, installed when an mpv-family player is here (-MpvBuild Auto),
// and then the libmpv of mpv.net, MPC-QT, Jellyfin Desktop, Stremio; unchecked: -MpvBuild No
std::atomic<bool> g_mpvBuild{ true };
// --mpv-build (scripted installs): PushMPC's own mpv even when no mpv-family player is here (-MpvBuild Yes)
std::atomic<bool> g_mpvBuildForce{ false };

Result DoInstall(Op op, bool autoUpdates) {
    Result res;
    const std::wstring stage = ScratchDir();
    RemoveTree(stage);
    // the components: the payload, or for a repair of a newer installed version, a copy of the installed ones
    std::string installed = InstalledVersion();
    bool fromInstalled = op == Op::Repair && !installed.empty() && (!g_payload.data || CompareVersions(installed, g_payload.list.release) > 0);
    UiProgress(1, L"Preparing");
    if (fromInstalled) {
        Log::Write(L"Repairing the installed version " + Widen(installed) + L" (newer than this setup's " + Widen(g_payload.list.release) + L")");
        for (const components::Row& r : components::kRows) {
            const std::wstring src = JoinPath(g_installDir, Widen(r.folder));
            if (r.kind != components::Kind::Built || r.install == components::Install::IfPresent) continue;   // a player's part: its step takes the installed one
            if (r.install == components::Install::WithRelease && !DirExists(src)) continue;
            const std::wstring bad = CheckManifestFiles(src, ReadManifest(src), true);
            if (!bad.empty()) { Log::Write(Widen(r.id) + L": " + bad); res.message = L"The installed " + Widen(r.id) + L" is damaged. Use Update, or uninstall and install again with the newest setup."; return res; }
            CopyTree(src, JoinPath(stage, Widen(r.folder)));
        }
        for (const wchar_t* f : { install_root::kReleaseJson, install_root::kReleaseJsonSig }) CopyFileW(JoinPath(g_installDir, f).c_str(), JoinPath(stage, f).c_str(), FALSE);
    } else {
        if (!g_payload.data) { res.message = L"This setup has no " PM_kProductName_W L" files inside (a developer build): use a release's " + std::wstring(names::kSetupBuildExe) + L"."; return res; }
        if (!g_payload.extract(stage)) { Log::Write(L"not unpacked to " + stage); res.message = L"The files inside setup could not be unpacked. Is there room on the drive?"; return res; }
    }
    const std::wstring script = JoinPath(stage, install_root::kSetupScript);
    UiProgress(3, L"Installing");
    std::wstring fail;
    std::map<std::string, std::string> done;   // absent = chosen parts that could not be brought: everything else is installed, so Setup finishes, and says so
    const int rc = RunScript(script, L"install -StageDir " + QuoteArg(stage) + PartArgs() +
                   (opt.sandbox || !g_mpvBuild ? L" -MpvBuild No" : g_mpvBuildForce ? L" -MpvBuild Yes" : L""), 3, 98, &done, fail);
    g_cancellable = false;
    if (WaitForSingleObject(g_cancel, 0) == WAIT_OBJECT_0) { res.cancelled = true; res.message = L"Setup was cancelled. What is downloaded is kept: run setup again to go on."; RemoveTree(stage); return res; }
    if (rc != 0 && done["absent"].empty()) { res.message = L"The installation failed" + Why(fail, rc) + L"\r\nNothing of an earlier " PM_kProductName_W L" was removed."; RemoveTree(stage); return res; }
    if (!opt.dryRun) {
        // maintenance copy, Apps entry, update setting
        std::wstring self = ModulePath(), copy = JoinPath(g_installDir, kSetupExe);
        if (_wcsicmp(self.c_str(), copy.c_str()) != 0) {
            if (CopyFileW(self.c_str(), copy.c_str(), FALSE)) Log::Write(L"Setup kept as " + copy + L" (Repair, Update, Uninstall)");
            else Log::Write(L"Note: could not keep setup in the install folder: " + ErrorText(GetLastError()));
        }
        std::string v = InstalledVersion();
        WriteAppsEntry(Widen(v));
        // always written: the wizard's checkbox, or with --quiet the current value (absent = on). A quiet install thus
        // leaves the same Update\Enabled as the default checkbox, and a repair keeps the user's choice.
        RegSetDword(HKEY_CURRENT_USER, UpdateKeyDefault(), L"Enabled", autoUpdates ? 1 : 0);
        SyncUpdateTask();
        RegSetStr(HKEY_CURRENT_USER, UpdateKeyDefault(), L"InstalledVersion", Widen(v));
        res.message = PM_kProductName_W L" " + Widen(v) + L" is installed." + Outcome(done["absent"]) + (done["later"].empty() ? L"" : L"\r\n\r\n" + Widen(done["later"]));
        // capture mode (pushmpc-capture.ps1 enable) was switched on for players without a native route
        if (FileExists(JoinPath(g_installDir, L"capture\\capture.json")))
            res.message += L"\r\n\r\nFor your other players, open " PM_kCaptureName_W L" from the Start menu. It is slightly delayed "
                           L"and copy-protected video stays black.";
    } else res.message = L"Dry run finished: nothing was changed.";
    RemoveTree(stage);
    UiProgress(100, L"Done");
    res.ok = done["absent"].empty(); res.partly = !res.ok;
    return res;
}

Result DoUpdate() {
    Result res;
    std::wstring upd = JoinPath(g_installDir, kUpdaterExe);
    if (!FileExists(upd)) upd = JoinPath(JoinPath(g_installDir, install_root::kAppPart), kUpdaterExe);
    if (!FileExists(upd)) { res.message = L"The updater is missing: use Repair first."; return res; }
    std::wstring base = QuoteArg(upd) + L" --machine --install-dir " + QuoteArg(g_installDir) + (opt.sandbox ? L" --no-register" : L"");
    if (opt.dryRun) {   // even the updater's --check records LastCheck / Status and writes its log: a dry run runs nothing
        Log::Write(L"[dry run] would run " + base + L" --download --force, then --apply");
        res.ok = true; res.message = L"Dry run finished: nothing was changed.";
        UiProgress(100, L"Done");
        return res;
    }
    // the maintenance page wrote Update\Enabled: the logon task follows it (this path never runs the installer script)
    SyncUpdateTask();
    std::wstring status, message, late;   // late: what could not be fetched; the rest of the update goes on
    auto onLine = [&](const std::string& raw) {
        std::wstring l = Widen(raw);
        if (raw.rfind("@@progress|", 0) == 0) { size_t b = l.find(L'|', 11); UiProgress(_wtoi(l.c_str() + 11), b == std::wstring::npos ? L"" : l.substr(b + 1)); }
        else if (raw.rfind("@@status|", 0) == 0) { size_t b = l.find(L'|', 9); status = l.substr(9, b - 9); message = b == std::wstring::npos ? L"" : l.substr(b + 1); Log::Write(message); }
        else if (raw.rfind("@@late|", 0) == 0) late = l.substr(l.find(L'|') + 1);
        else if (raw.rfind("@@info|", 0) == 0) Log::Write(l.substr(7));
        else if (!Trim(raw).empty()) Log::Write(l);
    };
    UiProgress(1, L"Checking for updates");
    int rc = RunHidden(base + L" --download --force", onLine);
    if (rc != 0 && (late.empty() || status != L"Downloaded")) { res.message = message.empty() ? Format(L"The update failed (exit %d).", rc) : message; return res; }
    if (status == L"UpToDate") { res.ok = true; res.message = message; UiProgress(100, L"Up to date"); return res; }
    rc = RunHidden(base + L" --apply", onLine);
    res.ok = (rc == 0 || rc == update::kCardExit) && late.empty();   // it waits for the graphics card and goes on by itself: nothing more to do here
    res.message = message + (late.empty() ? L"" : L"\r\n" + late);
    if (rc == 2 && !RegGetStr(HKEY_CURRENT_USER, UpdateKeyDefault(), L"WaitsFor").empty()) res.message += RegGetDword(HKEY_CURRENT_USER, UpdateKeyDefault(), L"Enabled", 1)
        ? L"\r\nClose MPC-HC (or MPC-BE), then run Update again (or it installs at your next sign-in)."
        : L"\r\nClose MPC-HC (or MPC-BE), then run Update again.";
    if (res.ok) UiProgress(100, rc ? L"Ready" : L"Updated");
    return res;
}

Result DoUninstall() {
    Result res;
    std::wstring script = JoinPath(g_installDir, install_root::kSetupScript);
    std::wstring stage; std::map<std::string, std::string> said;   // stays = what could not be removed, a sentence
    if (!FileExists(script) && g_payload.data) {   // the installed script is gone: use the one inside setup
        stage = ScratchDir(); RemoveTree(stage);
        g_payload.extract(stage);
        script = JoinPath(stage, install_root::kSetupScript);
    }
    if (FileExists(script)) {
        std::wstring fail;
        int rc = RunScript(script, L"uninstall", 2, 90, &said, fail);
        if (!stage.empty()) RemoveTree(stage);
        if (rc != 0) { res.message = L"Uninstall did not finish" + Why(fail, rc); return res; }
    } else Log::Write(L"No installer script found: removing the setup entry only.");
    if (opt.dryRun) { res.ok = true; res.message = L"Dry run finished: nothing was changed."; return res; }
    RegDeleteTreeKey(HKEY_CURRENT_USER, AppsKey());
    Log::Write(L"Windows Apps entry removed");
    // this exe may be the maintenance copy inside the install folder: delete it once it has exited
    std::wstring self = ModulePath(), copy = JoinPath(g_installDir, kSetupExe);
    if (_wcsicmp(self.c_str(), copy.c_str()) == 0) {
        std::wstring cmd = QuoteArg(SystemExe(L"cmd.exe")) + L" " + RemoveBehind(copy);
        STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, TempDir().c_str(), &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    } else DeleteFileW(copy.c_str());
    UiProgress(100, L"Removed");
    res.ok = true;
    res.partly = !said["stays"].empty();
    res.message = PM_kProductName_W L" was removed" + (res.partly ? L", but not all of it. " + Widen(said["stays"]) + L"\r\n\r\n" : std::wstring(L". ")) + L"MPC-HC and MPC-BE play as before; your logs are kept.";
    return res;
}

// the uninstall's too (it keeps logs\); a dry run leaves the install folder alone: its log goes to %TEMP%
std::wstring LogFile() { return opt.dryRun ? JoinPath(TempDir(), PM_kProductName_W L"-Setup-dry-run.log") : JoinPath(JoinPath(g_installDir, L"logs"), L"setup.log"); }
Result RunOp(Op op, bool autoUpdates) {
    Log::Open(LogFile());
    Log::Writef(PM_kProductName_W L" setup %s: %s, install folder %s%s%s", SetupVersion().c_str(),
                op == Op::Install ? L"install" : op == Op::Repair ? L"repair" : op == Op::Update ? L"update" : L"uninstall", g_installDir.c_str(),
                opt.sandbox ? L" (sandbox)" : L"", opt.dryRun ? L" (dry run)" : L"");
    {   // round 2: which players are here (the script adds PushMPC to each one found)
        const auto found = DetectPlayers();
        Log::Write(FoundLog(found, true));
        Log::Write(FoundLog(found, false));
    }
    Result r;
    try {
        switch (op) {
        case Op::Install: case Op::Repair: r = DoInstall(op, autoUpdates); break;
        case Op::Update: r = DoUpdate(); break;
        case Op::Uninstall: r = DoUninstall(); break;
        }
    } catch (...) { r.message = L"Unexpected error."; }
    Log::Write((r.ok ? L"OK: " : r.cancelled ? L"CANCELLED: " : L"FAILED: ") + r.message);
    return r;
}

// ================================================================== the players whose settings change must be closed
// (the players table's rows Setup closes, Row::close; FindPlayerProcesses looks for the same rows' process names)
std::wstring ClosedPlayerNames() {
    std::vector<std::wstring> n;
    for (const pp::Row& r : pp::kRows) if (r.close) n.push_back(Widen(r.name));   // r.close: the row's close names (nullptr = none)
    std::wstring s;
    for (size_t i = 0; i < n.size(); i++) s += (i ? (i + 1 == n.size() ? L" or " : L", ") : L"") + n[i];
    return s;
}
bool EnsurePlayersClosed(HWND owner) {
    if (opt.sandbox || opt.dryRun) return true;   // no player's settings are touched then
    while (!FindPlayerProcesses().empty()) {
        if (opt.quiet) { Log::Write(ClosedPlayerNames() + L" is running: closing it"); if (ClosePlayersGracefully(20000)) return true; Log::Write(L"the player did not close"); return false; }
        int a = MessageBoxW(owner, (ClosedPlayerNames() + L" is running. It must be closed during setup, because it saves its settings when it closes.\r\n\r\n"
                                   L"Close it now? Anything playing stops; the player keeps your position if \"Remember file position\" is on.").c_str(),
                            PM_kProductName_W L" setup", MB_OKCANCEL | MB_ICONINFORMATION);
        if (a != IDOK) return false;
        if (ClosePlayersGracefully(15000)) return true;
        if (MessageBoxW(owner, L"The player is still running (it may be asking something). Close it yourself, then click Retry.", PM_kProductName_W L" setup",
                        MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY) return false;
    }
    return true;
}

// ================================================================== the wizard
enum Page { PWelcome, PMaintenance, PLicence, PProgress, PFinish };
enum Ctl {
    IDC_TITLE = 100, IDC_SUBTITLE, IDC_BODY, IDC_WARN, IDC_AUTOUPD, IDC_LICENCE, IDC_ACCEPT, IDC_R_REPAIR, IDC_R_UPDATE, IDC_R_UNINSTALL,
    IDC_PROGRESS, IDC_STATUS, IDC_BACK, IDC_NEXT, IDC_CANCEL, IDC_LINK, IDC_PMML, IDC_PLEX, IDC_MPVBUILD, IDC_OPENAPP
};
HFONT g_font = nullptr, g_titleFont = nullptr, g_boldFont = nullptr;
int g_dpi = 96;
int S(int v) { return MulDiv(v, g_dpi, 96); }
Page g_page = PWelcome;
Op g_op = Op::Install;
bool g_busy = false, g_done = false, g_installed = false;
Result g_result;
std::vector<Found> g_found;
GpuAdapter g_gpu;
bool NoPlayerFound() { return g_found.empty(); }
// PushFlow's runtime pmml installs for this GPU (schema/gpu.json pmmlEp) and its download size (ONNX Runtime plus the EP), or empty when
// PushFlow stays on DirectML or the size is not known here (Windows fetches AMD's EP itself)
std::string PmmlEp() { return components::FactOf({ g_gpu.vendor, g_gpu.device, g_gpu.name }, "pmmlEp"); }
std::wstring PmmlOffer() {
    const std::string ep = PmmlEp();
    return ep.empty() ? L"" : PartsSize(g_gpu, { "onnxruntime", "pmml-" + ep });
}
bool PlexFound() { return std::any_of(g_found.begin(), g_found.end(), [](const Found& f) { return !strcmp(f.row->route, "plex"); }); }
// the welcome page's list of the players found, one line each, grouped as GroupOf; the sentences that are not in the
// players table (what Setup does for each DirectShow player, per route for the others) stay here
std::wstring FoundText() {
    const wchar_t* cap = L"capture mode (works with any player; slightly delayed, copy-protected video stays black)";
    std::wstring w;
    auto line = [&](const std::wstring& s) { w += (w.empty() ? L"" : L"\r\n") + s; };
    for (Group g : { Group::Dshow, Group::Mpv, Group::Other }) for (auto& f : g_found) {
        if (GroupOf(*f.row) != g) continue;
        const std::string id = f.row->player, route = f.row->route;
        const std::wstring name = Widen(f.row->name);
        if (g == Group::Dshow)
            line(name + L" " + f.version + L" found"
                 + (id == "mpc-be" ? L" (" PM_kProductName_W L" is added to it and its video decoder is set to D3D11 copy-back)"
                  : id == "potplayer" ? L" (" PM_kProductName_W L" is added to its filter list; choose MPC Video Renderer and a copy-back decoder in PotPlayer)" : L""));
        else if (g == Group::Mpv) {
            std::wstring missing; const std::wstring label = Label(f, g_found, &missing);
            line(label + L" found (" + (!missing.empty() ? L"install " + missing + L" first, then run setup again"
                 : !g_payload.has("vsplugin") ? std::wstring(L"not supported by this release yet")
                 : std::wstring(L"preview: " PM_kProductName_W L" is added through VapourSynth once its runtime is installed")) + L")");
        } else if (route == "vlc") line(name + L" found: " + (g_payload.has("vlc") ? L"the " PM_kProductName_W L" add-on for VLC" : cap));
        else if (route == "plex") line(name + L" found: smoother motion inside Plex (tested Plex versions; others: capture mode)");
        else if (f.row->minVersion && VersionAtLeast(f.version, f.row->minVersion)) line(name + L" found: set up automatically");
        else if (f.row->minVersion) line(name + L" found: " + cap + L"; " + name + L" " + Widen(f.row->minVersion) + L" or newer gets the built-in route"
                                         + (f.version.empty() ? L"" : L" (this is " + f.version + L")"));
        else line(name + L" found: " + cap);
    }
    return w;
}
// The optional parts the welcome page offers, a box each, on by default. A part the user removed earlier (the component store's record) starts
// off and is left alone; ticked there, it is asked for again. part = its catalogue row; arg = the installer script's switch, its no and its yes.
enum class Pick { Default, No, Yes };   // Default = the script decides, as the record says
struct PartBox {
    int id; const wchar_t *text, *arg, *no, *yes; std::string (*part)();
    std::atomic<Pick> pick{ Pick::Default };
    bool Removed() const { const components::State s = components::Load(g_installDir); const auto r = s.find(part()); return r != s.end() && r->second.status == components::Status::Removed && r->second.by == components::By::User; }
    void Set(bool on) { const bool was = !Removed(); pick = on == was ? Pick::Default : on ? Pick::Yes : Pick::No; }
};
PartBox g_parts[] = {
    // PushFlow's runtime for this GPU (pmml: TensorRT-RTX on RTX, OpenVINO on Intel)
    { IDC_PMML, L"Download faster AI frame generation for this graphics card", L" -Pmml ", L"No", L"Yes", [] { return "pmml-" + PmmlEp(); } },
    // frame generation inside Plex (the proxy avfilter-8.dll, or the VapourSynth-enabled libmpv when the proxy fails its self-test)
    { IDC_PLEX, L"Give Plex smoother motion (changes Plex's folder, undone on uninstall; asks for administrator permission)", L" -PlexSwap ", L"No", L"Yes", [] { return std::string("plexnative"); } },
};
// a sandbox gets no yes: RunScript's own no for Plex and the PushFlow runtime stands
std::wstring PartArgs() { std::wstring a; for (const PartBox& b : g_parts) if (b.pick == Pick::No || (b.pick == Pick::Yes && !opt.sandbox)) a += std::wstring(b.arg) + (b.pick == Pick::No ? b.no : b.yes); return a; }
HBRUSH g_white = nullptr;

// the app this run set up (scripts/release-components.txt: beside the filter), offered on the last page; "" = none to offer
std::wstring AppToOpen() {
    const std::wstring exe = JoinPath(JoinPath(g_installDir, L"filter"), PM_kAppExeWin_W);
    return g_result.ok && g_op != Op::Uninstall && !opt.sandbox && !opt.dryRun && FileExists(exe) ? exe : std::wstring();
}

HWND C(int id) { return GetDlgItem(g_wnd, id); }
void SetText(int id, const std::wstring& t) { SetWindowTextW(C(id), t.c_str()); }
void Show(int id, bool on) { ShowWindow(C(id), on ? SW_SHOW : SW_HIDE); }

std::wstring Licence() { return std::wstring(
    PM_kProductName_W L" is free software under the GNU General Public License, version 3 or later (GPL-3.0-or-later). You may use, "
    L"study, share and change it under that licence. It comes with no warranty. Full text: https://www.gnu.org/licenses/gpl-3.0.html\r\n"
    L"Source code: ") + kRepoUrl + L"\r\n\r\n"
    L"Credits\r\n"
    L"- PushFPS by DosukaSOL and contributors (GPL-3.0): " PM_kProductName_W L"'s processing core is built from PushFPS's source with a small patch set.\r\n"
    L"- Veyra by Likely7 (GPL-3.0), which PushFPS is a modified version of.\r\n"
    L"- MPC Video Renderer and MPC-HC's DirectShow base classes (GPL).\r\n"
    L"- FFmpeg (LGPL / GPL), from Veyra's release.\r\n"
    L"- PushFlow: ONNX Runtime and DirectML (MIT, Microsoft), RIFE models (MIT), from PushFPS's release.\r\n\r\n"
    L"The makers' components\r\n"
    PM_kProductName_W L" does not ship NVIDIA's, AMD's or Intel's files. Setup downloads the ones your graphics card can use from the addresses of "
    L"their makers and of the projects that publish them (NVIDIA, AMD, Intel, Microsoft, Veyra, PushFPS and others) and checks each file's pinned "
    L"SHA-256 and its maker's signature. They are used under their makers' licences, which are installed with them. "
    L"Community-modified NVIDIA files (unlocks for older RTX cards) are installed too, as PushFPS's installer does; "
    L"they are outside NVIDIA's terms, and you can take them out again in the " PM_kProductName_W L" app.\r\n\r\n"
    L"By installing you accept these licences, including NVIDIA's licences for its components."; }

void Layout();
void ShowPage(Page p) {
    g_page = p;
    for (int id = IDC_BODY; id <= IDC_STATUS; id++) Show(id, false);
    for (int id = IDC_LINK; id <= IDC_OPENAPP; id++) Show(id, false);   // F-SU1: the welcome page's offers too
    Show(IDC_BACK, p == PLicence || (p == PWelcome && false));
    EnableWindow(C(IDC_BACK), TRUE);
    EnableWindow(C(IDC_NEXT), TRUE);
    EnableWindow(C(IDC_CANCEL), TRUE);
    SetText(IDC_CANCEL, L"Cancel");
    const std::wstring ver = SetupVersion();
    switch (p) {
    case PWelcome: {
        SetText(IDC_TITLE, L"Welcome to " PM_kProductName_W L" setup");
        SetText(IDC_SUBTITLE, PM_kProductName_W L" " + ver + L" for your video players");
        const std::wstring size = PartsSize(g_gpu);
        std::wstring body =
            PM_kProductName_W L" makes video in your player smoother and sharper: more frames for fluid motion, AI upscaling to your screen, "
            L"cleaner low-quality video and SDR to HDR, all on your graphics card. Setup finds your players and your graphics card "
            L"and sets everything up for you.\r\n\r\n"
            L"Works with MPC-HC, MPC-BE, PotPlayer, mpv, mpv.net, SMPlayer, MPC-QT, VLC, Kodi, Stremio, Plex and Jellyfin. "
            L"Other players: capture mode.\r\n\r\n"
            L"Installs for your Windows account only (no administrator rights needed) into " + g_installDir + L". The first install "
            L"downloads " + (size.empty() ? L"the parts" : size) + L" for your graphics card, unless an installed PushFPS or Veyra already has the same files.\r\n\r\n"
            L"Graphics card: " + (g_gpu.name.empty() ? L"not detected" : g_gpu.name);
        SetText(IDC_BODY, body); Show(IDC_BODY, true);
        if (NoPlayerFound()) {
            SetText(IDC_WARN, L"No supported player was found. Install one first (MPC-HC: github.com/clsid2/mpc-hc/releases, or mpv, VLC, Kodi), "
                              L"or continue and run setup again later: it sets up every player it finds then.");
        } else {
            SetText(IDC_WARN, FoundText());
        }
        Show(IDC_WARN, true);
        Show(IDC_AUTOUPD, true);
        if (!PmmlOffer().empty()) SetText(IDC_PMML, L"Download faster AI frame generation for this graphics card (" + PmmlOffer() + L")");
        Show(IDC_PMML, !PmmlOffer().empty());
        Show(IDC_PLEX, PlexFound());
        Show(IDC_MPVBUILD, g_payload.list.find("mpv-build") != nullptr);
        SetText(IDC_NEXT, L"Next");
        break;
    }
    case PMaintenance: {
        std::string iv = InstalledVersion();
        SetText(IDC_TITLE, PM_kProductName_W L" is installed");
        SetText(IDC_SUBTITLE, L"Version " + (iv.empty() ? std::wstring(L"unknown") : Widen(iv)) + L" in " + g_installDir);
        SetText(IDC_BODY, L"What would you like to do?"); Show(IDC_BODY, true);
        bool newer = g_payload.data && (iv.empty() || CompareVersions(g_payload.list.release, iv) > 0);
        SetText(IDC_R_REPAIR, newer ? L"Install version " + ver + L" from this setup" : L"Repair: check and reinstall the files, the registration and the player entries");
        SetText(IDC_R_UPDATE, L"Update: download and install the newest release");
        SetText(IDC_R_UNINSTALL, L"Uninstall: remove " PM_kProductName_W L" and put the players' settings back");
        for (int id : { IDC_R_REPAIR, IDC_R_UPDATE, IDC_R_UNINSTALL }) Show(id, true);
        Show(IDC_AUTOUPD, true);
        SetText(IDC_NEXT, L"Next");
        break;
    }
    case PLicence:
        SetText(IDC_TITLE, L"Licence and credits");
        SetText(IDC_SUBTITLE, L"Please read the terms before installing");
        Show(IDC_LICENCE, true); Show(IDC_ACCEPT, true);
        SetText(IDC_NEXT, L"Install");
        EnableWindow(C(IDC_NEXT), Button_GetCheck(C(IDC_ACCEPT)) == BST_CHECKED);
        break;
    case PProgress:
        SetText(IDC_TITLE, g_op == Op::Uninstall ? L"Removing " PM_kProductName_W : g_op == Op::Update ? L"Updating " PM_kProductName_W : L"Installing " PM_kProductName_W);
        SetText(IDC_SUBTITLE, L"This takes a few minutes when the parts are downloaded");
        Show(IDC_PROGRESS, true); Show(IDC_STATUS, true);
        SetText(IDC_NEXT, L"Next"); EnableWindow(C(IDC_NEXT), FALSE);
        EnableWindow(C(IDC_CANCEL), FALSE);
        break;
    case PFinish:
        SetText(IDC_TITLE, g_result.ok ? (g_op != Op::Uninstall ? PM_kProductName_W L" is ready" : g_result.partly ? PM_kProductName_W L" was removed, but not all of it" : PM_kProductName_W L" was removed") : g_result.cancelled ? L"Setup was cancelled" : g_result.partly ? PM_kProductName_W L" is installed, a part is missing" : L"Setup did not finish");
        SetText(IDC_SUBTITLE, g_result.ok ? L"" : L"Details are in the log");
        {
            std::wstring body = g_result.message;
            if (g_result.ok && g_op != Op::Uninstall)
                body += L"\r\n\r\nOpen a video in your player: " PM_kProductName_W L" starts by itself, with Auto for everything. You can change that in the " PM_kProductName_W L" app; "
                        L"MPC-HC and MPC-BE also have the settings under Play > Filters > " PM_kFilterName_W L".\r\n\r\nUpdates, repair and uninstall: Windows Settings > Apps > Installed apps > " PM_kProductName_W L".";
            SetText(IDC_BODY, body);
        }
        Show(IDC_BODY, true); Show(IDC_LINK, true); Show(IDC_OPENAPP, !AppToOpen().empty());
        Button_SetCheck(C(IDC_OPENAPP), g_op == Op::Install ? BST_CHECKED : BST_UNCHECKED);
        SetText(IDC_NEXT, L"Finish"); EnableWindow(C(IDC_NEXT), TRUE);
        Show(IDC_CANCEL, false);
        break;
    }
    Layout();
}

// the height a static's text takes when wrapped at width w (its own font)
int TextHeight(int id, int w) {
    HWND h = C(id);
    std::wstring t(size_t(GetWindowTextLengthW(h)) + 1, L' ');
    t.resize(size_t(GetWindowTextW(h, t.data(), int(t.size()))));
    HDC dc = GetDC(h);
    HGDIOBJ old = SelectObject(dc, reinterpret_cast<HGDIOBJ>(SendMessageW(h, WM_GETFONT, 0, 0)));
    RECT r = { 0, 0, w, 0 };
    DrawTextW(dc, t.c_str(), int(t.size()), &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, old);
    ReleaseDC(h, dc);
    return r.bottom + S(4);
}

void Layout() {
    RECT rc; GetClientRect(g_wnd, &rc);
    int W = rc.right, H = rc.bottom, m = S(24), top = S(84);
    MoveWindow(C(IDC_TITLE), m, S(14), W - 2 * m, S(28), TRUE);
    MoveWindow(C(IDC_SUBTITLE), m, S(44), W - 2 * m, S(20), TRUE);
    const int by = H - S(44), end = W - S(108);   // the place at the right edge: Cancel's, on the last page (which hides it) Finish's
    MoveWindow(C(IDC_BACK), W - S(300), by, S(88), S(28), TRUE);
    MoveWindow(C(IDC_NEXT), g_page == PFinish ? end : W - S(204), by, S(88), S(28), TRUE);
    MoveWindow(C(IDC_CANCEL), end, by, S(88), S(28), TRUE);
    MoveWindow(C(IDC_LINK), m, by + S(6), W - S(332), S(20), TRUE);
    int ch = by - S(16) - top;
    switch (g_page) {
    case PWelcome: {
        // F-SU2: laid out from the text's own height at this DPI (the body was a fixed S(178) and lost its last line at
        // 200 %), then the shown offers one under another (hidden ones leave no gap); the player list gets the rest
        const int w = W - 2 * m;
        std::vector<int> boxes;
        for (int id : { IDC_AUTOUPD, IDC_PMML, IDC_PLEX, IDC_MPVBUILD }) if (GetWindowLongW(C(id), GWL_STYLE) & WS_VISIBLE) boxes.push_back(id);
        const int boxesH = int(boxes.size()) * S(22);
        int y = top;
        const int bodyH = TextHeight(IDC_BODY, w);
        MoveWindow(C(IDC_BODY), m, y, w, bodyH, TRUE);
        y += bodyH + S(8);
        const int warnH = std::max(S(20), std::min(TextHeight(IDC_WARN, w), ch - (y - top) - boxesH - S(8)));
        MoveWindow(C(IDC_WARN), m, y, w, warnH, TRUE);
        y += warnH + S(8);
        for (int id : boxes) { MoveWindow(C(id), m, y, w, S(22), TRUE); y += S(22); }
        break;
    }
    case PMaintenance:
        MoveWindow(C(IDC_BODY), m, top, W - 2 * m, S(22), TRUE);
        MoveWindow(C(IDC_R_REPAIR), m + S(8), top + S(34), W - 2 * m, S(22), TRUE);
        MoveWindow(C(IDC_R_UPDATE), m + S(8), top + S(62), W - 2 * m, S(22), TRUE);
        MoveWindow(C(IDC_R_UNINSTALL), m + S(8), top + S(90), W - 2 * m, S(22), TRUE);
        MoveWindow(C(IDC_AUTOUPD), m, top + S(136), W - 2 * m, S(22), TRUE);
        break;
    case PLicence:
        MoveWindow(C(IDC_LICENCE), m, top, W - 2 * m, ch - S(30), TRUE);
        MoveWindow(C(IDC_ACCEPT), m, top + ch - S(24), W - 2 * m, S(22), TRUE);
        break;
    case PProgress:
        MoveWindow(C(IDC_STATUS), m, top, W - 2 * m, S(20), TRUE);
        MoveWindow(C(IDC_PROGRESS), m, top + S(24), W - 2 * m, S(18), TRUE);
        break;
    case PFinish: {   // the text as high as it is, then the tick (shown when there is an app to open)
        const int w = W - 2 * m, bodyH = std::min(TextHeight(IDC_BODY, w), ch - S(42));
        MoveWindow(C(IDC_BODY), m, top, w, bodyH, TRUE);
        MoveWindow(C(IDC_OPENAPP), m, top + bodyH + S(20), w, S(22), TRUE);
        break;
    }
    }
    InvalidateRect(g_wnd, nullptr, TRUE);
}

void StartOp() {
    if (!EnsurePlayersClosed(g_wnd)) return;
    g_busy = true;
    ResetEvent(g_cancel);
    ShowPage(PProgress);
    bool autoUpd = Button_GetCheck(C(IDC_AUTOUPD)) == BST_CHECKED;
    Op op = g_op;
    std::thread([op, autoUpd]() {
        Result* r = new Result(RunOp(op, autoUpd));
        PostMessageW(g_wnd, WM_APP_DONE, 0, reinterpret_cast<LPARAM>(r));
    }).detach();
}

void OnNext() {
    switch (g_page) {
    case PWelcome: g_op = Op::Install; ShowPage(PLicence); break;
    case PMaintenance: {
        if (Button_GetCheck(C(IDC_R_UNINSTALL)) == BST_CHECKED) {
            if (MessageBoxW(g_wnd, L"Remove " PM_kProductName_W L"? Every player setting " PM_kProductName_W L" changed is put back.", PM_kProductName_W L" setup", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;
            g_op = Op::Uninstall;
        } else if (Button_GetCheck(C(IDC_R_UPDATE)) == BST_CHECKED) g_op = Op::Update;
        else g_op = Op::Repair;
        // the maintenance page's update checkbox; a dry run writes nothing (it left Update\Enabled=1 behind, U-1)
        if ((g_op == Op::Repair || g_op == Op::Update) && !opt.dryRun)
            RegSetDword(HKEY_CURRENT_USER, UpdateKeyDefault(), L"Enabled", Button_GetCheck(C(IDC_AUTOUPD)) == BST_CHECKED ? 1 : 0);
        StartOp();
        break;
    }
    case PLicence: StartOp(); break;
    case PFinish:
        if (const std::wstring app = AppToOpen(); !app.empty() && Button_GetCheck(C(IDC_OPENAPP)) == BST_CHECKED) ShellExecuteW(g_wnd, L"open", app.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        DestroyWindow(g_wnd);
        break;
    default: break;
    }
}

LRESULT CALLBACK WndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_wnd = w;
        auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
            HWND h = CreateWindowExW(ex, cls, text, WS_CHILD | style, 0, 0, 10, 10, w, reinterpret_cast<HMENU>(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(h, WM_SETFONT, WPARAM(g_font), TRUE);
            return h;
        };
        SendMessageW(mk(L"STATIC", L"", WS_VISIBLE, IDC_TITLE), WM_SETFONT, WPARAM(g_titleFont), TRUE);
        mk(L"STATIC", L"", WS_VISIBLE | SS_PATHELLIPSIS | SS_NOPREFIX, IDC_SUBTITLE);
        mk(L"STATIC", L"", 0, IDC_BODY);
        mk(L"STATIC", L"", 0, IDC_WARN);
        HWND au = mk(L"BUTTON", L"Check for updates automatically (at most once a day, in the background)", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_AUTOUPD);
        Button_SetCheck(au, RegGetDword(HKEY_CURRENT_USER, UpdateKeyDefault(), L"Enabled", 1) ? BST_CHECKED : BST_UNCHECKED);
        HWND lic = mk(L"EDIT", Licence().c_str(), ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP, IDC_LICENCE, WS_EX_CLIENTEDGE);
        (void)lic;
        mk(L"BUTTON", L"I accept the licence terms", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_ACCEPT);
        for (const PartBox& b : g_parts) Button_SetCheck(mk(L"BUTTON", b.text, BS_AUTOCHECKBOX | WS_TABSTOP, b.id), b.Removed() ? BST_UNCHECKED : BST_CHECKED);
        Button_SetCheck(mk(L"BUTTON", PM_kProductName_W L"'s own mpv, also for mpv.net, MPC-QT, Jellyfin Desktop and Stremio (a separate download when one of them is here)", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_MPVBUILD), BST_CHECKED);
        Button_SetCheck(mk(L"BUTTON", L"", BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, IDC_R_REPAIR), BST_CHECKED);
        mk(L"BUTTON", L"", BS_AUTORADIOBUTTON, IDC_R_UPDATE);
        mk(L"BUTTON", L"", BS_AUTORADIOBUTTON, IDC_R_UNINSTALL);
        mk(PROGRESS_CLASSW, L"", PBS_SMOOTH, IDC_PROGRESS);
        SendMessageW(C(IDC_PROGRESS), PBM_SETRANGE32, 0, 100);
        mk(L"STATIC", L"", SS_ENDELLIPSIS, IDC_STATUS);
        mk(L"BUTTON", L"Open the " PM_kProductName_W L" app: your settings, presets and parts in one place", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_OPENAPP);
        mk(L"BUTTON", L"Back", WS_VISIBLE | WS_TABSTOP, IDC_BACK);
        mk(L"BUTTON", L"Next", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, IDC_NEXT);
        mk(L"BUTTON", L"Cancel", WS_VISIBLE | WS_TABSTOP, IDC_CANCEL);
        mk(WC_LINK, (L"<a id=\"log\">Show the log</a>      <a href=\"" + std::wstring(kRepoUrl) + L"\">" PM_kProductName_W L" on GitHub</a>").c_str(), WS_TABSTOP, IDC_LINK);
        ShowPage(g_installed && !opt.uninstall ? PMaintenance : PWelcome);
        if (opt.uninstall) { g_op = Op::Uninstall; PostMessageW(w, WM_APP_DONE + 1, 0, 0); }
        return 0;
    }
    case WM_APP_DONE + 1:   // --uninstall from Windows Apps: confirm, then go
        if (MessageBoxW(w, L"Remove " PM_kProductName_W L"? Every player setting " PM_kProductName_W L" changed is put back.", PM_kProductName_W L" setup", MB_OKCANCEL | MB_ICONQUESTION) == IDOK) StartOp();
        else DestroyWindow(w);
        return 0;
    case WM_SIZE: Layout(); return 0;
    case WM_CTLCOLORSTATIC: {
        HWND c = reinterpret_cast<HWND>(lp);
        int id = GetDlgCtrlID(c);
        HDC dc = reinterpret_cast<HDC>(wp);
        SetBkMode(dc, TRANSPARENT);
        if (id == IDC_WARN && NoPlayerFound()) SetTextColor(dc, RGB(160, 60, 0));
        if (id == IDC_TITLE || id == IDC_SUBTITLE) return reinterpret_cast<LRESULT>(g_white);
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
    }
    case WM_ERASEBKGND: {
        HDC dc = reinterpret_cast<HDC>(wp);
        RECT rc; GetClientRect(w, &rc);
        FillRect(dc, &rc, GetSysColorBrush(COLOR_BTNFACE));
        RECT hdr = rc; hdr.bottom = S(72);
        FillRect(dc, &hdr, g_white);
        RECT line = rc; line.top = S(72); line.bottom = line.top + 1;
        FillRect(dc, &line, GetSysColorBrush(COLOR_3DSHADOW));
        RECT bl = rc; bl.top = rc.bottom - S(56); bl.bottom = bl.top + 1;
        FillRect(dc, &bl, GetSysColorBrush(COLOR_3DLIGHT));
        return 1;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_NEXT: OnNext(); return 0;
        case IDC_BACK: if (g_page == PLicence) ShowPage(g_installed ? PMaintenance : PWelcome); return 0;
        case IDC_ACCEPT: if (g_page == PLicence) EnableWindow(C(IDC_NEXT), Button_GetCheck(C(IDC_ACCEPT)) == BST_CHECKED); return 0;
        case IDC_PMML: case IDC_PLEX:
            for (PartBox& b : g_parts) if (b.id == LOWORD(wp)) b.Set(Button_GetCheck(C(b.id)) == BST_CHECKED);
            return 0;
        case IDC_MPVBUILD: g_mpvBuild = Button_GetCheck(C(IDC_MPVBUILD)) == BST_CHECKED; return 0;
        case IDCANCEL:
        case IDC_CANCEL:
            if (g_busy) {
                if (g_cancellable && MessageBoxW(w, L"Stop the download? What is downloaded is kept for the next time you run setup.", PM_kProductName_W L" setup", MB_YESNO | MB_ICONQUESTION) == IDYES) SetEvent(g_cancel);
                return 0;
            }
            if (g_page == PFinish || MessageBoxW(w, L"Quit " PM_kProductName_W L" setup?", PM_kProductName_W L" setup", MB_YESNO | MB_ICONQUESTION) == IDYES) DestroyWindow(w);
            return 0;
        }
        break;
    case WM_NOTIFY: {
        auto* n = reinterpret_cast<NMHDR*>(lp);
        if (n->idFrom == IDC_LINK && (n->code == NM_CLICK || n->code == NM_RETURN)) ShellExecuteW(w, L"open", wcscmp(reinterpret_cast<NMLINK*>(lp)->item.szID, L"log") ? kRepoUrl : LogFile().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case WM_APP_PROGRESS: {
        auto* t = reinterpret_cast<std::wstring*>(lp);
        SendMessageW(C(IDC_PROGRESS), PBM_SETPOS, wp, 0);
        if (!t->empty()) SetText(IDC_STATUS, *t);
        delete t;
        EnableWindow(C(IDC_CANCEL), g_cancellable.load());
        return 0;
    }
    case WM_APP_CANCEL: EnableWindow(C(IDC_CANCEL), g_cancellable.load()); return 0;
    case WM_APP_DONE: {
        auto* r = reinterpret_cast<Result*>(lp);
        g_result = *r; delete r;
        g_busy = false; g_done = true;
        ShowPage(PFinish);
        return 0;
    }
    case WM_CLOSE:
        if (g_busy) { SendMessageW(w, WM_COMMAND, IDC_CANCEL, 0); return 0; }
        if (g_page != PFinish && MessageBoxW(w, L"Quit " PM_kProductName_W L" setup?", PM_kProductName_W L" setup", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
        DestroyWindow(w);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

bool ParseArgs() {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        auto next = [&](std::wstring& v) { if (i + 1 < argc) v = argv[++i]; };
        if (a == L"--uninstall" || a == L"/uninstall") opt.uninstall = true;
        else if (a == L"--repair") opt.repair = true;
        else if (a == L"--update") opt.update = true;
        else if (a == L"--quiet" || a == L"/S" || a == L"/quiet") opt.quiet = true;
        else if (a == L"--dry-run") opt.dryRun = true;
        else if (a == L"--sandbox") { opt.sandbox = true; pm::SetRoot(pm::Root() + L"-Sandbox"); }   // the whole run and its children
        else if (a == L"--no-existing") opt.noExisting = true;
        else if (a == L"--gpu") opt.gpu = true;   // prints the GPU Setup plans for and exits (no window, nothing written)
        else if (a == L"--mpv-build") g_mpvBuild = g_mpvBuildForce = true;   // scripted installs: PushMPC's own mpv in any case
        else if (a == L"--no-mpv-build") g_mpvBuild = g_mpvBuildForce = false;
        else if (a == L"--install-dir") next(opt.installDir);
        else if (a == L"--package-cache") next(opt.packageCache);
    }
    LocalFree(argv);
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    ParseArgs();
    g_installDir = opt.installDir.empty() ? pm::DataRoot() : opt.installDir;
    if (!opt.installDir.empty()) { wchar_t full[MAX_PATH * 4]; if (GetFullPathNameW(g_installDir.c_str(), MAX_PATH * 4, full, nullptr)) g_installDir = full; }
    g_payload.load();
    SetUserAgent(PM_kProductName_W L"-Setup/" + Widen(g_payload.list.release));
    g_installed = IsInstalled();

    if (opt.quiet || opt.gpu) {
        // no window: install (or repair), update or uninstall, or the GPU line; output to the parent console and the log
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!out || out == INVALID_HANDLE_VALUE || GetFileType(out) == FILE_TYPE_UNKNOWN) {
            out = nullptr;
            if (AttachConsole(ATTACH_PARENT_PROCESS)) out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        }
        Log::SetEcho([out](const std::wstring& l) {
            if (!out || out == INVALID_HANDLE_VALUE) return;
            std::wstring s = l + L"\r\n"; DWORD n = 0, mode = 0;
            if (GetConsoleMode(out, &mode)) WriteConsoleW(out, s.c_str(), DWORD(s.size()), &n, nullptr);
            else { std::string u = Narrow(s); WriteFile(out, u.data(), DWORD(u.size()), &n, nullptr); }
        });
        if (opt.gpu) {   // the pick the page names and the size of its parts (no log file: Log::Open not called)
            const GpuAdapter g = FirstGpu();
            Log::Write(Format(L"GPU: %s (vendor %04X, device %04X, family %u); parts to download: %s", g.name.c_str(), g.vendor, g.device, g.family, PartsSize(g).c_str()));
            return 0;
        }
        Op op = opt.uninstall ? Op::Uninstall : opt.update ? Op::Update : (g_installed ? Op::Repair : Op::Install);
        if (!EnsurePlayersClosed(nullptr)) { Log::Write(L"MPC-HC, MPC-BE or PotPlayer is running: close it and run setup again."); return 5; }
        Result r = RunOp(op, RegGetDword(HKEY_CURRENT_USER, UpdateKeyDefault(), L"Enabled", 1) != 0);
        return r.ok ? 0 : r.cancelled ? 1223 : 1;
    }

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_PROGRESS_CLASS | ICC_LINK_CLASS | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    HDC sdc = GetDC(nullptr); g_dpi = GetDeviceCaps(sdc, LOGPIXELSY); ReleaseDC(nullptr, sdc);
    NONCLIENTMETRICSW ncm{ sizeof(ncm) };
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW lf = ncm.lfMessageFont; lf.lfHeight = -MulDiv(15, g_dpi, 72); lf.lfWeight = FW_SEMIBOLD;
    g_titleFont = CreateFontIndirectW(&lf);
    g_white = CreateSolidBrush(RGB(255, 255, 255));
    g_found = DetectPlayers();
    g_gpu = FirstGpu();

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"PushMpcSetup";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    RegisterClassExW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r{ 0, 0, S(620), S(510) };
    AdjustWindowRect(&r, style, FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    std::wstring title = opt.sandbox ? PM_kProductName_W L" setup (sandbox test)" : PM_kProductName_W L" setup";
    HWND w = CreateWindowExW(0, wc.lpszClassName, title.c_str(), style, (GetSystemMetrics(SM_CXSCREEN) - ww) / 2,
                             (GetSystemMetrics(SM_CYSCREEN) - wh) / 2, ww, wh, nullptr, nullptr, inst, nullptr);
    ShowWindow(w, show);
    UpdateWindow(w);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(w, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return g_result.ok || !g_done ? 0 : 1;
}
