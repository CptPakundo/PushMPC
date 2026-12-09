// pm_data_root.h: THE per-user data root (logs, caches, the install's core/runtime/pmml, crash records) for every component.
// Order: the override env PUSHMPC_DATA_DIR (PM_DATA_DIR_ENV: the data root itself, read live on every call so a test's
// in-process SetEnvironmentVariable counts), else the known Local AppData folder + PM_DATA_FOLDER, else <LOCALAPPDATA> +
// PM_DATA_FOLDER; elsewhere the first of pm_data_roots (override first there too). Tests and harnesses set the override;
// nothing else in PushMPC resolves the folder. Kept apart from pm_root.h so pure headers do not pull in windows.h.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <string>
#include "pm_root.h"
#if defined(_WIN32)
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#endif

namespace pm {

#if defined(_WIN32)
// an environment value, wide (read live; empty when unset or longer than 1023 characters)
inline std::wstring EnvW(const wchar_t* name)
{
    wchar_t b[1024];
    const DWORD n = GetEnvironmentVariableW(name, b, 1024);
    return n && n < 1024 ? std::wstring(b, n) : std::wstring();
}
#endif

inline std::wstring DataRoot()
{
#if defined(_WIN32)
    const auto env = EnvW;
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

// pmml's runtime folder (ort\<flavor>\ with an ONNX Runtime library): PMML_RUNTIME, else HKCU <root> MlRuntime, else the
// first <dir>\pmml walking up from the calling module (<install>\core\pushcore.dll -> <install>\pmml), else
// DataPath("pmml"); elsewhere PMML_RUNTIME, else the first of DataRoots("pmml"). Empty when none holds a runtime.
inline std::filesystem::path MlRuntimeFolder()
{
    namespace fs = std::filesystem;
    const auto ok = [](const fs::path& p) {
        std::error_code ec;
        for (const char* f : {"core", "directml"})
#if defined(_WIN32)
            if (!p.empty() && fs::is_regular_file(p / "ort" / f / "onnxruntime.dll", ec)) return true;
#elif defined(__APPLE__)
            if (!p.empty() && fs::is_regular_file(p / "ort" / f / "libonnxruntime.dylib", ec)) return true;
#else
            if (!p.empty() && fs::is_regular_file(p / "ort" / f / "libonnxruntime.so", ec)) return true;
#endif
        return false;
    };
#if defined(_WIN32)
    if (const fs::path e = EnvW(L"PMML_RUNTIME"); ok(e)) return e;
    wchar_t buf[1024]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, Root().c_str(), L"MlRuntime", RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS && ok(buf)) return buf;
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&MlRuntimeFolder), &self)) {
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(self, path, MAX_PATH);
        for (fs::path p = fs::path(path).parent_path(); !p.empty() && p != p.root_path(); p = p.parent_path())
            if (ok(p / L"pmml")) return p / L"pmml";
    }
    if (const fs::path d = DataPath(L"pmml"); ok(d)) return d;
#else
    if (const char* e = std::getenv("PMML_RUNTIME"); e && *e && ok(fs::path(e))) return fs::path(e);
    for (const auto& d : DataRoots("pmml")) if (ok(d)) return d;
#endif
    return {};
}

}  // namespace pm
