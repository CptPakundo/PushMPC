// SPDX-License-Identifier: GPL-3.0-or-later
// pmml's ONNX Runtime backend. ONNX Runtime is loaded at run time from <runtimeDir>/ort/<flavor>/ (one flavor per
// process); execution providers come from that build (CPU, DirectML, CoreML, MIGraphX) or are plugin EPs registered
// from <runtimeDir>/eps/<ep>/ep.json (TensorRT-RTX, OpenVINO, QNN, AMD GPU, WebGPU; ONNX Runtime >= 1.22 plugin-EP ABI).
// Three small graphs run around the PushFlow model on the same EP (make_graphs.py): pack (once per pair), addt
// (once per network run), synth (once per output frame). Intermediates stay in the EP's device memory (IoBinding
// with BindOutputToDevice): DirectML sessions share one D3D12 device and queue that pmml creates, so their
// tensors are interchangeable (and a D3D12 host such as pushcore can hand its own device in later).
#include "internal.h"

#include <onnxruntime_c_api.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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
#if __has_include(<dml_provider_factory.h>) && __has_include(<DirectML.h>)
#define PMML_HAVE_DML 1
#include <d3d12.h>
#include <dxgi1_6.h>
#include <DirectML.h>
#include <dml_provider_factory.h>
#endif
#endif
#ifndef PMML_HAVE_DML
#define PMML_HAVE_DML 0
#endif

namespace pmml::detail {

namespace {

std::basic_string<ORTCHAR_T> ortPath(const std::string& s) {
#ifdef _WIN32
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    for (auto& c : w) if (c == L'/') c = L'\\';
    return w;
#else
    return s;
#endif
}
// a filesystem path as UTF-8 (the same on C++17 and C++20)
std::string pathUtf8(const std::filesystem::path& p) {
#ifdef _WIN32
    const std::wstring w = p.wstring();
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
#else
    return p.string();
#endif
}

std::string envStr(const char* name) { const char* v = std::getenv(name); return v ? v : ""; }

std::string absolutePath(const std::string& p) {
#ifdef _WIN32
    char buf[4096];
    const DWORD n = GetFullPathNameA(p.c_str(), sizeof buf, buf, nullptr);
    return n && n < sizeof buf ? std::string(buf, n) : p;
#else
    char* r = realpath(p.c_str(), nullptr);
    if (!r) return p;
    std::string s(r);
    std::free(r);
    return s;
#endif
}

// --- the process-wide ONNX Runtime -------------------------------------------------------------------------------------
struct Ort {
    Library lib;
    const OrtApi* api = nullptr;
    uint32_t version = 0;         // the API version obtained (the runtime's own, up to the header's)
    OrtEnv* env = nullptr;
    std::string flavor, dir, runtimeDir;
    std::set<std::string> registered;   // plugin EP libraries registered with env
    std::string versionString;    // ONNX Runtime's own version ("1.30.0"): part of the EP context cache key
};

std::mutex g_mutex;
Ort* g_ort = nullptr;

Ort* loadOrt(const std::string& runtimeDir, const std::string& flavor, std::string* err) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_ort) {
        if (g_ort->flavor != flavor) { if (err) *err = "ONNX Runtime flavor '" + g_ort->flavor + "' is already loaded in this process (asked for '" + flavor + "'): one flavor per process"; return nullptr; }
        return g_ort;
    }
    auto o = std::make_unique<Ort>();
    o->flavor = flavor;
    o->runtimeDir = absolutePath(runtimeDir);   // plugin EP libraries must be given by absolute path
    o->dir = joinPath(joinPath(o->runtimeDir, "ort"), flavor);
    const std::string override_ = envStr("PMML_ORT_LIBRARY");
    const std::string path = override_.empty() ? joinPath(o->dir, ortLibraryName()) : override_;
    if (!o->lib.open(path, err)) return nullptr;
    using GetApiBase = const OrtApiBase* (ORT_API_CALL*)();
    auto base = reinterpret_cast<GetApiBase>(o->lib.symbol("OrtGetApiBase"));
    if (!base) { if (err) *err = path + " has no OrtGetApiBase"; return nullptr; }
    const OrtApiBase* b = base();
    // the newest table both sides know: the runtime refuses versions above its own
    for (uint32_t v = ORT_API_VERSION; v >= 14 && !o->api; --v) {
        o->api = b->GetApi(v);
        if (o->api) o->version = v;
    }
    if (!o->api) { if (err) *err = std::string("ONNX Runtime ") + b->GetVersionString() + " is too old (API 14+ needed)"; return nullptr; }
    o->versionString = b->GetVersionString();
    const std::string level = envStr("PMML_ORT_LOG");
    const OrtLoggingLevel lv = level == "verbose" ? ORT_LOGGING_LEVEL_VERBOSE : level == "info" ? ORT_LOGGING_LEVEL_INFO : ORT_LOGGING_LEVEL_ERROR;
    if (OrtStatus* s = o->api->CreateEnv(lv, "pmml", &o->env)) {
        if (err) *err = std::string("CreateEnv: ") + o->api->GetErrorMessage(s);
        o->api->ReleaseStatus(s);
        return nullptr;
    }
    g_ort = o.release();
    return g_ort;
}

#define PMML_TRY(expr)                                                         \
    do {                                                                       \
        if (OrtStatus* status_ = (expr)) {                                     \
            if (err) *err = std::string(#expr).substr(0, 60) + ": " + ort->api->GetErrorMessage(status_); \
            ort->api->ReleaseStatus(status_);                                  \
            return false;                                                      \
        }                                                                      \
    } while (0)

// --- plugin EPs -------------------------------------------------------------------------------------------------------
struct PluginEp { std::string id, epName, library, version; };

std::vector<PluginEp> pluginEps(const std::string& runtimeDir) {
    std::vector<PluginEp> v;
    for (const char* id : {"trt-rtx", "openvino", "qnn", "amdgpu", "webgpu"}) {
        const std::string dir = joinPath(joinPath(runtimeDir, "eps"), id);
        const std::string json = readText(joinPath(dir, "ep.json"));
        if (json.empty()) continue;
        PluginEp p;
        p.id = id;
        p.epName = jsonString(json, "epName");
        p.version = jsonString(json, "version");
        const std::string lib = jsonString(json, "library");
        if (lib.empty() || p.epName.empty()) continue;
        p.library = (lib.find(':') != std::string::npos || lib[0] == '/') ? lib : joinPath(dir, lib);
        v.push_back(p);
    }
    return v;
}

#if ORT_API_VERSION < 22
// built against headers older than API 22: no plugin EPs (TensorRT-RTX, QNN, OpenVINO, WebGPU); see pmml/CMakeLists.txt
#if defined(_MSC_VER)
#pragma message("pmml: ONNX Runtime headers older than API 22: the plugin EPs (TensorRT-RTX, QNN, OpenVINO, WebGPU) are not built")
#else
#warning "pmml: ONNX Runtime headers older than API 22: the plugin EPs (TensorRT-RTX, QNN, OpenVINO, WebGPU) are not built"
#endif
#endif
#if ORT_API_VERSION >= 22
bool registerPlugins(Ort* ort, std::string* log) {
    if (ort->version < 22) return false;
    for (const auto& p : pluginEps(ort->runtimeDir)) {
        if (ort->registered.count(p.id)) continue;
        ort->registered.insert(p.id);
#ifdef _WIN32
        // the EP's own dependencies (OpenVINO's frontends, TBB, ...) sit next to it: put that folder on the DLL search
        // path while ONNX Runtime loads the library
        std::basic_string<ORTCHAR_T> dir = ortPath(p.library);
        dir = dir.substr(0, dir.find_last_of(L"\\/"));
        SetDllDirectoryW(dir.c_str());
#endif
        OrtStatus* regStatus = ort->api->RegisterExecutionProviderLibrary(ort->env, p.id.c_str(), ortPath(p.library).c_str());
#ifdef _WIN32
        SetDllDirectoryW(nullptr);
#endif
        if (OrtStatus* s = regStatus) {
            if (log) *log += "plugin EP " + p.id + " not registered: " + ort->api->GetErrorMessage(s) + "\n";
            ort->api->ReleaseStatus(s);
        } else if (log) {
            *log += "plugin EP " + p.id + " registered (" + p.library + ")\n";
        }
    }
    return true;
}

const char* deviceType(Ort* ort, const OrtEpDevice* d) {
    switch (ort->api->HardwareDevice_Type(ort->api->EpDevice_Device(d))) {
        case OrtHardwareDeviceType_GPU: return "GPU";
        case OrtHardwareDeviceType_NPU: return "NPU";
        default: return "CPU";
    }
}

// The EP devices of one plugin EP, of the wanted type ("" = any non-CPU first, then CPU). A plugin EP's devices carry
// the name its factory reports, which is not always the EP's documented name: TensorRT-RTX 0.5.0 (and 0.5.1) under ONNX Runtime 1.30
// reports the registration name ("trt-rtx") instead of NvTensorRTRTXExecutionProvider, so both are taken.
std::vector<const OrtEpDevice*> epDevices(Ort* ort, const std::string& epName, const std::string& type, const std::string& regName = {}) {
    std::vector<const OrtEpDevice*> out;
    const OrtEpDevice* const* devs = nullptr;
    size_t n = 0;
    if (OrtStatus* s = ort->api->GetEpDevices(ort->env, &devs, &n)) { ort->api->ReleaseStatus(s); return out; }
    for (int pass = 0; pass < 2; ++pass)
        for (size_t i = 0; i < n; ++i) {
            if (!epDeviceMatches(ort->api->EpDevice_EpName(devs[i]), epName, regName)) continue;
            const std::string t = deviceType(ort, devs[i]);
            if (!type.empty() ? (pass == 0 && t == type) : ((pass == 0) == (t != "CPU"))) out.push_back(devs[i]);
        }
    return out;
}

std::string metadata(Ort* ort, const OrtKeyValuePairs* kv, const char* key) {
    if (!kv) return {};
    const char* v = ort->api->GetKeyValue(kv, key);
    return v ? v : "";
}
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
DmlShared g_dml;

std::vector<IDXGIAdapter1*> dxgiAdapters(bool warp) {
    std::vector<IDXGIAdapter1*> v;
    IDXGIFactory6* f = nullptr;
    if (FAILED(CreateDXGIFactory2(0, __uuidof(IDXGIFactory6), reinterpret_cast<void**>(&f)))) return v;
    if (warp) {
        IDXGIAdapter1* a = nullptr;
        if (SUCCEEDED(f->EnumWarpAdapter(__uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&a)))) v.push_back(a);
    } else {
        for (UINT i = 0;; ++i) {
            IDXGIAdapter1* a = nullptr;
            if (FAILED(f->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, __uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&a)))) break;
            DXGI_ADAPTER_DESC1 d{};
            a->GetDesc1(&d);
            bool seen = false;   // the same adapter can be listed once per output
            for (auto* o : v) { DXGI_ADAPTER_DESC1 e{}; o->GetDesc1(&e); seen = seen || (e.AdapterLuid.LowPart == d.AdapterLuid.LowPart && e.AdapterLuid.HighPart == d.AdapterLuid.HighPart); }
            if ((d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || seen) { a->Release(); continue; }
            v.push_back(a);
        }
    }
    f->Release();
    return v;
}

std::string narrowW(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(std::max(n, 1)) - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

void describeAdapter(IDXGIAdapter1* a, std::string* name, uint32_t* ven, uint32_t* dev, std::string* driver) {
    DXGI_ADAPTER_DESC1 d{};
    a->GetDesc1(&d);
    *name = narrowW(d.Description);
    *ven = d.VendorId; *dev = d.DeviceId;
    LARGE_INTEGER umd{};
    if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
        std::ostringstream ss;
        ss << HIWORD(umd.HighPart) << "." << LOWORD(umd.HighPart) << "." << HIWORD(umd.LowPart) << "." << LOWORD(umd.LowPart);
        *driver = ss.str();
    }
}

bool dmlShared(Ort* ort, int adapter, std::string* err) {
    if (g_dml.dml) {
        if (g_dml.adapter != adapter) { if (err) *err = "DirectML already runs on adapter " + std::to_string(g_dml.adapter); return false; }
        return true;
    }
    const bool warp = envStr("PMML_DML_WARP") == "1";
    auto adapters = dxgiAdapters(warp);
    if (adapter < 0 || size_t(adapter) >= adapters.size()) { if (err) *err = "no D3D12 adapter " + std::to_string(adapter); for (auto* a : adapters) a->Release(); return false; }
    IDXGIAdapter1* a = adapters[size_t(adapter)];
    describeAdapter(a, &g_dml.name, &g_dml.vendorId, &g_dml.deviceId, &g_dml.driver);
    HRESULT hr = D3D12CreateDevice(a, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&g_dml.device));
    for (auto* x : adapters) x->Release();
    if (FAILED(hr)) { if (err) *err = "D3D12CreateDevice failed"; return false; }
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    if (FAILED(g_dml.device->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&g_dml.queue)))) { if (err) *err = "CreateCommandQueue failed"; return false; }
    // DirectML.dll from the flavor folder (the redistributable next to onnxruntime.dll), not System32's
    static Library dmlLib;
    if (!dmlLib.loaded() && !dmlLib.open(joinPath(ort->dir, "DirectML.dll"), err)) return false;
    using Create = HRESULT(WINAPI*)(ID3D12Device*, DML_CREATE_DEVICE_FLAGS, REFIID, void**);
    auto create = reinterpret_cast<Create>(dmlLib.symbol("DMLCreateDevice"));
    if (!create || FAILED(create(g_dml.device, DML_CREATE_DEVICE_FLAG_NONE, __uuidof(IDMLDevice), reinterpret_cast<void**>(&g_dml.dml)))) { if (err) *err = "DMLCreateDevice failed"; return false; }
    g_dml.adapter = adapter;
    return true;
}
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

void parseOptions(const std::string& text, std::vector<std::string>* keys, std::vector<std::string>* vals) {
    std::stringstream ss(text);
    for (std::string kv; std::getline(ss, kv, ';');) {
        const auto eq = kv.find('=');
        if (eq != std::string::npos) { keys->push_back(kv.substr(0, eq)); vals->push_back(kv.substr(eq + 1)); }
    }
}

