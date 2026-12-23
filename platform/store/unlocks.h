// platform/store/unlocks.h - the unlock switches as this PC stores them (Windows): PUSHMPC_DISABLE_<NAME>, else HKCU\...\Unlocks <Name>.
// The one reader (ReadUnlockMode) of the engine, its hosts, the companion app and the updater; names and rules: logic/settings/unlocks.h.
#pragma once
#include "../../base/env.h"   // the one environment reader
#include "../../engine/include/pushmpc/pm_root.h"
#include "../../logic/settings/unlocks.h"
#include <windows.h>

namespace pmu {

// the mode from the environment and the registry (the environment's off wins)
inline UnlockMode ReadUnlockMode(Unlock u, std::wstring* source = nullptr)
{
    if (EnvOn(pm_env_wstr(EnvName(u).c_str()))) { if (source) *source = EnvName(u) + L"=1"; return UnlockMode::Off; }
    DWORD v = 0, sz = sizeof(v), type = 0;
    HKEY k = nullptr;
    UnlockMode m = UnlockMode::Auto;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubUnlocks).c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, UnlockName(u), nullptr, &type, reinterpret_cast<BYTE*>(&v), &sz) == ERROR_SUCCESS && type == REG_DWORD) {
            m = v == 0 ? UnlockMode::Off : UnlockMode::On;
            if (source) *source = std::wstring(L"HKCU\\") + pm::Root() + L"\\" + pm::names::kRegSubUnlocks + L"\\" + UnlockName(u) + (v == 0 ? L" = 0" : L" = 1");
        }
        RegCloseKey(k);
    }
    return m;
}

} // namespace pmu
