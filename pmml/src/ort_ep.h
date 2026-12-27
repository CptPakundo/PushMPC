// SPDX-License-Identifier: GPL-3.0-or-later
// pmml's ONNX Runtime layer under the sessions (ort.cpp): the process's runtime per flavor, the plugin EPs, the shared
// DirectML device and one EP on a session options object. Bodies in ort_ep.cpp.
#pragma once
#include "../../base/env.h"   // the one environment reader
#include "internal.h"
#include "pmml/runtime.h"

#include <onnxruntime_c_api.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// DirectML is in every Windows build of pmml: a header that is missing stops the build, never the feature
#define PMML_HAVE_DML 1
#include <d3d12.h>
#include <dxgi1_6.h>
#include <DirectML.h>                // the Windows SDK's
#include <dml_provider_factory.h>    // third_party/onnxruntime-directml
#else
#define PMML_HAVE_DML 0
#endif

namespace pmml::detail {

inline std::basic_string<ORTCHAR_T> ortPath(const std::string& s) { return pm::stored::Path(s).make_preferred().native(); }

// --- the process's ONNX Runtime (runtime.h owns which one: one per flavor per process) -----------------------------------
struct Ort {
    Library lib;
    const OrtApi* api = nullptr;
    uint32_t version = 0;         // the API version obtained (the runtime's own, up to the header's)
    OrtEnv* env = nullptr;
    std::string flavor, runtimeDir, dmlPath;   // runtimeDir: the pmml folder the plugin EPs come from; dmlPath: the pair's DirectML.dll
    std::set<std::string> registered;   // plugin EP libraries registered with env
    std::string versionString;    // ONNX Runtime's own version ("1.30.0"): part of the EP context cache key
};

constexpr uint32_t kOrtApiOldest = 14;   // the oldest ONNX Runtime API table pmml's calls need
constexpr size_t kTryExprChars = 60;     // PMML_TRY: how much of the failed call's text leads its error
#define PMML_TRY(expr)                                                         \
    do {                                                                       \
        if (OrtStatus* status_ = (expr)) {                                     \
            if (err) *err = std::string(#expr).substr(0, kTryExprChars) + ": " + ort->api->GetErrorMessage(status_); \
            ort->api->ReleaseStatus(status_);                                  \
            return false;                                                      \
        }                                                                      \
    } while (0)

Ort* loadOrt(const std::string& runtimeDir, const std::string& flavor, std::string* err);

struct PluginEp { std::string id, epName, library, version; };
std::vector<PluginEp> pluginEps(const std::string& runtimeDir);
#if ORT_API_VERSION >= 22
bool registerPlugins(Ort* ort, std::string* log);
std::vector<const OrtEpDevice*> epDevices(Ort* ort, const std::string& epName, const std::string& type, const std::string& regName = {});
std::string metadata(Ort* ort, const OrtKeyValuePairs* kv, const char* key);
#endif

// --- DirectML: one D3D12 device + queue + DML device per process, shared by every session ----------------------------
#if PMML_HAVE_DML
struct DmlShared {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDMLDevice* dml = nullptr;
    int adapter = -1;
    std::string name;
    uint32_t vendorId = 0, deviceId = 0;
    std::string driver;
};
extern DmlShared g_dml;
std::vector<IDXGIAdapter1*> dxgiAdapters(bool warp);
void describeAdapter(IDXGIAdapter1* a, std::string* name, uint32_t* ven, uint32_t* dev, std::string* driver);
bool dmlShared(Ort* ort, int adapter, std::string* err);
#endif

// --- one EP on a session options object -------------------------------------------------------------------------------
struct EpChoice {
    std::string describe;
    const OrtMemoryInfo* deviceMemory = nullptr;   // where intermediates live (nullptr = host)
    OrtMemoryInfo* ownedMemory = nullptr;
    bool gpu = false;
    // EP context cache (QNN: the compiled NPU / GPU graph kept on disk): what the compiled graph depends on besides the
    // model (EP name + version, the device and its driver, the EP options); empty = no cache for this EP
    std::string cacheIdentity;
    // trt-rtx only (OrtRawSession): the effective nv_runtime_cache_path (the EP writes its runtime cache there only when the
    // session is released) and the EP context identity of the raw session (kept apart from cacheIdentity, so the
    // interpolator's sessions are unchanged)
    std::string runtimeCache;
    std::string rawContextIdentity;
};

bool appendEp(Ort* ort, OrtSessionOptions* so, const Options& o, EpChoice* choice, std::string* err);

}  // namespace pmml::detail
