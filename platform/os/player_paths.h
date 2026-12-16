// Where a Windows player's program is on this PC, for the settings that belong to one program (display/vrr_switch.h): its registry install
// path, the usual program folders, scoop, PATH (the installer's rules: pushmpc-install.ps1 Test-MpvFamily, the VLC and PotPlayer
// lookups). Moved from routes/dshow/src/PushMpcExtras.h.
#pragma once
#include "win.h"
#include <string>
#include <vector>
#include "../../base/env.h"   // the one environment reader
#include "../../engine/include/pushmpc/pm_data_root.h"   // InstallRoot
#include "../store/registry.h"   // RegReadStr: the one reader of a stored value
#include "files.h"

namespace pm {

// a text value by its key's path; empty when the key or the value is not there
inline std::wstring RegTextAt(HKEY root, const wchar_t* key, const wchar_t* name, REGSAM view)
{
    HKEY k = nullptr;   // no key: no value (RegRead)
    RegOpenKeyExW(root, key, 0, KEY_READ | view, &k);
    const std::wstring v = RegReadStr(k, name);
    if (k) RegCloseKey(k);
    return v;
}
// the exe itself, or the exe in that folder; empty: not there
inline std::wstring ExeAt(std::wstring at, const wchar_t* exe)
{
    if (at.empty()) return {};
    const size_t n = at.size(), m = wcslen(exe);
    if (n > m && _wcsicmp(at.c_str() + n - m, exe) == 0) return FileExists(at) ? at : std::wstring();
    if (at.back() != L'\\') at += L'\\';
    return FileExists(at + exe) ? at + exe : std::wstring();
}
// MPC-BE (x64): HKCU/HKLM Software\MPC-BE ExePath, else an Uninstall entry named MPC-BE with InstallLocation
inline std::wstring MpcBeFromRegistry(const wchar_t* exe)
{
    constexpr DWORD kKeyChars = 256;   // a key's longest name and its end
    const std::wstring uninstall = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE })
        for (REGSAM view : { REGSAM(KEY_WOW64_64KEY), REGSAM(KEY_WOW64_32KEY) }) {
            if (std::wstring p = ExeAt(RegTextAt(root, L"Software\\MPC-BE", L"ExePath", view), exe); !p.empty()) return p;
            HKEY u = nullptr; std::wstring found; wchar_t sub[kKeyChars];
            if (RegOpenKeyExW(root, uninstall.c_str(), 0, KEY_READ | view, &u) != ERROR_SUCCESS) continue;
            for (DWORD i = 0, n = kKeyChars; found.empty() && RegEnumKeyExW(u, i, sub, &n, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; ++i, n = kKeyChars) {
                const std::wstring key = uninstall + L"\\" + sub;
                if (_wcsnicmp(RegTextAt(root, key.c_str(), L"DisplayName", view).c_str(), L"MPC-BE", wcslen(L"MPC-BE")) == 0) found = ExeAt(RegTextAt(root, key.c_str(), L"InstallLocation", view), exe);
            }
            RegCloseKey(u);
            if (!found.empty()) return found;
        }
    return {};
}
// PushMPC's own mpv (empty: not there)
inline std::wstring OwnMpvPath() { const std::wstring r = InstallRoot(); return r.empty() ? r : ExeAt(r + L"\\mpv-native", L"mpv.exe"); }

struct PlayerPlace { const wchar_t* exe; const wchar_t* key; const wchar_t* value; const wchar_t* dirs[3]; };   // dirs: below a program folder
inline constexpr PlayerPlace kPlayerPlaces[] = {
    { L"mpc-hc64.exe", L"Software\\MPC-HC\\MPC-HC", L"ExePath", { L"MPC-HC" } },
    { L"mpc-be64.exe", nullptr, nullptr, { L"MPC-BE x64", L"MPC-BE" } },
    { L"PotPlayerMini64.exe", L"Software\\DAUM\\PotPlayerMini64", L"ProgramPath", { L"DAUM\\PotPlayer" } },
    { L"mpv.exe", nullptr, nullptr, { L"mpv", L"mpv\\current" } },
    { L"mpvnet.exe", nullptr, nullptr, { L"mpv.net", L"mpv.net\\current" } },
    { L"vlc.exe", L"SOFTWARE\\VideoLAN\\VLC", L"InstallDir", { L"VideoLAN\\VLC" } },
};
// the player's program, full path; empty: not found on this PC
inline std::wstring FindPlayer(const wchar_t* exe)
{
    const PlayerPlace* at = nullptr;
    for (const PlayerPlace& p : kPlayerPlaces) if (_wcsicmp(p.exe, exe) == 0) at = &p;
    if (!at) return {};
    std::wstring p;
    if (_wcsicmp(exe, L"mpc-be64.exe") == 0) p = MpcBeFromRegistry(exe);
    else if (wchar_t found[MAX_PATH] = {}; SearchPathW(nullptr, exe, nullptr, MAX_PATH, found, nullptr)) return found;
    if (at->key) for (HKEY root : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER }) if (p.empty()) p = ExeAt(RegTextAt(root, at->key, at->value, KEY_WOW64_64KEY), exe);
    for (const auto& [var, below] : { std::pair(L"ProgramW6432", L""), { L"ProgramFiles", L"" }, { L"ProgramFiles(x86)", L"" }, { L"LOCALAPPDATA", L"\\Programs" }, { L"USERPROFILE", L"\\scoop\\apps" } }) {
        wchar_t v[MAX_PATH] = {};
        if (p.empty() && pm_env_w(var, v, MAX_PATH)) for (const wchar_t* d : at->dirs) if (d && p.empty()) p = ExeAt(std::wstring(v) + below + L"\\" + d, exe);
    }
    return p;
}

}  // namespace pm
