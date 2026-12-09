// pm_data_root.h: THE per-user data root (logs, caches, the install's core/runtime/pmml, crash records) for every component.
// Order: the override env PUSHMPC_DATA_DIR (PM_DATA_DIR_ENV: the data root itself, read live on every call so a test's
// in-process SetEnvironmentVariable counts), else the known Local AppData folder + PM_DATA_FOLDER, else <LOCALAPPDATA> +
// PM_DATA_FOLDER; elsewhere the first of pm_data_roots (override first there too). Tests and harnesses set the override;
// nothing else in PushMPC resolves the folder. Kept apart from pm_root.h so pure headers do not pull in windows.h.
#pragma once
#include <string>
#include "pm_root.h"
#if defined(_WIN32)
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#endif

namespace pm {

inline std::wstring DataRoot()
{
#if defined(_WIN32)
    const auto env = [](const wchar_t* name) {
        wchar_t b[1024];
        const DWORD n = GetEnvironmentVariableW(name, b, 1024);
        return n && n < 1024 ? std::wstring(b, n) : std::wstring();
    };
    const std::string ovr = PM_DATA_DIR_ENV;
    if (std::wstring o = env(std::wstring(ovr.begin(), ovr.end()).c_str()); !o.empty()) return o;
    PWSTR p = nullptr;
    std::wstring la;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) la = p;
    CoTaskMemFree(p);
    if (la.empty()) la = env(L"LOCALAPPDATA");
    return la.empty() ? std::wstring() : DataRootWin(la);
#else
    const std::vector<std::string> r = DataRoots();
    return r.empty() ? std::wstring() : std::wstring(r[0].begin(), r[0].end());
#endif
}

// <data root>\<sub> (empty when there is no root)
inline std::wstring DataPath(const std::wstring& sub)
{
    const std::wstring r = DataRoot();
#if defined(_WIN32)
    return r.empty() ? r : r + L"\\" + sub;
#else
    return r.empty() ? r : r + L"/" + sub;
#endif
}

}  // namespace pm
