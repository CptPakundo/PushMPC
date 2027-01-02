// The one owner of the update check: its settings key, the user's choice (Enabled, Channel), what the updater wrote there, and its starts.
// AskUpdate = the automatic check under the one rule (updater_launch.h: the choice, once per process), asked by every player route when a video
// starts (live_show.h) and by the app when it opens; the updater itself waits until the video runs steadily, looks for newer versions once a day, and swaps files only when no player
// holds them. PutUpdate = the last player has closed: what is loaded goes in, nothing is looked for. Knows no player. Windows; elsewhere there is no updater to start yet.
#pragma once
#ifdef _WIN32
#include "../../engine/include/pushmpc/pm_data_root.h"
#include "updater_launch.h"

namespace pm {

inline std::wstring UpdateKey() { return RegKey(names::kRegSubUpdate); }
// waits: the units ("|"-separated) that are ready and wait for a player to close; waitsFor: which one holds them; waitsSince: ISO, UTC
// cardWaits: what waits for a free graphics card, the updater's one value (logic/update/card_wait.h)
struct UpdateInfo { std::wstring status, available, lastCheck, message, installed, channel = L"Stable", waits, waitsFor, waitsSince, cardWaits; bool enabled = true; };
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
    u.status = RegStr(k, L"Status"); u.available = RegStr(k, L"AvailableVersion"); u.lastCheck = RegStr(k, L"LastCheck"); u.message = RegStr(k, L"Message"); u.installed = RegStr(k, L"InstalledVersion");
    u.waits = RegStr(k, L"Waits"); u.waitsFor = RegStr(k, L"WaitsFor"); u.waitsSince = RegStr(k, L"WaitsSince"); u.cardWaits = RegStr(k, L"CardWaits");
    const std::wstring ch = RegStr(k, L"Channel"); if (!ch.empty()) u.channel = ch;
    const std::wstring en = RegStr(k, L"Enabled"); u.enabled = en != L"0";
    RegCloseKey(k);
    return u;
}
inline bool HaveUpdater() { return GetFileAttributesW(UpdaterPath().c_str()) != INVALID_FILE_ATTRIBUTES; }
inline bool LaunchUpdater(const wchar_t* arg) { return LaunchUpdaterAt(UpdaterPath(), arg); }
// the user's choice; the updater's logon task exists only while automatic updates are on, so a changed one is told (never on the asking thread)
inline void WriteUpdatePrefs(bool enabled, const std::wstring& channel)
{
    const bool was = ReadUpdateInfo().enabled; HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, UpdateKey().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    const DWORD e = enabled ? 1 : 0; RegSetValueExW(k, L"Enabled", 0, REG_DWORD, (const BYTE*)&e, sizeof(e));
    RegSetValueExW(k, L"Channel", 0, REG_SZ, (const BYTE*)channel.c_str(), DWORD((channel.size() + 1) * 2));
    RegCloseKey(k);
    if (was != enabled && HaveUpdater()) PostLaunch([] { LaunchUpdater(L"--sync-task"); });
}
inline AutoAsks& UpdateAsks() { static AutoAsks asks; return asks; }
inline void AskUpdate() { if (HaveUpdater()) RequestAutoUpdate(UpdateAsks(), UpdateKey(), nullptr, LaunchUpdater); }
inline void PutUpdate() { LaunchUpdaterAt(UpdaterPath(), L"--auto --put", nullptr, false); }

}  // namespace pm
#else
namespace pm { inline void AskUpdate() {} inline void PutUpdate() {} }   // Linux and macOS: no updater is built for them yet
#endif
