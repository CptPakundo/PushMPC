// SPDX-License-Identifier: GPL-3.0-or-later
// pmml's ONNX Runtime layer (ort_ep.h): load, plugin EPs, the shared DirectML device, one EP on a session options object,
// and the device list (listOrt). Moved out of ort.cpp (e18), bodies unchanged.
#include "ort_ep.h"
#include "../../base/program_end.h"
#include "../../platform/os/per_process.h"
#include "../../platform/os/exit_first.h"   // the end asks for it
#include <atomic>
#include <thread>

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


// --- the card's memory after the last session of NVIDIA's provider (ort_ep.h CardRest) ----------------------------------

namespace {
constexpr const char* kPools = "trt-rtx";   // the provider that keeps them
// the process's: the pools are, and the core alone has two modules with sessions of the provider. turn: opened and closed so often; closed: when, last; device: whose; rests: one waits for its time (1) or
// is at work (2), in whichever module; owes: a session has been open since the last run, so there is something to give back
struct Card { std::atomic<int32_t> open, device, rests, runs, owes; std::atomic<uint64_t> turn; std::atomic<double> closed; };
Card& TheCard() { return pm::PerProcess<Card>("pmml-card-rest-2"); }
// y = Relu(x), 16 floats, as an ONNX file
const std::vector<uint8_t> kLeast = { 8, 8, 'B', 2, 16, 13, ':', 51, 10, 12, 10, 1, 'x', 18, 1, 'y', '"', 4, 'R', 'e', 'l', 'u', 18, 1, 'g',
                                      'Z', 15, 10, 1, 'x', 18, 10, 10, 8, 8, 1, 18, 4, 10, 2, 8, 16, 'b', 15, 10, 1, 'y', 18, 10, 10, 8, 8, 1, 18, 4, 10, 2, 8, 16 };
// what ONNX Runtime's environment keeps for the provider's card
void shrinkShared(Ort* ort) {
#if ORT_API_VERSION >= 25
    if (ort->version < 25) return;
    for (const PluginEp& p : pluginEps(ort->runtimeDir)) if (p.id == kPools) for (const OrtEpDevice* d : epDevices(ort, p.epName, "GPU", p.id)) {
        const OrtMemoryInfo* on = ort->api->EpDevice_MemoryInfo(d, OrtDeviceMemoryType_DEFAULT); OrtAllocator* a = nullptr; if (!on) continue;
        OrtStatus* s = ort->api->GetSharedAllocator(ort->env, on, &a);
        if (!s && a && a->version >= 25 && a->Shrink) s = a->Shrink(a);
        if (s) ort->api->ReleaseStatus(s);
    }
#else
    (void)ort;
#endif
}
}  // namespace
bool CardRest::Counts(const Backend& b) { return b.ep == kPools; }
int CardRest::Runs() { return TheCard().runs; }
bool CardRest::Owes() { return TheCard().owes; }
namespace {
// the provider's libraries wait at their end for threads of theirs that Windows has ended by then, while a session is being made: our end goes before theirs (platform/os/exit_first.h). Some come with the
// provider, some with its first session, so it is asked for before each (appendEp, which says in the session's line of the host's log when it is not so): behind the first one that is the small graph's
std::string endsFirst() { const std::string no = pm::LoadLast(); return no.empty() ? "" : "; closing the player while this opens may hang: " + no; }
}
void CardRest::Opens() { Card& c = TheCard(); ++c.open; ++c.turn; pm::UnderWay(1); }
// also behind one that did not open: that ended whoever was resting, and its own module rests next
void CardRest::Opened(Ort* ort, const Backend& b, bool did) { Card& c = TheCard(); if (did) c.owes = 1; if (c.owes) (void)Least(ort, b); pm::UnderWay(-1); }
void CardRest::Closes(Ort* ort, const Backend& b) {
    Card& c = TheCard(); c.closed = pm::MonoMs(); c.device = b.device; const bool last = !--c.open; ++c.turn;   // first the count, then the turn: whoever stops resting meanwhile sees the new turn, or is gone when `rests` is asked below
    if (!last || !c.owes) return;
    pm::ProgramEnd::Ask();   // now, not when the run begins: a program that ends meanwhile gets none
    if (c.rests.exchange(1)) return;
    try { std::thread(Rest, ort, b).detach(); } catch (...) { c.rests = 0; }   // the next close tries again
}
// the graph of one node, by device. Made while a film opens and kept: so the last run is a run and nothing else, a few ms, and each session of this provider that is made and released leaves about 1 MB behind
GraphSession* CardRest::Least(Ort* ort, const Backend& on, bool make) {
    static std::mutex* const one = new std::mutex(); static auto* const all = new std::map<int, GraphSession*>(); const std::lock_guard<std::mutex> lk(*one);   // never destroyed: the thread may outlive the statics
    const auto had = all->find(on.device); if (had != all->end()) return had->second; if (!make) return nullptr;
    std::string err; const double from = pm::MonoMs(); GraphSession* const g = createOrtGraph(ort->runtimeDir, on, kLeast, {}, &err, false, true).release();
    if (pm_env_str("PMML_ORT_LOG") != "") std::fprintf(stderr, "pmml: the graph for the last run made in %.0f ms %s\n", pm::MonoMs() - from, err.c_str());
    if (g) (*all)[on.device] = g;   // else the card may have been full: the next opening tries again
    return g;
}
void CardRest::Rest(Ort* ort, Backend on) {
    Card& c = TheCard();
    for (;;) {
        const uint64_t turn = c.turn; const auto quiet = [&] { return !c.open && c.turn == turn && !pm::ProgramEnd::Begun(); }; const bool was = quiet();
        if (const double more = c.closed + kQuietMs - pm::MonoMs(); was && more > 0) { std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(more)); continue; }
        std::string err; const double from = pm::MonoMs(); bool ran = false;
        if (const pm::ProgramEnd::Work work; work && was && quiet()) try {
            c.rests = 2;
            on.device = c.device; GraphSession* const l = Least(ort, on, false); if (!l) err = "no graph for it here";
            std::vector<GraphTensor> out; c.owes = 0; ran = l && quiet() && l->run({ { "x", ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, { 16 }, std::vector<uint8_t>(16 * sizeof(float)) } }, &out, &err);
            if (quiet()) shrinkShared(ort);
            if (ran) ++c.runs;
            if (pm_env_str("PMML_ORT_LOG") != "") std::fprintf(stderr, "pmml: the card's memory given back in %.0f ms%s\n", pm::MonoMs() - from, ran ? "" : (": the last run was not done: " + err).c_str());
        } catch (...) {}
        if (!ran || !quiet()) c.owes = 1;   // one that opened meanwhile, or tried to, has kept the environment's part
        c.rests = 0;   // whoever closes from here on begins the next; one that closed before found this one
        if (c.open || !c.owes || c.turn == turn || pm::ProgramEnd::Begun() || c.rests.exchange(1)) return;
    }
}
void EpSession::Close() {
    if (session_) { if (counts_) pm::UnderWay(1); ort_->api->ReleaseSession(std::exchange(session_, nullptr)); if (counts_) pm::UnderWay(-1); }   // one that lies open is not: a host keeps it warm behind the film
    if (std::exchange(counts_, false)) CardRest::Closes(ort_, on_);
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
    choice->on = o.backend;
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
        if (ort->version >= 23) choice->deviceMemory = ort->api->EpDevice_MemoryInfo(d, OrtDeviceMemoryType_DEFAULT);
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
            choice->describe += endsFirst();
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
    // the same EPs built into the ONNX Runtime library itself (older ABI), only where this library has them
    const char* legacy = ep == "openvino" ? "OpenVINO" : (ep == "qnn" || ep == "qnn-gpu") ? "QNN" : ep == "trt-rtx" ? "NvTensorRtRtx" : nullptr;
    if (!legacy) { if (err) *err = "unknown EP '" + ep + "'"; return false; }
    if (!builtIn(ort, legacy)) {
        if (err) {
            const bool plugin = it != plugins.end();
            *err = !plugin ? "no " + ep + " plugin EP in " + joinPath(ort->runtimeDir, "eps") + " and ONNX Runtime " + ort->versionString + " has no built-in " + legacy
                           : "the " + it->epName + " plugin EP needs ONNX Runtime API 22+ (this library: " + std::to_string(ort->version) + ")";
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
    return v;
}

}  // namespace pmml::detail

int pmml::dmlDevice([[maybe_unused]] uint64_t luid) {
    int found = -1;
#if PMML_HAVE_DML
    const auto all = detail::dxgiAdapters(false);
    for (size_t i = 0; i < all.size(); ++i) {
        DXGI_ADAPTER_DESC1 d{};
        all[i]->GetDesc1(&d);
        if (!std::memcmp(&d.AdapterLuid, &luid, sizeof luid)) found = int(i);
        all[i]->Release();
    }
#endif
    return found;
}
