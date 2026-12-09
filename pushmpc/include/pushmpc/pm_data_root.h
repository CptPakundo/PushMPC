// pm_data_root.h: THE per-user data root (logs, caches, the install's core/runtime/pmml, crash records) for every component.
// Order: the override env PUSHMPC_DATA_DIR (PM_DATA_DIR_ENV: the data root itself, read live on every call so a test's
// in-process SetEnvironmentVariable counts), else the known Local AppData folder + PM_DATA_FOLDER, else <LOCALAPPDATA> +
// PM_DATA_FOLDER; elsewhere the first of pm_data_roots (override first there too). Tests and harnesses set the override;
// nothing else in PushMPC resolves the folder. Kept apart from pm_root.h so pure headers do not pull in windows.h.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>
#include "pm_root.h"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX   // std::min / std::max in every includer
#endif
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

// a usable pmml runtime folder holds any of these files (relative). The default: an ONNX Runtime (ort\<core|directml>\);
// a host whose backends need no ONNX Runtime passes its own (ncnn / webgpu: graphs/synth-yuv.onnx).
using MlMarks = std::vector<std::filesystem::path>;
inline MlMarks OrtMarks()
{
#if defined(_WIN32)
    const char* lib = "onnxruntime.dll";
#elif defined(__APPLE__)
    const char* lib = "libonnxruntime.dylib";
#else
    const char* lib = "libonnxruntime.so";
#endif
    return {std::filesystem::path("ort") / "core" / lib, std::filesystem::path("ort") / "directml" / lib};
}
// the hosts' checks: pmml's graphs (the ncnn / webgpu / ORT ml backends); the anime upscaler model (Kodi, VLC 3)
inline MlMarks GraphMarks() { return {std::filesystem::path("graphs") / "synth-yuv.onnx"}; }
inline MlMarks AnimeSrMarks() { return {std::filesystem::path("graphs") / "anime-sr" / "ArtCNN_C4F16.onnx"}; }

// pmml's runtime folder, the pick on given inputs (pure: the contract rows pass temp folders): a set env is authoritative
// (that folder or none: a test's or user's override never silently picks another), else the stored setting, else the first
// <dir>\pmml walking up from walkFrom's folder, else the first of data. Empty when none is usable (holds one of marks).
inline std::filesystem::path MlRuntimeFolder(const std::filesystem::path& env, const std::filesystem::path& reg,
                                             const std::filesystem::path& walkFrom, const std::vector<std::filesystem::path>& data,
                                             const MlMarks& marks = OrtMarks())
{
    namespace fs = std::filesystem;
    const auto ok = [&marks](const fs::path& p) {
        std::error_code ec;
        for (const fs::path& m : marks)
            if (!p.empty() && fs::is_regular_file(p / m, ec)) return true;
        return false;
    };
    if (!env.empty()) return ok(env) ? env : fs::path();
    if (ok(reg)) return reg;
    for (fs::path p = walkFrom.parent_path(); !p.empty() && p != p.root_path(); p = p.parent_path())
        if (ok(p / "pmml")) return p / "pmml";
    for (const auto& d : data) if (ok(d)) return d;
    return {};
}

// the stored MlRuntime setting: HKCU <root> MlRuntime on Windows; elsewhere none here (a host passes its settings file's value)
inline std::filesystem::path StoredMlRuntime()
{
#if defined(_WIN32)
    wchar_t buf[1024]{};
    DWORD size = sizeof(buf);
    return RegGetValueW(HKEY_CURRENT_USER, Root().c_str(), L"MlRuntime", RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS ? buf : L"";
#else
    return {};
#endif
}

// The live pick, the same order on every OS and host: PMML_RUNTIME, the stored setting (default StoredMlRuntime(); a host
// passes its own ReadSetting("MlRuntime")), the calling module (<install>\core\pushcore.dll -> <install>\pmml; Windows), the
// data roots; usable = holds one of marks (the host's check). A per-call option (a host's ml_runtime) stays above this.
inline std::filesystem::path MlRuntimeFolder(const std::filesystem::path& stored = StoredMlRuntime(), const MlMarks& marks = OrtMarks())
{
    namespace fs = std::filesystem;
#if defined(_WIN32)
    wchar_t path[MAX_PATH]{};
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&StoredMlRuntime), &self))
        GetModuleFileNameW(self, path, MAX_PATH);
    return MlRuntimeFolder(EnvW(L"PMML_RUNTIME"), stored, path, {DataPath(L"pmml")}, marks);
#else
    const char* e = std::getenv("PMML_RUNTIME");
    const std::vector<std::string> d = DataRoots("pmml");
    return MlRuntimeFolder(e ? fs::path(e) : fs::path(), stored, {}, std::vector<fs::path>(d.begin(), d.end()), marks);
#endif
}

// the same pick for a host's narrow file APIs. storedOffWindows: the host's ReadSetting("MlRuntime") (its settings file);
// on Windows that is the registry value StoredMlRuntime() reads wide. Empty when none is usable or the folder has no
// narrow form.
inline std::string MlRuntimeDirA(const MlMarks& marks, [[maybe_unused]] const std::string& storedOffWindows = {})
{
#if defined(_WIN32)
    try { return MlRuntimeFolder(StoredMlRuntime(), marks).string(); } catch (...) { return {}; }
#else
    return MlRuntimeFolder(storedOffWindows, marks).string();
#endif
}

}  // namespace pm
