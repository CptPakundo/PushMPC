// PushMPC: helpers for the release round. G-SYNC in MPC-HC's own NVIDIA driver profile (apply / restore, never the
// global profile), the updater hook (PushMpcUpdater.exe, HKCU\Software\PushMPC\Update) and anonymised diagnostics.
#pragma once
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <format>
#include <string>
#include <vector>
#include "PushMpcAuto.h"
#include "../../logic/vrr/policy.h"
#include "../../platform/gpu/nvidia/drs_profile.h"
#include "version.h"
#include "../../pushmpc/include/pushmpc/pm_root.h"

namespace pm {

// ------------------------------------------------------------------------------------------------ G-SYNC profile
// The two G-SYNC scope values, both 0 off, 1 fullscreen only, 2 fullscreen and windowed (PushFPS docs\
// NVIDIA_GSYNC_PROFILE_2026-11-14.md): VRR_MODE 0x1194F158 ("GSYNC - Application Mode") and VRRREQUESTSTATE 0x1094F1F7
// ("GSYNC - Global Mode", which can be stored in a program's profile too). Apply writes 2 / 2 into the profile of each
// player: mpc-hc64.exe always (the player PushMPC installs into, what the button says), the other Windows players PushMPC
// integrates with (MPC-BE, PotPlayer, mpv, mpv.net, VLC) only when installed here (NvPlayerInstalled) or hosting the
// filter. The decisions are pm::vrr's engine (logic/vrr/policy.h ApplyNv / RestoreNv / StateNv, checked by auto_test over a
// fake driver); this file only adapts NVAPI (NvApiIo) and the HKCU backup (NvRegStore) to it:
//   NVIDIA's own (predefined) profile, e.g. "Media Player Classic": only our two values are written into it, once per
//   profile, the old ones recorded (NVIDIA's predefined value restored through the driver's restore-default call);
//   the player's own single-program profile: written; a profile the user shares between programs: left alone;
//   no profile: one of our own ("PushMPC <exe>", that program only); mpv.exe (used by SVP's mpv and others): never by
//   its bare name, PushMPC's own mpv by its full path only once a driver test of a path entry passes (note only now).
// One record per PROFILE in HKCU\Software\PushMPC\NvBackup\<profile name> (Exe, Profile, Created, per id a DWORD = the
// user's value, "absent" = none of its own, "nvidia-default:XXXXXXXX" = NVIDIA's), saved before the write; per-exe keys
// of earlier builds are restored the same way. After the save a new session re-reads the players' values (must be
// 2 / 2) and the global profile's two values (must be unchanged). The global / base profile is never written. Restore
// deletes a profile of ours only while it holds nothing but our two values and one program.
inline constexpr uint32_t kNvVrrMode = vrr::kNvVrrModeId, kNvVrrRequest = vrr::kNvVrrRequestId;   // one definition: logic/vrr/policy.h
using vrr::kNvPlayers;
// MPC-BE (x64) on this machine: its registry install path (HKCU/HKLM Software\MPC-BE ExePath, an Uninstall entry named
// MPC-BE with InstallLocation), else %ProgramFiles%\MPC-BE x64 or \MPC-BE; the exe must exist
inline bool MpcBeInstalled()
{
    auto exists = [](const std::wstring& p) { const DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); };
    auto regStr = [](HKEY root, const wchar_t* key, const wchar_t* name, REGSAM view) {
        std::wstring v; HKEY k = nullptr;
        if (RegOpenKeyExW(root, key, 0, KEY_READ | view, &k) == ERROR_SUCCESS) {
            wchar_t b[MAX_PATH * 2] = {}; DWORD sz = sizeof(b) - sizeof(wchar_t), t = 0;
            if (RegQueryValueExW(k, name, nullptr, &t, (BYTE*)b, &sz) == ERROR_SUCCESS && (t == REG_SZ || t == REG_EXPAND_SZ)) v = b;
            RegCloseKey(k);
        }
        return v;
    };
    auto inFolder = [&](std::wstring dir) { if (dir.empty()) return false; if (dir.back() != L'\\') dir += L'\\'; return exists(dir + L"mpc-be64.exe"); };
    for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE })
        for (REGSAM view : { REGSAM(KEY_WOW64_64KEY), REGSAM(KEY_WOW64_32KEY) }) {
            std::wstring p = regStr(root, L"Software\\MPC-BE", L"ExePath", view);
            if (!p.empty() && (exists(p) || inFolder(p))) return true;
            HKEY u = nullptr;
            if (RegOpenKeyExW(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, KEY_READ | view, &u) != ERROR_SUCCESS) continue;
            wchar_t sub[256];
            for (DWORD i = 0; ; ++i) {
                DWORD n = 256;
                if (RegEnumKeyExW(u, i, sub, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                const std::wstring key = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + sub;
                if (_wcsnicmp(regStr(root, key.c_str(), L"DisplayName", view).c_str(), L"MPC-BE", 6) == 0 && inFolder(regStr(root, key.c_str(), L"InstallLocation", view))) { RegCloseKey(u); return true; }
            }
            RegCloseKey(u);
        }
    wchar_t pf[MAX_PATH] = {};
    for (const wchar_t* var : { L"ProgramW6432", L"ProgramFiles" })
        if (GetEnvironmentVariableW(var, pf, MAX_PATH) && (inFolder(std::wstring(pf) + L"\\MPC-BE x64") || inFolder(std::wstring(pf) + L"\\MPC-BE"))) return true;
    return false;
}
// PushMPC's own mpv: <InstallDir>\filter\<this module> -> <InstallDir>\mpv-native\mpv.exe (empty: not there)
inline std::wstring NvOwnMpvPath()
{
    HMODULE self = nullptr; wchar_t m[MAX_PATH] = {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&MpcBeInstalled), &self)
        || !GetModuleFileNameW(self, m, MAX_PATH)) return {};
    std::wstring d = m; d.resize(d.find_last_of(L'\\') == std::wstring::npos ? 0 : d.find_last_of(L'\\'));   // ...\filter
    d.resize(d.find_last_of(L'\\') == std::wstring::npos ? 0 : d.find_last_of(L'\\'));                     // <InstallDir>
    if (d.empty()) return {};
    const std::wstring p = d + L"\\mpv-native\\mpv.exe";
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) ? p : std::wstring();
}
// a player of kNvPlayers on this machine (the installer's rules: pushmpc-install.ps1 Test-MpvFamily, the VLC and
// PotPlayer lookups): mpc-hc64.exe always; MPC-BE as above; the others on PATH, in their registry install folder
// (VLC InstallDir, PotPlayer ProgramPath), the usual program folders, scoop, or PushMPC's own mpv (<InstallDir>\mpv-native)
inline bool NvPlayerInstalled(const std::wstring& exe)
{
    if (_wcsicmp(exe.c_str(), kNvPlayers[0]) == 0) return true;
    if (_wcsicmp(exe.c_str(), kNvPlayers[1]) == 0) return MpcBeInstalled();
    auto exists = [](const std::wstring& p) { const DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); };
    wchar_t found[MAX_PATH] = {};
    if (SearchPathW(nullptr, exe.c_str(), nullptr, MAX_PATH, found, nullptr)) return true;
    auto regDir = [](HKEY root, const wchar_t* key, const wchar_t* name) {
        std::wstring v; HKEY k = nullptr;
        if (RegOpenKeyExW(root, key, 0, KEY_READ | KEY_WOW64_64KEY, &k) == ERROR_SUCCESS) {
            wchar_t b[MAX_PATH * 2] = {}; DWORD sz = sizeof(b) - sizeof(wchar_t), t = 0;
            if (RegQueryValueExW(k, name, nullptr, &t, (BYTE*)b, &sz) == ERROR_SUCCESS && (t == REG_SZ || t == REG_EXPAND_SZ)) v = b;
            RegCloseKey(k);
        }
        return v;
    };
    for (HKEY root : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER }) {
        std::wstring d;
        if (_wcsicmp(exe.c_str(), L"vlc.exe") == 0) d = regDir(root, L"SOFTWARE\\VideoLAN\\VLC", L"InstallDir");
        if (_wcsicmp(exe.c_str(), L"PotPlayerMini64.exe") == 0) d = regDir(root, L"Software\\DAUM\\PotPlayerMini64", L"ProgramPath");
        if (d.empty()) continue;
        if (exists(d)) return true;   // ProgramPath may name the exe itself
        if (d.back() != L'\\') d += L'\\';
        if (exists(d + exe)) return true;
    }
    std::vector<std::wstring> rel;
    if (_wcsicmp(exe.c_str(), L"mpv.exe") == 0) rel = { L"mpv\\mpv.exe", L"mpv\\current\\mpv.exe" };
    else if (_wcsicmp(exe.c_str(), L"mpvnet.exe") == 0) rel = { L"mpv.net\\mpvnet.exe", L"mpv.net\\current\\mpvnet.exe" };
    else if (_wcsicmp(exe.c_str(), L"vlc.exe") == 0) rel = { L"VideoLAN\\VLC\\vlc.exe" };
    else if (_wcsicmp(exe.c_str(), L"PotPlayerMini64.exe") == 0) rel = { L"DAUM\\PotPlayer\\PotPlayerMini64.exe" };
    std::vector<std::wstring> roots;
    wchar_t v[MAX_PATH] = {};
    for (const wchar_t* var : { L"ProgramW6432", L"ProgramFiles", L"ProgramFiles(x86)" })
        if (GetEnvironmentVariableW(var, v, MAX_PATH)) roots.push_back(v);
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", v, MAX_PATH)) roots.push_back(std::wstring(v) + L"\\Programs");
    if (GetEnvironmentVariableW(L"USERPROFILE", v, MAX_PATH)) roots.push_back(std::wstring(v) + L"\\scoop\\apps");
    for (const auto& r : roots) for (const auto& x : rel) if (exists(r + L"\\" + x)) return true;
    if (_wcsicmp(exe.c_str(), L"mpv.exe") == 0 && !NvOwnMpvPath().empty()) return true;
    return false;
}
// the players Apply looks at: the host's exe and every installed one
inline bool NvPlayerInScope(const wchar_t* exe, const wchar_t* host)
{
    return _wcsicmp(exe, host) == 0 || NvPlayerInstalled(exe);
}
inline const wchar_t* NvHostExe()
{
    switch (HostPlayer()) {
    case Host::MpcBe: return kNvPlayers[1];
    case Host::PotPlayer: return kNvPlayers[2];
    default: return kNvPlayers[0];
    }
}
// the engine's targets on this machine: kNvPlayers in scope (host or installed) through vrr::FindByExe, plus PushMPC's
// own mpv by its full path when it exists (the engine only notes it: a full-path driver entry is untested)
inline std::vector<vrr::NvTarget> NvTargetsHere()
{
    const wchar_t* host = NvHostExe();
    std::vector<std::wstring> exes;
    for (const wchar_t* exe : kNvPlayers) if (NvPlayerInScope(exe, host)) exes.emplace_back(exe);
    return vrr::NvTargetsFor(exes, NvOwnMpvPath());
}
// 1: the host's profile (any it has) and every other one PushMPC may write hold 2 / 2; 0: not; -1: no NVAPI
inline int NvGsyncState()
{
    const auto a = nvp::Load();
    const auto ses = NvSession::Open(a);
    return ses ? vrr::StateNv(*ses, NvTargetsHere(), NvHostExe()) : -1;
}
// detail (optional): the technical lines for the log (save result, read-back check, entry points); gated (optional): the
// players NVIDIA's gate keeps off (known exe names; the page asks before NvGsyncAllow)
inline std::wstring NvGsyncApply(std::wstring* detail = nullptr, std::vector<std::wstring>* gated = nullptr)
{
    const auto a = nvp::Load();
    if (!a.ok()) return L"NVAPI is not available (no NVIDIA driver)";
    std::wstring result, skipped, done, log = std::format(L"restore-default entry {}; ", a.restoreDefault ? L"resolved" : L"missing");
    vrr::NvApplyResult r;
    int globMode = -1, globReq = -1;
    if (auto ses = NvSession::Open(a); !ses) return L"the driver settings could not be read";
    else {
        globMode = NvGlobalValue(a, ses->s, kNvVrrMode); globReq = NvGlobalValue(a, ses->s, kNvVrrRequest);
        NvRegStore store;
        r = vrr::ApplyNv(*ses, store, NvTargetsHere());
        if (gated) *gated = r.gated;
        for (const auto& e : r.errors) result += e + L"; ";
        for (const auto& n : r.notes) skipped += n + L"; ";
        log += std::format(L"global before {} / {}; written {} covered {}; save {}; ", globMode, globReq, r.written.size(), r.covered.size(),
                           r.written.empty() ? std::wstring(L"not needed") : r.saved ? std::wstring(L"ok") : std::wstring(L"FAILED"));
        if (!r.written.empty() && !r.saved) { r.written.clear(); r.covered.clear(); }
    }
    // read back in a new session: the players' values and the global profile
    if (!r.written.empty()) {
        if (auto rses = NvSession::Open(a); !rses) result += L"the result could not be read back; ";
        else {
            void* rs = rses->s;
            const int gm = NvGlobalValue(a, rs, kNvVrrMode), gr = NvGlobalValue(a, rs, kNvVrrRequest);
            std::vector<std::wstring> all = r.written; all.insert(all.end(), r.covered.begin(), r.covered.end());
            for (size_t i = 0; i < all.size(); ++i) {
                void* prof = nvp::FindProfile(a, rs, all[i].c_str());
                const int m = prof ? nvp::OwnValue(a, rs, prof, kNvVrrMode) : -1, q = prof ? nvp::OwnValue(a, rs, prof, kNvVrrRequest) : -1;
                // the global check once (with the first player)
                result += vrr::VerifyNote(all[i], m, q, globMode, globReq, i == 0 ? gm : globMode, i == 0 ? gr : globReq);
                log += std::format(L"{} G-SYNC override {}; ", all[i], prof ? nvp::OwnValue(a, rs, prof, vrr::kNvVrrAppOverrideId) : -1);
                if (i) done += L", ";
                done += all[i];
            }
            log += std::format(L"global after {} / {}; ", gm, gr);
        }
    }
    if (detail) *detail = log;
    if (!skipped.empty()) skipped = L"left alone: " + skipped;
    if (!result.empty()) return result + skipped;
    if (done.empty()) return skipped.empty() ? L"nothing to change" : skipped;
    return std::format(L"G-SYNC is on for {} (windowed and full screen); restart the player to use it{}{}", done, skipped.empty() ? L"" : L". ", skipped);
}
// the elevated step's real start (route 1's only Windows part; tests inject their own): the updater with "runas", so Windows
// asks for permission (its prompt in front of owner), hidden, waited for; its exit code -> vrr::NvElevStart (no start:
// Windows' last error, 1223 = permission not given)
struct NvElevRunas {
    HWND owner = nullptr; std::wstring updater;
    vrr::NvElevStart operator()(vrr::NvElevOp op, const std::wstring& exe) const
    {
        const std::wstring args = std::format(L"--nv-gate {} \"{}\"", op == vrr::NvElevOp::Apply ? L"apply" : L"restore", exe);
        SHELLEXECUTEINFOW e{ sizeof(e) };
        e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC; e.hwnd = owner; e.lpVerb = L"runas";
        e.lpFile = updater.c_str(); e.lpParameters = args.c_str(); e.nShow = SW_HIDE;
        if (!ShellExecuteExW(&e) || !e.hProcess) return { false, GetLastError(), 0 };
        WaitForSingleObject(e.hProcess, INFINITE);
        DWORD code = DWORD(vrr::kElevStartFailed); GetExitCodeProcess(e.hProcess, &code); CloseHandle(e.hProcess);
        return { true, 0, int(code) };
    }
};
// the user's Allow on the page: one elevated step through start, the host's exe first; players sharing its NVIDIA profile
// read NotGated after it, so the first other result ends the run (one click = one Windows prompt). Ok -> the normal apply
// again (2 / 2). Returns the step's words for the page's note.
inline std::wstring NvGsyncAllow(std::vector<std::wstring> gated, const NvElevRunas& start)
{
    const auto a = nvp::Load();
    if (!a.ok()) return vrr::NvElevText(vrr::kElevNoDriver, vrr::NvElevOp::Apply);
    std::stable_partition(gated.begin(), gated.end(), [h = NvHostExe()](const std::wstring& e) { return vrr::IEq(e, h); });
    NvRegStore store; int rc = vrr::kElevNotGated;
    for (const auto& exe : gated) if ((rc = vrr::NvElevApply([&] { return NvSession::Open(a); }, store, exe, start)) != vrr::kElevNotGated) break;
    if (rc == vrr::kElevOk) NvGsyncApply();
    return vrr::NvElevText(rc, vrr::NvElevOp::Apply);
}
// the user's OK is remembered: every gated player already has a record holding the gate (no need to ask again)
inline bool NvGsyncRemembered(const std::vector<std::wstring>& gated)
{
    NvRegStore store; const auto held = vrr::NvElevatedRestores(store);
    return !gated.empty() && std::ranges::all_of(gated, [&](const std::wstring& e) { return std::ranges::any_of(held, [&](const std::wstring& h) { return vrr::IEq(h, e); }); });
}
// back to what PushMPC found, for every backup record (any player, old per-exe keys too); the records holding NVIDIA's
// gate first through the elevated step (start); true when nothing is left
inline bool NvGsyncRestore(const NvElevRunas& start, std::wstring* note = nullptr)
{
    NvRegStore store;
    if (store.Keys().empty()) { if (note) *note = L"nothing to restore"; return true; }   // no driver session, no save
    const auto a = nvp::Load();
    if (!a.ok()) { if (note) *note = L"NVAPI is not available: the backup is kept"; return false; }
    std::vector<std::wstring> kept; bool ok = false;
    const int rc = vrr::NvElevRestoreAll([&] { return NvSession::Open(a); }, store, start, kept, ok);
    std::wstring k;
    for (const auto& x : kept) k += (k.empty() ? L"" : L", ") + x;
    if (note) *note = (rc == vrr::kElevOk ? L"" : vrr::NvElevText(rc, vrr::NvElevOp::Restore) + L" ")
                    + (ok ? (k.empty() ? L"restored" : L"restored; left as they are now: " + k) : L"could not restore: the backup is kept");
    return ok && rc == vrr::kElevOk;
}

