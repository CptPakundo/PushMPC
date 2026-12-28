// pm_data_root.h: THE per-user data root (logs, caches, policy files, crash records) and THE install's folder (InstallRoot: core,
// runtime, pmml, filter, ...; the data root unless Setup was given another) for every component.
// Order: the override env PUSHMPC_DATA_DIR (PM_DATA_DIR_ENV: the data root itself, read live on every call so a test's
// in-process SetEnvironmentVariable counts), else the known Local AppData folder + PM_DATA_FOLDER, else <LOCALAPPDATA> +
// PM_DATA_FOLDER; elsewhere the first of pm_data_roots (override first there too). Tests and harnesses set the override;
// nothing else in PushMPC resolves the folder. On Windows the bodies that need Win32 live in ../../src/pm_data_root.cpp
// (cmake/pm_data_root.cmake: one static library each binary links), so this header brings no windows.h to any includer.
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>
#include "pm_root.h"
#include "../../../base/utf8.h"   // the folder as UTF-8 text, as every sink opens it (D20)
namespace pm {

#if defined(_WIN32)
std::wstring DataRoot();
#else
inline std::wstring DataRoot()
{
    const std::vector<std::string> r = DataRoots();
    return r.empty() ? std::wstring() : std::wstring(r[0].begin(), r[0].end());
}
#endif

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
// a host whose backends need no ONNX Runtime passes its own (ncnn / webgpu: graphs/addt.onnx).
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
// the hosts' checks: pmml's graphs (the ncnn / webgpu / ORT ml backends), by the one whose name every kind of them has (make_graphs.py); the anime upscaler model (Kodi, VLC 3)
inline MlMarks GraphMarks() { return {std::filesystem::path("graphs") / "addt.onnx"}; }
inline MlMarks AnimeSrMarks() { return {std::filesystem::path("graphs") / "anime-sr" / "ArtCNN_C4F16.onnx"}; }

inline bool Holds(const std::filesystem::path& p, const MlMarks& marks)
{
    std::error_code ec;
    for (const std::filesystem::path& m : marks)
        if (!p.empty() && std::filesystem::is_regular_file(p / m, ec)) return true;
    return false;
}
// a part of the install, the pick on given inputs: the first <dir>/sub walking up from walkFrom's folder (a module of the install: Setup's
// folder need not be the data root), else the first of data (the part's own folders); empty when none holds one of marks
inline std::filesystem::path InstalledFolder(const std::filesystem::path& sub, const std::filesystem::path& walkFrom,
                                             const std::vector<std::filesystem::path>& data, const MlMarks& marks)
{
    for (std::filesystem::path p = walkFrom.parent_path(); !p.empty() && p != p.root_path(); p = p.parent_path())
        if (Holds(p / sub, marks)) return p / sub;
    for (const auto& d : data) if (Holds(d, marks)) return d;
    return {};
}
// the install's folder, the pick on given inputs: the first folder walking up from walkFrom's that holds the deployed filter, else a
// set override (a test's data root), else the registered filter's install when its files are there (a module copied into a
// player's own folder is outside the install), else the data root
inline std::filesystem::path InstallRoot(const std::filesystem::path& walkFrom, const std::filesystem::path& over,
                                         const std::filesystem::path& registeredFilter, const std::filesystem::path& data)
{
    const MlMarks deployed{"manifest.txt"};
    if (const std::filesystem::path f = InstalledFolder("filter", walkFrom, {}, deployed); !f.empty()) return f.parent_path();
    if (!over.empty()) return over;
    return Holds(registeredFilter.parent_path(), deployed) ? registeredFilter.parent_path().parent_path() : data;
}
#if defined(_WIN32)
// the live ones, from the calling module: a part by its marks, the install's folder, and <install>\<sub> unless the stored
// folder override (HKCU <root>\Filter, value named so) is set
std::filesystem::path InstalledFolder(const std::filesystem::path& sub, const MlMarks& marks);
std::wstring InstallRoot();
std::wstring InstalledPart(const std::wstring& sub, const wchar_t* override = nullptr);
inline std::wstring UpdaterPath() { return InstalledPart(names::kUpdaterExe); }   // the filter's launches and the player's helper (platform/os/keeper.h)
#else
inline std::wstring InstalledPart(const std::wstring& sub) { return DataPath(sub); }
#endif

// pmml's runtime folder, the pick on given inputs (pure: the contract rows pass temp folders): a set env is authoritative
// (that folder or none: a test's or user's override never silently picks another), else the stored setting, else the first
// <dir>\pmml walking up from walkFrom's folder, else the first of data. Empty when none is usable (holds one of marks).
inline std::filesystem::path MlRuntimeFolder(const std::filesystem::path& env, const std::filesystem::path& reg,
                                             const std::filesystem::path& walkFrom, const std::vector<std::filesystem::path>& data,
                                             const MlMarks& marks = OrtMarks())
{
    if (!env.empty()) return Holds(env, marks) ? env : std::filesystem::path();
    return Holds(reg, marks) ? reg : InstalledFolder("pmml", walkFrom, data, marks);
}

// the stored MlRuntime row (Windows: LoadSettings, the one reader of HKCU <root>); elsewhere none here (a host passes its settings file's value)
// The live pick, the same order on every OS and host: PMML_RUNTIME, the stored setting (default StoredMlRuntime(); a host
// passes its own MlRuntime row), the calling module (<install>\core\pushcore.dll -> <install>\pmml; Windows: the
// binary that linked pm_data_root.cpp, whose StoredMlRuntime is the anchor), the data roots; usable = holds one of marks
// (the host's check). A per-call option (a host's ml_runtime) stays above this.
#if defined(_WIN32)
std::filesystem::path StoredMlRuntime();
std::filesystem::path MlRuntimeFolder(const std::filesystem::path& stored = StoredMlRuntime(), const MlMarks& marks = OrtMarks());
#else
inline std::filesystem::path StoredMlRuntime() { return {}; }
inline std::filesystem::path MlRuntimeFolder(const std::filesystem::path& stored = StoredMlRuntime(), const MlMarks& marks = OrtMarks())
{
    namespace fs = std::filesystem;
    const char* e = pm_env("PMML_RUNTIME");
    const std::vector<std::string> d = DataRoots("pmml");
    return MlRuntimeFolder(e ? fs::path(e) : fs::path(), stored, {}, std::vector<fs::path>(d.begin(), d.end()), marks);
}
#endif

// the same pick for a host's narrow file APIs. storedOffWindows: the host's MlRuntime row (its settings file);
// on Windows that is the registry value StoredMlRuntime() reads wide. Empty when none is usable or the folder has no
// narrow form.
inline std::string MlRuntimeDirA(const MlMarks& marks, [[maybe_unused]] const std::string& storedOffWindows = {})
{
#if defined(_WIN32)
    try { return stored::Text(MlRuntimeFolder(StoredMlRuntime(), marks)); } catch (...) { return {}; }
#else
    return stored::Text(MlRuntimeFolder(storedOffWindows, marks));
#endif
}

}  // namespace pm
