// PushMPC: helpers for the release round. G-SYNC in MPC-HC's own NVIDIA driver profile (apply / restore, never the
// global profile), the updater hook (PushMpcUpdater.exe, HKCU\Software\PushMPC\Update) and anonymised diagnostics.
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <format>
#include <string>
#include <vector>
#include "../../../platform/display/reader.h"   // HostPlayer: the host player
#include "../../../logic/auto/decide.h"
#include "../../../logic/vrr/policy.h"
#include "../../../platform/gpu/nvidia/drs_profile.h"
#include "../../../platform/store/registry.h"   // RegReadStr: the one reader of a stored value
#include "../../../platform/os/files.h"
#include "../../../platform/os/updates.h"
#include "version.h"
#include "../../../engine/include/pushmpc/pm_data_root.h"

namespace pm {

// ------------------------------------------------------------------------------------------------ G-SYNC profile
// The two G-SYNC scope values, both 0 off, 1 fullscreen only, 2 fullscreen and windowed (PushFPS docs\
// NVIDIA_GSYNC_PROFILE_2026-11-14.md): VRR_MODE 0x1194F158 ("GSYNC - Application Mode") and VRRREQUESTSTATE 0x1094F1F7
// ("GSYNC - Global Mode", which can be stored in a program's profile too). Apply writes 2 / 2 into the profile of each
// player: mpc-hc64.exe always (the player PushMPC installs into, what the button says), the other Windows players PushMPC
// integrates with (MPC-BE, PotPlayer, mpv, mpv.net, VLC) only when installed here (NvPlayerInstalled) or hosting the
// filter. The decisions are pm::vrr's engine (logic/vrr/policy.h ApplyNv / RestoreNv / StateNv, checked by logic_test over a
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
// a text value by its key's path; empty when the key or the value is not there
inline std::wstring RegTextAt(HKEY root, const wchar_t* key, const wchar_t* name, REGSAM view)
{
    HKEY k = nullptr;   // no key: no value (RegRead)
    RegOpenKeyExW(root, key, 0, KEY_READ | view, &k);
    const std::wstring v = RegReadStr(k, name);
    if (k) RegCloseKey(k);
    return v;
}
// MPC-BE (x64) on this machine: its registry install path (HKCU/HKLM Software\MPC-BE ExePath, an Uninstall entry named
// MPC-BE with InstallLocation), else %ProgramFiles%\MPC-BE x64 or \MPC-BE; the exe must exist
inline bool MpcBeInstalled()
{
    auto inFolder = [&](std::wstring dir) { if (dir.empty()) return false; if (dir.back() != L'\\') dir += L'\\'; return FileExists(dir + L"mpc-be64.exe"); };
    for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE })
        for (REGSAM view : { REGSAM(KEY_WOW64_64KEY), REGSAM(KEY_WOW64_32KEY) }) {
            std::wstring p = RegTextAt(root, L"Software\\MPC-BE", L"ExePath", view);
            if (!p.empty() && (FileExists(p) || inFolder(p))) return true;
            HKEY u = nullptr;
            if (RegOpenKeyExW(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, KEY_READ | view, &u) != ERROR_SUCCESS) continue;
            wchar_t sub[256];
            for (DWORD i = 0; ; ++i) {
                DWORD n = 256;
                if (RegEnumKeyExW(u, i, sub, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                const std::wstring key = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + sub;
                if (_wcsnicmp(RegTextAt(root, key.c_str(), L"DisplayName", view).c_str(), L"MPC-BE", 6) == 0 && inFolder(RegTextAt(root, key.c_str(), L"InstallLocation", view))) { RegCloseKey(u); return true; }
            }
            RegCloseKey(u);
        }
    wchar_t pf[MAX_PATH] = {};
    for (const wchar_t* var : { L"ProgramW6432", L"ProgramFiles" })
        if (pm_env_w(var, pf, MAX_PATH) && (inFolder(std::wstring(pf) + L"\\MPC-BE x64") || inFolder(std::wstring(pf) + L"\\MPC-BE"))) return true;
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
    return FileExists(p) ? p : std::wstring();
}
// a player of kNvPlayers on this machine (the installer's rules: pushmpc-install.ps1 Test-MpvFamily, the VLC and
// PotPlayer lookups): mpc-hc64.exe always; MPC-BE as above; the others on PATH, in their registry install folder
// (VLC InstallDir, PotPlayer ProgramPath), the usual program folders, scoop, or PushMPC's own mpv (<InstallDir>\mpv-native)
inline bool NvPlayerInstalled(const std::wstring& exe)
{
    if (_wcsicmp(exe.c_str(), kNvPlayers[0]) == 0) return true;
    if (_wcsicmp(exe.c_str(), kNvPlayers[1]) == 0) return MpcBeInstalled();
    wchar_t found[MAX_PATH] = {};
    if (SearchPathW(nullptr, exe.c_str(), nullptr, MAX_PATH, found, nullptr)) return true;
    for (HKEY root : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER }) {
        std::wstring d;
        if (_wcsicmp(exe.c_str(), L"vlc.exe") == 0) d = RegTextAt(root, L"SOFTWARE\\VideoLAN\\VLC", L"InstallDir", KEY_WOW64_64KEY);
        if (_wcsicmp(exe.c_str(), L"PotPlayerMini64.exe") == 0) d = RegTextAt(root, L"Software\\DAUM\\PotPlayerMini64", L"ProgramPath", KEY_WOW64_64KEY);
        if (d.empty()) continue;
        if (FileExists(d)) return true;   // ProgramPath may name the exe itself
        if (d.back() != L'\\') d += L'\\';
        if (FileExists(d + exe)) return true;
    }
    std::vector<std::wstring> rel;
    if (_wcsicmp(exe.c_str(), L"mpv.exe") == 0) rel = { L"mpv\\mpv.exe", L"mpv\\current\\mpv.exe" };
    else if (_wcsicmp(exe.c_str(), L"mpvnet.exe") == 0) rel = { L"mpv.net\\mpvnet.exe", L"mpv.net\\current\\mpvnet.exe" };
    else if (_wcsicmp(exe.c_str(), L"vlc.exe") == 0) rel = { L"VideoLAN\\VLC\\vlc.exe" };
    else if (_wcsicmp(exe.c_str(), L"PotPlayerMini64.exe") == 0) rel = { L"DAUM\\PotPlayer\\PotPlayerMini64.exe" };
    std::vector<std::wstring> roots;
    wchar_t v[MAX_PATH] = {};
    for (const wchar_t* var : { L"ProgramW6432", L"ProgramFiles", L"ProgramFiles(x86)" })
        if (pm_env_w(var, v, MAX_PATH)) roots.push_back(v);
    if (pm_env_w(L"LOCALAPPDATA", v, MAX_PATH)) roots.push_back(std::wstring(v) + L"\\Programs");
    if (pm_env_w(L"USERPROFILE", v, MAX_PATH)) roots.push_back(std::wstring(v) + L"\\scoop\\apps");
    for (const auto& r : roots) for (const auto& x : rel) if (FileExists(r + L"\\" + x)) return true;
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
// After a Plex or player update: "pushmpc-install.ps1 recheck" (hidden, as the user, never elevated; it asks for
// administrator permission with a normal UAC prompt only when the Plex proxy or a libmpv swap must go back in). Started
// once per player process when a PushMPC player starts, and only when one of those routes is installed. Replaces the
// logon tasks with the highest rights of earlier builds (no task may run a user-writable script elevated).
inline bool MaybeRecheckRoutes()
{
    static std::atomic<bool> s_done{ false };
    const std::wstring base = pm::InstallRoot();
    if (base.empty() || s_done.exchange(true)) return false;
    auto has = [&](const wchar_t* rel) { return GetFileAttributesW((base + rel).c_str()) != INVALID_FILE_ATTRIBUTES; };
    const std::wstring script = base + L"\\filter\\pushmpc-install.ps1";
    if (GetFileAttributesW(script.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    if (!has(L"\\libmpv-swap\\libmpv.json") && !has(L"\\plex\\plex.json") && !has(L"\\plexnative\\pushmpc-plex-native.ps1")) return false;
    wchar_t sys[MAX_PATH] = {};
    if (!GetSystemDirectoryW(sys, MAX_PATH)) return false;
    const std::wstring ps = std::wstring(sys) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    return StartHidden(ps, L"\"" + ps + L"\" -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File \"" + script +
                       L"\" recheck -InstallDir \"" + base + L"\"", CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, true);   // platform/os/updater_launch.h
}

}  // namespace pm
