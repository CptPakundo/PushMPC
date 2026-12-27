// SPDX-License-Identifier: GPL-3.0-or-later
// pmml's ONNX Runtime layer (ort_ep.h): load, plugin EPs, the shared DirectML device, one EP on a session options object,
// and the device list (listOrt). Moved out of ort.cpp (e18), bodies unchanged.
#include "ort_ep.h"

namespace pmml::detail {


// --- the process's ONNX Runtime (runtime.h owns which one: one per flavor per process) -----------------------------------

namespace { std::mutex g_mutex; }

Ort* loadOrt(const std::string& runtimeDir, const std::string& flavor, std::string* err) {
    std::lock_guard<std::mutex> lock(g_mutex);
    static std::map<std::string, Ort*> byFlavor;   // this module's env over the process's runtime of each flavor
    if (Ort* o = byFlavor[flavor]) return o;
    const RuntimeRoots roots = installedMlRoots(pm::stored::Path(runtimeDir));
    const MlRuntime rt = acquireMlRuntime(flavor, roots, err);
    if (!rt.ort) return nullptr;
    auto o = std::make_unique<Ort>();
    o->lib.adopt(rt.ort);
    o->flavor = flavor;
    o->dmlPath = pm::stored::Text(rt.pair.dml);
    // plugin EP libraries (absolute paths) from the pmml folder the runtime came from (<pmml>/ort/<flavor>/), never mixed
    const auto ortDir = rt.pair.ort.parent_path().parent_path();
    o->runtimeDir = pm::stored::Text(ortDir.filename() == "ort" ? ortDir.parent_path() : roots.pmml);
    using GetApiBase = const OrtApiBase* (ORT_API_CALL*)();
    auto base = reinterpret_cast<GetApiBase>(o->lib.symbol("OrtGetApiBase"));
    if (!base) { if (err) *err = pm::stored::Text(rt.pair.ort) + " has no OrtGetApiBase"; return nullptr; }
    const OrtApiBase* b = base();
    // the newest table both sides know: the runtime refuses versions above its own
    for (uint32_t v = ORT_API_VERSION; v >= kOrtApiOldest && !o->api; --v) {
        o->api = b->GetApi(v);
        if (o->api) o->version = v;
    }
    if (!o->api) { if (err) *err = std::string("ONNX Runtime ") + b->GetVersionString() + " is too old (API 14+ needed)"; return nullptr; }
    o->versionString = b->GetVersionString();
    const std::string level = pm_env_str("PMML_ORT_LOG");
    const OrtLoggingLevel lv = level == "verbose" ? ORT_LOGGING_LEVEL_VERBOSE : level == "info" ? ORT_LOGGING_LEVEL_INFO : ORT_LOGGING_LEVEL_ERROR;
    if (OrtStatus* s = o->api->CreateEnv(lv, "pmml", &o->env)) {
        if (err) *err = std::string("CreateEnv: ") + o->api->GetErrorMessage(s);
        o->api->ReleaseStatus(s);
        return nullptr;
    }
    return byFlavor[flavor] = o.release();
}


// --- plugin EPs -------------------------------------------------------------------------------------------------------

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

static const char* deviceType(Ort* ort, const OrtEpDevice* d) {
    switch (ort->api->HardwareDevice_Type(ort->api->EpDevice_Device(d))) {
        case OrtHardwareDeviceType_GPU: return "GPU";
        case OrtHardwareDeviceType_NPU: return "NPU";
        default: return "CPU";
    }
}

// The EP devices of one plugin EP, of the wanted type ("" = any non-CPU first, then CPU). A plugin EP's devices carry
// the name its factory reports, which is not always the EP's documented name: TensorRT-RTX 0.5.0 (and 0.5.1) under ONNX Runtime 1.30
// reports the registration name ("trt-rtx") instead of NvTensorRTRTXExecutionProvider, so both are taken.
std::vector<const OrtEpDevice*> epDevices(Ort* ort, const std::string& epName, const std::string& type, const std::string& regName) {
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


void describeAdapter(IDXGIAdapter1* a, std::string* name, uint32_t* ven, uint32_t* dev, std::string* driver) {
    DXGI_ADAPTER_DESC1 d{};
    a->GetDesc1(&d);
    *name = pm::stored::Bytes(d.Description);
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
    const bool warp = pm_env_str("PMML_DML_WARP") == "1";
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
    // DirectML.dll of the acquired pair (runtime.h: the one in the process), not System32's
    static Library dmlLib;
    if (!dmlLib.loaded() && !dmlLib.open(ort->dmlPath, err)) return false;
    using Create = HRESULT(WINAPI*)(ID3D12Device*, DML_CREATE_DEVICE_FLAGS, REFIID, void**);
    auto create = reinterpret_cast<Create>(dmlLib.symbol("DMLCreateDevice"));
    if (!create || FAILED(create(g_dml.device, DML_CREATE_DEVICE_FLAG_NONE, __uuidof(IDMLDevice), reinterpret_cast<void**>(&g_dml.dml)))) { if (err) *err = "DMLCreateDevice failed"; return false; }
    g_dml.adapter = adapter;
    return true;
}
#endif

// --- one EP on a session options object -------------------------------------------------------------------------------

static void parseOptions(const std::string& text, std::vector<std::string>* keys, std::vector<std::string>* vals) {
    std::stringstream ss(text);
    for (std::string kv; std::getline(ss, kv, ';');) {
        const auto eq = kv.find('=');
        if (eq != std::string::npos) { keys->push_back(kv.substr(0, eq)); vals->push_back(kv.substr(eq + 1)); }
    }
}

// an EP compiled into the loaded ONNX Runtime library itself ("NvTensorRtRtx" -> "NvTensorRtRtxExecutionProvider")
static bool builtIn(Ort* ort, const std::string& legacy) {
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
    parseOptions(pm_env_str("PMML_EP_OPTIONS"), &keys, &vals);
    auto cstrs = [](const std::vector<std::string>& v) { std::vector<const char*> c; for (auto& s : v) c.push_back(s.c_str()); return c; };
    if (ep != "cpu" || o.beside) {   // the calling thread alone: no pool, so nothing that waits by spinning
        PMML_TRY(ort->api->SetIntraOpNumThreads(so, 1));
        PMML_TRY(ort->api->AddSessionConfigEntry(so, "session.intra_op.allow_spinning", "0"));
    }
    if (ep == "cpu") { choice->describe = "CPU"; return true; }
    choice->gpu = true;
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
        if (err) *err = "DirectML is a part of Windows";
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
                const std::string n = pm::stored::Text(i->path().filename());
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

std::vector<DeviceInfo> listOrt(const std::string& runtimeDir, std::string* log) {
    std::vector<DeviceInfo> v;
    std::string flavor = pm_env_str("PMML_FLAVOR");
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
        auto adapters = dxgiAdapters(pm_env_str("PMML_DML_WARP") == "1");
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