// an EP compiled into the loaded ONNX Runtime library itself ("NvTensorRtRtx" -> "NvTensorRtRtxExecutionProvider")
bool builtIn(Ort* ort, const std::string& legacy) {
    char** names = nullptr;
    int n = 0;
    if (OrtStatus* s = ort->api->GetAvailableProviders(&names, &n)) { ort->api->ReleaseStatus(s); return true; }   // unknown: let it try
    bool found = false;
    for (int i = 0; i < n && !found; ++i) found = std::string(names[i]).rfind(legacy, 0) == 0;
    ort->api->ReleaseAvailableProviders(names, n);
    return found;
}

bool appendEp(Ort* ort, OrtSessionOptions* so, const Options& o, EpChoice* choice, std::string* err) {
    const std::string& ep = o.backend.ep;
    std::vector<std::string> keys, vals;
    parseOptions(envStr("PMML_EP_OPTIONS"), &keys, &vals);
    auto cstrs = [](const std::vector<std::string>& v) { std::vector<const char*> c; for (auto& s : v) c.push_back(s.c_str()); return c; };
    if (ep == "cpu") { choice->describe = "CPU"; return true; }
    choice->gpu = true;
    PMML_TRY(ort->api->SetIntraOpNumThreads(so, 1));
    PMML_TRY(ort->api->AddSessionConfigEntry(so, "session.intra_op.allow_spinning", "0"));
    if (ep == "dml") {
#if PMML_HAVE_DML
        const OrtDmlApi* dml = nullptr;
        PMML_TRY(ort->api->GetExecutionProviderApi("DML", ort->version, reinterpret_cast<const void**>(&dml)));
        if (!dmlShared(ort, o.backend.device, err)) return false;
        PMML_TRY(ort->api->DisableMemPattern(so));
        PMML_TRY(ort->api->SetSessionExecutionMode(so, ORT_SEQUENTIAL));
        PMML_TRY(dml->SessionOptionsAppendExecutionProvider_DML1(so, g_dml.dml, g_dml.queue));
        if (!choice->ownedMemory) PMML_TRY(ort->api->CreateMemoryInfo("DML", OrtDeviceAllocator, 0, OrtMemTypeDefault, &choice->ownedMemory));
        choice->deviceMemory = choice->ownedMemory;
        choice->describe = "DirectML on " + g_dml.name + " (driver " + g_dml.driver + ")";
        return true;
#else
        if (err) *err = "this pmml was built without DirectML";
        return false;
#endif
    }
    if (ep == "coreml") {
        keys.insert(keys.begin(), {"ModelFormat", "MLComputeUnits"});
        vals.insert(vals.begin(), {"MLProgram", "ALL"});
        auto k = cstrs(keys), v = cstrs(vals);
        PMML_TRY(ort->api->SessionOptionsAppendExecutionProvider(so, "CoreML", k.data(), v.data(), k.size()));
        choice->describe = "CoreML (all compute units)";
        return true;
    }
    if (ep == "migraphx") {
        auto k = cstrs(keys), v = cstrs(vals);
        if (OrtStatus* s = ort->api->SessionOptionsAppendExecutionProvider(so, "MIGraphX", k.data(), v.data(), k.size())) {
            ort->api->ReleaseStatus(s);
            OrtMIGraphXProviderOptions mo{};
            mo.device_id = o.backend.device;
            PMML_TRY(ort->api->SessionOptionsAppendExecutionProvider_MIGraphX(so, &mo));
        }
        choice->describe = "MIGraphX (ROCm) device " + std::to_string(o.backend.device);
        return true;
    }
    // plugin EPs
    const auto plugins = pluginEps(ort->runtimeDir);
    const std::string id = ep == "qnn-gpu" ? "qnn" : ep;
    auto it = std::find_if(plugins.begin(), plugins.end(), [&](const PluginEp& p) { return p.id == id; });
#if ORT_API_VERSION >= 22
    if (it != plugins.end() && ort->version >= 22) {
        registerPlugins(ort, nullptr);
        const std::string type = ep == "qnn" ? "NPU" : "GPU";
        auto devs = epDevices(ort, it->epName, type, it->id);
        if (devs.empty()) { if (err) *err = it->epName + " reports no " + type + " device here"; return false; }
        if (o.backend.device < 0 || size_t(o.backend.device) >= devs.size()) { if (err) *err = it->epName + " has no device " + std::to_string(o.backend.device); return false; }
        const OrtEpDevice* d = devs[size_t(o.backend.device)];
        if (ep == "qnn" || ep == "qnn-gpu") {
            // G15: Snapdragon. The backend that matches the device (HTP = the Hexagon NPU, or the Adreno GPU); on the NPU the
            // fp32 PushFlow models run in fp16 (Hexagon v73+ has fp16; no int8 calibration needed) at the highest clocks
            // (playback is real time); PMML_EP_OPTIONS overrides any of these
            auto put = [&](const char* key, const char* value) {
                if (std::find(keys.begin(), keys.end(), key) == keys.end()) { keys.push_back(key); vals.push_back(value); }
            };
            put("backend_type", ep == "qnn" ? "htp" : "gpu");
            if (ep == "qnn") {
                put("htp_performance_mode", "burst");
                put("enable_htp_fp16_precision", "1");
                put("htp_graph_finalization_optimization_mode", "3");
            }
        }
        if (ep == "trt-rtx" && !o.cacheDir.empty()) {
            // TensorRT-RTX's runtime cache keeps the JIT-compiled kernels across runs (key per the EP's docs)
            if (std::find(keys.begin(), keys.end(), "nv_runtime_cache_path") == keys.end()) { keys.push_back("nv_runtime_cache_path"); vals.push_back(joinPath(o.cacheDir, "trt-rtx")); }
        }
        auto k = cstrs(keys), v = cstrs(vals);
        PMML_TRY(ort->api->SessionOptionsAppendExecutionProvider_V2(so, ort->env, &d, 1, k.data(), v.data(), k.size()));
#if ORT_API_VERSION >= 23
        if (ort->version >= 23) choice->deviceMemory = ort->api->EpDevice_MemoryInfo(d, OrtDeviceMemoryType_DEFAULT);
#endif
        const OrtHardwareDevice* hw = ort->api->EpDevice_Device(d);
        choice->describe = it->epName + " on " + ort->api->HardwareDevice_Vendor(hw) + " " + metadata(ort, ort->api->HardwareDevice_Metadata(hw), "Description") +
                           " (" + deviceType(ort, d) + ")";
        if (ep == "qnn" || ep == "qnn-gpu") {
            // the compiled QNN graph is valid for this EP build, this device + driver and these options only
            const OrtKeyValuePairs* md = ort->api->HardwareDevice_Metadata(hw);
            choice->cacheIdentity = it->epName + "|" + it->version + "|" + it->library + "|" + ort->api->HardwareDevice_Vendor(hw) + "|" +
                                    std::to_string(ort->api->HardwareDevice_VendorId(hw)) + ":" + std::to_string(ort->api->HardwareDevice_DeviceId(hw)) + "|" +
                                    metadata(ort, md, "Description") + "|" + metadata(ort, md, "DriverVersion") + "|" + metadata(ort, md, "DriverDate") + "|" + deviceType(ort, d);
            for (size_t i = 0; i < keys.size(); ++i) choice->cacheIdentity += "|" + keys[i] + "=" + vals[i];
        }
        if (ep == "trt-rtx") {
            // the compiled TensorRT-RTX engine is valid for this EP build (and its TensorRT-RTX library), this GPU + driver
            // and these options only: the EP DLL and the TensorRT DLLs next to it (tensorrt_rtx, its ONNX parser, plugins) enter by size and write time, so a
            // swapped DLL with the same ep.json version still gives a new identity
            namespace fs = std::filesystem;
            auto stamp = [](const fs::path& f) {
                std::error_code ec;
                const auto size = fs::file_size(f, ec);
                if (ec) return std::string("?");
                const auto t = fs::last_write_time(f, ec);
                // static_cast: Apple libc++ file_time_type has an __int128 rep (to_string is ambiguous); same digits elsewhere
                return std::to_string(size) + "@" + (ec ? std::string("?") : std::to_string(static_cast<long long>(t.time_since_epoch().count())));
            };
            const OrtKeyValuePairs* md = ort->api->HardwareDevice_Metadata(hw);
            std::string trtId = it->epName + "|" + it->version + "|" + it->library + "|" + ort->api->HardwareDevice_Vendor(hw) + "|" +
                             std::to_string(ort->api->HardwareDevice_VendorId(hw)) + ":" + std::to_string(ort->api->HardwareDevice_DeviceId(hw)) + "|" +
                             metadata(ort, md, "Description") + "|" + metadata(ort, md, "DriverVersion") + "|" + metadata(ort, md, "DriverDate") + "|" + deviceType(ort, d);
            const fs::path lib = fs::path(ortPath(it->library));
            trtId += "|ep " + stamp(lib);
            std::error_code ec;
            std::vector<std::string> trtLibs;
            for (fs::directory_iterator i(lib.parent_path(), ec), end; !ec && i != end; i.increment(ec)) {   // error_code form: never throws
                const std::string n = pathUtf8(i->path().filename());
                if (n.find("tensorrt") != std::string::npos) trtLibs.push_back(n + " " + stamp(i->path()));
            }
            std::sort(trtLibs.begin(), trtLibs.end());
            for (auto& t : trtLibs) trtId += "|" + t;
            for (size_t i = 0; i < keys.size(); ++i) {
                if (keys[i] == "nv_runtime_cache_path") { choice->runtimeCache = vals[i]; continue; }   // where, not what: not part of the engine
                trtId += "|" + keys[i] + "=" + vals[i];
            }
            choice->rawContextIdentity = trtId;
        }
        return true;
    }
#endif
    // the same EPs built into the ONNX Runtime library itself (older ABI), only where this library has them
    const char* legacy = ep == "openvino" ? "OpenVINO" : (ep == "qnn" || ep == "qnn-gpu") ? "QNN" : ep == "trt-rtx" ? "NvTensorRtRtx" : nullptr;
    if (!legacy) { if (err) *err = "unknown EP '" + ep + "'"; return false; }
    if (!builtIn(ort, legacy)) {
        if (err) {
            const bool plugin = it != plugins.end();
#if ORT_API_VERSION >= 22
            *err = !plugin ? "no " + ep + " plugin EP in " + joinPath(ort->runtimeDir, "eps") + " and ONNX Runtime " + ort->versionString + " has no built-in " + legacy
                           : "the " + it->epName + " plugin EP needs ONNX Runtime API 22+ (this library: " + std::to_string(ort->version) + ")";
#else
            *err = std::string(plugin ? "the " + it->epName + " plugin EP is installed, but this pmml was built against ONNX Runtime headers older than API 22 (no plugin EPs)"
                                      : "no " + ep + " plugin EP installed") + "; ONNX Runtime " + ort->versionString + " has no built-in " + legacy;
#endif
        }
        return false;
    }
    if (ep == "openvino" && std::find(keys.begin(), keys.end(), "device_type") == keys.end()) { keys.push_back("device_type"); vals.push_back("GPU"); }
    if (ep == "qnn" || ep == "qnn-gpu") { keys.push_back("backend_type"); vals.push_back(ep == "qnn" ? "htp" : "gpu"); }
    auto k = cstrs(keys), v = cstrs(vals);
    PMML_TRY(ort->api->SessionOptionsAppendExecutionProvider(so, legacy, k.data(), v.data(), k.size()));
    choice->describe = std::string(legacy) + " (built in)";
    return true;
}

// --- the interpolator -------------------------------------------------------------------------------------------------
class OrtInterpolator final : public Interpolator {
public:
    ~OrtInterpolator() override { release(); }