// ------------------------------------------------------------------------------------------------ updater
inline std::wstring UpdateKey() { return RegKey(names::kRegSubUpdate); }
struct UpdateInfo { std::wstring status, available, lastCheck, message, channel = L"Stable"; bool enabled = true; };
inline std::wstring RegStr(HKEY k, const wchar_t* n)
{
    wchar_t b[1024] = {}; DWORD sz = sizeof(b) - 2, t = 0;
    if (RegQueryValueExW(k, n, nullptr, &t, (BYTE*)b, &sz) == ERROR_SUCCESS) {
        if (t == REG_SZ || t == REG_EXPAND_SZ) return b;
        if (t == REG_DWORD) return std::to_wstring(*reinterpret_cast<DWORD*>(b));
        if (t == REG_QWORD) return std::to_wstring(*reinterpret_cast<unsigned long long*>(b));
    }
    return {};
}
inline UpdateInfo ReadUpdateInfo()
{
    UpdateInfo u; HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, UpdateKey().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return u;
    u.status = RegStr(k, L"Status"); u.available = RegStr(k, L"AvailableVersion"); u.lastCheck = RegStr(k, L"LastCheck"); u.message = RegStr(k, L"Message");
    const std::wstring ch = RegStr(k, L"Channel"); if (!ch.empty()) u.channel = ch;
    const std::wstring en = RegStr(k, L"Enabled"); u.enabled = en != L"0";
    RegCloseKey(k);
    return u;
}
inline void WriteUpdatePrefs(bool enabled, const std::wstring& channel)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, UpdateKey().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    const DWORD e = enabled ? 1 : 0; RegSetValueExW(k, L"Enabled", 0, REG_DWORD, (const BYTE*)&e, sizeof(e));
    RegSetValueExW(k, L"Channel", 0, REG_SZ, (const BYTE*)channel.c_str(), DWORD((channel.size() + 1) * 2));
    RegCloseKey(k);
}
inline std::wstring UpdaterPath(const std::wstring& localAppData) { return pm::DataRootWin(localAppData) + L"\\" + pm::names::kUpdaterExe; }
// detached, below-normal priority, no window; false when the updater is not installed. --parent-pid: the updater
// stops (a download is cancelled, no install starts) when this player process exits, so nothing keeps running or
// downloading once the player is closed.
inline bool LaunchUpdater(const std::wstring& localAppData, const wchar_t* arg)
{
    const std::wstring exe = UpdaterPath(localAppData);
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    std::wstring cmd = L"\"" + exe + L"\" " + arg + L" --parent-pid " + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_BREAKAWAY_FROM_JOB,
                        nullptr, nullptr, &si, &pi)
        && !CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}
