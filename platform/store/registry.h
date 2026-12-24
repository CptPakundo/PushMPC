// PushMPC's settings as Windows keeps them: HKCU\Software\PushMPC (REG_SZ unless the row is a DWORD, absent = the default). What a
// value means is the table's (logic/settings/stored.h); this file only gets, puts and deletes values by name.
// tests/contract/settings_corpus replays every stored value through LoadSettings and the raw writer.
// Debug and test values stay in HKCU\Software\PushMPC\Filter (ReadConfig, routes/dshow/src/config.cpp).
#pragma once
#include <windows.h>
#include "../../logic/settings/stored.h"   // path-independent, as stored.h: hosts without the root on their include path read here too
#include "../os/writer_lock.h"
#include "policy_files.h"   // Bind: the user's Auto policy files, bound by this reader

namespace pm {

// the settings key is the root itself (pm::Root(), names table kRegRoot)
inline std::wstring SettingsKey() { return Root(); }

// a value as text, read at its own size (how long a row's text may be is the row's maxLen, stored.h): REG_SZ / REG_EXPAND_SZ as
// it is, REG_DWORD in decimal, any other type = none
inline stored::Value RegRead(HKEY k, const wchar_t* name)
{
    DWORD sz = 0, type = 0;
    if (!k || RegQueryValueExW(k, name, nullptr, &type, nullptr, &sz) != ERROR_SUCCESS) return {};
    std::wstring s(sz / sizeof(wchar_t) + 2, L'\0');   // + a DWORD's tail and the text's end
    sz = DWORD(s.size() * sizeof(wchar_t));
    if (RegQueryValueExW(k, name, nullptr, &type, (BYTE*)s.data(), &sz) != ERROR_SUCCESS) return {};
    if (type == REG_DWORD) return { std::to_wstring(*(const DWORD*)s.data()), true };
    return type == REG_SZ || type == REG_EXPAND_SZ ? stored::Value{ s.c_str() } : stored::Value{};
}
inline std::wstring RegReadStr(HKEY k, const wchar_t* name) { return RegRead(k, name).text; }
// store, route: as stored::Read (the hosts read it as a typed store, for their player route: platform.h StoredSettings); the stored
// preset id resolves in the policy set this load binds
inline Settings LoadSettings(stored::Store store = stored::kRegistry, RouteId route = kRouteCount)
{
    policy_files::Bind();   // the user's Auto policy files, again when their folder moved
    HKEY k = nullptr;   // no key: every value absent (RegRead)
    RegOpenKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, KEY_READ, &k);
    const Settings s = stored::Read([&](const char* name) { return RegRead(k, stored::Wide(name).c_str()); }, settings::kTable, store, route);
    if (k) RegCloseKey(k);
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
template <class F> StoreSave UpdateSettings(F&& fn) { return UpdateStored(names::kSettingsWriteMutexWin, [] { return LoadSettings(); }, detail::SaveAll, fn); }

}  // namespace pm