    bool init(const Options& o, std::string* err) {
        o_ = o;
        ort = loadOrt(o.runtimeDir, o.backend.flavor, err);
        if (!ort) return false;
        if (!findModel(o, &model_, err)) return false;
        net_ = networkSize(o.width, o.height, o.tier, o.motionHeight, model_.pad);
        affine_ = gridAffine(o.width, o.height, net_);
        colour_ = o.colour.packed();
        const bool yuv = o.format == PlaneFormat::Yuv420;
        fmt_ = yuv ? "yuv" : "rgb";
        PMML_TRY(ort->api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &cpu_));
        PMML_TRY(ort->api->GetAllocatorWithDefaultOptions(&alloc_));
        const double t0 = nowMs();
        // the network: free dimensions fixed to the padded size
        std::vector<std::pair<std::string, int64_t>> netDims;
        if (model_.dims.size() == 4) {
            const int64_t vals[4] = {1, 7, net_.padH, net_.padW};
            for (int i = 0; i < 4; ++i)
                if (!model_.dims[size_t(i)].empty() && !std::isdigit(static_cast<unsigned char>(model_.dims[size_t(i)][0]))) netDims.push_back({model_.dims[size_t(i)], vals[i]});
        }
        // O4 (qnn-split): the int8 network on the Hexagon NPU, the graphs (pack, the warp in synth) on the Adreno GPU; the
        // tensors between them go through host memory
        const bool split = o.backend.ep == "qnn-split";
        if (split) o_.hostIntermediates = true;
        const std::string netEp = split ? "qnn" : std::string(), graphEp = split ? "qnn-gpu" : std::string();
        if (!session(model_.path, netDims, {}, &net, err, netEp)) return false;
        const std::string netDescribe = choice_.describe;
        const std::vector<std::pair<std::string, int64_t>> dims = {{"pmml_h", o.height}, {"pmml_w", o.width}, {"pmml_ch", o.height / 2},
                                                                   {"pmml_cw", o.width / 2}, {"pmml_ph", net_.padH}, {"pmml_pw", net_.padW}};
        const std::vector<std::pair<std::string, std::vector<int64_t>>> sizes = {
            {"nh", {net_.h}}, {"nw", {net_.w}}, {"padh", {net_.padH - net_.h}}, {"padw", {net_.padW - net_.w}}};
        if (!session(joinPath(o.graphsDir, "pack-" + fmt_ + ".onnx"), dims,
                     sizes, &pack, err, graphEp)) return false;
        if (!session(joinPath(o.graphsDir, "addt.onnx"), dims, {}, &addt, err, graphEp)) return false;
        // line-art protection (Options.lineArt): synth_line / synth_map_line pick one warped frame on line pixels where
        // the two disagree (no doubled lines); a graphs folder made before them runs the plain graphs
        const bool line = o.lineArt && fileExists(joinPath(o.graphsDir, "synth_line-" + fmt_ + ".onnx"));
        if (!session(joinPath(o.graphsDir, (line ? "synth_line-" : "synth-") + fmt_ + ".onnx"), dims, sizes, &synth, err, graphEp)) return false;
        // optional: the per-pixel phase graph (renderMap); graph folders made before it run without
        {
            std::string mapPath = joinPath(o.graphsDir, "synth_map_line-" + fmt_ + ".onnx");
            if (!line || !fileExists(mapPath)) mapPath = joinPath(o.graphsDir, "synth_map-" + fmt_ + ".onnx");
            if (FILE* f = std::fopen(mapPath.c_str(), "rb")) {
                std::fclose(f);
                std::string e;
                if (!session(mapPath, dims, sizes, &synthMap, &e, graphEp)) synthMap = nullptr;
            }
        }
        if (split) choice_.describe = "int8 network: " + netDescribe + "; warp: " + choice_.describe;
        initMs_ = nowMs() - t0;
        for (OrtSession* s : {pack, addt, net, synth}) {
            OrtIoBinding* b = nullptr;
            PMML_TRY(ort->api->CreateIoBinding(s, &b));
            bindings_.push_back(b);
        }
        if (synthMap) {
            OrtIoBinding* b = nullptr;
            PMML_TRY(ort->api->CreateIoBinding(synthMap, &b));
            bindings_.push_back(b);   // [4]
        }
        if (o_.hostIntermediates) choice_.deviceMemory = nullptr;
        std::ostringstream d;
        d << "pmml " << kVersion << " ORT " << ort->flavor << " (API " << ort->version << "), " << choice_.describe << "; PushFlow " << o.tier << " ("
          << model_.path.substr(model_.path.find_last_of("/\\") + 1) << ") network " << net_.w << "x" << net_.h << " (padded " << net_.padW << "x" << net_.padH
          << ") for " << o.width << "x" << o.height << ", intermediates " << (choice_.deviceMemory ? "on the device" : "in host memory") << ", sessions in "
          << int(initMs_) << " ms";
        describe_ = d.str();
        return true;
    }

    bool setPair(const Frame& a, const Frame& b, int phases, std::string* err) override {
        phases_ = phases;
        netT_ = -1.f;
        const int w = o_.width, h = o_.height;
        const bool yuv = o_.format == PlaneFormat::Yuv420;
        OrtIoBinding* bind = bindings_[0];
        ort->api->ClearBoundInputs(bind);
        ort->api->ClearBoundOutputs(bind);
        releaseValues(&inputs_);
        static const char* namesRgb[2][3] = {{"a_r", "a_g", "a_b"}, {"b_r", "b_g", "b_b"}};
        static const char* namesYuv[2][3] = {{"a_y", "a_u", "a_v"}, {"b_y", "b_u", "b_v"}};
        staging_.resize(6);
        for (int f = 0; f < 2; ++f) {
            const Frame& fr = f == 0 ? a : b;
            for (int p = 0; p < 3; ++p) {
                const int pw = (yuv && p) ? w / 2 : w, ph = (yuv && p) ? h / 2 : h;
                const uint16_t* src = fr.plane[p];
                if (fr.stride[p] != pw) {   // contiguous copy
                    auto& s = staging_[size_t(f * 3 + p)];
                    s.resize(size_t(pw) * ph);
                    for (int y = 0; y < ph; ++y) std::memcpy(&s[size_t(y) * pw], src + y * fr.stride[p], size_t(pw) * 2);
                    src = s.data();
                }
                OrtValue* v = nullptr;
                if (!tensor(const_cast<uint16_t*>(src), {1, 1, ph, pw}, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16, &v, err)) return false;
                inputs_.push_back(v);
                PMML_TRY(ort->api->BindInput(bind, (yuv ? namesYuv : namesRgb)[f][p], v));
            }
        }
        OrtValue* c = nullptr;
        if (!tensor(colour_.data(), {8}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &c, err)) return false;
        inputs_.push_back(c);
        PMML_TRY(ort->api->BindInput(bind, "colour", c));
        if (!bindOut(bind, "small_ab") || !bindOut(bind, "frame_a") || !bindOut(bind, "frame_b")) { if (err) *err = "BindOutput (pack) failed"; return false; }
        const double t0 = nowMs();
        PMML_TRY(ort->api->RunWithBinding(pack, nullptr, bind));
        if (o_.syncTiming) PMML_TRY(ort->api->SynchronizeBoundOutputs(bind));
        stats_.packMs = nowMs() - t0;
        return outputs(bind, &packed_, 3, err);
    }

    bool render(float t, const OutFrame& out, std::string* err) override {
        const bool once = phases_ > 1;
        const float tn = once ? o_.tRef : t;
        if (netT_ != tn) {
            if (!runNetwork(tn, err)) return false;
            netT_ = tn;
        }
        const float s0 = once ? t / o_.tRef : 1.f, s1 = once ? (1.f - t) / (1.f - o_.tRef) : 1.f;
        const float scale[2] = {s0, s1};
        std::vector<OrtValue*> tmp;
        OrtValue* sv = nullptr;
        { std::string e; if (tensor(const_cast<float*>(scale), {2}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &sv, &e)) tmp.push_back(sv); }
        return runSynth(synth, bindings_[3], {{"scale", sv}}, tmp, out, err);
    }

    // per-pixel phase: t per cell of a mapW x mapH grid over the picture (bilinear at the network's pixel centres; the
    // padding takes the nearest edge), the network once at tRef, synth_map with s0 = t / tRef, s1 = (1 - t) / (1 - tRef)
    bool renderMap(const float* tMap, int mapW, int mapH, const OutFrame& out, std::string* err) override {
        if (!synthMap) { if (err) *err = "synth_map-" + fmt_ + ".onnx is not in the graphs folder (make_graphs.py)"; return false; }
        if (!tMap || mapW < 1 || mapH < 1) { if (err) *err = "renderMap: no phase map"; return false; }
        if (netT_ != o_.tRef) {
            if (!runNetwork(o_.tRef, err)) return false;
            netT_ = o_.tRef;
        }
        const int pw = net_.padW, ph = net_.padH;
        map0_.resize(size_t(pw) * ph); map1_.resize(size_t(pw) * ph);
        for (int y = 0; y < ph; ++y)
            for (int x = 0; x < pw; ++x) {
                const float fx = std::clamp((float(std::min(x, net_.w - 1)) + 0.5f) / float(net_.w) * float(mapW) - 0.5f, 0.f, float(mapW - 1));
                const float fy = std::clamp((float(std::min(y, net_.h - 1)) + 0.5f) / float(net_.h) * float(mapH) - 0.5f, 0.f, float(mapH - 1));
                const int x0 = int(fx), y0 = int(fy), x1 = std::min(x0 + 1, mapW - 1), y1 = std::min(y0 + 1, mapH - 1);
                const float ax = fx - float(x0), ay = fy - float(y0);
                const float t = (tMap[size_t(y0) * mapW + x0] * (1 - ax) + tMap[size_t(y0) * mapW + x1] * ax) * (1 - ay)
                              + (tMap[size_t(y1) * mapW + x0] * (1 - ax) + tMap[size_t(y1) * mapW + x1] * ax) * ay;
                map0_[size_t(y) * pw + x] = t / o_.tRef;
                map1_[size_t(y) * pw + x] = (1.f - t) / (1.f - o_.tRef);
            }
        std::vector<OrtValue*> tmp;
        OrtValue *m0 = nullptr, *m1 = nullptr;
        if (!tensor(map0_.data(), {1, ph, pw, 1}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &m0, err)) return false;
        tmp.push_back(m0);
        if (!tensor(map1_.data(), {1, ph, pw, 1}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &m1, err)) { for (OrtValue* v : tmp) ort->api->ReleaseValue(v); return false; }
        tmp.push_back(m1);
        return runSynth(synthMap, bindings_[4], {{"scale0_map", m0}, {"scale1_map", m1}}, tmp, out, err);
    }

    // a synth graph (synth or synth_map) with its own scale inputs; tmp: values to release afterwards (taken over)
    bool runSynth(OrtSession* graph, OrtIoBinding* bind, const std::vector<std::pair<const char*, OrtValue*>>& scaleIn, std::vector<OrtValue*>& tmp,
                  const OutFrame& out, std::string* err) {
        ort->api->ClearBoundInputs(bind);
        ort->api->ClearBoundOutputs(bind);
        auto host = [&](const float* data, int64_t n) -> OrtValue* {
            OrtValue* v = nullptr;
            std::string e;
            if (!tensor(const_cast<float*>(data), {n}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &v, &e)) return nullptr;
            tmp.push_back(v);
            return v;
        };
        bool scalesOk = true;
        for (const auto& s : scaleIn) scalesOk = scalesOk && s.second;
        OrtValue* av = host(affine_.data(), 4);
        OrtValue* cv = host(colour_.data(), 8);
        bool ok = scalesOk && av && cv;
        auto bindIn = [&](const char* name, OrtValue* v) {
            if (!ok) return;
            if (OrtStatus* s = ort->api->BindInput(bind, name, v)) { ok = false; if (err) *err = std::string("BindInput ") + name + ": " + ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); }
        };
        bindIn("frame_a", packed_[1]); bindIn("frame_b", packed_[2]);
        bindIn("grid0", netOut_[1]); bindIn("grid1", netOut_[2]); bindIn("mask", netOut_[3]);
        for (const auto& s : scaleIn) bindIn(s.first, s.second);
        bindIn("affine", av); bindIn("colour", cv);
        // outputs straight into the caller's planes when contiguous
        const bool yuv = o_.format == PlaneFormat::Yuv420;
        static const char* outRgb[3] = {"out_r", "out_g", "out_b"};
        static const char* outYuv[3] = {"out_y", "out_u", "out_v"};
        outStaging_.resize(3);
        uint16_t* dst[3];
        for (int p = 0; p < 3 && ok; ++p) {
            const int pw = (yuv && p) ? o_.width / 2 : o_.width, ph = (yuv && p) ? o_.height / 2 : o_.height;
            dst[p] = out.plane[p];
            if (out.stride[p] != pw) { outStaging_[size_t(p)].resize(size_t(pw) * ph); dst[p] = outStaging_[size_t(p)].data(); }
            OrtValue* v = nullptr;
            ok = tensor(dst[p], {1, 1, ph, pw}, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16, &v, err);
            if (ok) {
                tmp.push_back(v);
                if (OrtStatus* s = ort->api->BindOutput(bind, (yuv ? outYuv : outRgb)[p], v)) { ok = false; if (err) *err = ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); }
            }
        }
        if (ok) {
            const double t0 = nowMs();
            if (OrtStatus* s = ort->api->RunWithBinding(graph, nullptr, bind)) { ok = false; if (err) *err = std::string("synth: ") + ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); }
            stats_.synthMs = nowMs() - t0;
            ++stats_.synthRuns;
        }
        for (int p = 0; p < 3 && ok; ++p) {
            if (dst[p] == out.plane[p]) continue;
            const int pw = (yuv && p) ? o_.width / 2 : o_.width, ph = (yuv && p) ? o_.height / 2 : o_.height;
            for (int y = 0; y < ph; ++y) std::memcpy(out.plane[p] + y * out.stride[p], dst[p] + size_t(y) * pw, size_t(pw) * 2);
        }
        for (OrtValue* v : tmp) ort->api->ReleaseValue(v);
        return ok;
    }

    Stats stats() const override {
        Stats s = stats_;
        s.netW = net_.w; s.netH = net_.h; s.padW = net_.padW; s.padH = net_.padH;
        return s;
    }
    std::string describe() const override { return describe_; }

    Ort* ort = nullptr;
    OrtSession* pack = nullptr;
    OrtSession* addt = nullptr;
    OrtSession* net = nullptr;
    OrtSession* synth = nullptr;
    OrtSession* synthMap = nullptr;   // synth_map-<fmt>.onnx (renderMap), when the graphs folder has it

