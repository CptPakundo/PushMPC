// SPDX-License-Identifier: GPL-3.0-or-later
// The process side of runtime.h: the loaded-module list, the loader and the flavor test (GetApi(20) + the DML EP API).
#include "pmml/runtime.h"
#include "internal.h"
#include "../../engine/include/pushmpc/pm_data_root.h"

#include <onnxruntime_c_api.h>

#include <cstdlib>
#include <mutex>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <dlfcn.h>
#endif

namespace pmml {
namespace fs = std::filesystem;

namespace {
constexpr uint32_t kApi = 20;   // the C API level every consumer asks (DML-1a: engine headers API 20)
void* sym(void* h, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(h), name));
#else
    return dlsym(h, name);
#endif
}
#if !defined(_WIN32)
std::vector<std::pair<fs::path, void*>> g_loaded;   // no module list query here: what this module loaded
#endif
}  // namespace

const MlLoader& systemMlLoader() {
    static const MlLoader l{
        [](const std::wstring& name) {
            std::vector<std::pair<fs::path, void*>> v;
#if defined(_WIN32)
            HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
            if (s == INVALID_HANDLE_VALUE) return v;
            MODULEENTRY32W m{sizeof m};
            for (BOOL ok = Module32FirstW(s, &m); ok; ok = Module32NextW(s, &m))
                if (_wcsicmp(m.szModule, name.c_str()) == 0) v.push_back({m.szExePath, m.hModule});
            CloseHandle(s);
#else
            for (const auto& x : g_loaded) if (x.first.filename() == name) v.push_back(x);
#endif
            return v;
        },
        [](const fs::path& p) -> void* {
#if defined(_WIN32)
            return LoadLibraryExW(p.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
#else
            void* h = dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (h) g_loaded.push_back({p, h});
            return h;
#endif
        },
        [](void* h, bool directml) {
            using Base = const OrtApiBase*(ORT_API_CALL*)();
            const auto base = reinterpret_cast<Base>(sym(h, "OrtGetApiBase"));
            const OrtApi* api = base ? base()->GetApi(kApi) : nullptr;
            if (!api) return false;
            const void* dml = nullptr;
            OrtStatus* st = api->GetExecutionProviderApi("DML", kApi, &dml);
            if (st) api->ReleaseStatus(st);
            return (!st && dml) == directml;
        },
        [](const fs::path& p) { std::error_code ec; return fs::is_regular_file(p, ec); }};
    return l;
}

RuntimeRoots installedMlRoots(const fs::path& fallbackPmml, const fs::path& app, const fs::path& runtime) {
    RuntimeRoots r;
#if defined(_WIN32)
    for (const wchar_t* e : {L"PUSHMPC_DMLVFG_RUNTIME", L"VEYRA_VFG_DML_RUNTIME", L"VEYRA_AMD_VFG_RUNTIME"})
        if (const std::wstring v = pm_env_wstr(e); !v.empty()) r.overrides.push_back(v);
#endif
    r.pmml = pm::MlRuntimeFolder();
    if (r.pmml.empty()) r.pmml = fallbackPmml.empty() ? fs::path() : fs::absolute(fallbackPmml);
    r.app = app.empty() ? fs::path(pm::InstalledPart(L"runtime")) : app;
    r.runtime = runtime;
    return r;
}

MlRuntime acquireMlRuntime(const std::string& flavor, const RuntimeRoots& roots, std::string* err, const MlLoader& L) {
    static std::mutex local;
    std::lock_guard<std::mutex> lock(local);
#if defined(_WIN32)
    // the modules that link pmml (filter, pushcore) each have their own statics: one named mutex per process orders them
    HANDLE m = CreateMutexW(nullptr, FALSE, (L"Local\\pmml-ml-runtime-" + std::to_wstring(GetCurrentProcessId())).c_str());
    if (m) WaitForSingleObject(m, INFINITE);
    struct Release { HANDLE m; ~Release() { if (m) { ReleaseMutex(m); CloseHandle(m); } } } release{m};
#endif
    const bool dml = flavor == "directml", core = flavor == "core";
    const RuntimePair want = pickMlRuntime(flavor, roots, L.exists);
    const auto dmls = L.loaded(L"DirectML.dll");
    for (const auto& [p, h] : L.loaded(ortFileName()))   // the latch: a flavor already in the process (core/directml by API, others by path)
        if ((dml || core) ? L.accepts(h, dml) : p.lexically_normal() == want.ort) {
            if (!dml || !dmls.empty()) return {h, dml ? dmls.front().second : nullptr, {dml ? dmls.front().first : fs::path(), p, "already loaded"}};
            // a DirectML ONNX Runtime another module loaded before its DirectML.dll: the one beside it (else the pick's) is loaded
            // now, so ort.cpp's DMLCreateDevice and the runtime's own load by name share one DirectML.dll (never an empty pair.dml)
            const fs::path d = L.exists(p.parent_path() / "DirectML.dll") ? p.parent_path() / "DirectML.dll" : want.dml;
            void* hd = d.empty() ? nullptr : L.load(d);
            if (!hd) { if (err) *err = pm::stored::Text(p) + " is loaded without DirectML.dll and none is installed"; return {}; }
            return {h, hd, {d, p, "already loaded"}};
        }
    if (want.empty()) { if (err) *err = "no ONNX Runtime '" + flavor + "' installed (pmml " + pm::stored::Text(roots.pmml) + ")"; return {}; }
    RuntimePair got = want;
    void* hd = nullptr;
    if (dml && !dmls.empty()) got.dml = dmls.front().first, hd = dmls.front().second;   // one DirectML.dll per process (every install ships the same 1.15.4)
    else if (dml && !(hd = L.load(got.dml))) { if (err) *err = "cannot load " + pm::stored::Text(got.dml); return {}; }
    void* h = L.load(got.ort);
    if (!h) { if (err) *err = "cannot load " + pm::stored::Text(got.ort); return {}; }
    if ((dml || core) && !L.accepts(h, dml)) { if (err) *err = pm::stored::Text(got.ort) + " is not an API 20+ '" + flavor + "' ONNX Runtime"; return {}; }
    return {h, hd, got};
}

}  // namespace pmml
