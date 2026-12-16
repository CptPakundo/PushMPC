// warm_state.cpp: the process warm state of the core (warm_state.h): the graph lock, the NGX core cache with its device and user,
// the VideoSuperRes pool and the fast start (pushcore_prewarm). Moved whole from PushCoreGpu.cpp (e14); it reads no instance of the core.
#include "../../base/env.h"   // the one environment reader
#include "engine/src/warm_state.h"
#include "engine/src/gpu_caps.h"   // system32
#include "veyra/engine/EnhancementSettings.h"   // NrRuntime
#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/ngx/FgCompatibilitySession.h"
#include "veyra/ngx/NgxCoreCache.h"
#include "veyra/ngx/NgxCoreHost.h"
#include "veyra/pipeline/VfgBackend.h"
#include "veyra/pipeline/VfxSrBackend.h"
#include "veyra/Log.h"
#include "veyra/RuntimePaths.h"   // pushcore_prewarm2: the runtime folder as pushcore_open resolves it
#include "../../logic/auto/caps.h"
#include "../../logic/settings/core_intake.h"   // pushcore_prewarm2: the core's settings intake (eabi::Intake)
#include "../../logic/settings/stored.h"
#include <condition_variable>
#include <format>
#include <fstream>
#include <thread>
#include <vector>