private:
    std::vector<float> map0_, map1_;   // renderMap's scale maps at the padded network size
    bool runNetwork(float t, std::string* err) {
        OrtIoBinding* ba = bindings_[1];
        ort->api->ClearBoundInputs(ba);
        ort->api->ClearBoundOutputs(ba);
        OrtValue* tv = nullptr;
        float tt = t;
        if (!tensor(&tt, {1}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &tv, err)) return false;
        bool ok = true;
        std::string e;
        if (OrtStatus* s = ort->api->BindInput(ba, "small_ab", packed_[0])) { e = ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); ok = false; }
        if (ok) if (OrtStatus* s = ort->api->BindInput(ba, "t", tv)) { e = ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); ok = false; }
        if (ok) ok = bindOut(ba, "net_input");
        double t0 = nowMs();
        if (ok) if (OrtStatus* s = ort->api->RunWithBinding(addt, nullptr, ba)) { e = ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); ok = false; }
        std::vector<OrtValue*> netIn;
        if (ok) ok = outputs(ba, &netIn, 1, &e);
        ort->api->ReleaseValue(tv);
        if (!ok) { if (err) *err = "addt: " + e; return false; }
        OrtIoBinding* bn = bindings_[2];
        ort->api->ClearBoundInputs(bn);
        ort->api->ClearBoundOutputs(bn);
        if (netInName_.empty()) {
            char* name = nullptr;
            PMML_TRY(ort->api->SessionGetInputName(net, 0, alloc_, &name));
            netInName_ = name;
            alloc_->Free(alloc_, name);
            size_t n = 0;
            PMML_TRY(ort->api->SessionGetOutputCount(net, &n));
            if (n < 4) { if (err) *err = "the PushFlow model has no grid/mask outputs (" + std::to_string(n) + " outputs)"; return false; }
            for (size_t i = 0; i < 4; ++i) {
                PMML_TRY(ort->api->SessionGetOutputName(net, i, alloc_, &name));
                netOutNames_.push_back(name);
                alloc_->Free(alloc_, name);
            }
        }
        PMML_TRY(ort->api->BindInput(bn, netInName_.c_str(), netIn[0]));
        for (auto& n : netOutNames_) if (!bindOut(bn, n.c_str())) { if (err) *err = "BindOutput " + n; return false; }
        PMML_TRY(ort->api->RunWithBinding(net, nullptr, bn));
        if (o_.syncTiming) PMML_TRY(ort->api->SynchronizeBoundOutputs(bn));
        stats_.netMs = nowMs() - t0;
        ++stats_.networkRuns;
        releaseValues(&netIn);
        if (!outputs(bn, &netOut_, 4, err)) return false;
        if (!model_.maskForFirst) { if (err) *err = "models whose mask weights the second frame are not supported yet"; return false; }
        return true;
    }

    bool session(const std::string& path, const std::vector<std::pair<std::string, int64_t>>& dims,
                 const std::vector<std::pair<std::string, std::vector<int64_t>>>& inits, OrtSession** out, std::string* err, const std::string& ep = {}) {
        if (!fileExists(path)) { if (err) *err = "missing " + path; return false; }
        OrtSessionOptions* so = nullptr;
        PMML_TRY(ort->api->CreateSessionOptions(&so));
        struct Guard { Ort* o; OrtSessionOptions* s; ~Guard() { o->api->ReleaseSessionOptions(s); } } guard{ort, so};
        PMML_TRY(ort->api->SetSessionGraphOptimizationLevel(so, ORT_ENABLE_ALL));
        for (auto& d : dims) PMML_TRY(ort->api->AddFreeDimensionOverrideByName(so, d.first.c_str(), d.second));
        EpChoice c;
        c.ownedMemory = choice_.ownedMemory;
        // ep: this session's EP when it differs from the interpolator's (qnn-split: the network on qnn, the graphs on qnn-gpu)
        Options eo = o_;
        if (!ep.empty()) eo.backend.ep = ep;
        sessionEp_ = eo.backend.ep;
        if (!appendEp(ort, so, eo, &c, err)) return false;
        choice_ = c;
        const bool ctx = !c.cacheIdentity.empty() && !o_.cacheDir.empty() && envStr("PMML_EP_CONTEXT") != "0";
        if (inits.empty() && !ctx) {
            PMML_TRY(ort->api->CreateSession(ort->env, ortPath(path).c_str(), so, out));
            return true;
        }
        // size constants: make_graphs.py writes unique int64 sentinels, replaced here in the model bytes, so they are
        // true constants for every EP (DirectML ignores AddInitializer overrides of the file's own initializers)
        std::string bytes = readText(path);
        if (ctx) {
            for (auto& i : inits) replaceSentinel(bytes, i.first, i.second.front());
            return contextSession(path, bytes, dims, inits, c.cacheIdentity, so, out, err);
        }
        for (auto& i : inits) replaceSentinel(bytes, i.first, i.second.front());
        PMML_TRY(ort->api->CreateSessionFromArray(ort->env, bytes.data(), bytes.size(), so, out));
        return true;
    }
    static void replaceSentinel(std::string& bytes, const std::string& name, int64_t v) {
        const uint64_t sentinel = 0x504D4D4C00000000ull | uint64_t(name == "nh" ? 1 : name == "nw" ? 2 : name == "padh" ? 3 : 4);
        char pat[8], val[8];
        for (int k = 0; k < 8; ++k) { pat[k] = char((sentinel >> (8 * k)) & 0xff); val[k] = char((uint64_t(v) >> (8 * k)) & 0xff); }
        for (size_t pos = 0; (pos = bytes.find(std::string(pat, 8), pos)) != std::string::npos; pos += 8) bytes.replace(pos, 8, val, 8);
    }
    static uint64_t fnv64(const void* p, size_t n, uint64_t h = 1469598103934665603ull) {
        const auto* b = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
        return h;
    }
    static std::string hex64(uint64_t v) { char b[17]; std::snprintf(b, sizeof b, "%016llx", (unsigned long long)v); return b; }

    // EP context cache (G15, QNN): the EP's compiled graph as an ONNX "EP context" model in <cacheDir>/ep-context, named
    // <model>-<ep>-<shape>-<key>. key = the model bytes (after the size constants) + the EP identity (EP name, version and
    // library, device, driver, options: appendEp's cacheIdentity) + ONNX Runtime's version: any change gives a new key,
    // and the files of the same model / EP / shape with another key are deleted. The first session compiles and writes
    // the file (ep.context_enable, embedded); later sessions load it, which skips the NPU compile. A file that does not
    // load is deleted and the model is compiled again. PMML_EP_CONTEXT=0 turns the cache off.
    bool contextSession(const std::string& path, const std::string& bytes, const std::vector<std::pair<std::string, int64_t>>& dims,
                        const std::vector<std::pair<std::string, std::vector<int64_t>>>& inits, const std::string& identity,
                        OrtSessionOptions* so, OrtSession** out, std::string* err) {
        namespace fs = std::filesystem;
        std::string shape;
        for (auto& d : dims) shape += d.first + "=" + std::to_string(d.second) + ";";
        for (auto& i : inits) shape += i.first + "=" + std::to_string(i.second.front()) + ";";
        uint64_t key = fnv64(bytes.data(), bytes.size());
        const std::string ident = identity + "|ort " + ort->versionString + "|api " + std::to_string(ort->version) + "|" + shape;
        key = fnv64(ident.data(), ident.size(), key);
        std::string stem = pathUtf8(fs::path(ortPath(path)).stem());
        const std::string prefix = stem + "-" + sessionEp_ + "-" + hex64(fnv64(shape.data(), shape.size())).substr(0, 8) + "-";
        const fs::path dir = fs::path(ortPath(joinPath(o_.cacheDir, "ep-context")));
        const fs::path file = dir / fs::path(ortPath(prefix + hex64(key) + ".onnx"));
        std::error_code ec;
        if (fs::exists(file, ec)) {
            if (OrtStatus* s = ort->api->CreateSession(ort->env, file.c_str(), so, out)) {
                // stale or damaged: compile again below
                ort->api->ReleaseStatus(s);
                fs::remove(file, ec);
                *out = nullptr;
            } else {
                return true;
            }
        }
        fs::create_directories(dir, ec);
        for (const auto& e : fs::directory_iterator(dir, ec)) {   // the same model / EP / shape under an older key
            const std::string n = pathUtf8(e.path().filename());
            if (n.rfind(prefix, 0) == 0 && e.path() != file) fs::remove(e.path(), ec);
        }
        const fs::path part = dir / fs::path(ortPath(prefix + hex64(key) + ".part.onnx"));
        fs::remove(part, ec);
        const std::string partUtf8 = pathUtf8(part);
        PMML_TRY(ort->api->AddSessionConfigEntry(so, "ep.context_enable", "1"));
        PMML_TRY(ort->api->AddSessionConfigEntry(so, "ep.context_embed_mode", "1"));
        PMML_TRY(ort->api->AddSessionConfigEntry(so, "ep.context_file_path", partUtf8.c_str()));
        PMML_TRY(ort->api->CreateSessionFromArray(ort->env, bytes.data(), bytes.size(), so, out));
        if (fs::exists(part, ec)) fs::rename(part, file, ec);
        if (ec) fs::remove(part, ec);
        return true;
    }

    bool tensor(void* data, std::vector<int64_t> shape, ONNXTensorElementDataType type, OrtValue** out, std::string* err) {
        size_t n = 1;
        for (auto d : shape) n *= size_t(d);
        const size_t bytes = n * (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16 ? 2 : 4);
        PMML_TRY(ort->api->CreateTensorWithDataAsOrtValue(cpu_, data, bytes, shape.data(), shape.size(), type, out));
        return true;
    }

    bool bindOut(OrtIoBinding* b, const char* name) {
        OrtStatus* s = ort->api->BindOutputToDevice(b, name, choice_.deviceMemory ? choice_.deviceMemory : cpu_);
        if (s) { ort->api->ReleaseStatus(s); return false; }
        return true;
    }

    bool outputs(OrtIoBinding* b, std::vector<OrtValue*>* dst, size_t want, std::string* err) {
        releaseValues(dst);
        OrtValue** vals = nullptr;
        size_t n = 0;
        PMML_TRY(ort->api->GetBoundOutputValues(b, alloc_, &vals, &n));
        for (size_t i = 0; i < n; ++i) dst->push_back(vals[i]);
        if (vals) alloc_->Free(alloc_, vals);
        if (n < want) { if (err) *err = "expected " + std::to_string(want) + " outputs, got " + std::to_string(n); return false; }
        return true;
    }

    void releaseValues(std::vector<OrtValue*>* v) {
        if (!ort) return;
        for (OrtValue* x : *v) ort->api->ReleaseValue(x);
        v->clear();
    }

    void release() {
        if (!ort) return;
        releaseValues(&inputs_);
        releaseValues(&packed_);
        releaseValues(&netOut_);
        for (auto* b : bindings_) ort->api->ReleaseIoBinding(b);
        for (OrtSession* s : {pack, addt, net, synth, synthMap}) if (s) ort->api->ReleaseSession(s);
        if (cpu_) ort->api->ReleaseMemoryInfo(cpu_);
        if (choice_.ownedMemory) ort->api->ReleaseMemoryInfo(choice_.ownedMemory);
    }

    Options o_;
    ModelFiles model_;
    NetworkSize net_;
    std::array<float, 4> affine_{};
    std::array<float, 8> colour_{};
    std::string fmt_, describe_, netInName_;
    std::vector<std::string> netOutNames_;
    EpChoice choice_;
    std::string sessionEp_;       // the EP of the session being created (qnn-split: qnn or qnn-gpu), for the EP context file name
    OrtMemoryInfo* cpu_ = nullptr;
    OrtAllocator* alloc_ = nullptr;
    std::vector<OrtIoBinding*> bindings_;
    std::vector<OrtValue*> inputs_, packed_, netOut_;
    std::vector<std::vector<uint16_t>> staging_, outStaging_;
    int phases_ = 0;
    float netT_ = -1.f;
    double initMs_ = 0;
    Stats stats_;
};

class OrtRawSession final : public RawSession {
public:
    ~OrtRawSession() override {
        if (!ort) return;
        if (session_) ort->api->ReleaseSession(session_);
        if (cpu_) ort->api->ReleaseMemoryInfo(cpu_);
    }
    bool init(const std::string& runtimeDir, const Backend& b, const std::string& model, const std::vector<std::pair<std::string, int64_t>>& dims,
              const std::string& cacheDir, std::string* err) {
        ort = loadOrt(runtimeDir, b.flavor, err);
        if (!ort) return false;
        o_.runtimeDir = runtimeDir;
        o_.backend = b;
        o_.cacheDir = cacheDir;
        model_ = model;
        dims_ = dims;
        OrtSessionOptions* so = nullptr;
        EpChoice c;
        if (!newOptions(&so, &c, err)) return false;
        struct Guard { Ort* o; OrtSessionOptions* s; ~Guard() { o->api->ReleaseSessionOptions(s); } } guard{ort, so};
        describe_ = c.describe;
        const bool trt = b.ep == "trt-rtx";
        std::string notes;
        // trt-rtx: the compiled engine as an EP context model, so later starts skip the engine build (PMML_EP_CONTEXT=0: off)
        const bool ctx = trt && !c.rawContextIdentity.empty() && !cacheDir.empty() && envStr("PMML_EP_CONTEXT") != "0";
        if (!ctx || !contextCreate(c.rawContextIdentity, &notes)) PMML_TRY(ort->api->CreateSession(ort->env, ortPath(model).c_str(), so, &session_));
        // trt-rtx: the EP writes its runtime cache (the JIT-compiled kernels) only when the session is released, which hosts
        // that keep their session until the process ends never do. So on the first start of this model (no marker yet)
        // run once on zeros, release the session (the EP saves the cache) and create it again (it now loads the cache).
        // PMML_TRT_PRIME=0 turns this off (as PMML_EP_CONTEXT=0 turns the EP context off)
        if (trt && !c.runtimeCache.empty() && envStr("PMML_TRT_PRIME") != "0" && !primeRuntimeCache(c, ctx && ctxFile_, &notes, err)) return false;
        if (!notes.empty()) describe_ += " [" + notes + "]";
        PMML_TRY(ort->api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &cpu_));
        OrtAllocator* alloc = nullptr;
        PMML_TRY(ort->api->GetAllocatorWithDefaultOptions(&alloc));
        char* name = nullptr;
        PMML_TRY(ort->api->SessionGetInputName(session_, 0, alloc, &name));
        input_ = name;
        alloc->Free(alloc, name);
        size_t n = 0;
        PMML_TRY(ort->api->SessionGetOutputCount(session_, &n));
        for (size_t i = 0; i < n; ++i) {
            PMML_TRY(ort->api->SessionGetOutputName(session_, i, alloc, &name));
            outputs_.push_back(name);
            alloc->Free(alloc, name);
        }
        return true;
    }
    size_t outputCount() const override { return outputs_.size(); }
    bool run(const float* input, const std::vector<int64_t>& shape, const std::vector<float*>& outs, const std::vector<size_t>& bytes, std::string* err) override {
        // tests: PMML_TEST_FAIL_RUN_AFTER=N makes every run after the first N fail (a host's mid-stream fallback)
        if (failAfter_ < 0) { const char* e = std::getenv("PMML_TEST_FAIL_RUN_AFTER"); failAfter_ = e && *e ? std::max(0, std::atoi(e)) : 0x7fffffff; }
        if (runs_++ >= failAfter_) { if (err) *err = "Run: failure injected by PMML_TEST_FAIL_RUN_AFTER"; return false; }
        size_t count = 1;
        for (auto d : shape) count *= size_t(d);
        OrtValue* in = nullptr;
        PMML_TRY(ort->api->CreateTensorWithDataAsOrtValue(cpu_, const_cast<float*>(input), count * 4, shape.data(), shape.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in));
        std::vector<const char*> names;
        for (auto& n : outputs_) names.push_back(n.c_str());
        std::vector<OrtValue*> got(outputs_.size(), nullptr);
        const char* inName = input_.c_str();
        OrtStatus* s = ort->api->Run(session_, nullptr, &inName, &in, 1, names.data(), names.size(), got.data());
        ort->api->ReleaseValue(in);
        bool ok = true;
        if (s) { if (err) *err = std::string("Run: ") + ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); ok = false; }
        for (size_t i = 0; i < got.size(); ++i) {
            if (ok && i < outs.size() && outs[i]) {
                void* data = nullptr;
                OrtTensorTypeAndShapeInfo* info = nullptr;
                size_t elems = 0;
                OrtStatus* s1 = ort->api->GetTensorMutableData(got[i], &data);
                OrtStatus* s2 = s1 ? nullptr : ort->api->GetTensorTypeAndShape(got[i], &info);
                if (s1 || s2) { ok = false; if (err) *err = "output " + std::to_string(i) + " unreadable"; if (s1) ort->api->ReleaseStatus(s1); if (s2) ort->api->ReleaseStatus(s2); }
                else {
                    if (OrtStatus* s3 = ort->api->GetTensorShapeElementCount(info, &elems)) ort->api->ReleaseStatus(s3);
                    ort->api->ReleaseTensorTypeAndShapeInfo(info);
                    if (elems * 4 > bytes[i]) { ok = false; if (err) *err = "output " + std::to_string(i) + " is larger than its buffer"; }
                    else std::memcpy(outs[i], data, elems * 4);
                }
            }
            if (got[i]) ort->api->ReleaseValue(got[i]);
        }
        return ok;
    }
    std::string describe() const override { return describe_; }

