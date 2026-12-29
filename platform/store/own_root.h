// own_root.h: the one private registry root AND data folder of a test process, so a test that writes settings or app data never
// reaches the real ones. pm_root.h SetRoot points this process, and the libraries and children it starts later, at
// <kRegRoot>-test-<who>-<pid>; the data-root override (PM_DATA_DIR_ENV, read live by pm::DataRoot and pm_data_roots) at a folder
// of the same name in the runner's scratch (PM_TEST_SCRATCH, else TEMP): make it first (before a host library is loaded).
// Holds(who) is the guard a writing row checks before its first write: both roots are this run's own. At the end the found
// roots come back and both test roots are deleted. TEST-ONLY: no product unit includes this (check: Grep own_root.h).
#pragma once
#include <windows.h>
#include <filesystem>
#include <string>
#include "../../base/env.h"
#include "../../engine/include/pushmpc/pm_root.h"

namespace pm::test {
struct OwnRoot {
    const std::wstring root, found, data, dataWas;
    explicit OwnRoot(const wchar_t* who) : root(Name(who)), found(SetRoot(root)), data(Data(who)), dataWas(pm_env_wstr(L"PUSHMPC_DATA_DIR")) {
        std::error_code ec; std::filesystem::create_directories(data, ec);
        _wputenv_s(L"PUSHMPC_DATA_DIR", data.c_str());
    }
    OwnRoot(const OwnRoot&) = delete;
    ~OwnRoot() { _wputenv_s(L"PUSHMPC_DATA_DIR", dataWas.c_str()); std::error_code ec; std::filesystem::remove_all(data, ec); SetRoot(found); RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str()); }
    static std::wstring Name(const wchar_t* who) { return std::wstring(names::kRegRoot) + L"-test-" + who + L"-" + std::to_wstring(GetCurrentProcessId()); }
    static std::wstring Data(const wchar_t* who) {
        const std::wstring s = pm_env_wstr(L"PM_TEST_SCRATCH"), n = Name(who);
        return ((s.empty() ? std::filesystem::temp_directory_path() : std::filesystem::path(s)) / n.substr(n.rfind(L'\\') + 1)).wstring();
    }
    static bool Holds(const wchar_t* who) { return Root() == Name(who) && pm_env_wstr(L"PUSHMPC_DATA_DIR") == Data(who); }
};
}  // namespace pm::test