namespace pushmpc::core::warm {

std::mutex graphLock;

namespace {
veyra::ngx::NgxCoreCache* gSharedCache = nullptr;   // never destroyed: no NGX shutdown during process exit
const void* gSharedCacheUser = nullptr;
// keeps the singleton device (and the cached core's key) valid. Never destroyed (P53): as a static, its destructor released the
// device at DLL detach; when no graph had published a core (an open refused, e.g. a failed Video Effects open) that was the last
// reference and the device was destroyed inside process exit: ffmpeg exited 0xC0000005 in D3D12Core (MEASURED, notes-p53).
Microsoft::WRL::ComPtr<ID3D12Device>& gSharedDevice = *new Microsoft::WRL::ComPtr<ID3D12Device>();

// P25: NVIDIA Video Effects VideoSuperRes, loaded once per process. NvVFX_Load took 2-35 s on every graph build and warm
// reload (P21). A graph going away gives its loaded backend back (EnhanceGraph::shutdown, after its queue drained); the
// next graph with the same size, quality, runtime and D3D12 device takes it whole: its effect, CUDA stream, shared
// buffers and fences were made on that device and stay valid, so nothing is rebound or loaded again. A take removes the
// entry, so two live graphs never share one (a second concurrent graph loads its own). Entries hold references on the
// device (their shared buffers and fences), so a kept entry's device pointer cannot be reused by another device.
// Released on device removal (give, take and pushcore close check it); kept for the process otherwise, as the NGX core
// cache is (no CUDA/NVVFX teardown during process exit; the process ends when the player closes).
namespace vfxpool {
struct Entry {
    ID3D12Device* device = nullptr;
    std::wstring root;
    veyra::pipeline::PushMpcVfxSrKey key;
    veyra::pipeline::VfxSrBackend* backend = nullptr;
};
constexpr size_t kMax = 2;   // a graph holds at most two (the final and, under double SR, the first pass)
std::mutex lock;
std::vector<Entry>* entries = new std::vector<Entry>();   // never destroyed (see above)
bool same(const veyra::pipeline::PushMpcVfxSrKey& a, const veyra::pipeline::PushMpcVfxSrKey& b) {
    return a.inW == b.inW && a.inH == b.inH && a.outW == b.outW && a.outH == b.outH && a.quality == b.quality && a.bits == b.bits;
}
std::string text(const veyra::pipeline::PushMpcVfxSrKey& k) { return std::format("quality={} bits={} input={}x{} output={}x{}", k.quality, k.bits, k.inW, k.inH, k.outW, k.outH); }
bool removed(ID3D12Device* d) { return !d || FAILED(d->GetDeviceRemovedReason()); }
// destroys the kept entries of `device` (nullptr: all); the caller holds `lock`
void purgeLocked(ID3D12Device* device, const char* why) {
    for (auto it = entries->begin(); it != entries->end();) {
        if (device && it->device != device) { ++it; continue; }
        veyra::log::info("pushcore", std::format("VideoSuperRes kept model released ({}): {}", why, text(it->key)));
        delete it->backend;
        it = entries->erase(it);
    }
}
void purge(ID3D12Device* device, const char* why) { std::lock_guard<std::mutex> lk(lock); purgeLocked(device, why); }
veyra::pipeline::VfxSrBackend* take(veyra::gfx::D3D12DeviceContext& ctx, const std::wstring& root, const veyra::pipeline::PushMpcVfxSrKey& key) {
    std::lock_guard<std::mutex> lk(lock);
    ID3D12Device* device = ctx.device();
    for (auto it = entries->begin(); it != entries->end(); ++it) {
        if (it->device != device || it->root != root || !same(it->key, key)) continue;
        if (removed(device)) { purgeLocked(device, "device removed"); return nullptr; }
        auto* b = it->backend;
        entries->erase(it);
        veyra::log::info("pushcore", std::format("VideoSuperRes {} reused: model already loaded in this process (loadMs=0)", text(key)));
        return b;
    }
    if (!entries->empty()) veyra::log::info("pushcore", std::format("VideoSuperRes {}: no kept model matches ({} kept), loads", text(key), entries->size()));
    return nullptr;
}
void give(veyra::gfx::D3D12DeviceContext& ctx, const std::wstring& root, const veyra::pipeline::PushMpcVfxSrKey& key, veyra::pipeline::VfxSrBackend* b) {
    std::lock_guard<std::mutex> lk(lock);
    ID3D12Device* device = ctx.device();
    if (!b->created() || removed(device)) {
        veyra::log::info("pushcore", std::format("VideoSuperRes {} not kept ({})", text(key), b->created() ? "device removed" : "failed"));
        delete b;
        if (removed(device)) purgeLocked(device, "device removed");
        return;
    }
    entries->push_back({device, root, key, b});
    while (entries->size() > kMax) {
        veyra::log::info("pushcore", std::format("VideoSuperRes kept model released (more than {} kept): {}", kMax, text(entries->front().key)));
        delete entries->front().backend;
        entries->erase(entries->begin());
    }
    veyra::log::info("pushcore", std::format("VideoSuperRes {} kept loaded for the next graph of this process", text(key)));
}
struct Install { Install() { veyra::pipeline::pushMpcVfxSrTake = &take; veyra::pipeline::pushMpcVfxSrGive = &give; } } install;
}  // namespace vfxpool

// ---------------------------------------------------------------------------------------------
// Fast start (PushMPC 1.0): pushcore_prewarm. The first open in a process creates the adapter's D3D12 device (~100 ms
// with its context) and initialises CUDA with the device's primary context for VFG (~80 ms). A background thread does
// both while the player is still connecting its filters and keeps them alive until the next open succeeded (the open
// then holds its own references, so the device and the context are found ready) or 30 s passed.
// what pushcore_prewarm2 asks for besides the device and the CUDA context (the NGX core and its runtime folder)
struct PrewarmJob { bool want = false; std::wstring runtimeDir; };
namespace prewarm {
std::mutex lock;
HANDLE release = nullptr;     // set by a successful open (or the timeout)
bool running = false;
std::string note;             // what the prewarm did, for the next open's log
// pushcore_prewarm2: the NGX core as well. NGX Init (~2 s on an RTX 5090: it loads and checks every feature the driver
// knows) needs only the D3D12 device, so it runs here, outside the graph lock, while the quick graph builds; the core is
// published into the process-wide cache under the key the full graph will build, and the full graph borrows it.
int ngxState = 0;             // 1 = an NGX Init for gSharedCache runs now (graphs wait for it in waitNgx)
std::condition_variable ngxCv;
void waitNgx(veyra::ngx::NgxCoreCache* cache) {
    if (cache != gSharedCache) return;
    std::unique_lock<std::mutex> lk(lock);
    const auto t = Clock::now();
    const bool waited = ngxState == 1;
    constexpr int kNgxWaitS = 15;   // the longest a graph waits for the prewarm's NGX Init (moved unchanged from PushCoreGpu.cpp)
    ngxCv.wait_for(lk, std::chrono::seconds(kNgxWaitS), [] { return ngxState != 1; });
    if (waited) veyra::log::info("prewarm", std::format("the graph waited {:.0f} ms for the NGX core of the prewarm", msSince(t)));
}
std::string ngxPrewarm(veyra::gfx::D3D12DeviceContext& ctx, const PrewarmJob& job) {
    using namespace veyra;
    const auto t = Clock::now();
    // the key EnhanceGraph builds (EnhanceGraph::initialize, the NGX core block; PushMPC keys frame generation only for DLSS-G)
    ngx::NgxCoreCache::Key key;
    key.device = ctx.device();
    key.runtimeDirectory = std::filesystem::absolute(job.runtimeDir).lexically_normal().wstring();
    engine::NrRuntime nr = engine::NrRuntime::Ampere;   // as buildFromPushMpc
    {
        const std::filesystem::path rt(job.runtimeDir);
        std::error_code ec;
        if (!std::filesystem::exists(rt / L"nr-ampere" / L"nvngx_dlssnr.dll", ec) && std::filesystem::exists(rt / L"nr-original" / L"nvngx_dlssnr.dll", ec)) nr = engine::NrRuntime::NvidiaOriginal;
    }
    key.nrRuntime = int(engine::currentNrRuntime(nr));
    key.frameGeneration = false; key.fgBackend = 0; key.fgMultiplier = 1;
    // P266: the same VSR 1.8.3 folder the graph's own NGX start lists first (EnhanceGraph resolveVsr183Directory), so a borrowed core serves 1.8.3
    if (!pm_env_w(L"VEYRA_TEST_VFX_SR_LEGACY", nullptr, 0)) {   // run() calls this on NVIDIA only
        const auto dir = pipeline::VfgBackend::runtimeDirectory(job.runtimeDir);
        std::error_code ec;
        if (!dir.empty() && std::filesystem::is_regular_file(std::filesystem::path(dir) / L"nvngx_vsr.dll", ec)) key.vsrDirectory = std::filesystem::absolute(dir, ec).lexically_normal().wstring();
    }
    const bool enabled = !ngx::FgCompatibilitySession::requested(ctx.adapter().vendorId, ctx.adapter().deviceId) &&
                         !pm_env_w(L"VEYRA_TEST_DISABLE_NGX_CORE_REUSE", nullptr, 0);
    if (!enabled) return "NGX core: not prewarmed (no core reuse on this GPU)";
    std::ifstream ids(job.runtimeDir + L"\\..\\config\\ngx-local.json", std::ios::binary);
    const std::string idText((std::istreambuf_iterator<char>(ids)), std::istreambuf_iterator<char>());
    auto scan = [&idText](const char* k) {
        const std::string needle = std::string("\"") + k + "\"";
        size_t q = idText.find(needle);
        if (q == std::string::npos) return std::string();
        q = idText.find('"', idText.find(':', q + needle.size()));
        if (q == std::string::npos) return std::string();
        return idText.substr(q + 1, idText.find('"', q + 1) - q - 1);
    };
    const std::string projectId = scan("ngxProjectId"), engineVersion = scan("engineVersion");
    if (projectId.empty()) return "NGX core: not prewarmed (ngx-local.json missing)";
    {
        std::lock_guard<std::mutex> g(graphLock);
        if (gSharedDevice || gSharedCacheUser) return "NGX core: not prewarmed (the process already has a warm or busy core)";
        if (!gSharedCache) gSharedCache = new ngx::NgxCoreCache();
        std::lock_guard<std::mutex> lk(lock);
        ngxState = 1;
    }
    auto host = std::make_shared<ngx::NgxCoreHost>();
    Status st = Status::Ok;
    const bool ok = host->initialize(ctx.device(), job.runtimeDir, projectId.c_str(), engineVersion.c_str(), st, {}, key.vsrDirectory);
    bool published = false;
    if (ok && gSharedCache->prepare(std::move(key), true)) {   // no graph uses the cache now: it waits in waitNgx
        gSharedCache->publish(host);
        gSharedDevice = ctx.device();
        published = true;
    }
    host.reset();
    {
        std::lock_guard<std::mutex> lk(lock);
        ngxState = 0;
    }
    ngxCv.notify_all();
    return std::format("NGX core {} in {:.0f} ms", published ? "initialised and kept for the graph" : ok ? "initialised but not kept" : "did not initialise", msSince(t));
}
using CuInit = int(__stdcall*)(unsigned);
using CuCount = int(__stdcall*)(int*);
using CuGet = int(__stdcall*)(int*, int);
using CuLuid = int(__stdcall*)(char*, unsigned*, int);
using CuRetain = int(__stdcall*)(void**, int);
using CuRelease = int(__stdcall*)(int);
void run(uint64_t luid, PrewarmJob job) {
    const auto t0 = Clock::now();
    veyra::gfx::D3D12DeviceContext ctx;
    veyra::Status status = veyra::Status::Ok;
    veyra::gfx::DeviceContextDesc dd;
    dd.commandSlotCount = 1;
    dd.requiredLuid = luid;
    const bool d3d = ctx.initialize(dd, status), nvidia = d3d && pm::NvidiaRuntimes(pm::FamilyOf(ctx.adapter().vendorId, ctx.adapter().description));
    const double d3dMs = msSince(t0);
    int cuDevice = -1; CuRelease cuRelease = nullptr; double cudaMs = -1;
    if (nvidia) {
        const auto t1 = Clock::now();
        if (HMODULE cu = LoadLibraryExW((system32() / L"nvcuda.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            auto init = reinterpret_cast<CuInit>(GetProcAddress(cu, "cuInit"));
            auto count = reinterpret_cast<CuCount>(GetProcAddress(cu, "cuDeviceGetCount"));
            auto get = reinterpret_cast<CuGet>(GetProcAddress(cu, "cuDeviceGet"));
            auto getLuid = reinterpret_cast<CuLuid>(GetProcAddress(cu, "cuDeviceGetLuid"));
            auto retain = reinterpret_cast<CuRetain>(GetProcAddress(cu, "cuDevicePrimaryCtxRetain"));
            cuRelease = reinterpret_cast<CuRelease>(GetProcAddress(cu, "cuDevicePrimaryCtxRelease_v2"));
            int n = 0;
            if (init && count && get && getLuid && retain && cuRelease && init(0) == 0 && count(&n) == 0) {
                for (int i = 0; i < n && cuDevice < 0; ++i) {
                    int dev = -1; uint64_t l = 0; unsigned node = 0;
                    if (get(&dev, i) != 0 || getLuid(reinterpret_cast<char*>(&l), &node, dev) != 0) continue;
                    void* c = nullptr;   // the LUID bytes as DXGI has them (LowPart, then HighPart)
                    if (l == ctx.adapter().luid && retain(&c, dev) == 0) cuDevice = dev;
                }
            }
            cudaMs = msSince(t1);
        }
    }
    {   // logged by the next open (the log file is opened there)
        std::lock_guard<std::mutex> lk(lock);
        note = std::format("fast start: D3D12 device {} in {:.0f} ms, CUDA primary context {} ({:.0f} ms), adapter {}",
            d3d ? "ready" : "failed", d3dMs, cuDevice >= 0 ? "retained" : "not used", cudaMs, d3d ? pm::stored::Bytes(ctx.adapter().description) : std::string("-"));
    }
    if (nvidia && job.want) {
        const std::string n = ngxPrewarm(ctx, job);
        std::lock_guard<std::mutex> lk(lock);
        note += "; " + n;
    }
    constexpr DWORD kKeepMs = 30000;   // the prewarm keeps its device and CUDA context this long without an open (moved unchanged)
    WaitForSingleObject(release, kKeepMs);
    if (cuDevice >= 0 && cuRelease) cuRelease(cuDevice);
    if (ctx.initialized()) ctx.shutdown();
    std::lock_guard<std::mutex> lk(lock);
    running = false;
}
}  // namespace prewarm
}  // namespace

veyra::ngx::NgxCoreCache* borrowCache(const void* user, ID3D12Device* device) {
    if (gSharedCacheUser) return nullptr;
    if (!gSharedCache) gSharedCache = new veyra::ngx::NgxCoreCache();
    gSharedCacheUser = user;
    gSharedDevice = device;
    return gSharedCache;
}
void returnCache(bool deviceLost) {
    if (deviceLost) { (void)gSharedCache->close("device-removed"); gSharedDevice.Reset(); }
    gSharedCacheUser = nullptr;
}
void purgeVfx(ID3D12Device* device, const char* why) { vfxpool::purge(device, why); }

namespace {
int startPrewarm(uint64_t adapterLuid, PrewarmJob job) {   // PUSHCORE_OK / PUSHCORE_ERROR
    try {
        veyra::pipeline::pushMpcBeforeNgxCore = &prewarm::waitNgx;
        std::lock_guard<std::mutex> lk(prewarm::lock);
        if (prewarm::running) return PUSHCORE_OK;
        if (!prewarm::release) prewarm::release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!prewarm::release) return PUSHCORE_ERROR;
        ResetEvent(prewarm::release);
        prewarm::running = true;
        std::thread([adapterLuid, job] {
            try { prewarm::run(adapterLuid, job); }
            catch (...) {
                std::lock_guard<std::mutex> l(prewarm::lock);
                prewarm::running = false;
                if (prewarm::ngxState == 1) { prewarm::ngxState = 0; prewarm::ngxCv.notify_all(); }
            }
        }).detach();
        return PUSHCORE_OK;
    } catch (...) { return PUSHCORE_ERROR; }
}
void releasePrewarm() {   // a successful open: it holds its own references now
    std::lock_guard<std::mutex> lk(prewarm::lock);
    if (prewarm::running && prewarm::release) SetEvent(prewarm::release);
}
}  // namespace
void logPrewarm() {
    std::lock_guard<std::mutex> lk(prewarm::lock);
    if (!prewarm::note.empty()) { veyra::log::info("prewarm", prewarm::note); prewarm::note.clear(); }
}
void openDone() {
    releasePrewarm();
    veyra::pipeline::pushMpcBeforeNgxCore = &prewarm::waitNgx;
}

}  // namespace pushmpc::core::warm

// ---------------------------------------------------------------------------------------------
// C ABI: the fast start
extern "C" {
using namespace pushmpc::core;
// the player's filter is going away: nothing of the prewarm may stay (thread, device, CUDA context)
int pushcore_prewarmRelease(void) { try { warm::releasePrewarm(); } catch (...) {} return PUSHCORE_OK; }
int pushcore_prewarm(uint64_t adapterLuid) { return warm::startPrewarm(adapterLuid, {}); }
int pushcore_prewarm2(const PushCoreConfig* config, const PushCoreSettings* settings, uint64_t adapterLuid) {
    warm::PrewarmJob job;
    try {
        PushCoreSettings ps{};
        if (config && config->structSize >= sizeof(PushCoreConfig) && pushmpc::eabi::Intake(settings, ps)) {
            // the NGX core is wanted when the full graph has an NGX stage and DLSS-G (keyed by its multiplier) is not the method
            job.want = ((ps.sr && ps.srMethod == PUSHCORE_SR_METHOD_RTX) || ps.nr || ps.videoHdr) && !(ps.multiplier > 1 && ps.fgBackend == PUSHCORE_FG_DLSSG);
            if (job.want) {
                // the runtime folder as pushcore_open resolves it (RuntimePaths override first)
                const std::filesystem::path root = config->pushfpsDir && *config->pushfpsDir ? std::filesystem::path(config->pushfpsDir) : moduleDirectory();
                veyra::runtime::setApplicationRootOverride(root);
                job.runtimeDir = config->runtimeDir && *config->runtimeDir ? std::wstring(config->runtimeDir) : veyra::runtime::localRuntimeDirectory().wstring();
            }
        }
    } catch (...) { job.want = false; }
    return warm::startPrewarm(adapterLuid, job);
}
}  // extern "C"