private:
    // fresh session options with the EP appended (every create gets its own: the EP context entries must not leak)
    bool newOptions(OrtSessionOptions** out, EpChoice* c, std::string* err) {
        OrtSessionOptions* so = nullptr;
        PMML_TRY(ort->api->CreateSessionOptions(&so));
        auto fail = [&]() { ort->api->ReleaseSessionOptions(so); return false; };
        if (OrtStatus* s = ort->api->SetSessionGraphOptimizationLevel(so, ORT_ENABLE_ALL)) {
            if (err) *err = ort->api->GetErrorMessage(s);
            ort->api->ReleaseStatus(s);
            return fail();
        }
        for (auto& d : dims_) {
            if (OrtStatus* s = ort->api->AddFreeDimensionOverrideByName(so, d.first.c_str(), d.second)) {
                if (err) *err = ort->api->GetErrorMessage(s);
                ort->api->ReleaseStatus(s);
                return fail();
            }
        }
        if (!appendEp(ort, so, o_, c, err)) return fail();
        *out = so;
        return true;
    }
    // a plain session (no EP context) on fresh options
    bool plainCreate(std::string* err) {
        OrtSessionOptions* so = nullptr;
        EpChoice c;
        if (!newOptions(&so, &c, err)) return false;
        OrtStatus* s = ort->api->CreateSession(ort->env, ortPath(model_).c_str(), so, &session_);
        ort->api->ReleaseSessionOptions(so);
        if (s) { if (err) *err = ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); session_ = nullptr; return false; }
        return true;
    }
    static uint64_t fnv64(const void* p, size_t n, uint64_t h = 1469598103934665603ull) {
        const auto* b = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
        return h;
    }
    static std::string hex64(uint64_t v) { char b[17]; std::snprintf(b, sizeof b, "%016llx", (unsigned long long)v); return b; }
    static void addNote(std::string* notes, const std::string& n) { if (notes) *notes += (notes->empty() ? "" : "; ") + n; }
    std::string shapeText() const {
        std::string shape;
        for (auto& d : dims_) shape += d.first + "=" + std::to_string(d.second) + ";";
        return shape;
    }

    // EP context cache for trt-rtx (the raw sessions only; the interpolator's QNN cache is OrtInterpolator::contextSession):
    // <cacheDir>/ep-context/<model>-trt-rtx-raw-<shape>-<key>.onnx, key = the model bytes + the EP identity (EP name,
    // version, library and DLL stamps, GPU, driver, options: appendEp's rawContextIdentity) + ONNX Runtime's version + the
    // shape. Another GPU, driver, EP or runtime gives another key: the file of the old key (same model / shape) is deleted
    // and the engine is built again, never loaded. A file that does not load is deleted and built again. A refused EP
    // context (the EP or ONNX Runtime rejects ep.context_*) leaves <...>-<key>.refused (count=N); after 2 refusals within 7 days
    // it is not tried again for this key, and a success removes it. Each process writes its own temporary file (.<unique>.part.onnx). false = no session made here (the caller
    // creates a plain one); notes say why.
    bool contextCreate(const std::string& identity, std::string* notes) {
        namespace fs = std::filesystem;
        ctxFile_ = false;
        std::string bytes;
        {   // the model through its wide path (readText opens a narrow, code-page path)
            std::ifstream f(fs::path(ortPath(model_)), std::ios::binary | std::ios::ate);
            const std::streamoff size = f ? std::streamoff(f.tellg()) : -1;
            if (size > 0) {
                bytes.resize(size_t(size));
                f.seekg(0);
                if (!f.read(bytes.data(), size)) bytes.clear();
            }
        }
        if (bytes.empty()) { addNote(notes, "EP context: model unreadable"); return false; }
        const std::string shape = shapeText();
        uint64_t key = fnv64(bytes.data(), bytes.size());
        const std::string ident = identity + "|ort " + ort->versionString + "|api " + std::to_string(ort->version) + "|" + shape;
        key = fnv64(ident.data(), ident.size(), key);
        const std::string stem = pathUtf8(fs::path(ortPath(model_)).stem());
        const std::string prefix = stem + "-trt-rtx-raw-" + hex64(fnv64(shape.data(), shape.size())).substr(0, 8) + "-";
        const fs::path dir = fs::path(ortPath(joinPath(o_.cacheDir, "ep-context")));
        const std::string keyed = prefix + hex64(key);
        const fs::path file = dir / fs::path(ortPath(keyed + ".onnx"));
        const fs::path refused = dir / fs::path(ortPath(keyed + ".refused"));
        std::error_code ec;
        std::string why;
        // refusal marker: first line count=N, its write time is the stamp. Skip only after 2 refusals within 7 days, so one
        // transient failure (e.g. VRAM pressure) is retried next start, and an old refusal is retried after a week
        int refusedCount = 0;
        if (fs::exists(refused, ec)) {
            std::string first;
            { std::ifstream r(refused, std::ios::binary); std::getline(r, first); }
            if (first.rfind("count=", 0) == 0) refusedCount = std::atoi(first.c_str() + 6);
            const auto t = fs::last_write_time(refused, ec);
            const bool fresh = !ec && fs::file_time_type::clock::now() - t < std::chrono::hours(24 * 7);
            ec.clear();
            if (refusedCount >= 2 && fresh) { addNote(notes, "EP context refused before for this EP identity, not tried"); return false; }
        }
        if (fs::exists(file, ec)) {
            OrtSessionOptions* so = nullptr;
            EpChoice c;
            // options failing is not the file's fault: keep it and let the caller try the plain create
            if (!newOptions(&so, &c, &why)) { addNote(notes, "EP context: " + why.substr(0, 120)); return false; }
            OrtStatus* s = ort->api->CreateSession(ort->env, file.c_str(), so, &session_);
            ort->api->ReleaseSessionOptions(so);
            if (!s) { ctxFile_ = true; fs::remove(refused, ec); addNote(notes, "EP context loaded"); return true; }
            why = ort->api->GetErrorMessage(s);
            ort->api->ReleaseStatus(s);
            session_ = nullptr;
            fs::remove(file, ec);   // stale or damaged: build again below
            addNote(notes, "EP context did not load (" + why.substr(0, 120) + "), rebuilt");
        }
        fs::create_directories(dir, ec);
        // the same model / shape under an older key (files of this key stay; another process's temporary file stays while
        // it is younger than 10 minutes, older ones are left over from a crash). error_code form: never throws
        const auto now = fs::file_time_type::clock::now();
        for (fs::directory_iterator i(dir, ec), end; !ec && i != end; i.increment(ec)) {
            const std::string n = pathUtf8(i->path().filename());
            if (n.rfind(prefix, 0) != 0 || n.rfind(keyed + ".", 0) == 0) continue;
            if (n.find(".part.") != std::string::npos) {
                std::error_code tec;
                const auto t = fs::last_write_time(i->path(), tec);
                if (tec || now - t < std::chrono::minutes(10)) continue;
            }
            std::error_code rec;
            fs::remove(i->path(), rec);
        }
        ec.clear();
        uint64_t unique = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) ^ uint64_t(reinterpret_cast<uintptr_t>(this));
#ifdef _WIN32
        unique = fnv64(&unique, sizeof unique, uint64_t(GetCurrentProcessId()));
#endif
        const fs::path part = dir / fs::path(ortPath(keyed + "." + hex64(unique).substr(0, 8) + ".part.onnx"));
        fs::remove(part, ec);
        const std::string partUtf8 = pathUtf8(part);
        OrtSessionOptions* so = nullptr;
        EpChoice c;
        if (!newOptions(&so, &c, &why)) { addNote(notes, "EP context: " + why.substr(0, 120)); return false; }
        OrtStatus* s = ort->api->AddSessionConfigEntry(so, "ep.context_enable", "1");
        if (!s) s = ort->api->AddSessionConfigEntry(so, "ep.context_embed_mode", "1");
        if (!s) s = ort->api->AddSessionConfigEntry(so, "ep.context_file_path", partUtf8.c_str());
        if (!s) s = ort->api->CreateSession(ort->env, ortPath(model_).c_str(), so, &session_);
        ort->api->ReleaseSessionOptions(so);
        if (s) {
            const std::string msg = ort->api->GetErrorMessage(s);
            addNote(notes, "EP context not made (" + msg.substr(0, 120) + ")");
            ort->api->ReleaseStatus(s);
            if (session_) { ort->api->ReleaseSession(session_); session_ = nullptr; }
            fs::remove(part, ec);
            // remember it for this key (EP identity + model + shape), so later starts build the engine once, not twice
            std::ofstream r(refused, std::ios::binary | std::ios::trunc);
            r << "count=" << (refusedCount + 1) << "\n" << "EP context refused: " << msg.substr(0, 300) << "\n";
            return false;
        }
        if (fs::exists(part, ec)) {
            fs::rename(part, file, ec);
            const bool kept = !ec;
            if (!kept) fs::remove(part, ec);
            ctxFile_ = kept;
            if (kept) fs::remove(refused, ec);
            addNote(notes, kept ? "EP context written" : "EP context not kept");
        } else {
            addNote(notes, "EP context not written by the EP");
        }
        return true;
    }

    // trt-rtx runtime cache: run once on zeros, release (the EP saves its cache), create again. Once per model + shape +
    // EP identity + session kind (built from the model or loaded from the EP context; the EP names its cache file after
    // the partition / fused node, which may differ between the two): a marker file in the cache folder, written only when
    // the release saved a cache file (new or changed, non-empty); otherwise the next start tries again. A failed warm run
    // keeps the current session.
    bool primeRuntimeCache(const EpChoice& c, bool ctx, std::string* notes, std::string* err) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path cacheDir = fs::path(ortPath(c.runtimeCache));
        const std::string stem = pathUtf8(fs::path(ortPath(model_)).stem());
        const std::string modelStamp = std::to_string(fs::file_size(fs::path(ortPath(model_)), ec));
        auto markerFor = [&](bool fromContext) {
            const std::string what = c.rawContextIdentity + "|ort " + ort->versionString + "|" + shapeText() + "|" + modelStamp + "|" +
                                     (fromContext ? "ctx" : "graph");
            return cacheDir / fs::path(ortPath("pmml-primed-" + stem + "-" + hex64(fnv64(what.data(), what.size())) + ".txt"));
        };
        if (fs::exists(markerFor(ctx), ec)) return true;
        std::string why;
        if (ctx) {
            // warm the kind of session later starts get: the one loaded from the EP context model
            ort->api->ReleaseSession(session_);
            session_ = nullptr;
            if (!contextCreate(c.rawContextIdentity, notes) && !plainCreate(&why)) {
                if (err) *err = "trt-rtx re-create before the runtime cache warm-up: " + why;
                return false;
            }
        }
        const bool fromContext = ctxFile_;   // the kind actually warmed (a context file that stopped loading gives "graph")
        const fs::path marker = markerFor(fromContext);
        if (!zeroRun(&why)) { addNote(notes, "runtime cache warm-up failed (" + why.substr(0, 120) + "), session kept"); return true; }
        // the cache files before the release (name -> size, write time), markers excluded
        auto listing = [&]() {
            std::vector<std::pair<std::string, std::string>> files;
            std::error_code lec;
            for (fs::directory_iterator i(cacheDir, lec), end; !lec && i != end; i.increment(lec)) {
                const std::string n = pathUtf8(i->path().filename());
                if (n.rfind("pmml-primed-", 0) == 0) continue;
                std::error_code fec;
                const auto size = fs::file_size(i->path(), fec);
                if (fec || size == 0) continue;
                const auto t = fs::last_write_time(i->path(), fec);
                files.push_back({n, std::to_string(size) + "@" + (fec ? std::string("?") : std::to_string(static_cast<long long>(t.time_since_epoch().count())))});
            }
            std::sort(files.begin(), files.end());
            return files;
        };
        const auto before = listing();
        ort->api->ReleaseSession(session_);   // the EP writes its runtime cache here
        session_ = nullptr;
        const auto after = listing();
        bool saved = false;
        for (auto& f : after) saved = saved || std::find(before.begin(), before.end(), f) == before.end();
        if (saved) {
            fs::create_directories(cacheDir, ec);
            std::ofstream m(marker, std::ios::binary | std::ios::trunc);
            m << "runtime cache primed by pmml for " << stem << "\n";
        }
        if (!(fromContext && contextCreate(c.rawContextIdentity, notes))) {
            if (!plainCreate(&why)) { if (err) *err = "trt-rtx re-create after the runtime cache warm-up: " + why; return false; }
        }
        addNote(notes, saved ? "runtime cache primed" : "runtime cache not written by the EP (tried again next start)");
        return true;
    }
    // one Run on zeros for every input (float inputs of fixed shape only; ORT allocates the outputs)
    bool zeroRun(std::string* why) {
        size_t nIn = 0, nOut = 0;
        auto st = [&](OrtStatus* s) { if (!s) return true; *why = ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); return false; };
        if (!st(ort->api->SessionGetInputCount(session_, &nIn)) || !st(ort->api->SessionGetOutputCount(session_, &nOut))) return false;
        OrtAllocator* alloc = nullptr;
        if (!st(ort->api->GetAllocatorWithDefaultOptions(&alloc))) return false;
        OrtMemoryInfo* mem = nullptr;
        if (!st(ort->api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &mem))) return false;
        std::vector<std::vector<float>> data(nIn);
        std::vector<OrtValue*> ins(nIn, nullptr), outs(nOut, nullptr);
        std::vector<std::string> inNames, outNames;
        bool ok = true;
        for (size_t i = 0; i < nIn && ok; ++i) {
            char* name = nullptr;
            OrtTypeInfo* ti = nullptr;
            ok = st(ort->api->SessionGetInputName(session_, i, alloc, &name));
            if (!ok) break;
            inNames.push_back(name);
            alloc->Free(alloc, name);
            ok = st(ort->api->SessionGetInputTypeInfo(session_, i, &ti));
            if (!ok) break;
            const OrtTensorTypeAndShapeInfo* tsi = nullptr;   // owned by ti
            ONNXTensorElementDataType type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
            size_t rank = 0;
            std::vector<int64_t> shape;
            ok = st(ort->api->CastTypeInfoToTensorInfo(ti, &tsi)) && (tsi || (*why = "input " + inNames.back() + " is not a tensor", false)) && st(ort->api->GetTensorElementType(tsi, &type)) &&
                 st(ort->api->GetDimensionsCount(tsi, &rank));
            if (ok) { shape.resize(rank); ok = st(ort->api->GetDimensions(tsi, shape.data(), rank)); }
            ort->api->ReleaseTypeInfo(ti);
            if (!ok) break;
            if (type != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) { *why = "input " + inNames.back() + " is not float"; ok = false; break; }
            size_t count = 1;
            for (auto dv : shape) {
                if (dv <= 0) { *why = "input " + inNames.back() + " has no fixed shape"; ok = false; break; }
                count *= size_t(dv);
            }
            if (!ok) break;
            data[i].assign(count, 0.f);
            ok = st(ort->api->CreateTensorWithDataAsOrtValue(mem, data[i].data(), count * 4, shape.data(), shape.size(), type, &ins[i]));
        }
        for (size_t i = 0; i < nOut && ok; ++i) {
            char* name = nullptr;
            ok = st(ort->api->SessionGetOutputName(session_, i, alloc, &name));
            if (ok) { outNames.push_back(name); alloc->Free(alloc, name); }
        }
        if (ok) {
            std::vector<const char*> in, out;
            for (auto& n : inNames) in.push_back(n.c_str());
            for (auto& n : outNames) out.push_back(n.c_str());
            ok = st(ort->api->Run(session_, nullptr, in.data(), ins.data(), in.size(), out.data(), out.size(), outs.data()));
        }
        for (OrtValue* v : ins) if (v) ort->api->ReleaseValue(v);
        for (OrtValue* v : outs) if (v) ort->api->ReleaseValue(v);
        ort->api->ReleaseMemoryInfo(mem);
        return ok;
    }

    Ort* ort = nullptr;
    OrtSession* session_ = nullptr;
    OrtMemoryInfo* cpu_ = nullptr;
    std::string input_, describe_;
    std::vector<std::string> outputs_;
    int failAfter_ = -1, runs_ = 0;
    Options o_;
    std::string model_;
    std::vector<std::pair<std::string, int64_t>> dims_;
    bool ctxFile_ = false;   // the session came from (or wrote) an EP context file: a re-create loads it instead of building again
};

