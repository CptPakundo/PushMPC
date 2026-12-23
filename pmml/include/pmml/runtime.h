// SPDX-License-Identifier: GPL-3.0-or-later
// runtime.h: the ONE owner of which ONNX Runtime / DirectML a player process loads (design notes-dml-1d, owner O1).
// Rule: per process at most one DirectML.dll, one DirectML-flavor onnxruntime.dll and one onnxruntime.dll of every other
// flavor (core: TensorRT-RTX / OpenVINO / QNN / CPU). The pick depends only on the installed folders (pickMlRuntime), never on
// play order; the latch is the process's loaded-module list itself (acquireMlRuntime), so it holds across every module that
// links pmml statically (filter, pushcore, engine). DirectML is a delay-load import of ORT: its DirectML.dll is loaded first,
// by full path, from the same pair.
#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace pmml {

struct RuntimePair {
    std::filesystem::path dml, ort;   // dml empty for flavors other than directml
    std::string origin;
    bool empty() const { return ort.empty(); }
};

struct RuntimeRoots {
    std::vector<std::filesystem::path> overrides;   // directml only: folders holding the pair (absolute, else ignored)
    std::filesystem::path pmml;                     // pmml's runtime folder (ort\<flavor>\)
    std::filesystem::path app;                      // the engine's application root (<data root>\runtime)
    std::filesystem::path runtime;                  // the graph's runtime folder (PushFlow's is <runtime>\pushflow); empty = <app>\runtime\experimental
};

inline const wchar_t* ortFileName() {
#if defined(_WIN32)
    return L"onnxruntime.dll";
#elif defined(__APPLE__)
    return L"libonnxruntime.dylib";
#else
    return L"libonnxruntime.so";
#endif
}

// The pair for a flavor from the installed folders: the first candidate whose files all exist (never a mixed pair).
// directml: overrides -> pmml ort\directml -> the VFG folders -> Veyra's RIFE component -> PushFlow's folder last.
inline RuntimePair pickMlRuntime(const std::string& flavor, const RuntimeRoots& r, const std::function<bool(const std::filesystem::path&)>& exists) {
    namespace fs = std::filesystem;
    const bool dml = flavor == "directml";
    std::vector<RuntimePair> c;
    const auto pair = [&](const fs::path& d, const fs::path& o, const std::string& origin) {
        if (d.is_absolute() && o.is_absolute()) c.push_back({dml ? (d / L"DirectML.dll").lexically_normal() : fs::path(), (o / ortFileName()).lexically_normal(), origin});
    };
    const auto dir = [&](const fs::path& d, const std::string& origin) { pair(d, d, origin); };
    if (dml) for (const auto& o : r.overrides) dir(o, "override");
    if (!r.pmml.empty()) dir(r.pmml / L"ort" / flavor, "pmml ort\\" + flavor);
    if (dml && !r.app.empty()) {
        const fs::path rt = r.app / L"runtime", comp = r.app / L"runtime_local" / L"components";
        for (const char* n : {"amd-vfg", "vfg-dml", "nvidia-vfg"}) dir(rt / n, std::string("runtime\\") + n);
        dir(comp / L"amd-vfg", "components\\amd-vfg");
        pair(comp / L"rife" / L"dml-1.15.4", comp / L"rife" / L"ort-1.24.4", "components\\rife (dml-1.15.4 + ort-1.24.4)");
        dir(comp / L"rife", "components\\rife");
        dir(rt / L"rife", "runtime\\rife");
        dir((r.runtime.empty() ? rt / L"experimental" : r.runtime) / L"pushflow", "PushFlow <runtime>\\pushflow");
    }
    for (const auto& p : c) if (exists(p.ort) && (p.dml.empty() || exists(p.dml))) return p;
    return {};
}

// The process side, injectable so the latch is unit-tested with a fake (systemMlLoader() is the real one).
struct MlLoader {
    std::function<std::vector<std::pair<std::filesystem::path, void*>>(const std::wstring& fileName)> loaded;   // modules in the process
    std::function<void*(const std::filesystem::path&)> load;
    std::function<bool(void* ort, bool directml)> accepts;   // API 20 offered and the DML EP present == directml
    std::function<bool(const std::filesystem::path&)> exists;
};
const MlLoader& systemMlLoader();

struct MlRuntime {
    void* ort = nullptr;        // onnxruntime module handle
    void* dml = nullptr;        // directml: the process's DirectML.dll module (the one ORT binds), else null
    RuntimePair pair;           // what the process runs (origin "already loaded" when reused)
};

// The installed roots: overrides from PUSHMPC_DMLVFG_RUNTIME / VEYRA_VFG_DML_RUNTIME / VEYRA_AMD_VFG_RUNTIME, pmml =
// pm::MlRuntimeFolder() (else fallbackPmml while hosts still pass their own folder), app = the engine's application root (empty:
// pm::DataPath("runtime"), the install's), runtime = the graph's runtime folder (empty: <app>\runtime\experimental).
RuntimeRoots installedMlRoots(const std::filesystem::path& fallbackPmml, const std::filesystem::path& app = {}, const std::filesystem::path& runtime = {});

// The flavor's runtime for this process: one already loaded (any module) is reused; otherwise pickMlRuntime's pair is loaded
// (DirectML.dll first: an already loaded DirectML.dll is reused, never a second). Never a second load of a flavor.
MlRuntime acquireMlRuntime(const std::string& flavor, const RuntimeRoots& roots, std::string* err, const MlLoader& loader = systemMlLoader());

}  // namespace pmml
