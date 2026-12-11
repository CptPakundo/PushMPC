// PushMPC's settings as Windows keeps them: HKCU\Software\PushMPC (REG_SZ unless the row is a DWORD, absent = the default). What a
// value means is the table's (logic/settings/stored.h); this file only gets, puts and deletes values by name.
// tests/contract/settings_corpus replays every stored value through LoadSettings and the raw writer.
// Debug and test values stay in HKCU\Software\PushMPC\Filter (ReadConfig, routes/dshow/src/config.cpp).
#pragma once
#include <windows.h>
#include "logic/settings/stored.h"
#include "platform/os/writer_lock.h"

namespace pm {

// the settings key is the root itself (pm::Root(), names table kRegRoot)
inline std::wstring SettingsKey() { return Root(); }

// a value as text: REG_SZ / REG_EXPAND_SZ as it is (longer than the buffer = none), REG_DWORD in decimal, any other type = none
inline stored::Value RegRead(HKEY k, const wchar_t* name)
{
    wchar_t buf[256] = {};
    DWORD sz = sizeof(buf) - 2, type = 0, d = 0;
    if (!k) return {};
    if (RegQueryValueExW(k, name, nullptr, &type, (BYTE*)buf, &sz) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) return { buf };
    if (type != REG_DWORD) return {};
    sz = sizeof(d);
    if (RegQueryValueExW(k, name, nullptr, &type, (BYTE*)&d, &sz) != ERROR_SUCCESS) return {};
    return { std::to_wstring(d), true };
}
inline std::wstring RegReadStr(HKEY k, const wchar_t* name) { return RegRead(k, name).text; }
inline Settings LoadSettings()
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    const Settings s = stored::Read([&](const char* name) { return RegRead(k, stored::Wide(name).c_str()); });
    RegCloseKey(k);
    return s;
}
namespace detail {
inline bool SaveAll(const Settings& s)   // the whole set; only UpdateSettings calls it (and the corpus, on its scratch key)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    stored::Write(s, [&](const char* name, const stored::Value& v) {
        const DWORD d = v.text != L"0";
        const bool n = v.number;
        RegSetValueExW(k, stored::Wide(name).c_str(), 0, n ? REG_DWORD : REG_SZ, n ? (const BYTE*)&d : (const BYTE*)v.text.c_str(), n ? DWORD(sizeof d) : DWORD((v.text.size() + 1) * sizeof(wchar_t)));
    }, [&](const char* name) { RegDeleteValueW(k, stored::Wide(name).c_str()); });
    RegCloseKey(k);
    return true;
}
}  // namespace detail

// The ONE writer of the settings (the property page, the companion app): fn(Settings&) gets them as stored now, under the lock
template <class F> StoreSave UpdateSettings(F&& fn) { return UpdateStored(names::kSettingsWriteMutexWin, LoadSettings, detail::SaveAll, fn); }

}  // namespace pm