// --- one in-memory graph with named host tensors of any element type (VFG-EMA's graphs) ------------------------------
class OrtGraphSession final : public GraphSession {
public:
    ~OrtGraphSession() override {
        if (!ort) return;
        if (session_) ort->api->ReleaseSession(session_);
        if (cpu_) ort->api->ReleaseMemoryInfo(cpu_);
    }
    bool init(const std::string& runtimeDir, const Backend& b, const std::vector<uint8_t>& model, const std::string& cacheDir, bool strict, std::string* err) {
        ort = loadOrt(runtimeDir, b.flavor, err);
        if (!ort) return false;
        Options o;
        o.runtimeDir = runtimeDir;
        o.backend = b;
        o.cacheDir = cacheDir;
        OrtSessionOptions* so = nullptr;
        PMML_TRY(ort->api->CreateSessionOptions(&so));
        struct Guard { Ort* o; OrtSessionOptions* s; ~Guard() { o->api->ReleaseSessionOptions(s); } } guard{ort, so};
        PMML_TRY(ort->api->SetSessionGraphOptimizationLevel(so, ORT_ENABLE_ALL));
        // checks: PMML_NO_CPU_FALLBACK=1 makes a strict graph's session fail when any node would fall back to the CPU EP
        if (strict && b.ep != "cpu" && envStr("PMML_NO_CPU_FALLBACK") == "1") PMML_TRY(ort->api->AddSessionConfigEntry(so, "session.disable_cpu_ep_fallback", "1"));
        EpChoice c;
        if (!appendEp(ort, so, o, &c, err)) return false;
        describe_ = c.describe;
        PMML_TRY(ort->api->CreateSessionFromArray(ort->env, model.data(), model.size(), so, &session_));
        PMML_TRY(ort->api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &cpu_));
        OrtAllocator* alloc = nullptr;
        PMML_TRY(ort->api->GetAllocatorWithDefaultOptions(&alloc));
        size_t n = 0;
        char* name = nullptr;
        PMML_TRY(ort->api->SessionGetOutputCount(session_, &n));
        for (size_t i = 0; i < n; ++i) {
            PMML_TRY(ort->api->SessionGetOutputName(session_, i, alloc, &name));
            outputs_.push_back(name);
            alloc->Free(alloc, name);
        }
        return true;
    }
    std::vector<std::string> outputNames() const override { return outputs_; }
    bool run(const std::vector<GraphTensor>& inputs, std::vector<GraphTensor>* outputs, std::string* err) override {
        std::vector<OrtValue*> in;
        std::vector<const char*> inNames;
        auto releaseAll = [&](std::vector<OrtValue*>& v) { for (OrtValue* x : v) if (x) ort->api->ReleaseValue(x); v.clear(); };
        for (const auto& t : inputs) {
            OrtValue* v = nullptr;
            if (OrtStatus* s = ort->api->CreateTensorWithDataAsOrtValue(cpu_, const_cast<uint8_t*>(t.data.data()), t.data.size(), t.shape.data(), t.shape.size(),
                                                                        ONNXTensorElementDataType(t.type), &v)) {
                if (err) *err = "input " + t.name + ": " + ort->api->GetErrorMessage(s);
                ort->api->ReleaseStatus(s);
                releaseAll(in);
                return false;
            }
            in.push_back(v);
            inNames.push_back(t.name.c_str());
        }
        std::vector<const char*> names;
        for (auto& n : outputs_) names.push_back(n.c_str());
        std::vector<OrtValue*> got(outputs_.size(), nullptr);
        OrtStatus* s = ort->api->Run(session_, nullptr, inNames.data(), in.data(), in.size(), names.data(), names.size(), got.data());
        releaseAll(in);
        bool ok = true;
        if (s) { if (err) *err = std::string("Run: ") + ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); ok = false; }
        outputs->clear();
        for (size_t i = 0; i < got.size() && ok; ++i) {
            GraphTensor t;
            t.name = outputs_[i];
            void* data = nullptr;
            OrtTensorTypeAndShapeInfo* info = nullptr;
            size_t elems = 0, dimsN = 0;
            ONNXTensorElementDataType type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
            OrtStatus* st = ort->api->GetTensorMutableData(got[i], &data);
            if (!st) st = ort->api->GetTensorTypeAndShape(got[i], &info);
            if (!st) st = ort->api->GetTensorShapeElementCount(info, &elems);
            if (!st) st = ort->api->GetTensorElementType(info, &type);
            if (!st) st = ort->api->GetDimensionsCount(info, &dimsN);
            if (!st) { t.shape.resize(dimsN); st = ort->api->GetDimensions(info, t.shape.data(), dimsN); }
            if (info) ort->api->ReleaseTensorTypeAndShapeInfo(info);
            if (st) { ok = false; if (err) *err = "output " + t.name + ": " + ort->api->GetErrorMessage(st); ort->api->ReleaseStatus(st); break; }
            const size_t esz = type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16 || type == ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16 ? 2
                             : type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 || type == ONNX_TENSOR_ELEMENT_DATA_TYPE_DOUBLE ? 8 : 4;
            t.type = int(type);
            t.data.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + elems * esz);
            outputs->push_back(std::move(t));
        }
        releaseAll(got);
        return ok;
    }
    std::string describe() const override { return describe_; }

private:
    Ort* ort = nullptr;
    OrtSession* session_ = nullptr;
    OrtMemoryInfo* cpu_ = nullptr;
    std::string describe_;
    std::vector<std::string> outputs_;
};

// --- the anime upscalers (pmml/upscale.h): sr_in -> model -> sr_out, intermediates on the device ----------------------
class OrtUpscaler final : public Upscaler {
public:
    ~OrtUpscaler() override { release(); }