// After a Plex or player update: "pushmpc-install.ps1 recheck" (hidden, as the user, never elevated; it asks for
// administrator permission with a normal UAC prompt only when the Plex proxy or a libmpv swap must go back in). Started
// once per player process when a PushMPC player starts, and only when one of those routes is installed. Replaces the
// logon tasks with the highest rights of earlier builds (no task may run a user-writable script elevated).
inline bool MaybeRecheckRoutes(const std::wstring& localAppData)
{
    static std::atomic<bool> s_done{ false };
    if (localAppData.empty() || s_done.exchange(true)) return false;
    const std::wstring base = pm::DataRootWin(localAppData);
    auto has = [&](const wchar_t* rel) { return GetFileAttributesW((base + rel).c_str()) != INVALID_FILE_ATTRIBUTES; };
    const std::wstring script = base + L"\\filter\\pushmpc-install.ps1";
    if (GetFileAttributesW(script.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    if (!has(L"\\libmpv-swap\\libmpv.json") && !has(L"\\plex\\plex.json") && !has(L"\\plexnative\\pushmpc-plex-native.ps1")) return false;
    wchar_t sys[MAX_PATH] = {};
    if (!GetSystemDirectoryW(sys, MAX_PATH)) return false;
    const std::wstring ps = std::wstring(sys) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    std::wstring cmd = L"\"" + ps + L"\" -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File \"" + script +
                       L"\" recheck -InstallDir \"" + base + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(ps.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_BREAKAWAY_FROM_JOB,
                        nullptr, nullptr, &si, &pi)
        && !CreateProcessW(ps.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}
// `--auto` at most once per 24 h (HKCU\Software\PushMPC\Update\LastAutoLaunch, FILETIME), when enabled
inline bool MaybeAutoUpdate(const std::wstring& localAppData)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, UpdateKey().c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    DWORD en = 1, sz = sizeof(en), t = 0;
    if (RegQueryValueExW(k, L"Enabled", nullptr, &t, (BYTE*)&en, &sz) != ERROR_SUCCESS || t != REG_DWORD) en = 1;
    unsigned long long last = 0; sz = sizeof(last); t = 0;
    if (RegQueryValueExW(k, L"LastAutoLaunch", nullptr, &t, (BYTE*)&last, &sz) != ERROR_SUCCESS || t != REG_QWORD) last = 0;
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    const unsigned long long now = (unsigned long long(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    bool launched = false;
    if (en != 0 && (last == 0 || now - last >= 24ull * 3600ull * 10000000ull) && LaunchUpdater(localAppData, L"--auto")) {
        RegSetValueExW(k, L"LastAutoLaunch", 0, REG_QWORD, (const BYTE*)&now, sizeof(now));
        launched = true;
    }
    RegCloseKey(k);
    return launched;
}

// ------------------------------------------------------------------------------------------------ diagnostics
// For public bug reports: video file names are dropped (the extension stays: "<video>.mkv"), profile paths, other
// absolute folders outside Windows' own, the user name and the computer name become placeholders.
// A linear scan (no std::regex: MSVC's backtracking matcher threw std::regex_error on a 200-line log, which crashed
// MPC-HC from the About page, RC1 F4). The steps, in order:
//   1. video files, on the raw text: an absolute path (X:\ or \\server, spaces allowed, up to \r \n " < > | * ?)
//      ending in a video extension, else a bare name (no spaces; a quoted name may have them) -> <video>.ext
//   2. %LOCALAPPDATA%, %APPDATA%, %USERPROFILE% for those folders (case-insensitive)
//   3. any other absolute drive path, except under Program Files, Windows and ProgramData -> X:\<path>
//   4. the user name -> <user>, the computer name -> <computer>
namespace anon {
inline bool WordCh(wchar_t c) { return iswalnum(c) || c == L'_'; }
inline bool PathCh(wchar_t c) { return c != L'\r' && c != L'\n' && c != L'"' && c != L'<' && c != L'>' && c != L'|' && c != L'*' && c != L'?'; }
inline bool NameCh(wchar_t c) { return !iswspace(c) && c != L'"' && c != L'\'' && c != L'<' && c != L'>' && c != L'|' && c != L'*' && c != L'?' && c != L':'; }
inline const wchar_t* const kVideoExt[] = { L"mkv", L"mp4", L"m4v", L"avi", L"mov", L"ts", L"m2ts", L"mts", L"webm", L"wmv", L"mpg", L"mpeg", L"flv",
                                            L"vob", L"3gp", L"ogv", L"rmvb", L"hevc", L"h264", L"264", L"265" };
// the length of the video extension starting at s[p] (just after the dot), 0 = none (a whole word: ".mkv", not ".mkvx")
inline size_t VideoExt(const std::wstring& s, size_t p)
{
    size_t best = 0;
    for (const wchar_t* e : kVideoExt) {
        const size_t n = wcslen(e);
        if (n > best && p + n <= s.size() && _wcsnicmp(s.c_str() + p, e, n) == 0 && (p + n == s.size() || !WordCh(s[p + n]))) best = n;
    }
    return best;
}
// an absolute path starts here: "X:\" (or X:/) not inside a word, or "\\server" after a separator
inline bool DriveStart(const std::wstring& s, size_t i)
{
    return i + 2 < s.size() && iswalpha(s[i]) && s[i + 1] == L':' && (s[i + 2] == L'\\' || s[i + 2] == L'/') && (i == 0 || !WordCh(s[i - 1]));
}
inline bool PathStart(const std::wstring& s, size_t i)
{
    if (DriveStart(s, i)) return true;
    return i + 2 < s.size() && s[i] == L'\\' && s[i + 1] == L'\\' && s[i + 2] != L'\\' &&
           (i == 0 || iswspace(s[i - 1]) || s[i - 1] == L'=' || s[i - 1] == L'"' || s[i - 1] == L'\'' || s[i - 1] == L'(');
}
inline std::wstring Lower(std::wstring s) { for (auto& c : s) c = wchar_t(towlower(c)); return s; }
inline void ReplaceAllCi(std::wstring& s, const std::wstring& from, const std::wstring& to)
{
    if (from.size() < 3) return;
    const std::wstring ls = Lower(s), lf = Lower(from);
    std::wstring out; out.reserve(s.size());
    size_t p = 0;
    for (size_t q; (q = ls.find(lf, p)) != std::wstring::npos; p = q + from.size()) { out.append(s, p, q - p); out += to; }
    out.append(s, p, std::wstring::npos);
    s.swap(out);
}
inline std::wstring Videos(const std::wstring& s)
{
    const size_t npos = std::wstring::npos;
    std::wstring out; out.reserve(s.size());
    size_t emitted = 0, lineStart = 0, pathStart = npos;   // pathStart: the latest path start in the current run of path characters
    for (size_t i = 0; i < s.size(); ++i) {
        const wchar_t c = s[i];
        if (c == L'\r' || c == L'\n') { pathStart = npos; lineStart = i + 1; continue; }
        if (!PathCh(c)) pathStart = npos;
        else if (PathStart(s, i)) pathStart = i;
        if (c != L'.' || i == 0) continue;
        const size_t n = VideoExt(s, i + 1);
        if (!n) continue;
        // "1.264 ms" (a number) and "H.264" / "H.265" (the codecs) before a numeric extension are not file names
        if (iswdigit(s[i + 1])) {
            size_t b = i;
            while (b > lineStart && (iswdigit(s[b - 1]) || s[b - 1] == L'.' || s[b - 1] == L',')) --b;
            if (b < i && (b == lineStart || !NameCh(s[b - 1]) || s[b - 1] == L'-' || s[b - 1] == L'+')) continue;
            if (i >= 1 && (s[i - 1] == L'H' || s[i - 1] == L'h') && (i == 1 || !NameCh(s[i - 2]) || s[i - 2] == L'-')) continue;
        }
        size_t start = npos;
        // a path's file name is its last segment; "; " in it means the line went on after the path ("x.dll; VSR ...")
        if (pathStart != npos && pathStart >= emitted && pathStart < i) {
            size_t seg = i;
            while (seg > pathStart && s[seg - 1] != L'\\' && s[seg - 1] != L'/') --seg;
            if (s.substr(seg, i - seg).find(L"; ") == std::wstring::npos) start = pathStart;
        }
        if (start != npos) {}
        else {
            size_t b = i;
            while (b > emitted && b > lineStart && NameCh(s[b - 1])) --b;
            if (b >= emitted + 2 && b >= lineStart + 2 && s[b - 1] == L':' && iswalpha(s[b - 2])) b -= 2;   // "X:name.mkv"
            bool word = false;   // "1.264 ms" is a number, not a file
            for (size_t k = b; k < i && !word; ++k) word = !(iswdigit(s[k]) || s[k] == L'.' || s[k] == L',' || s[k] == L'-' || s[k] == L'+');
            if (b < i && word) {
                start = b;
                // a quoted name may hold spaces: "Some Title (2020).mkv"
                const size_t close = i + 1 + n;
                if (close < s.size() && (s[close] == L'"' || s[close] == L'\'')) {
                    for (size_t k = b; k > lineStart && k > emitted; --k)
                        if (s[k - 1] == s[close]) { start = k; break; }
                }
            }
        }
        if (start == npos) continue;
        out.append(s, emitted, start - emitted);
        out += L"<video>.";
        out.append(s, i + 1, n);
        emitted = i + 1 + n;
        i = emitted - 1;
        pathStart = npos;
    }
    out.append(s, emitted, npos);
    return out;
}
// absolute drive paths outside Windows' own folders (a user's folders on any drive, a portable install, ...)
inline std::wstring OtherPaths(const std::wstring& s)
{
    static const wchar_t* const keep[] = { L"program files", L"windows", L"programdata" };
    std::wstring out; out.reserve(s.size());
    size_t emitted = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (!DriveStart(s, i)) continue;
        const size_t body = i + 3;
        bool system = false;
        for (const wchar_t* k : keep) {
            const size_t n = wcslen(k);
            if (body + n <= s.size() && _wcsnicmp(s.c_str() + body, k, n) == 0 && (body + n == s.size() || !WordCh(s[body + n]))) system = true;
        }
        size_t end = body;
        while (end < s.size() && PathCh(s[end]) && s[end] != L';') ++end;
        while (end > body && (s[end - 1] == L' ' || s[end - 1] == L'.' || s[end - 1] == L',' || s[end - 1] == L')')) --end;
        if (system || end == body) { if (end > i + 1) i = end - 1; continue; }
        out.append(s, emitted, body - emitted);
        out += L"<path>";
        emitted = end;
        i = end - 1;
    }
    out.append(s, emitted, std::wstring::npos);
    return out;
}
// "github.com/<owner>/<name>" from PUSHMPC_REPO_URL (scheme dropped, so http/https and sub-paths all match)
inline std::wstring RepoKey()
{
    std::wstring u;
    for (const char* p = PUSHMPC_REPO_URL; *p; ++p) u += wchar_t(static_cast<unsigned char>(*p));
    if (const size_t k = u.find(L"://"); k != std::wstring::npos) u.erase(0, k + 3);
    while (!u.empty() && u.back() == L'/') u.pop_back();
    return u;
}
}  // namespace anon
inline std::wstring Anonymise(std::wstring s)
{
    s = anon::Videos(s);
    wchar_t b[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH)) anon::ReplaceAllCi(s, b, L"%LOCALAPPDATA%");
    if (GetEnvironmentVariableW(L"APPDATA", b, MAX_PATH)) anon::ReplaceAllCi(s, b, L"%APPDATA%");
    if (GetEnvironmentVariableW(L"USERPROFILE", b, MAX_PATH)) anon::ReplaceAllCi(s, b, L"%USERPROFILE%");
    s = anon::OtherPaths(s);
    // round 2: the project's own repository (version.h; its owner name may contain the user name) is public and kept
    const std::wstring repoUrl = anon::RepoKey(), shield = L"\x1<pushmpc-repository>\x1";
    anon::ReplaceAllCi(s, repoUrl, shield);
    DWORD n = MAX_PATH; if (GetUserNameW(b, &n)) anon::ReplaceAllCi(s, b, L"<user>");
    n = MAX_PATH; if (GetComputerNameW(b, &n)) anon::ReplaceAllCi(s, b, L"<computer>");
    anon::ReplaceAllCi(s, shield, repoUrl);
    return s;
}
}  // namespace pm
