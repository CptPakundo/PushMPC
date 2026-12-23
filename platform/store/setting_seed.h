// A stored word of one settings row for a test, in the run's own registry root (own_root.h): the row's key from the settings table. TEST-ONLY,
// as own_root.h.
#pragma once
#include <windows.h>
#include <cwchar>
#include <string>
#include "../../engine/include/pushmpc/pm_root.h"
#include "../../logic/settings/settings_table.h"

namespace pm::test {
inline bool SeedSetting(int row, const wchar_t* word)
{
    const std::string key = pm::settings::kTable[row].key;
    return RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), std::wstring(key.begin(), key.end()).c_str(), REG_SZ, word, DWORD((wcslen(word) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}
inline bool SeedSwitch(int row, DWORD on)   // a setting stored as 0 or 1
{
    const std::string key = pm::settings::kTable[row].key;
    return RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), std::wstring(key.begin(), key.end()).c_str(), REG_DWORD, &on, sizeof(on)) == ERROR_SUCCESS;
}
}  // namespace pm::test