    bool init(const UpscaleOptions& u, std::string* err) {
        u_ = u;
        m_ = findUpscaleModel(u.model);
        if (!m_) { if (err) *err = "unknown anime upscaler " + u.model; return false; }
        ort = loadOrt(u.runtimeDir, u.backend.flavor, err);
        if (!ort) return false;
        o_.runtimeDir = u.runtimeDir; o_.backend = u.backend; o_.cacheDir = u.cacheDir;
        rgba_ = u.io == UpscaleIo::Rgba8;
        recurrent_ = std::string(m_->kind) == "animesr";
        luma_ = std::string(m_->kind) == "luma";
        const int w = u.width, h = u.height, s = m_->scale;
        if (w < 8 || h < 8 || (!rgba_ && (w % 2 || h % 2))) { if (err) *err = "upscaler: bad input size"; return false; }
        outW_ = rgba_ && u.outWidth > 0 ? u.outWidth : w * s;
        outH_ = rgba_ && u.outHeight > 0 ? u.outHeight : h * s;
        inPw_ = rgba_ && u.inPitchPx > w ? u.inPitchPx : w;
        outPw_ = rgba_ && u.outPitchPx > outW_ ? u.outPitchPx : outW_;
        colour_ = u.colour.packed();
        PMML_TRY(ort->api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &cpu_));
        PMML_TRY(ort->api->GetAllocatorWithDefaultOptions(&alloc_));
        const std::string dir = u.modelsDir.empty() ? joinPath(u.graphsDir, "anime-sr") : u.modelsDir;
        const std::string kind = luma_ ? "luma" : "rgb", io = rgba_ ? "rgba8" : "yuv";
        const int ch = rgba_ ? h : h / 2, cw = rgba_ ? w : w / 2;
        const std::vector<std::pair<std::string, int64_t>> dims = {
            {"pmml_h", h}, {"pmml_w", w}, {"pmml_ch", ch}, {"pmml_cw", cw}, {"H", h}, {"W", w}, {"H4", 4 * h}, {"W4", 4 * w},
            {"pmml_oh2", h * s}, {"pmml_ow2", w * s}, {"pmml_oh2c", h * s / 2}, {"pmml_ow2c", w * s / 2}, {"pmml_oh", outH_}, {"pmml_ow", outW_},
            {"pmml_ipw", inPw_}, {"pmml_opw", outPw_}};
        const double t0 = nowMs();
        if (!session(joinPath(u.graphsDir, "sr_in_" + kind + "-" + io + ".onnx"), dims, rgba_, &in_, err)) return false;
        if (!session(joinPath(dir, m_->graph), dims, false, &net_, err)) return false;
        if (!session(joinPath(u.graphsDir, "sr_out_" + kind + "-" + io + ".onnx"), dims, rgba_, &out_, err)) return false;
        for (OrtSession* x : {in_, net_, out_}) {
            OrtIoBinding* b = nullptr;
            PMML_TRY(ort->api->CreateIoBinding(x, &b));
            bind_.push_back(b);
        }
        if (!rgba_) {   // YUV wrappers: float32 codes (current graphs) or uint16 planes (graphs from before)
            OrtTypeInfo* ti = nullptr;
            const OrtTensorTypeAndShapeInfo* tt = nullptr;
            ONNXTensorElementDataType et = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
            PMML_TRY(ort->api->SessionGetInputTypeInfo(in_, 0, &ti));
            OrtStatus* s = ort->api->CastTypeInfoToTensorInfo(ti, &tt);
            if (!s && tt) s = ort->api->GetTensorElementType(tt, &et);
            ort->api->ReleaseTypeInfo(ti);
            if (s) { if (err) *err = std::string("sr_in input type: ") + ort->api->GetErrorMessage(s); ort->api->ReleaseStatus(s); return false; }
            yuvFloat_ = et == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
        }
        char* name = nullptr;
        PMML_TRY(ort->api->SessionGetInputName(net_, 0, alloc_, &name)); netIn_ = name; alloc_->Free(alloc_, name);
        PMML_TRY(ort->api->SessionGetOutputName(net_, 0, alloc_, &name)); netOut_ = name; alloc_->Free(alloc_, name);
        if (recurrent_) {
            zeroFb_.assign(size_t(3) * 16 * w * h, 0.f);
            zeroState_.assign(size_t(64) * w * h, 0.f);
        }
        std::ostringstream d;
        d << "pmml " << kVersion << " ORT " << ort->flavor << ", " << choice_.describe << "; anime upscaler " << m_->id << " (" << m_->licence << ") "
          << w << "x" << h << " -> " << outW_ << "x" << outH_ << (rgba_ ? " RGBA8" : " YUV 4:2:0") << ", sessions in " << int(nowMs() - t0) << " ms";
        if (!cpuFallback_.empty()) d << "; SLOW: nodes on the CPU EP in " << cpuFallback_ << " (strict GPU EP try: " << cpuFallbackWhy_ << ")";
        describe_ = d.str();
        return true;
    }

    int outWidth() const override { return outW_; }
    int outHeight() const override { return outH_; }
    void reset() override { releaseValues(&prevX_); releaseValues(&fb_); releaseValues(&state_); }
    UpscaleStats stats() const override { return stats_; }
    std::string describe() const override { return describe_; }
    void noteFallback(const std::string& why) { describe_ += "; instead of " + why; }

    bool run(const Frame& in, const OutFrame& out, std::string* err) override {
        if (rgba_) { if (err) *err = "this upscaler was created for RGBA8"; return false; }
        const int w = u_.width, h = u_.height;
        std::vector<OrtValue*> tmp;
        static const char* inNames[3] = {"in_y", "in_u", "in_v"};
        static const char* outNames[3] = {"out_y", "out_u", "out_v"};
        stagingIn_.resize(3);
        bool ok = true;
        if (yuvFloat_) {
            // the codes as float32 both ways (GPU EPs take no uint16; anime_sr_graphs.py _yuv_inputs): converted here, on
            // the host, where these planes are anyway (the EP copies the tensors to the device)
            floatIn_.resize(3); floatOut_.resize(3);
            std::vector<std::pair<const char*, OrtValue*>> ins, outs;
            for (int p = 0; p < 3 && ok; ++p) {
                const int pw = p ? w / 2 : w, ph = p ? h / 2 : h;
                auto& f = floatIn_[size_t(p)];
                f.resize(size_t(pw) * ph);
                for (int y = 0; y < ph; ++y) {
                    const uint16_t* s = in.plane[p] + ptrdiff_t(y) * in.stride[p];
                    float* d = &f[size_t(y) * pw];
                    for (int x = 0; x < pw; ++x) d[x] = float(s[x]);
                }
                OrtValue* v = nullptr;
                ok = tensor(f.data(), {1, 1, ph, pw}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 4, &v, err);
                if (ok) { tmp.push_back(v); ins.push_back({inNames[p], v}); }
            }
            OrtValue* cv = nullptr;
            if (ok) { ok = tensor(colour_.data(), {8}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 4, &cv, err); if (ok) { tmp.push_back(cv); ins.push_back({"colour", cv}); } }
            for (int p = 0; p < 3 && ok; ++p) {
                const int pw = p ? outW_ / 2 : outW_, ph = p ? outH_ / 2 : outH_;
                floatOut_[size_t(p)].resize(size_t(pw) * ph);
                OrtValue* v = nullptr;
                ok = tensor(floatOut_[size_t(p)].data(), {1, 1, ph, pw}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 4, &v, err);
                if (ok) { tmp.push_back(v); outs.push_back({outNames[p], v}); }
            }
            if (ok) ok = chain(ins, outs, err);
            for (int p = 0; p < 3 && ok; ++p) {   // already rounded and clipped to 0..max by the graph
                const int pw = p ? outW_ / 2 : outW_, ph = p ? outH_ / 2 : outH_;
                for (int y = 0; y < ph; ++y) {
                    const float* s = &floatOut_[size_t(p)][size_t(y) * pw];
                    uint16_t* d = out.plane[p] + ptrdiff_t(y) * out.stride[p];
                    for (int x = 0; x < pw; ++x) d[x] = uint16_t(std::clamp(s[x], 0.f, 65535.f) + 0.5f);
                }
            }
            for (OrtValue* v : tmp) ort->api->ReleaseValue(v);
            return ok;
        }
        // graphs written before float32 I/O: 16-bit planes
        for (int p = 0; p < 3 && ok; ++p) {
            const int pw = p ? w / 2 : w, ph = p ? h / 2 : h;
            const uint16_t* src = in.plane[p];
            if (in.stride[p] != pw) {
                auto& st = stagingIn_[size_t(p)];
                st.resize(size_t(pw) * ph);
                for (int y = 0; y < ph; ++y) std::memcpy(&st[size_t(y) * pw], src + y * in.stride[p], size_t(pw) * 2);
                src = st.data();
            }
            OrtValue* v = nullptr;
            ok = tensor(const_cast<uint16_t*>(src), {1, 1, ph, pw}, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16, 2, &v, err);
            if (ok) tmp.push_back(v);
        }
        OrtValue* cv = nullptr;
        if (ok) { ok = tensor(colour_.data(), {8}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 4, &cv, err); if (ok) tmp.push_back(cv); }
        std::vector<std::pair<const char*, OrtValue*>> ins;
        for (int p = 0; p < 3 && ok; ++p) ins.push_back({inNames[p], tmp[size_t(p)]});
        if (ok) ins.push_back({"colour", cv});
        // outputs into the caller's planes when contiguous
        stagingOut_.resize(3);
        uint16_t* dst[3] = {};
        std::vector<std::pair<const char*, OrtValue*>> outs;
        for (int p = 0; p < 3 && ok; ++p) {
            const int pw = p ? outW_ / 2 : outW_, ph = p ? outH_ / 2 : outH_;
            dst[p] = out.plane[p];
            if (out.stride[p] != pw) { stagingOut_[size_t(p)].resize(size_t(pw) * ph); dst[p] = stagingOut_[size_t(p)].data(); }
            OrtValue* v = nullptr;
            ok = tensor(dst[p], {1, 1, ph, pw}, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16, 2, &v, err);
            if (ok) { tmp.push_back(v); outs.push_back({outNames[p], v}); }
        }
        if (ok) ok = chain(ins, outs, err);
        for (int p = 0; p < 3 && ok; ++p) {
            if (dst[p] == out.plane[p]) continue;
            const int pw = p ? outW_ / 2 : outW_, ph = p ? outH_ / 2 : outH_;
            for (int y = 0; y < ph; ++y) std::memcpy(out.plane[p] + y * out.stride[p], dst[p] + size_t(y) * pw, size_t(pw) * 2);
        }
        for (OrtValue* v : tmp) ort->api->ReleaseValue(v);
        return ok;
    }

    bool runRgba(const uint8_t* in, ptrdiff_t inPitch, uint8_t* out, ptrdiff_t outPitch, std::string* err) override {
        if (!rgba_) { if (err) *err = "this upscaler was created for YUV planes"; return false; }
        const int w = u_.width, h = u_.height;
        const uint8_t* src = in;
        if (inPitch != ptrdiff_t(inPw_) * 4) {
            rgbaIn_.resize(size_t(inPw_) * h * 4);
            for (int y = 0; y < h; ++y) std::memcpy(&rgbaIn_[size_t(y) * inPw_ * 4], in + y * inPitch, size_t(w) * 4);
            src = rgbaIn_.data();
        }
        uint8_t* dst = out;
        if (outPitch != ptrdiff_t(outPw_) * 4) { rgbaOut_.resize(size_t(outPw_) * outH_ * 4); dst = rgbaOut_.data(); }
        std::vector<OrtValue*> tmp;
        OrtValue *iv = nullptr, *ov = nullptr;
        bool ok = tensor(const_cast<uint8_t*>(src), {1, h, inPw_, 4}, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, 1, &iv, err);
        if (ok) { tmp.push_back(iv); ok = tensor(dst, {1, outH_, outPw_, 4}, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, 1, &ov, err); }
        if (ok) { tmp.push_back(ov); ok = chain({{"in_rgba", iv}}, {{"out_rgba", ov}}, err); }
        if (ok && dst != out)
            for (int y = 0; y < outH_; ++y) std::memcpy(out + y * outPitch, dst + size_t(y) * outPw_ * 4, size_t(outW_) * 4);
        for (OrtValue* v : tmp) ort->api->ReleaseValue(v);
        return ok;
    }

    std::string deviceKind() const override {
        if (!rgba_ || !choice_.deviceMemory) return "host";
        return o_.backend.ep == "dml" ? "dml" : o_.backend.ep == "trt-rtx" ? "cuda" : "host";
    }
#if PMML_HAVE_DML
    void* dmlDevice() const override { return deviceKind() == "dml" ? g_dml.device : nullptr; }
    void* dmlQueue() const override { return deviceKind() == "dml" ? g_dml.queue : nullptr; }
    void* wrapDml(void* resource, std::string* err) override {
        const OrtDmlApi* dml = nullptr;
        void* alloc = nullptr;
        if (failed(ort->api->GetExecutionProviderApi("DML", ort->version, reinterpret_cast<const void**>(&dml)), "DML API", err) || !dml) return nullptr;
        if (failed(dml->CreateGPUAllocationFromD3DResource(static_cast<ID3D12Resource*>(resource), &alloc), "CreateGPUAllocationFromD3DResource", err)) return nullptr;
        return alloc;
    }
    void freeDml(void* alloc) override {
        const OrtDmlApi* dml = nullptr;
        if (alloc && !ort->api->GetExecutionProviderApi("DML", ort->version, reinterpret_cast<const void**>(&dml)) && dml) dml->FreeGPUAllocation(alloc);
    }
#endif
    bool runRgbaDevice(void* in, void* out, std::string* err) override {
        if (deviceKind() == "host") { if (err) *err = "no zero copy on " + o_.backend.key(); return false; }
        std::vector<OrtValue*> tmp;
        const int64_t inShape[4] = {1, u_.height, inPw_, 4}, outShape[4] = {1, outH_, outPw_, 4};
        OrtValue *iv = nullptr, *ov = nullptr;
        PMML_TRY(ort->api->CreateTensorWithDataAsOrtValue(choice_.deviceMemory, in, rgbaTensorBytes(inPw_, u_.height), inShape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, &iv));
        tmp.push_back(iv);
        OrtStatus* s = ort->api->CreateTensorWithDataAsOrtValue(choice_.deviceMemory, out, rgbaTensorBytes(outPw_, outH_), outShape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, &ov);
        bool ok = !failed(s, "output tensor", err);
        if (ok) { tmp.push_back(ov); ok = chain({{"in_rgba", iv}}, {{"out_rgba", ov}}, err); }
        if (ok && deviceKind() == "cuda") ok = !failed(ort->api->SynchronizeBoundOutputs(bind_[2]), "sync", err);   // written when it returns
        for (OrtValue* v : tmp) ort->api->ReleaseValue(v);
        return ok;
    }

private:
    struct Release {   // releases a list of values at scope end
        OrtUpscaler* s;
        std::vector<OrtValue*>* v;
        ~Release() { s->releaseValues(v); }
    };

    bool failed(OrtStatus* s, const char* what, std::string* err) {
        if (!s) return false;
        if (err) *err = std::string(what) + ": " + ort->api->GetErrorMessage(s);
        ort->api->ReleaseStatus(s);
        return true;
    }

    // sr_in (host inputs) -> the model (device) -> sr_out (outputs into host tensors)
    bool chain(const std::vector<std::pair<const char*, OrtValue*>>& ins, const std::vector<std::pair<const char*, OrtValue*>>& outs, std::string* err) {
        for (auto* b : bind_) { ort->api->ClearBoundInputs(b); ort->api->ClearBoundOutputs(b); }
        // 1. the picture -> x (+ cbcr)
        for (auto& i : ins) if (failed(ort->api->BindInput(bind_[0], i.first, i.second), "sr_in input", err)) return false;
        if (!bindOut(bind_[0], "x") || (luma_ && !bindOut(bind_[0], "cbcr"))) { if (err) *err = "sr_in: BindOutput failed"; return false; }
        double t0 = nowMs();
        if (failed(ort->api->RunWithBinding(in_, nullptr, bind_[0]), "sr_in", err)) return false;
        if (u_.syncTiming && failed(ort->api->SynchronizeBoundOutputs(bind_[0]), "sync", err)) return false;
        stats_.inMs = nowMs() - t0;
        std::vector<OrtValue*> pre, net, host;
        Release relPre{this, &pre}, relNet{this, &net}, relHost{this, &host};
        if (!outputs(bind_[0], &pre, luma_ ? 2 : 1, err)) return false;
        // 2. the model
        OrtIoBinding* bn = bind_[1];
        if (recurrent_) {
            OrtValue* prev = prevX_.empty() ? pre[0] : prevX_[0];
            OrtValue* fb = fb_.empty() ? nullptr : fb_[0];
            OrtValue* st = state_.empty() ? nullptr : state_[0];
            if (!fb) { if (!tensor(zeroFb_.data(), {1, 3, 4 * u_.height, 4 * u_.width}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 4, &fb, err)) return false; host.push_back(fb); }
            if (!st) { if (!tensor(zeroState_.data(), {1, 64, u_.height, u_.width}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 4, &st, err)) return false; host.push_back(st); }
            const std::pair<const char*, OrtValue*> netIns[5] = {{"prev", prev}, {"cur", pre[0]}, {"next", pre[0]}, {"fb", fb}, {"state", st}};
            for (auto& i : netIns) if (failed(ort->api->BindInput(bn, i.first, i.second), "model input", err)) return false;
            if (!bindOut(bn, "y") || !bindOut(bn, "state_out")) { if (err) *err = "model: BindOutput failed"; return false; }
        } else {
            if (failed(ort->api->BindInput(bn, netIn_.c_str(), pre[0]), "model input", err)) return false;
            if (!bindOut(bn, netOut_.c_str())) { if (err) *err = "model: BindOutput failed"; return false; }
        }
        t0 = nowMs();
        if (failed(ort->api->RunWithBinding(net_, nullptr, bn), "model", err)) return false;
        if (u_.syncTiming && failed(ort->api->SynchronizeBoundOutputs(bn), "sync", err)) return false;
        stats_.netMs = nowMs() - t0;
        if (!outputs(bn, &net, recurrent_ ? 2 : 1, err)) return false;
        // 3. -> the picture
        OrtIoBinding* bo = bind_[2];
        if (failed(ort->api->BindInput(bo, "y", net[0]), "sr_out input", err)) return false;
        if (luma_ && failed(ort->api->BindInput(bo, "cbcr", pre[1]), "sr_out cbcr", err)) return false;
        if (!rgba_) {
            OrtValue* cv = nullptr;
            if (!tensor(colour_.data(), {8}, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, 4, &cv, err)) return false;
            host.push_back(cv);
            if (failed(ort->api->BindInput(bo, "colour", cv), "sr_out colour", err)) return false;
        }
        for (auto& o : outs) if (failed(ort->api->BindOutput(bo, o.first, o.second), "sr_out output", err)) return false;
        t0 = nowMs();
        if (failed(ort->api->RunWithBinding(out_, nullptr, bo), "sr_out", err)) return false;
        stats_.outMs = nowMs() - t0;
        ++stats_.runs;
        if (recurrent_) {   // carried to the next frame: this frame, its output and the state
            releaseValues(&prevX_); prevX_.push_back(pre[0]); pre[0] = nullptr;
            releaseValues(&fb_); fb_.push_back(net[0]); net[0] = nullptr;
            releaseValues(&state_); state_.push_back(net[1]); net[1] = nullptr;
        }
        return true;
    }

    // On a GPU EP every node of every session must land on that EP: a node it rejects goes to the CPU EP, with a copy of
    // the picture each way, and one CPU node can cost seconds a frame (a cubic Resize at 720x480 -> 3240x2160 took over
    // 20 s). So the session is made with the CPU fallback switched off first; if the EP refuses part of the graph, it is
    // made again with the fallback (the picture still comes out) and the graph is named in describe()
    // ("SLOW: nodes on the CPU EP in ..."), which pushcore logs. PMML_CPU_FALLBACK_PROBE=0 skips the first try.
    bool session(const std::string& path, const std::vector<std::pair<std::string, int64_t>>& dims, bool outSize, OrtSession** out, std::string* err) {
        if (o_.backend.ep == "cpu" || envStr("PMML_CPU_FALLBACK_PROBE") == "0") return session(path, dims, outSize, false, out, err);
        std::string strictErr;
        if (session(path, dims, outSize, true, out, &strictErr)) return true;
        if (!session(path, dims, outSize, false, out, err)) return false;
        cpuFallback_ += (cpuFallback_.empty() ? "" : ", ") + path.substr(path.find_last_of("/\\") + 1);
        if (cpuFallbackWhy_.empty()) {   // the strict try's ORT error, once (the first graph), on one line, capped
            std::string why = strictErr.substr(0, 300);
            for (char& ch : why) if (ch == '\r' || ch == '\n') ch = ' ';
            cpuFallbackWhy_ = path.substr(path.find_last_of("/\\") + 1) + ": " + why;
        }
        return true;
    }

    bool session(const std::string& path, const std::vector<std::pair<std::string, int64_t>>& dims, bool outSize, bool noCpu, OrtSession** out, std::string* err) {
        if (!fileExists(path)) { if (err) *err = "missing " + path; return false; }
        OrtSessionOptions* so = nullptr;
        PMML_TRY(ort->api->CreateSessionOptions(&so));
        struct Guard { Ort* o; OrtSessionOptions* s; ~Guard() { o->api->ReleaseSessionOptions(s); } } guard{ort, so};
        PMML_TRY(ort->api->SetSessionGraphOptimizationLevel(so, ORT_ENABLE_ALL));
        for (auto& d : dims) PMML_TRY(ort->api->AddFreeDimensionOverrideByName(so, d.first.c_str(), d.second));
        if (noCpu) PMML_TRY(ort->api->AddSessionConfigEntry(so, "session.disable_cpu_ep_fallback", "1"));
        EpChoice c;
        c.ownedMemory = choice_.ownedMemory;
        if (!appendEp(ort, so, o_, &c, err)) return false;
        choice_ = c;
        if (!outSize) {   // by path: the model graphs' weights are external data next to them
            PMML_TRY(ort->api->CreateSession(ort->env, ortPath(path).c_str(), so, out));
            return true;
        }
        // sr_out_*-rgba8: the output size sentinels (anime_sr_graphs.py SENTINEL_OUT) replaced in the bytes
        std::string bytes = readText(path);
        for (int k = 0; k < 4; ++k) {   // outh, outw, inw, opad
            const uint64_t sentinel = 0x504D4D4C00000000ull | uint64_t(5 + k);
            const int64_t v = k == 0 ? outH_ : k == 1 ? outW_ : k == 2 ? u_.width : outPw_ - outW_;
            char pat[8], val[8];
            for (int i = 0; i < 8; ++i) { pat[i] = char((sentinel >> (8 * i)) & 0xff); val[i] = char((uint64_t(v) >> (8 * i)) & 0xff); }
            for (size_t pos = 0; (pos = bytes.find(std::string(pat, 8), pos)) != std::string::npos; pos += 8) bytes.replace(pos, 8, val, 8);
        }
        PMML_TRY(ort->api->CreateSessionFromArray(ort->env, bytes.data(), bytes.size(), so, out));
        return true;
    }

    bool tensor(void* data, std::vector<int64_t> shape, ONNXTensorElementDataType type, size_t elem, OrtValue** out, std::string* err) {
        size_t n = 1;
        for (auto d : shape) n *= size_t(d);
        PMML_TRY(ort->api->CreateTensorWithDataAsOrtValue(cpu_, data, n * elem, shape.data(), shape.size(), type, out));
        return true;
    }

    bool bindOut(OrtIoBinding* b, const char* name) {
        OrtStatus* s = ort->api->BindOutputToDevice(b, name, choice_.deviceMemory ? choice_.deviceMemory : cpu_);
        if (s) { ort->api->ReleaseStatus(s); return false; }
        return true;
    }

    bool outputs(OrtIoBinding* b, std::vector<OrtValue*>* dst, size_t want, std::string* err) {
        releaseValues(dst);
        OrtValue** vals = nullptr;
        size_t n = 0;
        PMML_TRY(ort->api->GetBoundOutputValues(b, alloc_, &vals, &n));
        for (size_t i = 0; i < n; ++i) dst->push_back(vals[i]);
        if (vals) alloc_->Free(alloc_, vals);
        if (n < want) { if (err) *err = "expected " + std::to_string(want) + " outputs, got " + std::to_string(n); return false; }
        return true;
    }

    void releaseValues(std::vector<OrtValue*>* v) {
        if (!ort) return;
        for (OrtValue* x : *v) if (x) ort->api->ReleaseValue(x);
        v->clear();
    }

    void release() {
        if (!ort) return;
        reset();
        for (auto* b : bind_) ort->api->ReleaseIoBinding(b);
        bind_.clear();
        for (OrtSession* s : {in_, net_, out_}) if (s) ort->api->ReleaseSession(s);
        if (cpu_) ort->api->ReleaseMemoryInfo(cpu_);
        if (choice_.ownedMemory) ort->api->ReleaseMemoryInfo(choice_.ownedMemory);
    }

    Ort* ort = nullptr;
    UpscaleOptions u_;
    Options o_;
    const UpscaleModel* m_ = nullptr;
    bool rgba_ = false, recurrent_ = false, luma_ = true;
    int outW_ = 0, outH_ = 0, inPw_ = 0, outPw_ = 0;
    std::array<float, 8> colour_{};
    OrtSession *in_ = nullptr, *net_ = nullptr, *out_ = nullptr;
    std::vector<OrtIoBinding*> bind_;
    std::string netIn_, netOut_, describe_;
    EpChoice choice_;
    OrtMemoryInfo* cpu_ = nullptr;
    OrtAllocator* alloc_ = nullptr;
    std::vector<OrtValue*> prevX_, fb_, state_;   // AnimeSR's carry
    std::vector<float> zeroFb_, zeroState_;
    std::vector<std::vector<uint16_t>> stagingIn_, stagingOut_;
    std::vector<uint8_t> rgbaIn_, rgbaOut_;
    UpscaleStats stats_;
    std::string cpuFallback_;   // graphs the GPU EP did not take whole
    std::string cpuFallbackWhy_;   // the first one's ORT error from the strict (no CPU fallback) try
    bool yuvFloat_ = false;     // the YUV wrappers take / give float32 codes
    std::vector<std::vector<float>> floatIn_, floatOut_;
};

}  // namespace

std::unique_ptr<RawSession> createOrtRaw(const std::string& runtimeDir, const Backend& b, const std::string& model,
                                         const std::vector<std::pair<std::string, int64_t>>& dims, const std::string& cacheDir, std::string* err) {
    auto p = std::make_unique<OrtRawSession>();
    if (!p->init(runtimeDir, b, model, dims, cacheDir, err)) return nullptr;
    return p;
}

std::unique_ptr<GraphSession> createOrtGraph(const std::string& runtimeDir, const Backend& b, const std::vector<uint8_t>& model, const std::string& cacheDir,
                                             std::string* err, bool strict) {
    auto p = std::make_unique<OrtGraphSession>();
    if (!p->init(runtimeDir, b, model, cacheDir, strict, err)) return nullptr;
    return p;
}

std::unique_ptr<Interpolator> createOrt(const Options& o, std::string* err) {
    auto p = std::make_unique<OrtInterpolator>();
    if (!p->init(o, err)) return nullptr;
    return p;
}

// The anime upscaler on the asked backend; when that cannot start (a GPU EP that does not register, no device, an EP
// the library lacks), the other GPU EPs of the same ONNX Runtime library in quality order before giving up. Never
// the CPU on its own (it is far from real time for these models), and never another flavor's library in this process.
std::unique_ptr<Upscaler> createOrtUpscaler(const UpscaleOptions& o, std::string* err) {
    std::string why;
    auto p = std::make_unique<OrtUpscaler>();
    if (p->init(o, &why)) return p;
    std::string all = o.backend.ep + ": " + why;
    if (o.backend.ep != "cpu" && envStr("PMML_NO_FALLBACK") != "1") {
        std::vector<std::string> alts;
        for (const char* id : {"trt-rtx", "openvino", "qnn-gpu", "qnn", "webgpu", "amdgpu"}) {
            const std::string want = std::string(id) == "qnn-gpu" ? "qnn" : id;
            for (const auto& pe : pluginEps(o.runtimeDir))
                if (pe.id == want && id != o.backend.ep) { alts.push_back(id); break; }
        }
        if (o.backend.flavor == "directml" && o.backend.ep != "dml") alts.push_back("dml");
        for (const std::string& ep : alts) {
            UpscaleOptions a = o;
            a.backend.ep = ep; a.backend.device = 0;
            std::string w;
            auto q = std::make_unique<OrtUpscaler>();
            if (q->init(a, &w)) { q->noteFallback(o.backend.ep + " did not start (" + why + ")"); return q; }
            all += "; " + ep + ": " + w;
        }
    }
    if (err) *err = all;
    return nullptr;
}

std::vector<DeviceInfo> listOrt(const std::string& runtimeDir, std::string* log) {
    std::vector<DeviceInfo> v;
    std::string flavor = envStr("PMML_FLAVOR");
    if (flavor.empty()) flavor = "core";
    std::string err;
    Ort* ort = loadOrt(runtimeDir, flavor, &err);
    if (!ort) { if (log) *log += "ort/" + flavor + ": " + err + "\n"; return v; }
    if (log) *log += "ort/" + flavor + ": API " + std::to_string(ort->version) + "\n";
    DeviceInfo cpu;
    cpu.backend.flavor = flavor; cpu.backend.ep = "cpu"; cpu.type = "CPU"; cpu.name = "ONNX Runtime CPU";
    v.push_back(cpu);
#if PMML_HAVE_DML
    if (flavor == "directml") {
        auto adapters = dxgiAdapters(envStr("PMML_DML_WARP") == "1");
        for (size_t i = 0; i < adapters.size(); ++i) {
            DeviceInfo d;
            d.backend.flavor = flavor; d.backend.ep = "dml"; d.backend.device = int(i); d.type = "GPU";
            describeAdapter(adapters[i], &d.name, &d.vendorId, &d.deviceId, &d.driver);
            adapters[i]->Release();
            v.push_back(d);
        }
    }
#endif
#if defined(__APPLE__)
    if (flavor == "core") { DeviceInfo d; d.backend.ep = "coreml"; d.type = "GPU"; d.name = "CoreML (ANE / GPU / CPU)"; v.push_back(d); }
#endif
    if (flavor == "migraphx") { DeviceInfo d; d.backend.flavor = flavor; d.backend.ep = "migraphx"; d.type = "GPU"; d.name = "MIGraphX (ROCm)"; v.push_back(d); }
#if ORT_API_VERSION >= 22
    if (registerPlugins(ort, log)) {
        for (const auto& p : pluginEps(runtimeDir)) {
            for (const char* type : {"GPU", "NPU"}) {
                auto devs = epDevices(ort, p.epName, type, p.id);
                for (size_t i = 0; i < devs.size(); ++i) {
                    const OrtHardwareDevice* hw = ort->api->EpDevice_Device(devs[i]);
                    DeviceInfo d;
                    d.backend.flavor = flavor;
                    d.backend.ep = (p.id == "qnn" && std::string(type) == "GPU") ? "qnn-gpu" : p.id;
                    d.backend.device = int(i);
                    d.type = type;
                    d.vendor = ort->api->HardwareDevice_Vendor(hw);
                    d.vendorId = ort->api->HardwareDevice_VendorId(hw);
                    d.deviceId = ort->api->HardwareDevice_DeviceId(hw);
                    d.name = metadata(ort, ort->api->HardwareDevice_Metadata(hw), "Description");
                    if (d.name.empty()) d.name = d.vendor;
                    d.driver = metadata(ort, ort->api->HardwareDevice_Metadata(hw), "DriverVersion");
                    d.note = p.epName;
                    v.push_back(d);
                }
            }
        }
    }
#endif
    return v;
}

}  // namespace pmml::detail
