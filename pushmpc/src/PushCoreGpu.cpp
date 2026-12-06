// pushcore.dll: GPU-in, GPU-out PushFPS enhancement graph behind the C ABI in pushcore_abi.h.
//
// Ingress (design 2.2): the caller's D3D11 NV12/P010 slice is copied into a ring of 8 shared
// NT-handle textures on the D3D11 immediate context, a shared D3D11 fence is signalled, and the
// frame enters EnhanceGraph::process through HardwareSurfaceInput, exactly as PushFPS's own
// FFmpegVideoDecoder.cpp (D3D11VA path) does. Unlike PushFPS, a slot is reused only after a
// D3D12 -> D3D11 fence says the graph has consumed it (PushFPS relies on ring depth).
//
// Processing: the graph is described as PushFPS's player describes it for a file
// (EngineController.cpp initializePreview): exportJob=false, vfgAsyncSubmission for VFG,
// nrReusePreview, DIRECT queue, 16 command slots, an NgxCoreCache.
//
// Egress (design 2.3): option A shares the graph's own output pool (EnhanceGraphDesc::
// shareableOutputs, a small guarded PushFPS patch) and opens each texture in D3D11 once. The
// fallback copies each output on the graph queue into a dedicated shared ring. Either way the
// D3D11 consumer waits on a shared D3D12 fence on the GPU, signals a shared D3D11 fence after its
// draw, and the graph waits on that before reusing the slot (presentationSubmitted).
//
// PushMPC additions in this file: the deband pass in the ingress (PushCoreDeband.h: our own D3D11 compute pass on 8-bit
// SDR sources, before the graph), the RTX VSR model family (PushCoreSettings.srFamily), the frame generation method
// (VFG, DLSS-G, PushFlow, FSR FG, AMD FRC) with a fallback chain, the upscaler (RTX VSR, FSR, NIS), the scene-cut guard
// for every method (PushMpcCutGuard in the patched PushFPS tree), non-NVIDIA GPUs, pushcore_capabilities and
// pushcore_pushFlowBench (PushFPS's PushFlowBench, ported), and held-frame re-timing (PushCoreSettings.heldFrames:
// a held source frame is not given to the graph, the next distinct one comes with a per-call multiplier that spreads
// the generated frames over the whole held span; HeldFrames.h).
#define PUSHCORE_BUILD 1
#include "pushmpc/pushcore_abi.h"
#include "pushmpc/content_detect.h"     // IntervalMeter: the source frame interval from the submitted timestamps
#include "PushCoreDeband.h"
#include "PushCoreQuickVsr.h"        // fast start Route B: driver RTX VSR through the D3D11 video processor
#include "PushCoreXess.h"                   // G10: XeSS frame generation (headless swap chain) and XeSS SR
#include "veyra/gfx/FsrSrBackend.h"         // its provider override: XeSS SR in the graph's temporal upscaler slot
#include "veyra/pipeline/PushMpcCutGuard.h" // the cut guard of the XeFG route (pushcore's own, on the real frames it hands XeFG)
#include "PushCoreHeld.h"          // held-frame re-timing (HeldFrames.h): animation on twos / threes
#include "HoldPlan.h"              // anime round 5: hold plans for generated frames (motion classes, transients)
#include "PushCoreHold.h"          // ... and their compose pass
#include "PushCoreTimer11.h"       // the route's D3D11 passes timed (PushCoreStats route block)
#include "StageCost.h"             // GPU ms per stage (PushCoreStats stage block, the "stage cost" log line)
#include "VfgFastModel.h"          // P477/P583: the per-pair VFG fast model rules (on by default; PUSHMPC_TEST_VFG_FAST=0 = off)
#include "HoldDefer.h"             // round 6b: the hold compose without a GPU wait on the host's D3D11 context
#include "../../logic/auto/motion.h"   // the motion-provider rule (Decide): which optical flow serves this graph
#include "RepairSequence.h"        // round 7: the source repair's steps (the cascade's future ends, then the frame itself)
#include "FenceWait.h"              // P71: CPU fence waits decide by the completed value, not by the shared event
#include "pushmpc/stats_copy.h"    // pushcore_stats' copy rule (both directions tested in reload_test)
#include "pushmpc/cold_groups.h"   // P71: the first groups after the GPU idled (a seek) are kept out of the costs
#include "pushmpc/grain_meter_capture.h"   // P384 TEST ONLY: PUSHMPC_TEST_GRAIN_METER=1, the grain meter's tile capture
#include "pushmpc/eabi_settings.h"      // E-ABI: the extMask block -> engine values (also checked in auto_test)
#include "pushmpc/PushCoreGrain.h"         // P410 TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE=1, the grain merge on the frame path
#include <deque>                           // P452 TEST ONLY: the =2 chain arm's texture pool (stable references)
#include "pushmpc/grain_meter.h"           // P386 TEST ONLY: its maths on a worker thread (front + back end of the CPU reference)
#include "PushCoreAnimeSr.h"        // anime upscalers (srMethod PMML) through pmml in the RTX VSR slot
#include "PushCoreRegion.h"        // per-region re-timing: source repair (held parts between their drawings)
#include "pushmpc/unlocks.h"            // T5b: off switches and self-test results of the vendor unlocks
#include "PushCoreDlssgPort.h"          // DLSS-G on RTX 20 / GTX 16 / RTX 30 through the community port (sdli1995/dlssg_for_sm86)
#include "pushmpc/dlssg_route.h"        // RTX 30: Transfusion or the port, per open, from the stored per-backend record
#include "PushCoreHelix.h"              // HelixSR (community): its frame generation and HLX FSR 4, fetched by Setup
#include "veyra/ngx/FgCompatibilitySession.h"   // processHealthy: Transfusion's in-process patches rolled back cleanly
#include "veyra/pipeline/VfxSrBackend.h"     // runtimeAvailable: the VFX VideoSuperRes files (high bitrate / streaming)
#include "veyra/pipeline/VfgBackend.h"
#include "veyra/pipeline/VfgAmdDmlBackend.h"   // P633: DirectML VFG (AmdVfg) file probes
#include "pushmpc/dmlvfg_caps.h"
#include "veyra/pipeline/Rdna3NrBackend.h"
#include "PushCoreIntel.h"                   // Intel VSR (before the graph) and Intel VPL frame interpolation (after it)
#include "PushCoreIntelVsr.h"
#include "veyra/pipeline/ResolutionPlan.h"   // srStageExtents: Intel VSR's output size = PushFPS's SR size rule
#include "veyra/pipeline/AmdNrProvider.h"
#include "veyra/pipeline/AmdHipPreflight.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include "veyra/pushflow/PushFlowBackend.h"
#include "veyra/gfx/AmfFrcBackend.h"
#include "veyra/gfx/FsrFgPresenter.h"   // VEYRA_FSR_PAIR_API: the anime FSR pair hunks of patches/engine/veyra-2.2.4-pushmpc.patch
#include "veyra/ngx/DlssgLite.h"
#include "veyra/ngx/NvOfSession.h"          // builtWithSdk: the NVOF frame generation capability
#include "PushCoreSelfTest.h"                // pushcore_features: the registered vendor methods' bits
#include "PushCoreZludaVsr.h"               // G11: RTX VSR on AMD RX 7000 / 9000 through ZLUDA (worker process)
#include <cstddef>
#include <cstdlib>
#include <cstdio>
#include <cwctype>

#include "veyra/engine/EngineController.h"   // PlayerOptions
#include "veyra/engine/GraphDescription.h"   // StageRequest, describeStages
#include "veyra/engine/EffectChain.h"
#include "veyra/engine/PresetLibrary.h"      // ChainSessionStore
#include "veyra/engine/HdrOutputTuning.h"    // HDR metadata hint (VideoPresenter::applyHdrMetadata)
#include "veyra/pipeline/FrameBatch.h"
#include "veyra/pipeline/EnhanceGraph.h"
#include "veyra/pipeline/FramePacket.h"
#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/gfx/CommandSlotRing.h"
#include "veyra/gfx/GpuSchedulingPriority.h"
#include "veyra/ngx/NgxCoreCache.h"
#include "veyra/ngx/FgCompatibilitySession.h"
#include "veyra/diagnostics/FrameMetrics.h"
#include "veyra/RuntimePaths.h"
#include "veyra/Log.h"

#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <map>
#include <array>
#include <set>
#include <tuple>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

using Microsoft::WRL::ComPtr;

namespace {
thread_local bool tSwapNextOpen = false;   // P290: pushcore_swap_next_open (the filter's swap thread, around its open)
using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
std::string narrow(const std::wstring& s) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string r(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), r.data(), n, nullptr, nullptr);
    return r;
}
std::filesystem::path moduleDirectory() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&pushcore_abiVersion), &self);
    wchar_t path[32768]{};
    const DWORD n = GetModuleFileNameW(self, path, DWORD(std::size(path)));
    if (!n || n >= std::size(path)) return {};
    return std::filesystem::path(path).parent_path();
}
void noFree(void*, uint8_t*) {}
uint8_t gDummy = 0;

// Warm state shared by the instances of one process (MPC-HC opens one file after another, each with a new
// renderer and D3D11 device, but D3D12 devices are per-adapter singletons): the NGX core of the last graph
// (NGX Init is ~2.6 s of a 3.3 s open) stays alive with a reference on its D3D12 device, and the next graph on
// the same device borrows it (NgxCoreCache's own rules: same key, no live parameters, device not removed).
// One instance at a time may use it; a second concurrent instance gets a private cache. Graph build and
// teardown are serialised process-wide because NgxCoreCache is single-threaded by design.
std::mutex gGraphLock;
// F-T1 diagnostics: the instance that holds gGraphLock now (reload, close, open), read by pushcore_debugPhase.
// gGraphHolderLock guards the pointer: it is cleared before gGraphLock is released, and an instance is deleted only
// after it released gGraphLock, so a reader holding gGraphHolderLock always sees a live instance or none.
std::mutex gGraphHolderLock;
PushCore* gGraphHolder = nullptr;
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

veyra::pipeline::ColorDescription describeColor(const PushCoreStreamInfo& s) {
    using namespace veyra::pipeline;
    ColorDescription cd;   // as MediaFileSource::parseColor fills it for a file
    cd.pixelFormat = s.format == PUSHCORE_INPUT_P010 ? SourcePixelFormat::P010 : SourcePixelFormat::NV12;
    cd.range = s.range == AVCOL_RANGE_MPEG ? ColorRange::Limited : s.range == AVCOL_RANGE_JPEG ? ColorRange::Full : ColorRange::Unknown;
    switch (s.matrix) {
    case AVCOL_SPC_BT470BG: case AVCOL_SPC_SMPTE170M: cd.matrix = YuvMatrix::BT601; break;
    case AVCOL_SPC_BT709: cd.matrix = YuvMatrix::BT709; break;
    case AVCOL_SPC_BT2020_NCL: cd.matrix = YuvMatrix::BT2020NCL; break;
    case AVCOL_SPC_BT2020_CL: cd.matrix = YuvMatrix::BT2020CL; break;
    default: cd.matrix = YuvMatrix::Unknown; break;
    }
    switch (s.transfer) {
    case AVCOL_TRC_BT709: cd.transfer = TransferFunction::BT709; break;
    case AVCOL_TRC_IEC61966_2_1: cd.transfer = TransferFunction::SRGB; break;
    case AVCOL_TRC_BT2020_10: cd.transfer = TransferFunction::BT2020_10; break;
    case AVCOL_TRC_LINEAR: cd.transfer = TransferFunction::Linear; break;
    case AVCOL_TRC_SMPTE2084: cd.transfer = TransferFunction::PQ; break;      // resolveFrameColor sets these from the
    case AVCOL_TRC_ARIB_STD_B67: cd.transfer = TransferFunction::HLG; break;  // AVFrame too; explicit here for logs
    default: cd.transfer = TransferFunction::Unknown; break;
    }
    switch (s.primaries) {
    case AVCOL_PRI_BT470M: case AVCOL_PRI_BT470BG: cd.primaries = ColorPrimaries::BT601_625; break;
    case AVCOL_PRI_SMPTE170M: cd.primaries = ColorPrimaries::BT601_525; break;
    case AVCOL_PRI_BT709: cd.primaries = ColorPrimaries::BT709; break;
    case AVCOL_PRI_BT2020: cd.primaries = ColorPrimaries::BT2020; break;
    default: cd.primaries = ColorPrimaries::Unknown; break;
    }
    if (cd.primaries == ColorPrimaries::Unknown) {
        cd.primaries = cd.matrix == YuvMatrix::BT2020NCL || cd.matrix == YuvMatrix::BT2020CL ? ColorPrimaries::BT2020 : ColorPrimaries::BT709;
        cd.primariesAssumed = true;
    }
    cd.preserveSdrCodeValues = true;  // desktop SDR playback, as PushFPS plays a file
    // static HDR metadata as MediaFileSource::parseColor takes it from the container (0 = absent)
    auto nits = [](float v) { return std::isfinite(v) && v > 0 && v <= 10000 ? v : 0.0f; };
    cd.hdrMasteringPeakNits = nits(s.masteringPeakNits);
    cd.hdrMaxCllNits = nits(s.maxCllNits);
    cd.hdrMaxFallNits = nits(s.maxFallNits);
    if (cd.hdrMaxFallNits > cd.hdrMaxCllNits) cd.hdrMaxFallNits = 0;   // resolveFrameColor's validity rule
    // 4:2:0 chroma: the YUV pass (YuvToLinearRgb.hlsl ReconstructChroma) interpolates bilinearly at the stream's chroma
    // siting only with reconstructChroma; without it every chroma sample is repeated over its 2x2 luma pixels (nearest,
    // 0.5 px off for left-sited video). Unspecified siting = left (MPEG-2 / H.264 / HEVC default, H.273 type 0; the pass
    // takes Unknown as Left). PUSHMPC_TEST_CHROMA=nearest|left|center|topleft: A/B arms of one DLL (tests only).
    cd.reconstructChroma = true;
    // AVChromaLocation 1..6 = ChromaLocation Left, Center, TopLeft, Top, BottomLeft, Bottom (same order)
    cd.chromaLocation = s.chromaLocation >= 1 && s.chromaLocation <= 6 ? ChromaLocation(s.chromaLocation) : ChromaLocation::Unknown;
    {
        wchar_t v[16] = {};
        const DWORD n = GetEnvironmentVariableW(L"PUSHMPC_TEST_CHROMA", v, 16);
        if (n && n < 16) {
            if (!wcscmp(v, L"nearest")) cd.reconstructChroma = false;
            else if (!wcscmp(v, L"left")) cd.chromaLocation = ChromaLocation::Left;
            else if (!wcscmp(v, L"center")) cd.chromaLocation = ChromaLocation::Center;
            else if (!wcscmp(v, L"topleft")) cd.chromaLocation = ChromaLocation::TopLeft;
            veyra::log::info("pushcore", std::format("PUSHMPC_TEST_CHROMA={} (test switch)", narrow(v)));
        }
    }
    veyra::log::info("pushcore", std::format("4:2:0 chroma: {} (stream chroma location {})", !cd.reconstructChroma ? "nearest (no reconstruction)" :
        std::format("bilinear at siting {}", cd.chromaLocation == ChromaLocation::Unknown ? "left (unspecified)" : std::to_string(int(cd.chromaLocation))), s.chromaLocation));
    return cd;
}

// PushCoreSettings of any size since the first ABI 3 layout: fields beyond structSize get their defaults.
static_assert(offsetof(PushCoreStreamInfo, chromaLocation) == PUSHCORE_STREAM_INFO_SIZE_BASE, "PushCoreStreamInfo base layout");
static_assert(offsetof(PushCoreSettings, srFamily) == PUSHCORE_SETTINGS_SIZE_BASE, "PushCoreSettings base layout");
static_assert(offsetof(PushCoreSettings, fgBackend) == PUSHCORE_SETTINGS_SIZE_V2, "PushCoreSettings V2 layout");
static_assert(offsetof(PushCoreSettings, grainRemoval) == PUSHCORE_SETTINGS_SIZE_HUD_LOCK, "PushCoreSettings grain offset");
static_assert(offsetof(PushCoreSettings, extMask) == PUSHCORE_SETTINGS_SIZE_GRAIN, "PushCoreSettings E-ABI offset (after the grain fields)");
static_assert(offsetof(PushCoreSettings, nrIntensity) == PUSHCORE_SETTINGS_SIZE_EABI, "PushCoreSettings NR dials offset (after extReserved)");
static_assert(sizeof(PushCoreSettings) == PUSHCORE_SETTINGS_SIZE_NR, "PushCoreSettings NR dials layout");
// the NR dials carry the engine's NrSizePolicy number as is (every engine tree pushcore builds with)
static_assert(PUSHCORE_NR_SIZE_REALTIME == unsigned(veyra::pipeline::NrSizePolicy::Realtime) && PUSHCORE_NR_SIZE_NATIVE == unsigned(veyra::pipeline::NrSizePolicy::Native)
              && PUSHCORE_NR_SIZE_AUTO == unsigned(veyra::pipeline::NrSizePolicy::Auto), "PUSHCORE_NR_SIZE_* = pipeline::NrSizePolicy");
static_assert(offsetof(PushCoreStats, debandMs) == PUSHCORE_STATS_SIZE_M2C, "PushCoreStats M2c layout");
static_assert(offsetof(PushCoreStats, fullCostRecentP95Ms) == PUSHCORE_STATS_SIZE_HUD_LOCK, "PushCoreStats route block offset");
static_assert(offsetof(PushCoreStats, colorMsP50) == PUSHCORE_STATS_SIZE_ROUTE_COST, "PushCoreStats stage block offset");
static_assert(offsetof(PushCoreStats, vfgFastLoaded) == PUSHCORE_STATS_SIZE_STAGE_COST, "PushCoreStats stage block layout");
static_assert(offsetof(PushCoreStats, liveMultiplierMax) == PUSHCORE_STATS_SIZE_VFG_FAST, "PushCoreStats live multiplier block offset (P663)");
static_assert(sizeof(PushCoreStats) == PUSHCORE_STATS_SIZE_LIVE_MULT, "PushCoreStats live multiplier block layout (P663)");
// TEST ONLY (round 17: which part of the held-frame route changes a frame; no host sets it and it is no user setting):
// PUSHMPC_TEST_OFF = a comma-separated list of the route's parts to switch off for a capture: "lineart", "signs" (sign
// hold), "hud" (HUD lock), "hold" (every hold-compose flag: flash / impact and held objects, line art, signs),
// "tolerant" (no effect since round 17: the held test is strict everywhere), "layin" (the repair plans, lays nothing
// in), "repeat" (no pulldown repeat is taken) and "budget" (the repair admits every span). Unset: no effect.
bool testOff(const char* part) {
    const char* e = std::getenv("PUSHMPC_TEST_OFF");
    if (!e || !*e) return false;
    const std::string list = std::string(",") + e + ",";
    return list.find(std::string(",") + part + ",") != std::string::npos;
}
// TEST ONLY (P151, the P147 repro step 2; no host sets it and it is no user setting): PUSHMPC_TEST_ARMED_READ_DEFER set
// (not "0") stops submit's own tail pump from reading held-frame test results, so the reads (and a route disarm) land
// in canSubmit's or poll's pump. Read once per process. Unset: no effect.
// TEST ONLY (P384): PUSHMPC_TEST_GRAIN_METER=1 (grain_meter_capture.h). Read once per process; off: nothing created.
bool grainMeterTest() {
    static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GRAIN_METER"));
    return on;
}
// TEST ONLY (P712g, R7a): PUSHMPC_TEST_GRAIN_METER_C=1 = meter (c)'s block table on the GPU (FULL merge arm). Off: nothing created or run.
bool grainMeterCTest() {
    static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_METER_C"); return e && std::strcmp(e, "1") == 0; }();
    return on;
}
// P591: pin EnhancementSettings::vfgPerfOptimized = false on NVIDIA where the engine has the field (Veyra 2.2.4+); a no-op
// on older engines. Compile-proven only on g6eng (no field there).
template <class S> inline void PinVfgPerfOptimized(S& s, bool nvidia)
{
    if constexpr (requires { s.vfgPerfOptimized = false; }) { if (nvidia) s.vfgPerfOptimized = false; }
    else { (void)s; (void)nvidia; }
}
// P583 (ladder rung 2 on by default): the engine's per-pair VFG fast model for files (VfgFastModel.h) is asked for on every
// frame-generation graph but the quick-start one; the renderer's level 3 runs a pair on it. TEST ONLY knob:
// PUSHMPC_TEST_VFG_FAST=0 turns it off (the "no rung 2" row: levels 0..2 as before P477). Read once per process.
const char* vfgFastKnob() {
    static const char* const v = [] { const char* e = std::getenv("PUSHMPC_TEST_VFG_FAST"); return e ? _strdup(e) : static_cast<char*>(nullptr); }();
    return v;
}
// TEST ONLY (P515): PUSHMPC_TEST_GPU_METER_ALIGN=1: the meter's align on the GPU (double kernels; step 3b). Read once per process; off: nothing created.
bool gpuMeterAlignTest() {
    static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN"));
    return on;
}
// TEST ONLY (P520, step 3c): PUSHMPC_TEST_GPU_METER_FLOWS=1 (with PUSHMPC_TEST_GPU_METER_ALIGN=1): the meter worker takes the align flows of all
// 16 tiles from the GPU chain (GPU seed + null-seed chain, read back on the submit thread) instead of its CPU phasecorr + align. Off: unchanged.
bool gpuMeterFlowsFeed() {
    static const bool on = gpuMeterAlignTest() && pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_FLOWS"));
    return on;
}
// TEST ONLY (P790g): PUSHMPC_TEST_GRAIN_METER_C_TILES=1 (with PUSHMPC_TEST_GRAIN_METER_C=1 and the GPU meter feed, ALIGN=1 + FLOWS=1): meter (c)
// on meter (a)'s tiles, seeds and feed flows, each 512 tile warped on its own (clamp at the tile edge) in a 2048x2048 atlas; the frame-wide (c)
// on the remover's flows is not dispatched. Off: unchanged.
bool mcTiles() {
    static const bool on = grainMeterCTest() && gpuMeterFlowsFeed() && pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GRAIN_METER_C_TILES"));
    return on;
}
// TEST ONLY (P410): PUSHMPC_TEST_GRAIN_MERGE=1 (PushCoreGrain.h). Read once per process; off: nothing created, nothing run.
// P452 (R7b-5): PUSHMPC_TEST_GRAIN_MERGE=2 = the chain arm (seed -> GPU align -> GPU warp -> merge) on the meter tile when
// PUSHMPC_TEST_GRAIN_MERGE_TILE=1 (the frame grid is R7b-6); 1 = the R7a path (wsin), unchanged; anything else: off.
int grainMergeMode() {
    static const int m = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE"); return pushmpc::grainmerge::KnobOn(e) ? 1 : (e && std::strcmp(e, "2") == 0 ? 2 : 0); }();
    return m;
}
bool grainMergeTest() { return grainMergeMode() != 0; }
// P675g TEST ONLY: PUSHMPC_TEST_SEQ_LOG=1: one log line per routeFeed call (the per-seq detection record, gate G3). Read once per process; unset: nothing.
bool seqLogTest() { static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_SEQ_LOG"); return e && std::strcmp(e, "1") == 0; }(); return on; }
// P619g (R3a): the PRODUCT path = =2 WITHOUT the TILE=1 test knob: the aligned FULL chain with the EXACT median (was: =2 alone ran as =1).
// The test arms keep their old spelling and meaning, reachable only with TILE=1: crop arm (TILE=1), FULL stand-in (+ FULL=1), FULL exact (+ MEDIAN=exact).
bool grainMergeTileKnob() {
    static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_TILE"); return e && std::strcmp(e, "1") == 0; }();
    return on;
}
bool grainMergeProduct() { return grainMergeMode() == 2 && !grainMergeTileKnob(); }
bool grainMergeTileOnly() { return grainMergeTileKnob() || grainMergeProduct(); }
// P560 TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_FULL=1 (with =2 and TILE=1): the =2 chain on the FULL frame (seed from the tile, median = strided stand-in)
bool grainMergeFull() {
    static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_FULL"); return e && std::strcmp(e, "1") == 0; }();
    return on || grainMergeProduct();
}
// P588g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_MEDIAN=exact (with FULL=1): the exact median of the whole previous-level field instead of the strided stand-in
bool grainMergeMedExact() {
    static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_MEDIAN"); return e && std::strcmp(e, "exact") == 0; }();
    return on || grainMergeProduct();
}
// P620g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_CUT=raw = the cut statistic on the RAW neighbours everywhere (HEAD 676ad7a, reproducible); unset = the FULL
// chain's statistic on the WARPED neighbours (after the warp; epoch, host read-back and the GmV2 gate all use it). =g is reserved (F2, not built yet).
bool grainMergeCutRaw() {
    static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_CUT"); return e && std::strcmp(e, "raw") == 0; }();
    return on;
}
// P632g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_CUT=g (F2): on ring-stage centres that do not defer to the FULL chain, GmCut reads each neighbour at
// pixel + that neighbour's GPU phasecorr seed of this centre (computed on the ring stage, no read-back). Unset = as before.
bool grainMergeCutG() {
    static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_CUT"); return e && std::strcmp(e, "g") == 0; }();
    return on;
}
// P637g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_NOHOLD=<k> = the first k non-warm-up submits run without the hold (the merge runs with the shown frame unused,
// as under frame generation); later submits hold as usual. Unset = 0 = unchanged. A harness driver for the no-hold path on clips where FG does not open.
int grainMergeNoHold() {
    static const int k = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_NOHOLD"); return e ? std::max(0, std::atoi(e)) : 0; }();
    return k;
}
// P594g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_MEDSYN=1 (with FULL=1): before each FULL median dispatch of the first 40 chain runs, Fm is overwritten
// with a synthetic field of distinct shuffled values (the median known-answer arm; the output after it is garbage by design)
bool grainMergeMedSyn() {
    static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_MEDSYN"); return e && std::strcmp(e, "1") == 0; }();
    return on;
}
bool armedReadDefer() {
    static const bool on = [] { const char* e = std::getenv("PUSHMPC_TEST_ARMED_READ_DEFER"); return e && *e && std::string(e) != "0"; }();
    return on;
}

bool copySettings(const PushCoreSettings* in, PushCoreSettings& out) {
    if (!in || in->structSize < PUSHCORE_SETTINGS_SIZE_BASE) return false;
    PushCoreSettings s{};
    s.srFamily = PUSHCORE_SR_FAMILY_STANDARD; s.deband = 0; s.debandStrength = PUSHCORE_DEBAND_MEDIUM;
    s.fgBackend = PUSHCORE_FG_VFG; s.fgTier = 1; s.srMethod = PUSHCORE_SR_METHOD_RTX; s.cutGuard = 1; s.fgLite = 0; s.heldFrames = 0;
    s.grainRemoval = 0; s.grainStrength = PUSHCORE_GRAIN_STRENGTH_DEFAULT;
    std::memcpy(&s, in, std::min<size_t>(in->structSize, sizeof(PushCoreSettings)));
    s.structSize = sizeof(PushCoreSettings);
    // E-ABI: only the bits whose field the caller's struct holds (unknown bits dropped); 0 for a struct before the block
    s.extMask = pushmpc::eabi::ClampMask(s.extMask, in->structSize);
    // grain removal (settings plumbing; no pass acts on it yet): clamp to 0..2 and a sane factor
    if (s.grainRemoval < 0 || s.grainRemoval > 2) s.grainRemoval = 0;
    if (!(s.grainStrength > 0.0f && s.grainStrength <= 2.0f)) s.grainStrength = PUSHCORE_GRAIN_STRENGTH_DEFAULT;
    if (testOff("lineart")) s.holdFlags &= ~PUSHCORE_HOLD_LINE_ART;
    if (testOff("signs")) s.holdFlags &= ~(PUSHCORE_HOLD_SIGNS | PUSHCORE_HOLD_SIGNS_STRICT);
    if (testOff("hold")) s.holdFlags = 0;
    if (testOff("hud")) s.hudLock = 0;
    out = s;
    return true;
}

// the cut guard's flow extent when only the guard takes the flow (PUSHMPC_CUT_FLOW_WIDTH overrides; calibration)
uint32_t guardFlowWidth() {
    if (const char* e = std::getenv("PUSHMPC_CUT_FLOW_WIDTH")) { const int w = std::atoi(e); if (w >= 160 && w <= 8192) return uint32_t(w); }
    return 960;
}

const char* fgName(uint32_t b) {
    switch (b) {
    case PUSHCORE_FG_VFG: return "VFG";
    case PUSHCORE_FG_DLSSG: return "DLSS-G";
    case PUSHCORE_FG_PUSHFLOW: return "PushFlow";
    case PUSHCORE_FG_FSR: return "FSR FG";
    case PUSHCORE_FG_AMDFRC: return "AMD FRC";
    case PUSHCORE_FG_NVOF: return "NVOF FG";
    case PUSHCORE_FG_XEFG: return "XeFG";
    case PUSHCORE_FG_VPL: return "Intel VPL FI";
    case PUSHCORE_FG_HELIXFG: return "HelixSR FG";
    default: return "none";
    }
}

// ---- GPU family and capabilities (pushcore_capabilities, the open's normalisation) -------------------------------
bool contains(const std::wstring& s, const wchar_t* what) {
    std::wstring a = s, b = what;
    for (auto& c : a) c = wchar_t(towlower(c));
    for (auto& c : b) c = wchar_t(towlower(c));
    return a.find(b) != std::wstring::npos;
}
uint32_t familyOf(uint32_t vendor, const std::wstring& name) {
    if (vendor == 0x10DE) {
        if (contains(name, L"RTX 50") || contains(name, L"Blackwell") || contains(name, L"RTX PRO")) return PUSHCORE_FAMILY_RTX50;
        if (contains(name, L"RTX 40") || contains(name, L"Ada")) return PUSHCORE_FAMILY_RTX40;
        if (contains(name, L"RTX 30") || contains(name, L"RTX A")) return PUSHCORE_FAMILY_RTX30;
        if (contains(name, L"RTX 20") || contains(name, L"TITAN RTX") || contains(name, L"Quadro RTX")) return PUSHCORE_FAMILY_RTX20;
        if (contains(name, L"RTX")) return PUSHCORE_FAMILY_RTX40;   // an unknown RTX name: a newer card
        return PUSHCORE_FAMILY_GTX;
    }
    if (vendor == 0x1002) {
        // "RX 9070", "RX 7900", "RX 6800", "RX 5700": the first digit of the model number
        for (size_t i = 0; i + 3 < name.size(); ++i) {
            if (towlower(name[i]) != L'r' || towlower(name[i + 1]) != L'x') continue;
            size_t n = i + 2;
            while (n < name.size() && (name[n] == L' ' || name[n] == L'\t')) ++n;
            if (n >= name.size() || !iswdigit(name[n])) continue;
            switch (name[n]) {
            case L'9': return PUSHCORE_FAMILY_RDNA4;
            case L'7': return PUSHCORE_FAMILY_RDNA3;
            case L'6': return PUSHCORE_FAMILY_RDNA2;
            case L'5': return PUSHCORE_FAMILY_RDNA1;
            default: break;
            }
        }
        return PUSHCORE_FAMILY_AMD_OTHER;
    }
    if (vendor == 0x8086) return PUSHCORE_FAMILY_INTEL;
    return PUSHCORE_FAMILY_OTHER;
}
bool rtxFamily(uint32_t f) { return f >= PUSHCORE_FAMILY_RTX50 && f <= PUSHCORE_FAMILY_RTX20; }
bool fileExists(const std::filesystem::path& p) { std::error_code ec; return std::filesystem::is_regular_file(p, ec); }
std::filesystem::path system32() { wchar_t s[MAX_PATH]{}; GetSystemDirectoryW(s, MAX_PATH); return s; }

// The adapter by LUID (0 = DXGI's first high-performance hardware adapter)
bool findAdapter(uint64_t luid, DXGI_ADAPTER_DESC1& out) {
    ComPtr<IDXGIFactory6> f;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f)))) return false;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> a;
        if (f->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a)) == DXGI_ERROR_NOT_FOUND || !a) break;
        DXGI_ADAPTER_DESC1 d{};
        if (FAILED(a->GetDesc1(&d))) continue;
        const uint64_t l = (uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart;
        // WARP only by LUID with PUSHMPC_TEST_WARP=1 (CI), as the patched D3D12DeviceContext
        if ((d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && !(luid && l == luid && pmu::EnvTrue(L"PUSHMPC_TEST_WARP"))) continue;
        if (luid && l != luid) continue;
        out = d;
        return true;
    }
    return false;
}

// The user-mode driver version of the adapter ("32.0.15.9140"), the key of the self-test cache (pushmpc/unlocks.h)
std::wstring driverVersionOf(const LUID& luid) {
    ComPtr<IDXGIFactory4> f;
    ComPtr<IDXGIAdapter> a;
    LARGE_INTEGER v{};
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f))) || FAILED(f->EnumAdapterByLuid(luid, IID_PPV_ARGS(&a))) ||
        FAILED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &v))) return L"unknown";
    return std::format(L"{}.{}.{}.{}", HIWORD(v.HighPart), LOWORD(v.HighPart), HIWORD(v.LowPart), LOWORD(v.LowPart));
}
// T5b unlock: RTX VSR on GTX 16 (TU116 / TU117, compute capability 7.5: nvngx_vsr ships complete sm_75 kernels; the only
// gate is NGX's feature table). Eligible when the files are there; on only after its self-test passed on this adapter
// and driver (tests\gtx16-vsr-manual.ps1 runs pushmpc\tools\vsr_gate_probe and records the result), or forced on.
// Off switch PUSHMPC_DISABLE_GTX16VSR=1 / Unlocks\Gtx16Vsr = 0. The decision goes to the log and to reason[RTX_VSR].
pmu::UnlockDecision gtx16VsrDecision(const DXGI_ADAPTER_DESC1& d, bool files) {
    std::wstring src;
    const pmu::UnlockMode mode = pmu::ReadUnlockMode(pmu::Unlock::Gtx16Vsr, &src);
    const pmu::SelfTest t = pmu::ReadSelfTest(pmu::Unlock::Gtx16Vsr, pmu::SelfTestKey(d.VendorId, d.DeviceId, driverVersionOf(d.AdapterLuid)));
    return pmu::DecideUnlock(pmu::Unlock::Gtx16Vsr, mode, files, L"nvngx_vsr.dll is not installed", t, false, src);
}
// The GPUs the community DLSS-G port serves: Turing (compute capability 7.5), i.e. RTX 20 and the GTX 16 chips TU116 /
// TU117 (no tensor cores: the same SM 7.5 instruction set, the matrix work runs on their FP16 units, as for Gtx16Vsr;
// unproven upstream, so only the self-test decides)
bool turingPortGpu(uint32_t vendor, uint32_t device, uint32_t fam) {
    return vendor == 0x10DE && (fam == PUSHCORE_FAMILY_RTX20 || pmu::IsTu116(vendor, device) || pmu::IsTu117(vendor, device));
}
// The port's unlock on this GPU: TuringDlssg (RTX 20 / GTX 16: the port is the only DLSS-G), AmpereDlssg (RTX 30: the port
// next to DlssgTransfusion, pmu::ChooseDlssgRoute), Count = the port does not serve this GPU
pmu::Unlock portUnlockFor(uint32_t vendor, uint32_t device, uint32_t fam) {
    if (turingPortGpu(vendor, device, fam)) return pmu::Unlock::TuringDlssg;
    if (vendor == 0x10DE && fam == PUSHCORE_FAMILY_RTX30) return pmu::Unlock::AmpereDlssg;
    return pmu::Unlock::Count;
}
// DLSS-G through the community port (unlock TuringDlssg / AmpereDlssg): NVIDIA's DLSS-G runtime 310.9.16 with the port's
// SM75 / SM86 kernels (PushCoreDlssgPort.h; Setup fetches the port pinned). Eligible when the pinned files are there;
// Auto tries it once on a new adapter + driver (the first DLSS-G open on the port is the self-test: the port installs,
// NGX reports frame generation, the graph starts and delivers valid generated frames) and keeps it on only after that
// passed. Off switch PUSHMPC_DISABLE_TURINGDLSSG=1 / PUSHMPC_DISABLE_AMPEREDLSSG=1 or Unlocks\<Name> = 0.
// The port's self-test key: card + driver + the port's version (pmport::kPortVersion), so a result from another port
// version is not reused (the new version tests again; the decision's why says so)
std::wstring portVersionW() { const std::string v = pmport::kPortVersion; return std::wstring(v.begin(), v.end()); }
std::wstring portSelfTestKey(uint32_t vendor, uint32_t device, const LUID& luid) {
    return pmu::PortSelfTestKey(pmu::SelfTestKey(vendor, device, driverVersionOf(luid)), portVersionW());
}
pmu::UnlockDecision portDlssgDecision(pmu::Unlock u, uint32_t vendor, uint32_t device, const LUID& luid, bool files) {
    std::wstring src;
    const pmu::UnlockMode mode = pmu::ReadUnlockMode(u, &src);
    const pmu::SelfTest t = pmu::ReadSelfTest(u, portSelfTestKey(vendor, device, luid));
    pmu::UnlockDecision d = pmu::DecideUnlock(u, mode, files, L"the community DLSS-G port is not installed (Setup fetches it on RTX 20, GTX 16 and RTX 30 cards)", t, false, src);
    const std::wstring drop = pmu::PortSelfTestDropWhy(t, pmu::SelfTestKey(vendor, device, driverVersionOf(luid)), portVersionW());
    if (!drop.empty() && files && mode != pmu::UnlockMode::Off) d.why += L"; " + drop;
    return d;
}
// Crash guard for the port's self-test: the value "Running" (the adapter + driver key) is set while a self-test graph
// runs and cleared when it records a result or closes cleanly. Found at the next open, the earlier attempt ended the
// player process (crash or kill): that counts as a failed self-test, so a crashing port is never tried twice.
std::wstring portSelfTestPath(pmu::Unlock u) { return pm::RegKey(pm::names::kRegSubSelfTest) + L"\\" + pmu::UnlockName(u); }
std::wstring portRunningKey(pmu::Unlock u) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, portSelfTestPath(u).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    const std::wstring v = pmu::RegStr(k, L"Running");
    RegCloseKey(k);
    return v;
}
// RTX 30: the DLSS-G backend this process is latched to (both patch DLSS-G in-process: never both in one process)
std::atomic<int> gDlssgLatch{int(pmu::DlssgRoute::None)};
void setPortRunning(pmu::Unlock u, const std::wstring& key) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, portSelfTestPath(u).c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    if (key.empty()) RegDeleteValueW(k, L"Running");
    else RegSetValueExW(k, L"Running", 0, REG_SZ, reinterpret_cast<const BYTE*>(key.c_str()), DWORD((key.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}

// HelixSR (PushCoreHelix.h). Its frame generation: on GPUs without DLSS-G / VFG (GTX, Radeon, Intel, other hardware);
// HLX FSR 4 as the FSR upscaler: RX 5000 (Full network) and GTX 16 / GTX 10 (Lite), where AMD's DLL only has FSR 3.1.
// Both are unproven on these cards by their author ("expected"), so each runs only after its self-test on this adapter
// + driver (unlocks HelixFg / HlxFsr4; off: PUSHMPC_DISABLE_HELIXFG=1 / PUSHMPC_DISABLE_HLXFSR4=1 or Unlocks\<Name> = 0).
bool helixFgGpu(uint32_t vendor, uint32_t fam) {
    if (vendor == 0 || vendor == 0x1414) return false;   // no hardware GPU (WARP)
    return !(vendor == 0x10DE && rtxFamily(fam));
}
int hlxFsr4Kind(uint32_t vendor, uint32_t fam) {   // 2 = Full (RX 5000), 1 = Lite (GTX), 0 = not here
    if (fam == PUSHCORE_FAMILY_RDNA1) return 2;
    if (vendor == 0x10DE && fam == PUSHCORE_FAMILY_GTX) return 1;
    return 0;
}
std::filesystem::path helixRoot() { return pmhelix::Root(veyra::runtime::localDataDirectory()); }
std::filesystem::path hlxFsr4Dir(int kind) { return helixRoot() / (kind == 2 ? L"fsr4-full" : L"fsr4"); }
bool hlxFsr4Files(int kind) {
    const auto ld = veyra::runtime::localDataDirectory();
    return kind == 2 ? pmhelix::Fsr4FullPresent(ld) : kind == 1 ? pmhelix::Fsr4LitePresent(ld) : false;
}
pmu::UnlockDecision communityDecision(pmu::Unlock u, uint32_t vendor, uint32_t device, const LUID& luid, bool files, const wchar_t* notInstalled) {
    std::wstring src;
    const pmu::UnlockMode mode = pmu::ReadUnlockMode(u, &src);
    const pmu::SelfTest t = pmu::ReadSelfTest(u, pmu::SelfTestKey(vendor, device, driverVersionOf(luid)));
    return pmu::DecideUnlock(u, mode, files, notInstalled, t, false, src);
}
// HLX FSR 4 is loaded once per process (the FidelityFX loader finds its provider by name): the folder this process uses
std::atomic<int> gHlxFsr4Process{0};   // 0 = not decided, 1 = HLX FSR 4, 2 = AMD's (after a failed HLX self-test)

// P643: TEST ONLY switch PUSHMPC_TEST_DMLVFG_ANY=1 (the engine reads the same one): DirectML VFG on an NVIDIA adapter too,
// to prove the backend on a card here. Read in this one place; unset = no change. Logged once when active.
bool dmlVfgTestAny() {
    static const bool on = [] {
        wchar_t v[4] = {};
        const bool set = GetEnvironmentVariableW(L"PUSHMPC_TEST_DMLVFG_ANY", v, 4) == 1 && v[0] == L'1';
        if (set) veyra::log::info("pushcore", "PUSHMPC_TEST_DMLVFG_ANY=1: DirectML VFG allowed on NVIDIA adapters (TEST ONLY)");
        return set;
    }();
    return on;
}
// P633: DirectML VFG on a non-NVIDIA adapter (pushmpc/dmlvfg_caps.h): the engine's own file probes + the unlock decision;
// P832: also on NVIDIA without native VFG (RTX 20, GTX; family = PUSHCORE_FAMILY_*)
pushmpc::dmlvfg::Decision dmlVfgDecide(uint32_t realVendor, uint32_t device, const LUID& luid, const std::wstring& rt, uint32_t family) {
    // P643: under the test switch an NVIDIA adapter is decided as a non-NVIDIA one (the self-test key keeps the real ids)
    const uint32_t vendor = (realVendor == 0x10DE && dmlVfgTestAny()) ? 0x1002u : realVendor;
    using veyra::pipeline::VfgAmdDmlBackend;
    pushmpc::dmlvfg::Files f;
    f.compiledIn = VfgAmdDmlBackend::compiledIn();
    f.dmlOrt = f.compiledIn && VfgAmdDmlBackend::dmlRuntimeAvailable(rt);
    f.modelDll = f.compiledIn && VfgAmdDmlBackend::modelDllAvailable(rt);
    f.shaders = f.compiledIn && VfgAmdDmlBackend::shadersAvailable();
    const bool files = f.compiledIn && f.dmlOrt && f.modelDll && f.shaders;
    const bool off = pmu::ReadUnlockMode(pmu::Unlock::DmlVfg) == pmu::UnlockMode::Off;
    bool allows = false;
    const bool nativeVfg = vendor == 0x10DE && !pushmpc::dmlvfg::NvidiaNoNativeVfg(vendor, family);
    if (!nativeVfg && !off && files) {
        const pmu::UnlockDecision u = communityDecision(pmu::Unlock::DmlVfg, realVendor, device, luid, true, L"DirectML VFG is not installed");
        allows = u.on || u.runSelfTest;
    }
    return pushmpc::dmlvfg::Decide(vendor, false, f, off, allows, nativeVfg);
}
pushmpc::dmlvfg::Decision dmlVfgDecide(const DXGI_ADAPTER_DESC1& d, const std::wstring& rt) {
    return dmlVfgDecide(d.VendorId, d.DeviceId, d.AdapterLuid, rt, familyOf(d.VendorId, d.Description));
}

void fillCaps(const DXGI_ADAPTER_DESC1& d, const std::filesystem::path& runtimeDir, PushCoreCaps& c) {
    const std::wstring name = d.Description;
    const uint32_t v = d.VendorId, fam = familyOf(v, name);
    c.vendorId = v; c.deviceId = d.DeviceId; c.family = fam;
    c.adapterLuid = (uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart;
    c.dedicatedVideoMemory = d.DedicatedVideoMemory;
    { const std::string n = narrow(name); std::snprintf(c.adapter, sizeof(c.adapter), "%s", n.c_str()); }
    const std::filesystem::path data = veyra::runtime::localDataDirectory(), fsr = data / L"amd" / L"fidelityfx";
    const bool fsrLoader = fileExists(fsr / L"amd_fidelityfx_loader_dx12.dll");
    const bool nvidia = v == 0x10DE, rtx = rtxFamily(fam), amd = v == 0x1002;
    const bool vfgHw = nvidia && (fam == PUSHCORE_FAMILY_RTX50 || fam == PUSHCORE_FAMILY_RTX40 || fam == PUSHCORE_FAMILY_RTX30);
    auto set = [&](uint32_t bit, bool hardware, bool files, const char* needHw, const char* needFiles) {
        if (hardware) c.hardware |= 1u << bit;
        if (hardware && files) { c.available |= 1u << bit; c.reason[bit][0] = 0; return; }
        std::snprintf(c.reason[bit], sizeof(c.reason[bit]), "%s", !hardware ? needHw : needFiles);
    };
    const std::wstring rt = runtimeDir.wstring();
    // T5b: NVOF frame generation (FSR 3.1 interpolation on NVIDIA's optical-flow hardware): NVOFA on the card (every Turing
    // but TU117, Ampere and later), a core built with the Optical Flow SDK, the FidelityFX files; off switch NvofWarp
    {
        const bool nvofa = pmu::HasNvofa(v, d.DeviceId, rtx, name);
        const bool offSwitch = pmu::ReadUnlockMode(pmu::Unlock::NvofWarp) == pmu::UnlockMode::Off;
        const bool ffx = fsrLoader && fileExists(fsr / L"amd_fidelityfx_framegeneration_dx12.dll");
        set(PUSHCORE_CAP_NVOF_FG, nvofa && !offSwitch, ffx && veyra::ngx::NvOfSession::builtWithSdk(),
            offSwitch ? "switched off (PUSHMPC_DISABLE_NVOFWARP / Unlocks NvofWarp = 0)" : "needs NVIDIA's optical-flow hardware (Turing except GTX 1650 / TU117, or newer)",
            !ffx ? "the FidelityFX files are not installed (runtime_local\\amd\\fidelityfx)" : "this pushcore was built without NVIDIA Optical Flow support");
    }
    // G10: Intel XeSS frame generation and super resolution (PushCoreXessCaps.cpp: Intel GPU or the files installed, the
    // pinned Intel-signed files, the unlocks XessFg / XessSr behind their self-tests, run here once per adapter + driver)
    {
        const pushmpc::xess::XessCaps xc = pushmpc::xess::capabilities(d, driverVersionOf(d.AdapterLuid), true);
        set(PUSHCORE_CAP_XEFG, xc.fgHw, xc.fgOn, xc.fgWhy.c_str(), xc.fgWhy.c_str());
        set(PUSHCORE_CAP_XESS_SR, xc.srHw, xc.srOn, xc.srWhy.c_str(), xc.srWhy.c_str());
        if (xc.srOn && xc.srMs4k > 0) std::snprintf(c.reason[PUSHCORE_CAP_XESS_SR], sizeof(c.reason[0]), "ms4k=%.2f", xc.srMs4k);
        if (xc.fgOn && xc.fgMs4k > 0) std::snprintf(c.reason[PUSHCORE_CAP_XEFG], sizeof(c.reason[0]), "ms4k=%.2f", xc.fgMs4k);
    }
    if (nvidia && !pushmpc::dmlvfg::NvidiaNoNativeVfg(v, fam)) {
        set(PUSHCORE_CAP_VFG, vfgHw, veyra::pipeline::VfgBackend::runtimeAvailable(rt), "needs an NVIDIA RTX 30, 40 or 50 card",
            "the VFG files are not installed (runtime\\nvidia-vfg)");
    } else {
        // P633: AMD, Intel and other GPUs (P832: and NVIDIA RTX 20 / GTX, no native VFG): VFG through the engine's DirectML backend (AmdVfg, runtime\amd-vfg), Experimental
        // behind its self-test (unlock DmlVfg: the first VFG graph on this adapter + driver; a failure falls back to the next
        // method and turns it off until a new driver; off switch PUSHMPC_DISABLE_DMLVFG=1 / Unlocks\DmlVfg = 0)
        const pushmpc::dmlvfg::Decision dv = dmlVfgDecide(d, rt);
        set(PUSHCORE_CAP_VFG, dv.hardware, dv.available, dv.reason, dv.reason);
        if (dv.route) veyra::log::info("pushcore", std::format("unlock DmlVfg: {}", dv.available ? "available (Experimental)" : dv.reason));
    }
    if (turingPortGpu(v, d.DeviceId, fam)) {
        // RTX 20 / GTX 16: the community port (unlock TuringDlssg); available while its self-test is pending (the first DLSS-G
        // open runs it; a failure falls back to the next method and turns it off for this adapter + driver) or passed
        const bool files = pmport::PortFilesPresent(runtimeDir);
        const pmu::UnlockDecision u = portDlssgDecision(pmu::Unlock::TuringDlssg, v, d.DeviceId, d.AdapterLuid, files);
        const std::string why = narrow(u.why);
        veyra::log::info("pushcore", std::format("unlock {}", why));
        const bool off = pmu::ReadUnlockMode(pmu::Unlock::TuringDlssg) == pmu::UnlockMode::Off;
        set(PUSHCORE_CAP_DLSSG, !off, files && (u.on || u.runSelfTest), why.c_str(),
            files ? why.c_str() : "the community DLSS-G port is not installed (Setup fetches it on RTX 20 and GTX 16 cards)");
    } else {
        // RTX 30: Transfusion's runtime, or the community port (unlock AmpereDlssg) when only that is installed
        const bool portOnly = fam == PUSHCORE_FAMILY_RTX30 && pmport::PortFilesPresent(runtimeDir)
                           && pmu::ReadUnlockMode(pmu::Unlock::AmpereDlssg) != pmu::UnlockMode::Off;
        set(PUSHCORE_CAP_DLSSG, nvidia && rtx, fileExists(runtimeDir / L"nvngx_dlssg.dll") || portOnly, "needs an NVIDIA RTX 20, 30, 40 or 50 card",
            "the DLSS-G files are not installed (nvngx_dlssg.dll)");
    }
    if (nvidia && fam == PUSHCORE_FAMILY_RTX30) {
        // RTX 30: FG Lite is the community port's DLSS-G preset C (unlock AmpereDlssg); offered once the port's self-test
        // passed on this card + driver (Auto's FG Lite tier then runs on the port, pmu::ChooseDlssgRoute)
        const bool files = pmport::PortFilesPresent(runtimeDir);
        const pmu::UnlockDecision u = portDlssgDecision(pmu::Unlock::AmpereDlssg, v, d.DeviceId, d.AdapterLuid, files);
        const std::string why = narrow(u.why);
        veyra::log::info("pushcore", std::format("unlock {}", why));
        set(PUSHCORE_CAP_DLSSG_LITE, pmu::ReadUnlockMode(pmu::Unlock::AmpereDlssg) != pmu::UnlockMode::Off, files && u.on, why.c_str(),
            files ? "RTX 30: FG Lite runs on the community DLSS-G port once its self-test passed (the first DLSS-G videos run it)"
                  : "RTX 30: FG Lite needs the community DLSS-G port (Setup fetches it on RTX 30 cards)");
    } else {
        set(PUSHCORE_CAP_DLSSG_LITE, nvidia && fam == PUSHCORE_FAMILY_RTX50, veyra::ngx::dlssgLiteRuntimePresent(runtimeDir),
            "DLSS-G performance mode runs on RTX 50 (and RTX 30 through the community port)", "the DLSS-G Lite runtime is not installed (dlssg-lite)");
    }
    {   // HelixSR (community): frame generation and HLX FSR 4, each available while its self-test is pending or passed
        const bool fgHw = helixFgGpu(v, fam);
        const bool fgFiles = pmhelix::FgPresent(veyra::runtime::localDataDirectory());
        const pmu::UnlockDecision uf = communityDecision(pmu::Unlock::HelixFg, v, d.DeviceId, d.AdapterLuid, fgFiles, L"HelixSR is not installed (Setup fetches it)");
        const std::string wf = narrow(uf.why);
        set(PUSHCORE_CAP_HELIX_FG, fgHw, fgFiles && (uf.on || uf.runSelfTest), "RTX cards run DLSS-G / VFG instead", fgFiles ? wf.c_str() : "HelixSR is not installed (Setup fetches it)");
        const int hk = hlxFsr4Kind(v, fam);
        const bool srFiles = hlxFsr4Files(hk);
        const pmu::UnlockDecision us = communityDecision(pmu::Unlock::HlxFsr4, v, d.DeviceId, d.AdapterLuid, srFiles, L"HLX FSR 4 is not installed (Setup fetches it)");
        const std::string ws = narrow(us.why);
        set(PUSHCORE_CAP_HLX_FSR4, hk != 0, srFiles && (us.on || us.runSelfTest), "only for RX 5000 and GTX cards (others have AMD's FSR 4 or RTX VSR)",
            srFiles ? ws.c_str() : "HLX FSR 4 is not installed (Setup fetches it)");
        if (fgHw || hk) veyra::log::info("pushcore", std::format("unlock {}; unlock {}", wf, ws));
    }
    std::wstring why;
    const bool pf = veyra::pushflow::runtimeInstalled(rt, &why);
    set(PUSHCORE_CAP_PUSHFLOW, true, pf, "", "the PushFlow files are not installed (runtime\\experimental\\pushflow)");
    set(PUSHCORE_CAP_FSR_FG, true, fsrLoader && fileExists(fsr / L"amd_fidelityfx_framegeneration_dx12.dll"), "",
        "the FidelityFX files are not installed (runtime_local\\amd\\fidelityfx)");
    set(PUSHCORE_CAP_FSR4_FG, amd && fam == PUSHCORE_FAMILY_RDNA4, fsrLoader && fileExists(fsr / L"amd_fidelityfx_framegeneration_dx12.dll"),
        "FSR 4 ML frame generation needs an AMD RX 9000", "the FidelityFX files are not installed (runtime_local\\amd\\fidelityfx)");
    set(PUSHCORE_CAP_AMDFRC, amd || fileExists(system32() / L"amfrt64.dll"), veyra::gfx::AmfFrcBackend::runtimeInstalled(),
        "needs AMD's driver (AMF runtime)", "AMD's AMF runtime is not installed");
    const bool vsrFiles = fileExists(runtimeDir / L"nvngx_vsr.dll");
    const bool gtx16 = nvidia && !rtx && pmu::IsGtx16(v, d.DeviceId, name);
    if (gtx16) {
        // hardware: the card can run it through the unlock (unless switched off); available: files + the unlock is on
        const pmu::UnlockDecision u = gtx16VsrDecision(d, vsrFiles);
        const std::string why = narrow(u.why);
        veyra::log::info("pushcore", std::format("unlock {}", why));
        const bool off = pmu::ReadUnlockMode(pmu::Unlock::Gtx16Vsr) == pmu::UnlockMode::Off;
        set(PUSHCORE_CAP_RTX_VSR, !off, vsrFiles && u.on, why.c_str(), vsrFiles ? why.c_str() : "nvngx_vsr.dll is not installed");
    } else if (amd && pmu::ZludaEligibleFamily(fam)) {
        // G11: RTX VSR on RX 7000 / 9000 through ZLUDA (unlock ZludaVsr): hardware = the family (unless switched off);
        // available = HIP + ZLUDA + nvngx_vsr.dll + the worker, and its self-test passed (or forced on). The RTX VSR
        // bit follows it, so the filter's "RTX VSR" choice and Auto pick it like on NVIDIA (pushcore runs it through
        // ZLUDA, PUSHCORE_SR_METHOD_ZLUDA_VSR); PUSHCORE_CAP_ZLUDA_VSR says which route it is.
        const auto z = pushmpc::zludaVsrState(d, fam, driverVersionOf(d.AdapterLuid), runtimeDir, moduleDirectory());
        const std::string why = narrow(z.decision.why);
        veyra::log::info("pushcore", std::format("unlock {}", why));
        const bool off = z.mode == pmu::UnlockMode::Off;
        const char* filesWhy = !z.elig.files ? z.elig.why.c_str() : why.c_str();
        set(PUSHCORE_CAP_ZLUDA_VSR, !off, z.elig.files && z.decision.on, off ? why.c_str() : z.elig.why.c_str(), filesWhy);
        set(PUSHCORE_CAP_RTX_VSR, !off, z.elig.files && z.decision.on, off ? why.c_str() : "RTX VSR on AMD runs through ZLUDA (RX 7000 / 9000)", filesWhy);
    } else {
        set(PUSHCORE_CAP_RTX_VSR, nvidia && rtx, vsrFiles, "needs an NVIDIA RTX card (GTX 16: unlock Gtx16Vsr after its self-test)", "nvngx_vsr.dll is not installed");
    }
    if (!(amd && pmu::ZludaEligibleFamily(fam)))
        set(PUSHCORE_CAP_ZLUDA_VSR, false, false, "RTX VSR through ZLUDA needs an AMD RX 7000 or RX 9000", "");
    set(PUSHCORE_CAP_VSR_FAMILIES, nvidia && rtx, veyra::pipeline::VfxSrBackend::runtimeAvailable(rt), "needs an NVIDIA RTX card",
        "the Video Effects VideoSuperRes files are not installed");
    set(PUSHCORE_CAP_FSR_SR, true, fsrLoader && fileExists(fsr / L"amd_fidelityfx_upscaler_dx12.dll"), "",
        "the FidelityFX files are not installed (runtime_local\\amd\\fidelityfx)");
    const auto shaders = veyra::runtime::shaderDirectory();
    set(PUSHCORE_CAP_NIS, true, fileExists(shaders / L"NisScalerSdr.dxil") && fileExists(shaders / L"NisColor.dxil"), "", "the NIS shaders are missing");
    // anime upscalers (srMethod PMML): any DirectX 12 GPU through DirectML, TensorRT-RTX on RTX; the default model's files
    {
        const std::string miss = pushmpc::animeSrMissing(PUSHCORE_ANIME_SR_ARTCNN_C4F16, nvidia && rtx);
        set(PUSHCORE_CAP_ANIME_SR, true, miss.empty(), "", miss.c_str());
    }
    set(PUSHCORE_CAP_RTX_HDR, nvidia && rtx, fileExists(runtimeDir / L"nvngx_truehdr.dll"), "needs an NVIDIA RTX card", "nvngx_truehdr.dll is not installed");
    // DLSS 5 Neural Rendering (NR): NVIDIA's original (RTX 50) or the community SF build (RTX 20-50); AMD: lmxxf (RX 9000) or the
    // RedDuke ZLUDA worker (RX 7000)
    if (nvidia) {
        const bool sf = fileExists(runtimeDir / L"nr-ampere" / L"nvngx_dlssnr.dll");
        const bool original = fileExists(runtimeDir / L"nr-original" / L"nvngx_dlssnr.dll");
        const bool hw = rtx;
        const bool files = sf || (original && fam == PUSHCORE_FAMILY_RTX50);
        set(PUSHCORE_CAP_NR, hw, files, "needs an NVIDIA RTX card", fam == PUSHCORE_FAMILY_RTX50 ? "no Neural Rendering runtime installed" :
            "needs the community SF Neural Rendering runtime (nr-ampere) on this card");
        std::snprintf(c.nrRuntime, sizeof(c.nrRuntime), "%s", sf ? "SF 310.9.16 (community)" : original ? "NVIDIA 310.8.0" : "");
    } else if (amd) {
        const auto provider = veyra::pipeline::amdNrProvider(v, name);
        bool files = false;
        const char* missing = "";
        if (provider == veyra::pipeline::AmdNrProvider::RedDukeRdna3) {
            files = veyra::pipeline::Rdna3NrBackend::runtimeAvailable((runtimeDir / L".." / L"amd-nr-rdna3").lexically_normal()) &&
                    veyra::pipeline::Rdna3NrBackend::hipRuntimeAvailable();
            missing = "the RX 7000 Neural Rendering worker (amd-nr-rdna3) or AMD's HIP 7 runtime is missing";
            std::snprintf(c.nrRuntime, sizeof(c.nrRuntime), "RedDuke ZLUDA worker (RX 7000)");
        } else if (provider == veyra::pipeline::AmdNrProvider::LmxxfRdna4) {
            files = fileExists(runtimeDir / L".." / L"amd-nr" / L"LmxxfNrRuntime.dll") &&
                    (fileExists(system32() / L"amdhip64_7.dll") || GetModuleHandleW(L"amdhip64_7.dll"));
            missing = "the RX 9000 Neural Rendering runtime (amd-nr) or AMD's HIP 7 runtime is missing";
            std::snprintf(c.nrRuntime, sizeof(c.nrRuntime), "lmxxf (RX 9000)");
        }
        set(PUSHCORE_CAP_NR, provider != veyra::pipeline::AmdNrProvider::Unsupported, files, "Neural Rendering on AMD needs an RX 7000 or RX 9000", missing);
    } else {
        set(PUSHCORE_CAP_NR, false, false, "Neural Rendering needs an NVIDIA RTX or AMD RX 7000 / 9000 card", "");
    }
    // Intel video methods (PushCoreIntel.cpp): Intel VSR and VPL frame interpolation behind their self-tests (run here once
    // per adapter + driver on an Intel GPU, cached in SelfTest\IntelVsr / VplFi); when available, reason[] carries the
    // measured numbers Auto uses (the cost; VPL's default-on gate)
    {
        const pushmpc::IntelCaps ic = pushmpc::intelCaps(d, driverVersionOf(d.AdapterLuid), true);
        set(PUSHCORE_CAP_IVSR, ic.ivsrHw, ic.ivsrOn, ic.ivsrWhy.c_str(), ic.ivsrWhy.c_str());
        if (ic.ivsrOn) std::snprintf(c.reason[PUSHCORE_CAP_IVSR], sizeof(c.reason[0]), "ms4k=%.2f", ic.ivsrMs4k);
        set(PUSHCORE_CAP_VPL_FI, ic.vplHw, ic.vplOn, ic.vplWhy.c_str(), ic.vplWhy.c_str());
        if (ic.vplOn) std::snprintf(c.reason[PUSHCORE_CAP_VPL_FI], sizeof(c.reason[0]), "%s ms=%.2f psnr=%.2f maxM=%u", ic.vplGate ? "gate passed" : "candidate",
                                    ic.vplMs1080, ic.vplPsnr, ic.vplMaxMultiplier);
    }
}

// pushcore_selfTest PUSHCORE_SELFTEST_ZLUDA_VSR (G11): the ZludaVsr self-test now, waiting for it (Setup, the harness, a
// tester); the same state the capabilities and the open use
pushmpc::selftest::Result testZludaVsr(const pushmpc::selftest::Context& ctx) {
    pushmpc::selftest::Result r;
    if (!ctx.haveAdapter) { r.verdict = "unavailable: no adapter"; return r; }
    const uint32_t fam = familyOf(ctx.adapter.VendorId, ctx.adapter.Description);
    if (ctx.warp || ctx.adapter.VendorId != 0x1002 || !pmu::ZludaEligibleFamily(fam)) { r.verdict = "unavailable: needs an AMD RX 7000 / 9000"; return r; }
    const auto z = pushmpc::zludaVsrState(ctx.adapter, fam, driverVersionOf(ctx.adapter.AdapterLuid), veyra::runtime::localRuntimeDirectory(), moduleDirectory());
    std::string why;
    const int v = pushmpc::zludaVsrSelfTestNow(z, 120000, why);
    r.pass = v == 1;
    r.verdict = v == 1 ? "pass; " + why : v == 0 ? "fail: " + why : "unavailable: " + why;
    return r;
}
const pushmpc::selftest::Registrar kZludaVsrSelfTest({PUSHCORE_SELFTEST_ZLUDA_VSR, "zludavsr", PUSHCORE_FEATURE_ZLUDA_VSR, &testZludaVsr});
// pushcore_selfTest PUSHCORE_SELFTEST_ANIME_SR (256): the default anime upscaler (ArtCNN C4F16) on this adapter's backend
// (TensorRT-RTX on RTX, else DirectML / CPU), pushmpc::animeSrSelfTest
pushmpc::selftest::Result testAnimeSr(const pushmpc::selftest::Context& ctx) {
    pushmpc::selftest::Result r;
    const bool rtx = ctx.haveAdapter && !ctx.warp && ctx.adapter.VendorId == 0x10DE && rtxFamily(familyOf(ctx.adapter.VendorId, ctx.adapter.Description));
    std::string why;
    const bool ok = pushmpc::animeSrSelfTest(PUSHCORE_ANIME_SR_ARTCNN_C4F16, rtx, &why);
    r.pass = ok;
    r.verdict = ok ? "pass; " + why : (pushmpc::animeSrMissing(PUSHCORE_ANIME_SR_ARTCNN_C4F16, rtx).empty() ? "fail: " : "unavailable: ") + why;
    return r;
}
const pushmpc::selftest::Registrar kAnimeSrSelfTest({PUSHCORE_SELFTEST_ANIME_SR, "animesr", PUSHCORE_FEATURE_ANIME_SR, &testAnimeSr});
}  // namespace

// RTX 30 VFG (VfgAmpereCompat) compiles its retargeted kernels from PTX; CUDA's default compute cache cannot hold them,
// so every session would recompile and stall (PushFPS sets the same in its main()). pushcore runs inside MPC-HC, so it
// sets it for the process when it is loaded, before anything here initialises CUDA, and never replaces a value the
// user set. UNTESTED on an RTX 30 (no card here).
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        wchar_t value[64]{};
        if (GetEnvironmentVariableW(L"CUDA_CACHE_MAXSIZE", value, 64) == 0) {
            SetEnvironmentVariableW(L"CUDA_CACHE_MAXSIZE", L"4294967296");
            _wputenv_s(L"CUDA_CACHE_MAXSIZE", L"4294967296");   // this CRT's copy too
        }
    }
    return TRUE;
}

struct PushCore {
    // ---- F-T1 diagnostics: the step a reload / close / open is in (pushcore_debugPhase; each change is logged) ----
    std::atomic<const char*> phase{ "idle" };
    std::atomic<int64_t> phaseAt{ 0 };   // Clock ticks
    void setPhase(const char* p) {
        phase.store(p);
        phaseAt.store(Clock::now().time_since_epoch().count());
        veyra::log::info("pushcore", std::format("phase: {}", p));
    }
    double phaseMs() const { return std::chrono::duration<double, std::milli>(Clock::now() - Clock::time_point(Clock::duration(phaseAt.load()))).count(); }
    // gGraphLock with the waiting and holding steps marked, and this instance recorded as the holder
    struct GraphHold {
        PushCore* core;
        std::unique_lock<std::mutex> lk;
        GraphHold(PushCore* c, const char* waiting, const char* held) : core(c) {
            c->setPhase(waiting);
            lk = std::unique_lock<std::mutex>(gGraphLock);
            { std::lock_guard<std::mutex> h(gGraphHolderLock); gGraphHolder = c; }
            c->setPhase(held);
        }
        ~GraphHold() { std::lock_guard<std::mutex> h(gGraphHolderLock); if (gGraphHolder == core) gGraphHolder = nullptr; }   // before lk unlocks
    };
    // ---- configuration ----
    PushCoreStreamInfo stream{};
    std::wstring dataDir, runtimeDir;
    int cfgSr = -1, cfgFg = -1, cfgMultiplier = -1, cfgVfgQuality = -1;
    uint32_t flags = 0;
    // ABI 3: PushMPC's own settings (absent = the PushFPS chain session in dataDir)
    bool haveSettings = false;
    PushCoreSettings settings{};
    // PushMPC 0.6: the frame generation method that is tried now (the fallback chain moves it), what runs, why
    uint32_t tryFg = PUSHCORE_FG_VFG, tryMultiplierCap = PUSHCORE_MAX_MULTIPLIER;
    uint32_t runFg = PUSHCORE_FG_NONE, runSr = PUSHCORE_SR_METHOD_RTX;
    // anime upscaler (PUSHCORE_FEATURE_ANIME_SR): the running one; failed = not available / stopped: RTX VSR or FSR until reopen
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
    std::shared_ptr<pushmpc::AnimeSr> animeSr;
#endif
    bool animeSrFailed = false;
    uint32_t builtAnimeSr = ~0u;
    bool fgFellBack = false, cutGuardOn = false;
    uint64_t cutBase = 0;                    // cuts of graphs torn down (the guard's count restarts with each graph)
    std::atomic<uint64_t> cutsSeen{0};       // cuts the guard held so far (PushCoreStats.cutGuardCuts)
    std::atomic<uint32_t> subtitleState{0}, subtitlePixels{0};   // PushFPS Subtitle Hold (PushCoreStats), read on the submit thread
    std::atomic<bool> srPlain{false};   // route C: the graph's RTX VSR fell to the plain resize (EnhanceGraph::pushMpcSrPlain), per frame
    uint32_t subtitlePoll = 0;
    // Subtitle Hold Auto (settings.subtitleHold == 2): the pass detects on every frame, composes only while burned-in
    // text is found (gate below); counters of consecutive polls above / below the thresholds
    bool subAutoInit = false, subCompose = false;
    bool signsOn = false, signsCompose = false;       // anime round 5: the sign hold (the subtitle pass over the whole picture)
    bool lineNvofOn = false, lineNvofCompose = true;  // anime round 5: NVOF FG line-art protection (PushMpcLinePass)
    uint32_t subOnRun = 0, subOffRun = 0;
    // Live HUD Lock (settings.hudLock; PushCoreStats.hudLock*), read on the submit thread. Auto (2): the lock learns and
    // counts on every real frame and composes only while a static overlay over a moving picture is found (gate below)
    std::atomic<uint32_t> hudState{0}, hudPixels{0}, hudMoving{0};
    uint32_t hudPoll = 0, hudOnRun = 0, hudOffRun = 0;
    bool hudAutoInit = false, hudCompose = false;
    std::string fgNote;
    uint32_t family = PUSHCORE_FAMILY_UNKNOWN;
    // ---- Intel video methods (PushCoreIntel.h): a D3D11 device beside the graph on the same adapter (the bridge),
    // Intel VSR on it before the graph (the graph then takes the upscaled frame, its own upscaler off), Intel VPL frame
    // interpolation on it after the graph (graph frame generation off)
    pushmpc::D3D11Bridge bridge;
    ComPtr<ID3D11Fence> fence11inBridge, fence12inBridge;   // pushcore's two fences as the bridge device sees them
    pushmpc::IntelVsrStage ivsr;
    bool ivsrOn = false; uint32_t ivsrW = 0, ivsrH = 0, ivsrFallback = PUSHCORE_SR_METHOD_FSR;
    std::string ivsrNote;
    pushmpc::VplEgress vpl;
    bool vplWanted = false, vplOn = false; uint32_t vplWant = 2;
    int64_t lastRealPts = 0;              // VPL: the previous real frame's time (the generated frames' timestamps)
    bool ensureBridge(std::string& why) {
        if (bridge.ready()) return true;
        if (!bridge.init(ctx.device(), ctx.adapter().luid, why)) return false;
        if (!bridge.importFence11(fence11.Get(), fence11inBridge, why) || !bridge.importFence12(fence12.Get(), fence12inBridge, why)) { bridge.reset(); return false; }
        veyra::log::info("pushcore", "D3D11 bridge device ready on " + narrow(bridge.adapterName()));
        return true;
    }
    // G11: RTX VSR through ZLUDA on RX 7000 / 9000 (decided at open; zludaFailed = it did not start or stopped in this
    // instance: FSR from then on)
    std::optional<pushmpc::ZludaVsrState> zvsr;
    bool zludaFailed = false;
    std::shared_ptr<pushmpc::ZludaVsrSr> zludaSr;

    // ---- D3D11 side (borrowed device, our objects) ----
    ComPtr<ID3D11Device> d11;
    ComPtr<ID3D11Device1> d11_1;
    ComPtr<ID3D11Device5> d11_5;
    ComPtr<ID3D11DeviceContext> imm;
    ComPtr<ID3D11DeviceContext4> imm4;
    ComPtr<ID3D11Fence> fence11;          // D3D11 signals (ingress copy done, presentation done)
    ComPtr<ID3D11Fence> fence12in11;      // D3D12 signals (ingress consumed, outputs ready)
    uint64_t value11 = 0;                 // last value signalled on fence11
    ID3D11DeviceContext* lastPresentCtx = nullptr;
    ComPtr<ID3D11DeviceContext4> lastPresentCtx4;

    // ---- D3D12 side ----
    veyra::gfx::D3D12DeviceContext ctx;
    veyra::gfx::CommandSlotRing ring;
    veyra::ngx::NgxCoreCache ownCache;     // used when the shared cache is taken (or warm cache is off)
    veyra::ngx::NgxCoreCache* cache = nullptr;
    bool sharedCache = false;
    bool deviceLost = false;
    std::unique_ptr<veyra::pipeline::EnhanceGraph> graph;
    veyra::pipeline::EnhanceGraphDesc gd;
    veyra::engine::PlayerOptions options;
    ComPtr<ID3D12Fence> fence11in12;      // fence11 opened in D3D12
    ComPtr<ID3D12Fence> fence12;          // D3D12 signals on the graph queue
    uint64_t value12 = 0;
    HANDLE waitEvent = nullptr;
    HANDLE readEvent = nullptr;           // round 7: the test reads' CPU wait on fence11 (testRead)
    uint32_t multiplier = 1;              // outputs per source frame (what the renderer paces by)
    uint32_t graphMultiplier = 1;         // the graph's built multiplier (> multiplier only with held-frame re-timing)
    uint32_t retimeK = 0;                 // buildFromPushMpc: multiplier when the graph is built larger for re-timing
    pushmpc::eabi::Resolved eabi;         // buildFromPushMpc: the E-ABI values of this graph (mask 0 = none applied)
    bool fg = false;
    bool hdrIn = false, hdrOut = false;
    bool hdrHint = false, hdrCurveOn = false;
    DXGI_HDR_METADATA_HDR10 hdrMeta{};

    // ---- FG admission (PushFPS EngineController admitFg for a file, simplified: see admit()) ----
    struct Inflight { double finishMs; uint64_t fenceValue; };
    std::deque<Inflight> inflight;          // predicted GPU finish of submitted source frames (host ms)
    struct CostWindow {                     // measured GPU ms of the last 20 s (older samples describe another load)
        std::deque<std::pair<Clock::time_point, double>> v;
        void push(double ms) { if (ms > 0 && std::isfinite(ms)) { v.emplace_back(Clock::now(), ms); if (v.size() > 64) v.pop_front(); } }
        size_t keep = 0;                    // never age below this many samples (the last known cost stays usable)
        void age() { const auto cut = Clock::now() - std::chrono::seconds(20); while (v.size() > keep && v.front().first < cut) v.pop_front(); }
        void dropOlderThan(std::chrono::seconds s) { const auto cut = Clock::now() - s; while (!v.empty() && v.front().first < cut) v.pop_front(); }
        size_t size() { age(); return v.size(); }
        void clear() { v.clear(); }
        double q75() { return pct(0.75); }   // admission cost (p75; p90 kept 1.0x in 2X groups after load spikes)
        double p50() { return pct(0.5); }    // queue prediction
        std::pair<double, uint32_t> recentP50(std::chrono::milliseconds span) {   // median of the samples in the last `span`
            const auto cut = Clock::now() - span;
            std::vector<double> x;
            for (auto& e : v) if (e.first >= cut) x.push_back(e.second);
            if (x.empty()) return {-1.0, 0u};
            std::nth_element(x.begin(), x.begin() + x.size() / 2, x.end());
            return {x[x.size() / 2], uint32_t(x.size())};
        }
        double recentPct(std::chrono::milliseconds span, double q) {   // the q quantile of the samples in the last `span` (pct's rule)
            const auto cut = Clock::now() - span;
            std::vector<double> x;
            for (auto& e : v) if (e.first >= cut) x.push_back(e.second);
            if (x.empty()) return -1.0;
            const size_t k = std::min(x.size() - 1, size_t(std::max(1.0, std::ceil(q * x.size()))) - 1);
            std::nth_element(x.begin(), x.begin() + k, x.end());
            return x[k];
        }
        double pct(double q) {
            age();
            if (v.empty()) return -1;
            std::vector<double> x; x.reserve(v.size());
            for (auto& e : v) x.push_back(e.second);
            const size_t k = std::min(x.size() - 1, size_t(std::max(1.0, std::ceil(q * x.size()))) - 1);
            std::nth_element(x.begin(), x.begin() + k, x.end());
            return x[k];
        }
    };
    CostWindow costFull, costReduced, costFirst, costFirstBatch; // graph span (full/reduced groups), FG1, FG batch
    CostWindow costFast;                    // P477: graph span of fast-model pairs (code 5), never in costFull
    void initCostWindows() { costFull.keep = costFirst.keep = costFirstBatch.keep = costFast.keep = 8; costReduced.keep = 4; }
    std::map<uint64_t, int> decisionOf;     // graph source frame id -> 0 full, 1 reduced, 2 none, 3 reset seed, 4 cold (P71), 5 fast model (P477)
    pushmpc::ColdGroups coldGroups;         // P71 (cold_groups.h): the groups right after a flush / reload / first frame
    uint64_t coldGroupsKept = 0;            // their timings kept out of the cost windows and the hosts' timings (per graph)
    std::map<uint64_t, uint32_t> gapOf;     // graph source frame id -> source frames its pair spans (re-timed > 1)

    // ---- round 19 (HeldFrames.h SourceRing): the source of the last frames while the deband applies (the tests read it) ----
    pushmpc::held::SourceRing srcRing;
    ComPtr<ID3D11Texture2D> srcTex[pushmpc::held::SourceRing::kSize];
    UINT srcW = 0, srcH = 0; DXGI_FORMAT srcFmt = DXGI_FORMAT_UNKNOWN;
    // keeps `src` (the decoder's slice, before the deband) as frame seq's test input
    void keepSource(ID3D11Texture2D* src, UINT sub, uint64_t seq) {
        if (srcW != inW || srcH != inH || srcFmt != inFormat || !srcTex[0]) {
            for (auto& t : srcTex) t.Reset();
            srcRing.Reset();
            D3D11_TEXTURE2D_DESC d{};
            d.Width = inW; d.Height = inH; d.MipLevels = 1; d.ArraySize = 1;
            d.Format = inFormat == DXGI_FORMAT_P016 ? DXGI_FORMAT_P010 : inFormat;
            d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            for (auto& t : srcTex) if (FAILED(d11->CreateTexture2D(&d, nullptr, &t))) { for (auto& u : srcTex) u.Reset(); return; }
            srcW = inW; srcH = inH; srcFmt = inFormat;
            veyra::log::info("pushcore", std::format("held-frame test: it reads the source while the deband applies ({} source copies {}x{})", pushmpc::held::SourceRing::kSize, inW, inH));
        }
        const int i = srcRing.Put(seq);
        imm->CopySubresourceRegion(srcTex[i].Get(), 0, 0, 0, 0, src, sub, nullptr);
    }
    // the picture the tests read for frame seq (ingress slot `slot`): its source copy when it was debanded, else the slot
    ID3D11Texture2D* testTex(uint64_t seq, int slot) {
        const int i = srcRing.Find(seq);
        return i >= 0 && srcTex[i] ? srcTex[i].Get() : inSlots[slot].tex.Get();
    }
    // ---- ingress ring ----
    static constexpr uint32_t kIngressSlots = 17;   // held-frame re-timing keeps up to kMaxQueued frames ahead of the graph and d0 behind it (12 + 3 + 2; 14 before the cascade)
    struct InSlot { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D12Resource> res; uint64_t freeValue = 0; ComPtr<ID3D11Texture2D> br; /* on the bridge (Intel VSR) */ };
    InSlot inSlots[kIngressSlots];
    uint32_t inW = 0, inH = 0; DXGI_FORMAT inFormat = DXGI_FORMAT_UNKNOWN;
    uint64_t inIndex = 0;
    // ---- deband (PushMPC's own pass on the source, PushCoreDeband.h) ----
    pushmpc::Deband deband;
    bool debandEligible = false;           // 8-bit SDR stream and the pass initialised on this device
    int debandLogged = -1;                 // last state logged (on/off/strength), to log changes only
    bool debandWanted() const { return debandEligible && haveSettings && settings.deband != 0; }
    // ---- TEST ONLY (P384, PUSHMPC_TEST_GRAIN_METER=1, grain_meter_capture.h): the grain meter's tile capture ----
    // The 16 tiles of the source frames of up to 4 triplets per shot are copied (the caller's slice, before the deband) into
    // one of 3 staging textures (P533; was 2) (3 slots of 4 x 4 tiles stacked: 2048 x 6144, the source's format) and read back with
    // DO_NOT_WAIT from 2 submits after the triplet's last copy on. P386: the mapped staging goes to the meter's worker thread
    // (grain_meter.h), which checksums and converts it, releases it (unmapped here on a later submit) and runs the meter maths.
    struct GmStage { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11Texture2D> dtex; ComPtr<ID3D11ShaderResourceView> dsrv; /* P515 TEST ONLY: GPU meter align source (DEFAULT, luma SRV) */ int state = 0; /* 0 free, 1 filling, 2 waiting, 3 mapped (worker reading) */ uint64_t shot = 0; int triplet = -1; uint64_t lastCopy = 0; int misses = 0;
                     std::shared_ptr<pushmpc::grainmeter::TripFlows> flows; /* P520 TEST ONLY: this triplet's GPU flows for the worker */ Clock::time_point t0{}; /* P520: its shot's first frame */
                     int feedEnt = -1; /* P532 TEST ONLY: the GPU meter feed ring entry whose flows this staging waits for (-1 none) */
                     std::atomic<int> released{0}; GmStage() = default; GmStage& operator=(GmStage&&) = delete; };
    uint64_t gmFullKey = ~0ull, gmFullWaits = 0;   // P545 TEST ONLY: the last triplet logged as waiting for a worker slot; how many waited
    // P548 TEST ONLY: PUSHMPC_TEST_GRAIN_WORKER_REFUSE=1: the first Submit attempt of each triplet is treated as refused (Submit not called), so the
    // P545 worker-full path (the staging waits in state 2 with its flows) runs once per triplet. Unset: no change.
    std::vector<uint64_t> gmRefused;
    bool gmRefuseOnce(uint64_t shot, uint64_t triplet) {
        static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GRAIN_WORKER_REFUSE")); if (!on) return false;
        const uint64_t k = (shot << 8) | (triplet & 0xff); if (std::find(gmRefused.begin(), gmRefused.end(), k) != gmRefused.end()) return false;
        gmRefused.push_back(k); veyra::log::info("pushcore", std::format("TEST ONLY grain meter: shot {} triplet {}: forced worker refusal (WORKER_REFUSE)", shot, triplet)); return true;
    }
    GmStage gmStage[3];   // P533: 3 (was 2): with the never-wait GPU feed a staging waits for its flows; at a real submit rate 2 skipped triplets (P533 PGSN)
    DXGI_FORMAT gmFormat = DXGI_FORMAT_UNKNOWN; uint32_t gmW = 0, gmH = 0; bool gmSd = false;   // P833g: gmSd = the stagings hold SD triplets (W x 3H, full picture per slot)
    pushmpc::grainmeter::ShotClock gmClock;   // reset at open and close (the first shot of a stream is shot 1)
    pushmpc::grainmeter::CutDedupe gmDedupe;   // P530 TEST ONLY: one cut seen by the guard and the merge flag starts one shot (reset with gmClock)
    uint64_t gmMergeCuts = 0;   // P528 TEST ONLY: cuts the merge's GPU cut flag found (w0 side, read back never-wait); monotonic, fed into gmClock with cutsSeen
    Clock::time_point gmShotT0{};   // P520: the current shot's first frame (the worker's time-to-table lines)
    std::unique_ptr<pushmpc::grainmeter::Worker> gmWorker;   // created at the first read-back
    uint64_t gmCuts = 0, gmSubmits = 0, gmSkipped = 0, gmRead = 0; bool gmBroken = false;
    // P537 TEST ONLY: wall split of submit() for the call that records a GPU meter feed and the 4 after it (set by gmAFeed)
    int gmTsWatch = 0; uint64_t gmTsRec = 0, gmTsCall = 0; Clock::time_point gmTsCap0{}, gmTsCap1{}, gmTsPf0{}, gmTsRet{};
    // P541 TEST ONLY: one end-state line per capture triplet (to-the-worker | dropped-shot-ended | skipped-no-staging | skipped-worker-full |
    // released-at-shot-end | released-at-discontinuity | released-after-N | released-at-teardown); N = PUSHMPC_TEST_GRAIN_METER_RELEASE_N (default 24)
    uint64_t gmEnds = 0;
    void gmEndState(uint64_t shot, int triplet, const std::string& st) { ++gmEnds;
        veyra::log::info("pushcore", std::format("TEST ONLY grain meter end state: shot {} triplet {}: {} (at submit {}, {} end states)", shot, triplet, st, gmSubmits, gmEnds)); }
    static uint64_t gmReleaseN() { static const uint64_t n = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_METER_RELEASE_N"); const int v = e ? std::atoi(e) : 24; return uint64_t(v > 0 ? v : 24); }(); return n; }
    void gmResetStages() {   // the worker first (it may read a mapped staging), then unmap and drop the textures
        for (auto& g : gmStage) if (g.tex && (g.state == 1 || g.state == 2))   // P541 TEST ONLY
            gmEndState(g.shot, g.triplet, std::format("released-at-teardown (staging state {}, feed entry {}, {} submit(s) after its last copy)", g.state, g.feedEnt, gmSubmits - g.lastCopy));
        gmWorker.reset();
        gmAFeedReset();   // P532: the feed ring (joins an unpack thread, unmaps)
        for (auto& g : gmStage) { g.feedEnt = -1; if (g.state == 3 && g.tex) imm->Unmap(g.tex.Get(), 0); g.tex.Reset(); g.dtex.Reset(); g.dsrv.Reset(); g.state = 0; g.shot = 0; g.triplet = -1; g.lastCopy = 0; g.misses = 0; g.released.store(0); g.flows.reset(); }
    }
    void grainMeterCapture(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint32_t submitFlags) {
        namespace gm = pushmpc::grainmeter;
        if (sd.Format != DXGI_FORMAT_NV12 && sd.Format != DXGI_FORMAT_P010) return;   // luma = the first plane, 1 or 2 bytes a sample
        // the visible picture (the decoder's texture may be padded, e.g. 2176 rows for 2160): the stream's size, before the driver's VSR
        const int vw = int(std::min<uint32_t>(sd.Width, qvsr.active() ? qvsrSrcW : stream.width)), vh = int(std::min<uint32_t>(sd.Height, qvsr.active() ? qvsrSrcH : stream.height));
        ++gmSubmits;
        // the shot: the first frame, a discontinuity or a cut the guard counted (it counts a few frames late)
        // P528: + the merge cut flag (counted once, on the w0 side). P530: deduped (a cut both sources saw within 8 submits counts once)
        const uint64_t guardNow = cutsSeen.load(std::memory_order_relaxed); uint64_t absorbed = 0;
        const uint64_t cuts = gmDedupe.Next(guardNow, gmMergeCuts, (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0, &absorbed);
        if (absorbed) veyra::log::info("pushcore", std::format("TEST ONLY grain meter: {} cut(s) absorbed (guard and merge flag within {} submits) | guard {} merge {} effective {} absorbed total {}",
            absorbed, pushmpc::grainmeter::CutDedupe::N, guardNow, gmMergeCuts, cuts, gmDedupe.absorbed));
        bool newShot = false;
        const uint64_t k = gmClock.Next((submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0, cuts, &newShot);
        if (newShot) { gmShotT0 = Clock::now(); const bool disc = (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0;
            for (auto& g : gmStage) if (g.state == 1) { gmEndState(g.shot, g.triplet, disc ? "released-at-discontinuity (cut short)" : "released-at-shot-end (cut short)"); g.state = 0; g.flows.reset(); }   // a triplet cut short is dropped
            std::string w; for (const auto& g : gmStage) if (g.state == 2 || g.state == 3) w += std::format(" staging {}:{}/{}", g.state, g.shot, g.triplet);   // P541 TEST ONLY
            for (int i = 0; i < kGmAFeedRing; ++i) if (gmAF[i].state) w += std::format(" feed {}:{}/{}", gmAF[i].state, gmAF[i].shot, gmAF[i].triplet);
            veyra::log::info("pushcore", std::format("TEST ONLY grain meter: shot {} starts at submit {}; still waiting (state:shot/triplet):{}", gmClock.shot, gmSubmits, w.empty() ? " none" : w)); }
        gmm.epConsumed = gmm.epSeen;   // P529: the next merge's levels belong to this cut count (merge runs before capture in a submit)
        const uint64_t gmShot = gmClock.shot;
        // stagings the worker has taken: unmap
        for (auto& g : gmStage) if (g.state == 3 && g.released.load(std::memory_order_acquire)) { imm->Unmap(g.tex.Get(), 0); g.state = 0; }
        // P532 TEST ONLY: the GPU meter feed ring (never-wait maps; flows attached to their staging when ready; a shot that ended first drops the triplet)
        if (gpuMeterFlowsFeed()) gmAFeedPoll(gmShot);
        if (mcTiles()) (void)mcPoll(mcT, false);   // P790g TEST ONLY: the tile-local (c) ring (DO_NOT_WAIT), every submit
        // the read-backs (before this frame's copy: never the staging being filled)
        for (auto& g : gmStage) {
            if (g.state != 2 || gmSubmits < g.lastCopy + 2) continue;
            if (g.feedEnt >= 0) continue;   // P532: its GPU flows are not read back yet
            if (gmSubmits >= g.lastCopy + 2 * gmReleaseN()) {   // P541 TEST ONLY: never read back (map never ready or held by the in-order rule): released
                gmEndState(g.shot, g.triplet, std::format("released-after-N (staging not read back {} submit(s) after its last copy, {} not ready; N {})", gmSubmits - g.lastCopy, g.misses, 2 * gmReleaseN()));
                g.state = 0; g.flows.reset(); ++gmSkipped; continue; }
            if (gpuMeterFlowsFeed()) { bool lower = false; for (const auto& c : gmStage) if (&c != &g && c.state == 2 && c.shot == g.shot && c.triplet < g.triplet) lower = true;
                if (lower) continue; }   // P532: with the feed on, triplets of a shot go to the worker in order
            D3D11_MAPPED_SUBRESOURCE m{};
            const HRESULT hr = imm->Map(g.tex.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) { ++g.misses; continue; }
            if (FAILED(hr)) { veyra::log::warn("pushcore", std::format("TEST ONLY grain meter: Map failed 0x{:08x}, capture off", uint32_t(hr))); gmBroken = true; g.state = 0;
                gmEndState(g.shot, g.triplet, std::format("capture-off (Map failed 0x{:08x})", uint32_t(hr))); return; }   // P545: the end-state line on this branch too
            if (!gmWorker) gmWorker = std::make_unique<gm::Worker>([](const std::string& l) { veyra::log::info("pushcore", l); },
                                                                   [] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST); });
            g.released.store(0);
            const bool hadFlows = g.flows != nullptr;   // P541 TEST ONLY
            const gm::Sample gmFmt = gmFormat == DXGI_FORMAT_P010 ? gm::Sample::P010 : gm::Sample::NV12;
            if (gmRefuseOnce(uint64_t(g.shot), uint64_t(g.triplet)) || !(gmSd   // P833g: SD stagings (W x 3H, stride H) go to SubmitSdRaw
                    ? gmWorker->SubmitSdRaw(g.shot, g.triplet, static_cast<const uint8_t*>(m.pData), m.RowPitch, gmFmt, int(gmW), int(gmH), &g.released, g.t0)
                    : gmWorker->Submit(g.shot, g.triplet, static_cast<const uint8_t*>(m.pData), m.RowPitch, gmFmt, &g.released,
                                  g.flows, g.t0))) {   // P545: flows passed as a copy (a refused Submit drops its copy, the staging keeps its own)
                // P545 TEST ONLY: the worker has 4 triplets waiting: the staging stays waiting (state 2, never-wait) with its flows and is handed over
                // when the worker frees a slot; bounded by the release-after-N guard above (was: dropped as skipped-worker-full)
                imm->Unmap(g.tex.Get(), 0); ++g.misses;
                const uint64_t key = (g.shot << 8) | uint64_t(g.triplet & 0xff);
                if (gmFullKey != key) { gmFullKey = key; ++gmFullWaits;
                    veyra::log::info("pushcore", std::format("TEST ONLY grain meter: shot {} triplet {}: the worker has {} triplets waiting; the staging waits (state 2) for a free slot, {} wait(s) so far", g.shot, g.triplet, gmSd ? gm::kSdTriplets : 4, gmFullWaits)); }
                continue;
            }
            g.flows.reset();
            ++gmRead;
            veyra::log::info("pushcore", std::format("TEST ONLY grain meter: shot {} triplet {} (frames {}-{} since the shot start) read back {} submit(s) after its last copy ({} not ready), {} read, {} skipped; to the worker",
                g.shot, g.triplet, (gmSd ? gm::SdCentre(g.triplet) : gm::kCentre[g.triplet]) - 1, (gmSd ? gm::SdCentre(g.triplet) : gm::kCentre[g.triplet]) + 1, gmSubmits - g.lastCopy, g.misses, gmRead, gmSkipped));
            g.state = 3;
            gmEndState(g.shot, g.triplet, hadFlows ? "to-the-worker (GPU flows attached)" : "to-the-worker (no GPU flows: CPU path)");
            // P502 TEST ONLY: PUSHMPC_TEST_GRAIN_METER_SYNC_MS=N: the submit waits up to N ms until the worker has measured every triplet
            // handed over (so the next capture finds a free staging and the shot's table exists from the next submit on). Unset: no wait.
            static const int syncMs = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_METER_SYNC_MS"); return e ? std::max(0, std::atoi(e)) : 0; }();
            if (syncMs > 0) {
                const auto t0 = Clock::now();
                const bool idle = gmWorker->WaitIdleFor(std::chrono::milliseconds(syncMs));
                veyra::log::info("pushcore", std::format("TEST ONLY grain meter: sync wait {} after {} ms (shot {} triplet {})", idle ? "done" : "timed out",
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count(), g.shot, g.triplet));
            }
        }
        int t = -1;
        const bool sdNow = gm::IsSd(vw, vh);   // P833g (SD R3a): tested BEFORE the tile path (720x576 passes TileOrigin); SD = 14 triplets, frames 3..44
        const int slot = sdNow ? gm::SdSlotOf(k, t) : gm::SlotOf(k, t);
        if (slot < 0) return;
        int x = 0, y = 0;
        if (sdNow) { if ((vw | vh) & 1) return; }   // NV12 / P010 copies need an even box and an even slot row: odd SD sizes are not captured
        else if (!gm::TileOrigin(vw, vh, 0, x, y)) return;   // under 512 in a dimension: no capture
        if (sd.Format != gmFormat || uint32_t(vw) != gmW || uint32_t(vh) != gmH) {   // a new stream format: new staging textures
            gmResetStages();
            gmFormat = sd.Format; gmW = uint32_t(vw); gmH = uint32_t(vh); gmSd = sdNow;
            D3D11_TEXTURE2D_DESC d{};
            d.Width = gm::kGrid * gm::kTile; d.Height = gm::kSlots * gm::kGrid * gm::kTile; d.MipLevels = 1; d.ArraySize = 1; d.Format = sd.Format;
            if (sdNow) { d.Width = UINT(vw); d.Height = UINT(gm::kSlots * vh); }   // P833g: SD staging W x 3H, slot s at row SdSlotRow(s, H)
            d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            for (auto& g : gmStage) if (FAILED(d11->CreateTexture2D(&d, nullptr, &g.tex))) {
                veyra::log::warn("pushcore", std::format("TEST ONLY grain meter: no staging texture for format {}, capture off", int(sd.Format))); gmBroken = true; return;
            }
            if (!sdNow && gpuMeterAlignTest()) {   // P515 TEST ONLY: the same stacked tiles (P833g: tile path only) in a DEFAULT texture with a luma SRV (R16_UINT for P010, R8_UINT for NV12)
                d.Usage = D3D11_USAGE_DEFAULT; d.CPUAccessFlags = 0; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = sd.Format == DXGI_FORMAT_P010 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R8_UINT; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;
                for (auto& g : gmStage) if (FAILED(d11->CreateTexture2D(&d, nullptr, &g.dtex)) || FAILED(d11->CreateShaderResourceView(g.dtex.Get(), &rv, &g.dsrv))) {
                    veyra::log::warn("pushcore", "TEST ONLY GPU meter align: no DEFAULT capture texture, the CPU meter align stays"); g.dtex.Reset(); g.dsrv.Reset(); }
            }
            if (sdNow) veyra::log::info("pushcore", std::format("TEST ONLY grain meter capture on (SD, P833g): {}x{} (texture {}x{}) format {}, the full picture per slot, staging {}x{} (slot s at row s x {}); "
                "the active rect is found on the worker over each triplet; {} triplets at frames {}-{} ... {}-{} of each shot, {} staging textures",
                vw, vh, sd.Width, sd.Height, int(sd.Format), vw, gm::kSlots * vh, vh, gm::kSdTriplets, gm::SdCentre(0) - 1, gm::SdCentre(0) + 1,
                gm::SdCentre(gm::kSdTriplets - 1) - 1, gm::SdCentre(gm::kSdTriplets - 1) + 1, std::size(gmStage)));
            std::string at;
            if (!sdNow) for (int j = 0; j < gm::kTiles; ++j) { gm::TileOrigin(vw, vh, j, x, y); at += std::format(" ({},{})", x, y); }
            if (!sdNow) veyra::log::info("pushcore", std::format("TEST ONLY grain meter capture on: {}x{} (texture {}x{}) format {}, 16 tiles 512x512 at (x,y){}; triplets at frames 3-5, 9-11, 15-17, 21-23 of each shot, {} staging textures",
                vw, vh, sd.Width, sd.Height, int(sd.Format), at, std::size(gmStage)));
            if (!sdNow && gpuMeterAlignTest() && gmAInit()) veyra::log::info("pushcore", std::format("TEST ONLY GPU meter align: the double align set is ready (RC {} RF {}); the GPU vs CPU meter align gate (P516..P518) runs on the first N triplets",
                pushmpc::grainmeter::ref::fe::kMeterRC, pushmpc::grainmeter::ref::fe::kMeterRF));
        }
        GmStage* g = nullptr;
        if (slot == 0) {
            for (auto& c : gmStage) if (c.state == 0) { g = &c; break; }
            if (!g) { ++gmSkipped;   // P537 TEST ONLY: this path was silent (only the counter)
                std::string ss; for (const auto& c : gmStage) ss += std::format(" {}:{}/{}", c.state, c.shot, c.triplet);
                veyra::log::info("pushcore", std::format("TEST ONLY grain meter: shot {} triplet {} skipped (no free capture staging; state/shot/triplet:{}) at submit {}, {} skipped", gmShot, t, ss, gmSubmits, gmSkipped));
                gmEndState(gmShot, t, "skipped-no-staging");
                return; }
            g->state = 1; g->shot = gmShot; g->triplet = t; g->misses = 0; g->flows.reset(); g->t0 = gmShotT0;
        } else {
            for (auto& c : gmStage) if (c.state == 1 && c.shot == gmShot && c.triplet == t) { g = &c; break; }
            if (!g) return;   // its first frame found no free staging (skipped)
        }
        if (sdNow) {   // P833g (SD R3a): one copy of the full SD picture per slot, at row SdSlotRow(slot, H) (the worker crops it to the triplet's active rect)
            const D3D11_BOX box{ 0, 0, 0, UINT(vw), UINT(vh), 1 };
            imm->CopySubresourceRegion(g->tex.Get(), 0, 0, UINT(gm::SdSlotRow(slot, vh)), 0, src, srcSub, &box);
        }
        else for (int j = 0; j < gm::kTiles; ++j) {
            gm::TileOrigin(vw, vh, j, x, y);
            const D3D11_BOX box{ UINT(x), UINT(y), 0, UINT(x + gm::kTile), UINT(y + gm::kTile), 1 };
            imm->CopySubresourceRegion(g->tex.Get(), 0, UINT((j % gm::kGrid) * gm::kTile), UINT(slot * 2048 + (j / gm::kGrid) * gm::kTile), 0, src, srcSub, &box);
            if (g->dtex) imm->CopySubresourceRegion(g->dtex.Get(), 0, UINT((j % gm::kGrid) * gm::kTile), UINT(slot * 2048 + (j / gm::kGrid) * gm::kTile), 0, src, srcSub, &box);   // P515 TEST ONLY
        }
        g->lastCopy = gmSubmits;
        if (slot == gm::kSlots - 1) {   // P516/P517 TEST ONLY: the GPU vs CPU meter align gate (first N triplets); P520: with FLOWS=1 and no TILES only the feed
            g->state = 2;
            if (gpuMeterAlignTest() && g->dsrv) { const bool feed = gpuMeterFlowsFeed();
                if (gmADone < gmATriplets() && (!feed || gmATilesSet())) gmADrive(*g); else if (feed) gmAFeed(*g); }
        }
    }
    // ---- TEST ONLY (P410, PUSHMPC_TEST_GRAIN_MERGE=1, PushCoreGrain.h): the grain merge on the frame path ----
    // The caller's raw slice (before the deband, P010 only) goes into an own 3-texture ring; from the 3rd frame on the 4 passes
    // run on luma with centre t = the previous frame and neighbours t-1 / t+1 = the frame before it / this frame, into a test
    // texture. NOT copied into the ingress slot yet (the direct path has no t+1 when t is handed over: the next step).
    // Levels: PUSHMPC_TEST_GRAIN_MERGE_SD (6 numbers, bands 64-192..704-940; default 2 2 3 3 4 4). PUSHMPC_TEST_GRAIN_MERGE_DUMP
    // (a file path): the 512x512 tile at (1184,554) (P556: PUSHMPC_TEST_GRAIN_MERGE_DUMP_XY) of centre frame 4 is read back (DO_NOT_WAIT, later submits) and written there.
    struct GmmState {
        bool init = false, broken = false; uint32_t w = 0, h = 0;
        DXGI_FORMAT fmt = DXGI_FORMAT_P010; bool nv12 = false, m2Logged = false;   // P566 (N7): the stream format the set was built for (NV12 = the GM_NV12 shaders, R8_UINT views)
        ComPtr<ID3D11Texture2D> ring[3]; ComPtr<ID3D11ShaderResourceView> ringV[3];
        ComPtr<ID3D11Texture2D> tf[3]; ComPtr<ID3D11ShaderResourceView> tfs[3]; ComPtr<ID3D11UnorderedAccessView> tfu[3];
        ComPtr<ID3D11Texture2D> out; ComPtr<ID3D11UnorderedAccessView> outU; ComPtr<ID3D11Buffer> cb; ComPtr<ID3D11ComputeShader> cs[4];
        ComPtr<ID3D11Texture2D> stage; int stageState = 0; /* 0 none, 1 copied, 2 written */ int misses = 0;
        uint64_t frames = 0, runs = 0; int64_t centrePts = 0, prevPts = 0; double sd[6] = {2, 2, 3, 3, 4, 4}; std::string dump; uint64_t dumpFrame = 4;   // P502: PUSHMPC_TEST_GRAIN_MERGE_DUMP_FRAME
        uint32_t dx = 1184, dy = 554;   // P556 TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_DUMP_XY (the dump box origin; unset = 1184,554)
        bool sdPinned = false; int sdLogged = -1; int workLogged = -1;  /* P558 */   // P499: PUSHMPC_TEST_GRAIN_MERGE_SD set (pinned wins); the last logged meter state (-1 none, 0 off, 1 on)
        double sdLast[6] = {};   // P510: the levels last logged while on (a change while on is logged as "levels refined")
        ComPtr<ID3D11Texture2D> shown; ComPtr<ID3D11UnorderedAccessView> shownU; bool merged = false;   // P418: the centre frame with the merged luma (for its slot)
        ComPtr<ID3D11Texture2D> slotStage, origStage; int slotState = 0; int64_t slotPts = 0;   // P423: tile of the SHOWN slot + of the raw centre (P010) read back
        // P527: the cut statistic (GmCut -> 3 uints: active, changed vs w0, changed vs w1), read by GmV2 (t7); TEST ONLY staging ring for the levels log
        int cutGRaw = 0; ComPtr<ID3D11ComputeShader> csCut, csCutG; ComPtr<ID3D11Buffer> cutB, cutSt[8]; ComPtr<ID3D11ShaderResourceView> cutS; ComPtr<ID3D11UnorderedAccessView> cutU;
        int64_t cutTag[8] = {-1, -1, -1, -1, -1, -1, -1, -1}; uint64_t cutAt[8] = {}; int cutNext = 0; uint64_t cutDropped = 0;   // P528: unconditional ring (centre tag, merge index of the copy)
        // P529: GPU cut epoch (cutB element 3, GmEpoch); epSeen = the newest epoch read back, epConsumed = epSeen when the shot clock last ran (the host count
        // the levels belong to, cbuffer p0); cutU3 clears elements 0..2 only; per ring slot the host count and gate-enable this centre's merge used (log)
        ComPtr<ID3D11ComputeShader> csEp; ComPtr<ID3D11UnorderedAccessView> cutU3; uint32_t epSeen = 0, epConsumed = 0, epHost[8] = {}; bool epEn[8] = {};
        // P620g: cutPend = this centre's epoch + read-back copy wait for the FULL chain's post-warp statistic (cutPad / cutEpEn = what the copy records)
        bool cutPend = false, cutEpEnP = false, cutLogged = false; uint32_t cutPad = 0; uint64_t cutLate = 0;
    } gmm;
    // P418 (TEST ONLY): hold-one-frame on the direct path while the merge knob is on: frame t waits for t+1's submit, gets the merged
    // luma in its slot there and goes to the graph then (same pts/flags/timing). EOF/pause: poll hands it out unmerged after 250 ms;
    // seek/reload/close drop it. Counts in pendingOut().
    int64_t gmSkipPts = INT64_MIN;   // P664g: the frame whose merge already ran in the hold-off branch (its BUSY resubmit skips it)
    // P686g (route Q, TEST ONLY): q = the held frame entered on the queue path; it leaves into pendingIn (gmQOut), never straight to the graph
    struct GmHeld { bool on = false, debandPending = false, q = false; uint32_t slot = 0; uint64_t copyValue = 0, seq = 0; int64_t pts = 0; uint32_t flags = 0; bool haveTiming = false; PushCoreSubmitTiming timing{}; } gmHeld;
    int gmNoHoldSeen = 0;   // P637g TEST ONLY: non-warm-up submits counted for PUSHMPC_TEST_GRAIN_MERGE_NOHOLD
    uint64_t gmHeldMerged = 0, gmHeldPlain = 0, gmDebandHeldRuns = 0; bool gmNv12DebandLogged = false;   // P566; P567: deband runs on held frames
    uint64_t gmHeldEntered = 0, gmHeldDropped = 0, gmSwitchMerged = 0, gmSwitchCut = 0, gmBusySite[6] = {};   // P671g TEST ONLY: closed hold totals + BUSY per site (knob on)
    int64_t gmBusyPts = INT64_MIN; std::chrono::steady_clock::time_point gmBusyT0{};
    void gmHeldDrop(const char* why) {
        if (!gmHeld.on) return;
        veyra::log::info("pushcore", std::format("TEST ONLY grain merge: held frame (pts {}) dropped: {}", gmHeld.pts, why));
        gmHeld = GmHeld{}; gmQPending = {}; gmSkipPts = INT64_MIN; ++gmHeldDropped;
    }
    uint64_t gmQHeldRefused = 0;   // P686g TEST ONLY: canSubmit refusals the q held frame decided (cap or slot)
    size_t gmQHeldN() const { return gmHeld.on && gmHeld.q ? 1u : 0u; }   // P686g: the q held frame (its test result is unread, its slot is live)
    // P686g (route Q): the q held frame goes into the queue (pendingIn) behind the frames before it; merged or as it is
    int gmQOut(bool merged, uint64_t copyValue) {
        if (gmHeld.debandPending && gmDebandHeld()) { if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held deband)")) return PUSHCORE_ERROR; copyValue = value11; }
        const GmHeld h = gmHeld; Pending p = gmQPending; gmHeld = GmHeld{}; gmQPending = {};
        ++(merged ? gmHeldMerged : gmHeldPlain);
        if (!merged)
            veyra::log::info("pushcore", std::format("TEST ONLY grain merge: unmerged hold frame pts {} seq {} (its own discontinuity flag {}); unmerged {} so far (queue)", h.pts, h.seq, (h.flags & PUSHCORE_SUBMIT_DISCONTINUITY) ? 1 : 0, gmHeldPlain));
        p.copyValue = copyValue;
        pendingIn.push_back(p);
        return PUSHCORE_OK;
    }
    // P423: drain (seamless swap), reload, close: the held frame goes on unmerged when the graph slot is free, else it is dropped
    bool gmHeldHandOn(const char* why, bool dropIfBusy) {
        if (!gmHeld.on) return true;
        if (gmHeld.q) {   // P686g: into the queue, the drain pump takes it (no graph slot needed)
            veyra::log::info("pushcore", std::format("TEST ONLY grain merge: {}: the held frame (pts {}) goes into the queue unmerged; merged {} unmerged {} so far", why, gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            return gmQOut(false, gmHeld.copyValue) == PUSHCORE_OK;
        }
        if (graph && graph->nextFrameSlotAvailable()) {
            veyra::log::info("pushcore", std::format("TEST ONLY grain merge: {}: the held frame (pts {}) goes on unmerged; merged {} unmerged {} so far", why, gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            return gmHeldOut(false, gmHeld.copyValue, Clock::now()) == PUSHCORE_OK;
        }
        if (dropIfBusy) gmHeldDrop(std::format("{} (graph slot busy)", why).c_str());
        return false;
    }
    // P567 (N12): NV12 with the deband on and the hold: the held frame's slot holds the merged centre (or the raw frame) and the deband
    // has not run on it yet; it runs once now, on the slot, with the frame's pts, and the slot takes its output (merge first, then the deband).
    bool gmDebandHeld() {
        if (!gmHeld.on || !gmHeld.debandPending) return false;
        gmHeld.debandPending = false;
        if (!deband.ready()) return false;
        D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
        if (!deband.run(imm.Get(), inSlots[gmHeld.slot].tex.Get(), 0, hd.Width, hd.Height, settings.debandStrength, gmHeld.pts)) return false;
        imm->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, deband.out(), 0, nullptr);
        ++gmDebandHeldRuns; return true;
    }
    int gmHeldOut(bool merged, uint64_t copyValue, Clock::time_point t0) {
        if (gmHeld.q) return gmQOut(merged, copyValue);   // P686g: a queue-entered held frame never goes straight to the graph
        if (gmHeld.debandPending && gmDebandHeld()) { if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held deband)")) return PUSHCORE_ERROR; copyValue = value11; }   // P567 (N12): flush paths
        const GmHeld h = gmHeld; gmHeld = GmHeld{};
        ++(merged ? gmHeldMerged : gmHeldPlain);
        if (!merged)   // P675g TEST ONLY (the hold runs only with the merge knob on): which held frames went out unmerged
            veyra::log::info("pushcore", std::format("TEST ONLY grain merge: unmerged hold frame pts {} seq {} (its own discontinuity flag {}); unmerged {} so far", h.pts, h.seq, (h.flags & PUSHCORE_SUBMIT_DISCONTINUITY) ? 1 : 0, gmHeldPlain));
        const int rc = processFrame(h.slot, copyValue, h.pts, h.flags, h.haveTiming ? &h.timing : nullptr, multiplier, 1, h.seq, t0);
        if (rc == PUSHCORE_OK && heldDetecting()) detectorRead(h.seq);   // P664g (route E): the held-frame results up to the frame that left
        return rc;
    }
    // P423 (TEST ONLY): <dump>.slot / <dump>.orig = the 512x512 tile at (1184,554) of the SHOWN ingress slot after the merged copy
    // and of the raw centre frame: luma 512 rows of 512 u16, then chroma 256 rows of 512 u16 (Cb,Cr pairs). DO_NOT_WAIT.
    void gmSlotDump() {
        D3D11_MAPPED_SUBRESOURCE a{}, b{};
        HRESULT hr = imm->Map(gmm.slotStage.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &a);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
        if (FAILED(hr)) { gmm.slotState = 3; veyra::log::warn("pushcore", std::format("TEST ONLY grain merge: slot tile Map failed 0x{:08x}", uint32_t(hr))); return; }
        if (FAILED(hr = imm->Map(gmm.origStage.Get(), 0, D3D11_MAP_READ, 0, &b))) { imm->Unmap(gmm.slotStage.Get(), 0); gmm.slotState = 3; return; }
        auto put = [&](const D3D11_MAPPED_SUBRESOURCE& m, const std::string& path) {
            bool ok = false;
            if (FILE* f = std::fopen(path.c_str(), "wb")) {
                ok = true; const auto* p = static_cast<const uint8_t*>(m.pData);
                const size_t bs = gmm.nv12 ? 1 : 2;   // P566: NV12 = 1 byte a sample
                for (int y = 0; y < 512; ++y) ok = ok && std::fwrite(p + size_t(y) * m.RowPitch, bs, 512, f) == 512;
                for (int y = 0; y < 256; ++y) ok = ok && std::fwrite(p + size_t(512 + y) * m.RowPitch, bs, 512, f) == 512;
                ok = std::fclose(f) == 0 && ok;
            }
            return ok;
        };
        const bool ok = put(a, gmm.dump + ".slot") && put(b, gmm.dump + ".orig");
        imm->Unmap(gmm.slotStage.Get(), 0); imm->Unmap(gmm.origStage.Get(), 0);
        gmm.slotState = 2;
        veyra::log::info("pushcore", std::format("TEST ONLY grain merge: tile of the SHOWN slot of frame pts {} (+ raw centre) read back, written: {}", gmm.slotPts, ok ? "yes" : "NO"));
    }
    // P528 / P620g: this centre's cut buffer -> the read-back ring (unconditional: the shot clock needs every centre's flag); clears cutPend
    void cutCopy(uint64_t s) {
        const int k = gmm.cutNext; gmm.cutNext = (k + 1) % 8;
        if (gmm.cutTag[k] >= 0) { ++gmm.cutDropped; veyra::log::info("pushcore", std::format("TEST ONLY grain merge cut: centre {} not read back (ring full), {} dropped", gmm.cutTag[k], gmm.cutDropped)); }
        imm->CopyResource(gmm.cutSt[k].Get(), gmm.cutB.Get()); gmm.cutTag[k] = int64_t(s - 1); gmm.cutAt[k] = s; gmm.epHost[k] = gmm.cutPad; gmm.epEn[k] = gmm.cutEpEnP;
        gmm.cutPend = false;
    }
    void grainMergeRun(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool shownUsed) {
        namespace gq = pushmpc::grainmerge;
        gmm.merged = false;
        if (gmm.broken || (sd.Format != DXGI_FORMAT_P010 && sd.Format != DXGI_FORMAT_NV12)) return;   // P566 (N7): NV12 too
        const uint32_t vw = std::min<uint32_t>(sd.Width, qvsr.active() ? qvsrSrcW : stream.width), vh = std::min<uint32_t>(sd.Height, qvsr.active() ? qvsrSrcH : stream.height);
        auto bad = [&](const char* what, HRESULT hr) { veyra::log::warn("pushcore", std::format("TEST ONLY grain merge: {} failed 0x{:08x}, merge off", what, uint32_t(hr))); gmm.broken = true; };
        HRESULT hr = S_OK;
        if (!gmm.init || gmm.w != sd.Width || gmm.h != sd.Height || gmm.fmt != sd.Format) {
            gmm = GmmState{};
            gmm.fmt = sd.Format; gmm.nv12 = sd.Format == DXGI_FORMAT_NV12;
            // P566 (N6/N7): NV12 = the same kHlsl text compiled with GM_NV12 (8-bit codes x4 in, round(q / 4) out); P010: no macro (unchanged)
            static const D3D_SHADER_MACRO kNv12[] = {{"GM_NV12", "1"}, {nullptr, nullptr}};
            const D3D_SHADER_MACRO* mac = gmm.nv12 ? kNv12 : nullptr;
            const DXGI_FORMAT lv = gmm.nv12 ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT;   // the luma plane's view format
            if (gmm.nv12) {   // P566 (N8): typed-UAV support on this device, logged (the CreateUnorderedAccessView result below is the off switch)
                D3D11_FEATURE_DATA_FORMAT_SUPPORT f1{DXGI_FORMAT_NV12, 0}, r1{DXGI_FORMAT_R8_UINT, 0};
                D3D11_FEATURE_DATA_FORMAT_SUPPORT2 f2{DXGI_FORMAT_NV12, 0}, r2{DXGI_FORMAT_R8_UINT, 0};
                const HRESULT h1 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT, &f1, sizeof f1), h2 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &f2, sizeof f2);
                const HRESULT h3 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT, &r1, sizeof r1), h4 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &r2, sizeof r2);
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge NV12 typed UAV: NV12 typed-UAV {} typed-store {} (0x{:08x}/0x{:08x}) | R8_UINT typed-UAV {} typed-store {} (0x{:08x}/0x{:08x})",
                    SUCCEEDED(h1) && (f1.OutFormatSupport & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) ? "yes" : "no", SUCCEEDED(h2) && (f2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) ? "yes" : "no", uint32_t(h1), uint32_t(h2),
                    SUCCEEDED(h3) && (r1.OutFormatSupport & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) ? "yes" : "no", SUCCEEDED(h4) && (r2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) ? "yes" : "no", uint32_t(h3), uint32_t(h4)));
            }
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_SD")) { double v[6]; if (std::sscanf(e, "%lf %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) { for (int b = 0; b < 6; ++b) gmm.sd[b] = v[b]; gmm.sdPinned = true; } }
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_DUMP")) gmm.dump = e;
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_DUMP_FRAME")) gmm.dumpFrame = uint64_t(std::max(2, std::atoi(e)));   // P502 TEST ONLY (default 4)
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_DUMP_XY")) { unsigned x = 0, y = 0; if (std::sscanf(e, "%u %u", &x, &y) == 2) { gmm.dx = x & ~1u; gmm.dy = y & ~1u; } }   // P556 TEST ONLY (even; the box must fit or nothing is dumped)
            const char* eps[4] = {"GmH1", "GmV1", "GmH2", "GmV2"};
            for (int i = 0; i < 4; ++i) {
                ComPtr<ID3DBlob> b, err;
                if (FAILED(hr = D3DCompile(gq::kHlsl, std::strlen(gq::kHlsl), "PushCoreGrain", mac, nullptr, eps[i], "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err))) return bad("compile", hr);
                if (FAILED(hr = d11->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &gmm.cs[i]))) return bad("CreateComputeShader", hr);
            }
            {   // P527: the cut statistic pass and its 3-uint buffer (+ the TEST ONLY staging ring)
                ComPtr<ID3DBlob> b, err;
                if (FAILED(hr = D3DCompile(gq::kHlsl, std::strlen(gq::kHlsl), "PushCoreGrain", mac, nullptr, "GmCut", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err))) return bad("compile GmCut", hr);
                if (FAILED(hr = d11->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &gmm.csCut))) return bad("CreateComputeShader GmCut", hr);
                if (grainMergeCutG() && !gmm.nv12) {   // P632g TEST ONLY: the seed-shifted statistic (P010 only)
                    const D3D_SHADER_MACRO sh[2] = {{"GM_SHIFT", "1"}, {nullptr, nullptr}}; ComPtr<ID3DBlob> b2, e2;
                    if (FAILED(hr = D3DCompile(gq::kHlsl, std::strlen(gq::kHlsl), "PushCoreGrain", sh, nullptr, "GmCut", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b2, &e2))) return bad("compile GmCut GM_SHIFT", hr);
                    if (FAILED(hr = d11->CreateComputeShader(b2->GetBufferPointer(), b2->GetBufferSize(), nullptr, &gmm.csCutG))) return bad("CreateComputeShader GmCut GM_SHIFT", hr);
                }
                D3D11_BUFFER_DESC cd{}; cd.ByteWidth = 16; cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                if (FAILED(hr = d11->CreateBuffer(&cd, nullptr, &gmm.cutB))) return bad("cut buffer", hr);
                D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = DXGI_FORMAT_R32_UINT; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = 4;
                D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = DXGI_FORMAT_R32_UINT; uv.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; uv.Buffer.FirstElement = 0; uv.Buffer.NumElements = 4;
                if (FAILED(hr = d11->CreateShaderResourceView(gmm.cutB.Get(), &sv, &gmm.cutS)) || FAILED(hr = d11->CreateUnorderedAccessView(gmm.cutB.Get(), &uv, &gmm.cutU))) return bad("cut views", hr);
                uv.Buffer.NumElements = 3; if (FAILED(hr = d11->CreateUnorderedAccessView(gmm.cutB.Get(), &uv, &gmm.cutU3))) return bad("cut view 0..2", hr);   // P529
                { const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU.Get(), z); }   // P529: the epoch starts at 0 with the host count
                if (FAILED(hr = D3DCompile(gq::kHlsl, std::strlen(gq::kHlsl), "PushCoreGrain", mac, nullptr, "GmEpoch", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err))) return bad("compile GmEpoch", hr);
                if (FAILED(hr = d11->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &gmm.csEp))) return bad("CreateComputeShader GmEpoch", hr);
                cd.Usage = D3D11_USAGE_STAGING; cd.BindFlags = 0; cd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                for (auto& st : gmm.cutSt) if (FAILED(hr = d11->CreateBuffer(&cd, nullptr, &st))) return bad("cut staging", hr);
            }
            D3D11_TEXTURE2D_DESC d{}; d.Width = sd.Width; d.Height = sd.Height; d.MipLevels = 1; d.ArraySize = 1; d.Format = gmm.fmt; d.SampleDesc = {1, 0};
            d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = lv; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;
            for (int k = 0; k < 3; ++k) {
                if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.ring[k]))) return bad("ring texture", hr);
                if (FAILED(hr = d11->CreateShaderResourceView(gmm.ring[k].Get(), &rv, &gmm.ringV[k]))) return bad("ring luma view", hr);
            }
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;   // P418: the shown centre frame (P010, luma written by the last pass)
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.shown))) return bad("shown texture", hr);
            { D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = lv; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
              if (FAILED(hr = d11->CreateUnorderedAccessView(gmm.shown.Get(), &uv, &gmm.shownU))) return bad("shown luma UAV", hr); }
            d.Width = vw; d.Height = vh; d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            for (int k = 0; k < 3; ++k) {
                if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.tf[k]))) return bad("temp texture", hr);
                if (FAILED(hr = d11->CreateShaderResourceView(gmm.tf[k].Get(), nullptr, &gmm.tfs[k])) || FAILED(hr = d11->CreateUnorderedAccessView(gmm.tf[k].Get(), nullptr, &gmm.tfu[k]))) return bad("temp views", hr);
            }
            d.Format = lv; d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.out)) || FAILED(hr = d11->CreateUnorderedAccessView(gmm.out.Get(), nullptr, &gmm.outU))) return bad("output texture", hr);
            d.Width = 512; d.Height = 512; d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.stage))) return bad("staging texture", hr);
            d.Format = gmm.fmt;   // P423: P010 (P566: NV12) stagings for the shown slot's tile and the raw centre's tile
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.slotStage)) || FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.origStage))) return bad("slot staging", hr);
            D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(gq::Consts); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(hr = d11->CreateBuffer(&bd, nullptr, &gmm.cb))) return bad("constant buffer", hr);
            gmm.init = true; gmm.w = sd.Width; gmm.h = sd.Height;
            veyra::log::info("pushcore", std::format("TEST ONLY grain merge on: {}x{} {} luma (texture {}x{}), levels {} {} {} {} {} {}, centre = the previous frame, test texture only (not in the slot){}",
                vw, vh, gmm.nv12 ? "NV12 (8-bit, GM_NV12)" : "P010", sd.Width, sd.Height, gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5], gmm.dump.empty() ? std::string() : std::format(", tile ({},{}) of centre frame {} read back", gmm.dx, gmm.dy, gmm.dumpFrame)));
        }
        // the read-back of an earlier tile copy (never waits)
        if (gmm.stageState == 1) {
            D3D11_MAPPED_SUBRESOURCE m{};
            hr = imm->Map(gmm.stage.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) ++gmm.misses;
            else if (FAILED(hr)) return bad("Map", hr);
            else {
                bool ok = false;
                if (FILE* f = std::fopen(gmm.dump.c_str(), "wb")) {
                    ok = true;
                    for (int y = 0; y < 512; ++y) ok = ok && std::fwrite(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, gmm.nv12 ? 1 : 2, 512, f) == 512;   // P566: 1 byte a sample on NV12
                    ok = std::fclose(f) == 0 && ok;
                }
                imm->Unmap(gmm.stage.Get(), 0);
                gmm.stageState = 2;
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge: tile of centre frame {} (pts {}) read back {} submit(s) later ({} not ready), written: {}", gmm.dumpFrame, gmm.centrePts, gmm.misses + 1, gmm.misses, ok ? "yes" : "NO"));
            }
        }
        if (gmm.slotState == 1) gmSlotDump();   // P423
        if ((submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) && gmm.frames) {   // a seek / new segment: the ring starts again (frame 0 = this one)
            veyra::log::info("pushcore", std::format("TEST ONLY grain merge: discontinuity after {} frame(s), the count starts again", gmm.frames));
            gmm.frames = 0; if (gmm.stageState == 1) gmm.stageState = 0;
            for (auto& t : gmm.cutTag) t = -1;   // P528: a centre from before the reset never feeds the clock
            if (gmm.cutU) { const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU.Get(), z); } gmm.epSeen = gmm.epConsumed = 0;   // P529: epoch and host count reset together
        }
        const int i = int(gmm.frames % 3);
        imm->CopySubresourceRegion(gmm.ring[i].Get(), 0, 0, 0, 0, src, srcSub, nullptr);
        const uint64_t s = gmm.frames++;   // this frame; the centre is s - 1
        const int64_t centrePts = gmm.prevPts; gmm.prevPts = pts;
        if (s < 2) return;
        // P499 (2b-2): with the meter on and no pinned levels, gmm.sd = the meter's per-band published levels of the current shot (one
        // frame-wide vector, both arms); before that shot's table (frame ~23 + worker time), on another shot and on clip abstain: 0 (passthrough).
        // P551: the merge strength is not the level itself: MergeStrength below makes it kGrainMergeStrengthScale (0.5) x the level.
        bool stLog = false;   // P551: log the strength + uploaded constants once per levels change
        if (!gmm.sdPinned && grainMeterTest()) {
            // P728g TEST ONLY: with PUSHMPC_TEST_GRAIN_METER_C=1 and meter (c) on, the levels come from meter (c)'s worker; otherwise meter (a)'s (HEAD)
            const McState& lc = mcTiles() ? mcT : mc;   // P790g TEST ONLY: the tile-local (c) instance with C_TILES=1
            // P800g: (c)'s worker only once its instance has run (frame-wide: ok, wk and the first run come from one mcRun call, so unchanged;
            // tile-local: a feed that never completes 16 tiles keeps meter (a)'s levels instead of an unfed worker's zeros)
            pushmpc::grainmeter::Worker* lw = (grainMeterCTest() && lc.ok && lc.runs > 0) ? lc.wk.get() : gmWorker.get();
            const bool on = lw && lw->Levels(gmClock.shot, gmm.sd);
            if (!lw) for (double& v : gmm.sd) v = 0;
            if (int(on) != gmm.sdLogged) {
                gmm.sdLogged = int(on);
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge: shot {} levels {} (from the meter) {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g}", gmClock.shot,
                    on ? "on" : "off (no table for this shot yet / abstain / clean)", gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
                for (int b = 0; b < 6; ++b) gmm.sdLast[b] = gmm.sd[b];
                stLog = true;
            } else if (on && !std::equal(gmm.sd, gmm.sd + 6, gmm.sdLast)) {   // P510: the 4th triplet refines the early (3-triplet) levels: a driver reads the final ones here
                for (int b = 0; b < 6; ++b) gmm.sdLast[b] = gmm.sd[b];
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge: shot {} levels refined (from the meter) {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g}", gmClock.shot,
                    gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
                stLog = true;
            }
        }
        {   // P525 TEST ONLY: one line per merge centre (shot, cuts, levels) for the cut gate; knob unset: nothing
            static const bool lvLog = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_LEVELS_LOG"); return e && *e == '1'; }();
            if (lvLog) veyra::log::info("pushcore", std::format("TEST ONLY grain merge levels: centre {} shot {} k {} cutsSeen {} mergeCuts {} levels {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
                s - 1, gmClock.shot, gmClock.k, cutsSeen.load(std::memory_order_relaxed), gmMergeCuts, gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
        }
        double st[6]; gq::MergeStrength(gmm.sd, gmm.sdPinned || !grainMeterTest(), st);   // P551: the merge's sD = kGrainMergeStrengthScale x the meter level
        gq::Consts c = gq::MakeConsts(st, vw, vh);
        if (stLog) veyra::log::info("pushcore", std::format("TEST ONLY grain merge strength: shot {} scale {:.17g} level {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} | consts sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} | 3sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
            gmClock.shot, gq::kGrainMergeStrengthScale, gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5],
            c.s2[0][3], c.s2[1][3], c.s2[2][3], c.s2[3][3], c.s2[4][3], c.s2[5][3], c.s2[0][2], c.s2[1][2], c.s2[2][2], c.s2[3][2], c.s2[4][2], c.s2[5][2]));
        const bool epEn = !gmm.sdPinned && grainMeterTest();   // P529: the epoch gate only when the levels come from the meter (pinned: shot-independent, the clock never runs)
        c.pad0 = gmm.epConsumed; c.pad1 = epEn ? 1u : 0u;
        imm->UpdateSubresource(gmm.cb.Get(), 0, nullptr, &c, 0, 0);
        // the host's compute state is kept (the immediate context is the caller's)
        ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[8] = {}; ID3D11UnorderedAccessView* oldUav[4] = {};
        imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, 8, oldSrv); imm->CSGetUnorderedAccessViews(0, 4, oldUav);
        imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf());
        const UINT gx = (vw + 7) / 8, gy = (vh + 7) / 8;
        ID3D11ShaderResourceView* gt = gmm.ringV[(s - 1) % 3].Get(); ID3D11ShaderResourceView* w0 = gmm.ringV[(s - 2) % 3].Get(); ID3D11ShaderResourceView* w1 = gmm.ringV[s % 3].Get();
        {   // P527: the whole-frame cut statistic of this centre (no lag: the last pass reads it below as t7)
            static const bool cutLog = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_LEVELS_LOG"); return e && *e == '1'; }();
            // P528: earlier centres' flags, never waits (oldest first); a trip vs w0 is a cut the shot clock counts (one cut trips w0 on one centre only)
            for (int j = 0; j < 8; ++j) { const int k = (gmm.cutNext + j) % 8;
                if (gmm.cutTag[k] < 0) continue;
                D3D11_MAPPED_SUBRESOURCE m{};
                if (FAILED(imm->Map(gmm.cutSt[k].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) continue;
                const auto* u = static_cast<const uint32_t*>(m.pData); const uint32_t a = u[0], c0 = u[1], c1 = u[2], ep = u[3]; imm->Unmap(gmm.cutSt[k].Get(), 0);
                const bool f0 = gq::CutTrip(a, c0), f1 = gq::CutTrip(a, c1);
                if (ep > gmm.epSeen) { gmMergeCuts += ep - gmm.epSeen; gmm.epSeen = ep; }   // P529: from the GPU epoch (a dropped ring slot never leaves the host behind)
                if (cutLog || f0) veyra::log::info("pushcore", std::format("TEST ONLY grain merge cut: centre {} active {} changed_w0 {} changed_w1 {} trip_w0 {} trip_w1 {} passthrough {} lag {} mergeCuts {} epoch {} host {} gated {}",
                    gmm.cutTag[k], a, c0, c1, int(f0), int(f1), int(f0 || f1), s - gmm.cutAt[k], gmMergeCuts, ep, gmm.epHost[k], int(gmm.epEn[k] && ep != gmm.epHost[k])));
                gmm.cutTag[k] = -1;
            }
            // P620g: the FULL product chain will run on this centre -> its post-warp statistic replaces this one (gate, epoch, read-back); this raw one
            // still feeds the =1 passes below (dump / the picture the chain then overwrites). CUT=raw or any other path: as HEAD.
            const bool defer = !grainMergeCutRaw() && grainMergeMode() == 2 && (shownUsed || !gmm.dump.empty()) && grainMergeFull() && !gm2.broken && (!gm2.init || gm2.full);   // not reached: the late fallback below
            // P632g TEST ONLY (CUT=g): the other centres read the neighbours at pixel + this centre's GPU phasecorr seed (P010, product mode, tile fits)
            const bool shift = !defer && grainMergeCutG() && gmm.csCutG && grainMergeMode() == 2 && gm2SeedOnly(s, vw, vh);
            if (grainMergeCutG() && !defer && !shift && ++gmm.cutGRaw <= 3) veyra::log::info("pushcore", std::format("grain merge cut guard (P632g): centre {}: CUT=g but no seed here (NV12 / small picture / no GPU seed / not mode 2): raw statistic ({} so far)", s - 1, gmm.cutGRaw));
            if (shift) imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf());   // the seed stage bound its own constants
            const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU3.Get(), z);   // P529: elements 0..2 (the epoch stays)
            ID3D11ShaderResourceView* sv[3] = {gt, w0, w1}; ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, gmm.cutU.Get()};
            ID3D11ShaderResourceView* nul[3] = {}; ID3D11UnorderedAccessView* nuu[4] = {};
            imm->CSSetShader(shift ? gmm.csCutG.Get() : gmm.csCut.Get(), nullptr, 0); imm->CSSetShaderResources(0, 3, sv); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
            ID3D11ShaderResourceView* old89[2] = {};
            if (shift) { imm->CSGetShaderResources(8, 2, old89); ID3D11ShaderResourceView* ss[2] = {gm2.sfS[0].Get(), gm2.sfS[1].Get()}; imm->CSSetShaderResources(8, 2, ss); }
            imm->Dispatch((vw + 15) / 16, (vh + 15) / 16, 1);
            if (shift) { imm->CSSetShaderResources(8, 2, old89); for (auto* v : old89) if (v) v->Release(); }
            if (!gmm.cutLogged) { gmm.cutLogged = true; veyra::log::info("pushcore", std::format("grain merge cut guard (P620g): statistic = {}", grainMergeCutRaw()
                ? "RAW neighbours everywhere (PUSHMPC_TEST_GRAIN_MERGE_CUT=raw)" : grainMergeCutG() ? "WARPED neighbours in the FULL chain; SEED-SHIFTED neighbours on the other centres (PUSHMPC_TEST_GRAIN_MERGE_CUT=g, P632g)"
                : "WARPED neighbours in the FULL chain (after the warp); raw neighbours on the other paths")); }
            if (!defer) { imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->Dispatch(1, 1, 1); }   // P529: the epoch (+1 on a trip vs w0)
            imm->CSSetShaderResources(0, 3, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
            gmm.cutPend = defer; gmm.cutPad = c.pad0; gmm.cutEpEnP = epEn;
            if (!defer) cutCopy(s);
        }
        auto pass = [&](int e, ID3D11ShaderResourceView* ti, ID3D11ShaderResourceView* t2, ID3D11UnorderedAccessView* to, ID3D11UnorderedAccessView* o) {
            ID3D11ShaderResourceView* sv[5] = {gt, w0, w1, ti, t2}; ID3D11UnorderedAccessView* uv[2] = {to, o};
            ID3D11ShaderResourceView* nul[5] = {}; ID3D11UnorderedAccessView* nuu[2] = {};
            imm->CSSetShader(gmm.cs[e].Get(), nullptr, 0); imm->CSSetShaderResources(0, 5, sv); imm->CSSetUnorderedAccessViews(0, 2, uv, nullptr); imm->Dispatch(gx, gy, 1);
            imm->CSSetShaderResources(0, 5, nul); imm->CSSetUnorderedAccessViews(0, 2, nuu, nullptr);
        };
        // P558 (bit-exact savings): gmm.out (the first last pass) is read only by the dump, so it runs only with the dump knob; all levels 0 =
        // passthrough (P525 ceiling: merge == centre byte for byte), so the shown centre stays the raw copy; the shown picture unused (no hold:
        // FG + held frames / quick VSR / ...): no merge at all. The ring, the cut statistic and the epoch above always run (the meter's shot clock).
        const bool needOut = !gmm.dump.empty();
        const bool zero = std::all_of(st, st + 6, [](double v) { return v == 0.0; });
        const bool needShown = shownUsed || needOut;
        if (needOut || (needShown && !zero)) {
            pass(0, nullptr, nullptr, gmm.tfu[0].Get(), nullptr);              // T1
            pass(1, gmm.tfs[0].Get(), nullptr, gmm.tfu[1].Get(), nullptr);     // T2 = (g, r0, r1)
            pass(2, gmm.tfs[1].Get(), nullptr, gmm.tfu[2].Get(), nullptr);     // T3
        }
        imm->CSSetShaderResources(7, 1, gmm.cutS.GetAddressOf());          // P527: the cut flag for both last passes (and the =2 crop merge)
        if (needOut) pass(3, gmm.tfs[2].Get(), gmm.tfs[1].Get(), nullptr, gmm.outU.Get());   // merged luma (dump only)
        if (needShown) {
            // P418: the centre frame as it is (chroma, padding), then the same last pass into its luma: the picture its slot gets
            imm->CopySubresourceRegion(gmm.shown.Get(), 0, 0, 0, 0, gmm.ring[(s - 1) % 3].Get(), 0, nullptr);
            if (!zero) pass(3, gmm.tfs[2].Get(), gmm.tfs[1].Get(), nullptr, gmm.shownU.Get());
            if (grainMergeMode() == 2 && gmm.nv12 && !gmm.m2Logged) { gmm.m2Logged = true; veyra::log::info("pushcore", "grain merge =2 on NV12 (8-bit, P655g): the chain runs with the GM_NV12 / GA_NV12 kernels on R8_UINT luma views; output = round(q / 4)"); }   // P655g (N10 + N13)
            if (grainMergeMode() == 2) gm2Run(s, vw, vh);   // P452 TEST ONLY: the chain arm on the meter tile, pasted over the shown centre
        }
        if (gmm.cutPend) {   // P620g: the chain did not reach its post-warp statistic: the raw one (still in cutB) gets its epoch + read-back now
            ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, gmm.cutU.Get()}; ID3D11UnorderedAccessView* nuu[4] = {};
            imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf()); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
            imm->Dispatch(1, 1, 1); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
            if (++gmm.cutLate <= 3) veyra::log::info("pushcore", std::format("grain merge cut guard (P620g): centre {}: the FULL chain did not run, raw statistic used ({} so far)", s - 1, gmm.cutLate));
            cutCopy(s);
        }
        {   // P558: one line when the work set changes (TEST ONLY knob path)
            const int ws = int(needOut) | int(needShown) << 1 | int(zero) << 2;
            if (ws != gmm.workLogged) { gmm.workLogged = ws; veyra::log::info("pushcore", std::format("TEST ONLY grain merge work: dump pass {}, shown {}, levels {} (centre {})",
                needOut ? "on" : "off", needShown ? (zero ? "passthrough copy" : "merged") : "skipped (unused: no hold)", zero ? "all 0" : "on", s - 1)); }
        }
        gmm.merged = needShown;
        imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, 8, oldSrv); imm->CSSetUnorderedAccessViews(0, 4, oldUav, nullptr);
        for (auto* v : oldSrv) if (v) v->Release();
        for (auto* v : oldUav) if (v) v->Release();
        ++gmm.runs;
        if (s - 1 == gmm.dumpFrame && !gmm.dump.empty() && gmm.stageState == 0 && vw >= gmm.dx + 512 && vh >= gmm.dy + 512) {
            const D3D11_BOX box{gmm.dx, gmm.dy, 0, gmm.dx + 512, gmm.dy + 512, 1};
            imm->CopySubresourceRegion(gmm.stage.Get(), 0, 0, 0, 0, gmm.out.Get(), 0, &box);
            gmm.stageState = 1; gmm.centrePts = centrePts;
        }
    }
    // ---- TEST ONLY (P452, R7b-5, PUSHMPC_TEST_GRAIN_MERGE=2): the chain arm on the meter tile (1184,554) 512 ----
    // The offline tools of P445/P449 (gpuchain, gpuwarp, gpuseed) on 512 crops of the 3 ring frames: GPU 4x4 means -> blocking read-back ->
    // PcSeedFromMeans (CPU, reference code) -> seeded neighbour -> 4-level align + 2 refine passes + pix -> GmWarp of the unseeded neighbour
    // crop -> the 4 merge passes with float Ws (GM_WSF) -> the crop's luma pasted over the shown centre at (1184,554) (outside: the =1 merge).
    // Needs PUSHMPC_TEST_GRAIN_MERGE_TILE=1 (the frame grid is R7b-6); without it =2 runs as =1 (logged once). The seed read-back WAITS
    // (the means of t+1 exist only from this submit on): a test-only stall, an open design point.
    struct Gm2Tex { ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11ShaderResourceView> s; ComPtr<ID3D11UnorderedAccessView> u; uint32_t w = 0, h = 0; };
    struct Gm2Buf { ComPtr<ID3D11Buffer> b; ComPtr<ID3D11UnorderedAccessView> u; };
    struct Gm2State {
        bool init = false, broken = false, logged = false;
        float lastW = -1.0f;   // P551: the =2 crop's last uploaded band-3 sD (strength log once per change)
        ComPtr<ID3D11ComputeShader> gh, gv, bm, wb, bl, blS, pk, pkP16, pkP64, md, me, ca, fd, wc, px, qm, ci, warp, mf[4], cutW;   // P620g cutW = GmCut on float Ws
        // R7b-5e-2b (P476): the GPU phasecorr seed (kHlslPhaseCorr PC_TEX), only with D3D11 doubles + extended doubles; else the CPU seed
        bool pcGpu = false, sdPending = false; uint64_t sdFrame = 0;
        ComPtr<ID3D11ComputeShader> pcMean, pcPrep, pcFft, pcCross, pcArg, ci2, px2;
        ComPtr<ID3D11Buffer> cbP, winB, twB, pcB, pcMn, sdB[2], sdSt[2];
        ComPtr<ID3D11ShaderResourceView> winS, twS, sdS[2]; ComPtr<ID3D11UnorderedAccessView> pcBU, pcMnU, sdU[2];
        ComPtr<ID3D11ComputeShader> pcSub; ComPtr<ID3D11Buffer> sfB[2]; ComPtr<ID3D11ShaderResourceView> sfS[2]; ComPtr<ID3D11UnorderedAccessView> sfU[2];   // P641g TEST ONLY (CUT=g)
        ComPtr<ID3D11Buffer> cbA, cbM;
        ComPtr<ID3D11Texture2D> crop[3], outT, qs[3]; ComPtr<ID3D11ShaderResourceView> cropV[3]; ComPtr<ID3D11UnorderedAccessView> outU;
        Gm2Buf bq, cl, be, fm, gmd;
        // P514 (step 3a): the GA_DOUBLE align kernels (bit-exact vs the meter's CPU align, P512): Bq 8 B, Wd (C x C, 8 B) at u7, pc0/pc1 = the
        // double PEND bits, pad0 (HLSL pa0) = refine flag. Nothing sets it yet (the TEST ONLY meter driver of step 3b will); off = today's float arm.
        bool alignDbl = false, meter = false; Gm2Buf wd;   // P515: meter = the TEST ONLY GPU meter align set (gmA): align shaders + buffers only, alignDbl on
        std::deque<Gm2Tex> pool; size_t next = 0;
        uint64_t runs = 0;
        // P560 TEST ONLY (PUSHMPC_TEST_GRAIN_MERGE_FULL=1): the chain's picture size (default the 512 crop = kGm2C); full = the frame-wide arm, meS = the strided median stand-in
        uint32_t cw = 512, ch = 512; bool full = false, medLogged = false; uint64_t splits = 0; bool splitLogged = false;   /* P619g */ ComPtr<ID3D11ComputeShader> meS;
        // P584g TEST ONLY (PUSHMPC_TEST_GRAIN_MERGE_CROP_XY="x y"): the crop / seed-tile origin (unset = kGm2X, kGm2Y = today); set once before the first init
        uint32_t cx = 1184, cy = 554; bool cxySet = false;
        // P609g TEST ONLY: the FULLDUMP prefix while the dump frame's chain runs (else empty): gm2Chain appends every pick's Call to <prefix>.calls<n>.bin
        std::string callDump;
    } gm2, gmA;   // P515: gmA = the TEST ONLY GPU meter align set (PUSHMPC_TEST_GPU_METER_ALIGN=1; gmAInit), own shaders, buffers and pool
    static constexpr uint32_t kGm2X = 1184, kGm2Y = 554, kGm2C = 512;
    static constexpr int kGm2RC = 8, kGm2RF = 4;   // search radius at the coarsest level / the finer levels (gm2Run's rf, <= RC: Bq holds 17^2 offsets)
    // P515 (step 3b part 1, TEST ONLY): the meter path's align set: double kernels (bit-exact vs the meter's CPU align, P512), RC/RF = the meter's
    // (kMeterRC / kMeterRF). Created on first use under the knob; P516: gmADrive = the one-tile gate (origin, stacked-texture source, read-back).
    bool gmAInit() { if (gmA.init) return true; if (gmA.broken) return false; gmA.meter = true; gmA.alignDbl = true; return gm2Init(gmA); }
    Gm2Tex& gm2Mk(uint32_t w, uint32_t h, DXGI_FORMAT f) { return gm2Mk(gm2, w, h, f); }
    Gm2Tex& gm2Mk(Gm2State& g, uint32_t w, uint32_t h, DXGI_FORMAT f) {   // the same call order every frame -> the same textures
        if (g.next < g.pool.size()) return g.pool[g.next++];
        Gm2Tex& r = g.pool.emplace_back(); r.w = w; r.h = h; ++g.next;
        D3D11_TEXTURE2D_DESC d{}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = f; d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(d11->CreateTexture2D(&d, nullptr, &r.t)) || FAILED(d11->CreateShaderResourceView(r.t.Get(), nullptr, &r.s)) || FAILED(d11->CreateUnorderedAccessView(r.t.Get(), nullptr, &r.u))) g.broken = true;
        return r;
    }
    bool gm2Init(Gm2State& g) {   // P515: the state is a parameter (gm2 = the =2 arm, float; gmA = the TEST ONLY meter align set, double)
        namespace gq = pushmpc::grainmerge;
        auto bad = [&](const char* what, HRESULT hr) { veyra::log::warn("pushcore", std::format("{}: {} failed 0x{:08x}, {} off", g.meter ? "TEST ONLY GPU meter align" : "TEST ONLY grain merge =2", what, uint32_t(hr), g.meter ? "the CPU meter align stays" : "chain arm")); g.broken = true; return false; };
        HRESULT hr = S_OK;
        if (g.meter) { D3D11_FEATURE_DATA_DOUBLES fdd{}; D3D11_FEATURE_DATA_D3D11_OPTIONS fo{};   // P515: the GA_DOUBLE set needs both, else the CPU meter align stays
            if (FAILED(d11->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &fdd, sizeof fdd)) || !fdd.DoublePrecisionFloatShaderOps
                || FAILED(d11->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &fo, sizeof fo)) || !fo.ExtendedDoublesShaderInstructions) {
                veyra::log::info("pushcore", "TEST ONLY GPU meter align: no D3D11 (extended) doubles, the CPU meter align stays"); g.broken = true; return false; } }
        auto comp = [&](const char* src, const char* ep, const D3D_SHADER_MACRO* def, ComPtr<ID3D11ComputeShader>& o) {
            ComPtr<ID3DBlob> b, err;
            if (FAILED(hr = D3DCompile(src, std::strlen(src), "PushCoreGrain", def, nullptr, ep, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err))) return false;
            return SUCCEEDED(hr = d11->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &o));
        };
        const struct { const char* ep; ComPtr<ID3D11ComputeShader>* o; } al[] = {{"GaGaussH", &g.gh}, {"GaGaussV", &g.gv}, {"GaBmean", &g.bm}, {"GaWarpBil", &g.wb},
            {"GaBlock", &g.bl}, {"GaPick", &g.pk}, {"GaMed3", &g.md}, {"GaMedian", &g.me}, {"GaCand", &g.ca}, {"GaField", &g.fd}, {"GaWarpBic", &g.wc},
            {"GaPix", &g.px}, {"GaQuarterMean", &g.qm}, {"GaCodesIn", &g.ci}};
        const D3D_SHADER_MACRO gad[2] = {{"GA_DOUBLE", "1"}, {nullptr, nullptr}};
        // P655g (R3b / N10): the merge set on an NV12 stream: GA_NV12 (GaCodesIn reads 8-bit luma, code << 2) and GM_NV12 below; P010 and the meter sets unchanged
        const bool nv = !g.meter && gmm.nv12; const D3D_SHADER_MACRO gan[2] = {{"GA_NV12", "1"}, {nullptr, nullptr}};
        for (const auto& a : al) if (!comp(gq::kHlslAlign, a.ep, g.alignDbl ? gad : nv ? gan : nullptr, *a.o)) return bad(a.ep, hr);
        static const bool blPert = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_BLOCK_PERTURB"); return e && std::strcmp(e, "1") == 0; }();   // P564 TEST ONLY negative control
        const D3D_SHADER_MACRO bpd[2] = {{"GA_BLK_PERTURB", "1"}, {nullptr, nullptr}};
        if (!g.alignDbl && !comp(gq::kHlslAlign, "GaBlockS", blPert ? bpd : nullptr, g.blS)) return bad("GaBlockS", hr);   // P562 B1 (float set)
        const D3D_SHADER_MACRO pk16[2] = {{"GA_PK_L", "16"}, {nullptr, nullptr}}, pk64[2] = {{"GA_PK_L", "64"}, {nullptr, nullptr}};
        if (!g.alignDbl && (!comp(gq::kHlslAlign, "GaPickP", pk16, g.pkP16) || !comp(gq::kHlslAlign, "GaPickP", pk64, g.pkP64))) return bad("GaPickP", hr);   // P564 A2 (float set)
        {   // P564 TEST ONLY: name the block-sum and pick kernels of this set (A/B runs self-evident)
            const bool bo = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_BLOCK_OLD"); return e && std::strcmp(e, "1") == 0; }();
            const bool po = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_PICK_OLD"); return e && std::strcmp(e, "1") == 0; }();
            veyra::log::info("pushcore", std::format("TEST ONLY grain align kernels ({}): block sums {}; pick {}", g.alignDbl ? "double meter set" : g.meter ? "float meter control set" : "float merge set",
                g.alignDbl ? "GaBlock (double)" : bo ? "GaBlock OLD (PUSHMPC_TEST_GRAIN_BLOCK_OLD=1; GaBlockS for none)" : blPert ? "GaBlockS PERTURBED +1 ulp (PUSHMPC_TEST_GRAIN_BLOCK_PERTURB=1, negative control)" : "GaBlockS (group-shared, R 1..8; GaBlock above R 8)",
                g.alignDbl ? "GaPick (double)" : po ? "GaPick OLD serial (PUSHMPC_TEST_GRAIN_PICK_OLD=1)" : "GaPickP parallel at <= 16384 cells per dispatch (64 lanes at nn > 128, 16 at nn > 32); serial GaPick above 16384 cells and at R <= 2"));
        }
        const D3D_SHADER_MACRO gmn[2] = {{"GM_NV12", "1"}, {nullptr, nullptr}};   // P655g: NV12 merge kernels (8-bit in x4, round(q / 4) out)
        if (!g.meter && !comp(gq::kHlsl, "GmWarp", nv ? gmn : nullptr, g.warp)) return bad("GmWarp", hr);
        const D3D_SHADER_MACRO wsf[3] = {{"GM_WSF", "1"}, {nv ? "GM_NV12" : nullptr, "1"}, {nullptr, nullptr}};
        const char* eps[4] = {"GmH1", "GmV1", "GmH2", "GmV2"};
        for (int i = 0; i < 4 && !g.meter; ++i) if (!comp(gq::kHlsl, eps[i], wsf, g.mf[i])) return bad(eps[i], hr);
        if (!g.meter && !comp(gq::kHlsl, "GmCut", wsf, g.cutW)) return bad("GmCut (GM_WSF)", hr);   // P620g
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(gq::AlignConsts); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(hr = d11->CreateBuffer(&bd, nullptr, &g.cbA))) return bad("align constants", hr);
        bd.ByteWidth = sizeof(gq::Consts); if (FAILED(hr = d11->CreateBuffer(&bd, nullptr, &g.cbM))) return bad("merge constants", hr);
        if (g.full) { const D3D_SHADER_MACRO ms[2] = {{grainMergeMedExact() ? "GA_MED_EXACT" : "GA_MED_STRIDE", "1"}, {nullptr, nullptr}};   // P560 / P588g TEST ONLY
            if (!comp(gq::kHlslAlign, "GaMedian", ms, g.meS)) return bad(grainMergeMedExact() ? "GaMedian exact" : "GaMedian stride stand-in", hr); }
        const uint32_t C = kGm2C, T = (g.cw / 8) * (g.ch / 8);   // P560: the chain's size (512 x 512 = the crop unless the FULL knob)
        auto mkb = [&](Gm2Buf& r, UINT n, UINT stride) { D3D11_BUFFER_DESC d{}; d.ByteWidth = n * stride; d.BindFlags = D3D11_BIND_UNORDERED_ACCESS; d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; d.StructureByteStride = stride;
            return SUCCEEDED(hr = d11->CreateBuffer(&d, nullptr, &r.b)) && SUCCEEDED(hr = d11->CreateUnorderedAccessView(r.b.Get(), nullptr, &r.u)); };
        if (!mkb(g.bq, 289 * T, g.alignDbl ? 8 : 4) || (g.alignDbl && !mkb(g.wd, C * C, 8)) || !mkb(g.cl, T, 16) || !mkb(g.be, T, 16) || !mkb(g.fm, T, 8) || !mkb(g.gmd, 1, 8)) return bad("align buffers", hr);
        if (!g.meter) {   // P515: the meter set = the align shaders, constants and buffers (its source is the capture); P518: + the phasecorr objects below
        D3D11_TEXTURE2D_DESC d{}; d.Width = C; d.Height = C; d.MipLevels = 1; d.ArraySize = 1; d.Format = nv ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010; d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = nv ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;   // P655g: NV12 crops = the luma plane as R8_UINT
        for (int k = 0; k < 3; ++k) if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.crop[k])) || FAILED(hr = d11->CreateShaderResourceView(g.crop[k].Get(), &rv, &g.cropV[k]))) return bad("crop", hr);
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        { D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = nv ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
          if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.outT)) || FAILED(hr = d11->CreateUnorderedAccessView(g.outT.Get(), &uv, &g.outU))) return bad("crop out", hr); }
        d.Width = C / 4; d.Height = C / 4; d.Format = DXGI_FORMAT_R32_FLOAT; d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (int k = 0; k < 3; ++k) if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.qs[k]))) return bad("means staging", hr);
        }   // !g.meter
        {   // R7b-5e-2b (P476): the GPU seed iff doubles + extended doubles (and not PUSHMPC_TEST_GRAIN_MERGE_CPUSEED=1); any failure -> the CPU seed
            D3D11_FEATURE_DATA_DOUBLES fdd{}; D3D11_FEATURE_DATA_D3D11_OPTIONS fo{};
            const bool dbl = SUCCEEDED(d11->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &fdd, sizeof fdd)) && fdd.DoublePrecisionFloatShaderOps
                && SUCCEEDED(d11->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &fo, sizeof fo)) && fo.ExtendedDoublesShaderInstructions;
            const char* ce = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_CPUSEED"); const bool forceCpu = !g.meter && ce && std::strcmp(ce, "1") == 0;
            const char* why = !dbl ? "no D3D11 (extended) doubles" : forceCpu ? "PUSHMPC_TEST_GRAIN_MERGE_CPUSEED=1" : nullptr;
            if (!why) {
                const int n = int(C / 4); std::vector<double> wtab, tw; gq::PcPhaseCorrTables(n, wtab, tw);
                const D3D_SHADER_MACRO tex[2] = {{"PC_TEX", "1"}, {nullptr, nullptr}}, sdm1[3] = {{"GA_SD_SEED", "1"}, {nv ? "GA_NV12" : nullptr, "1"}, {nullptr, nullptr}},   // P655g: + GA_NV12 on NV12
                    sdm2[3] = {{"GA_SD_SEED", "1"}, {"GA_DOUBLE", "1"}, {nullptr, nullptr}};   // P518: the meter double set's seeded kernels also GA_DOUBLE
                const D3D_SHADER_MACRO* sdm = g.alignDbl ? sdm2 : sdm1;
                auto mks = [&](ComPtr<ID3D11Buffer>& b, ComPtr<ID3D11ShaderResourceView>* s, ComPtr<ID3D11UnorderedAccessView>* u, UINT cnt, UINT stride, const void* init) {
                    D3D11_BUFFER_DESC bd2{}; bd2.ByteWidth = cnt * stride; bd2.Usage = init ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
                    bd2.BindFlags = (s ? D3D11_BIND_SHADER_RESOURCE : 0) | (u ? D3D11_BIND_UNORDERED_ACCESS : 0); bd2.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd2.StructureByteStride = stride;
                    D3D11_SUBRESOURCE_DATA sd{init, 0, 0};
                    return SUCCEEDED(hr = d11->CreateBuffer(&bd2, init ? &sd : nullptr, &b)) && (!s || SUCCEEDED(hr = d11->CreateShaderResourceView(b.Get(), nullptr, s->ReleaseAndGetAddressOf())))
                        && (!u || SUCCEEDED(hr = d11->CreateUnorderedAccessView(b.Get(), nullptr, u->ReleaseAndGetAddressOf()))); };
                D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = 16; cbd.Usage = D3D11_USAGE_DEFAULT; cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                D3D11_BUFFER_DESC sbd{}; sbd.ByteWidth = 16; sbd.Usage = D3D11_USAGE_STAGING; sbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (!comp(gq::kHlslPhaseCorr, "PcMean", tex, g.pcMean) || !comp(gq::kHlslPhaseCorr, "PcPrep", tex, g.pcPrep) || !comp(gq::kHlslPhaseCorr, "PcFft", tex, g.pcFft)
                    || !comp(gq::kHlslPhaseCorr, "PcCross", tex, g.pcCross) || !comp(gq::kHlslPhaseCorr, "PcArg", tex, g.pcArg)
                    || (grainMergeCutG() && !comp(gq::kHlslPhaseCorr, "PcSub", tex, g.pcSub))) why = "phasecorr compile";   // P644g: PcSub only with CUT=g
                else if (!comp(gq::kHlslAlign, "GaCodesIn", sdm, g.ci2) || !comp(gq::kHlslAlign, "GaPix", sdm, g.px2)) why = "seeded align compile";
                else if (FAILED(hr = d11->CreateBuffer(&cbd, nullptr, &g.cbP))) why = "phasecorr constants";
                else if (!mks(g.winB, &g.winS, nullptr, UINT(n), 16, wtab.data()) || !mks(g.twB, &g.twS, nullptr, UINT(2 * (n - 1)), 16, tw.data())
                    || !mks(g.pcB, nullptr, &g.pcBU, UINT(3 * n * n), 16, nullptr) || !mks(g.pcMn, nullptr, &g.pcMnU, 2, 8, nullptr)
                    || !mks(g.sdB[0], &g.sdS[0], &g.sdU[0], 1, 16, nullptr) || !mks(g.sdB[1], &g.sdS[1], &g.sdU[1], 1, 16, nullptr)
                    || (grainMergeCutG() && (!mks(g.sfB[0], &g.sfS[0], &g.sfU[0], 1, 16, nullptr) || !mks(g.sfB[1], &g.sfS[1], &g.sfU[1], 1, 16, nullptr)))) why = "phasecorr buffers";   // P644g: sfB only with CUT=g
                else if (FAILED(hr = d11->CreateBuffer(&sbd, nullptr, &g.sdSt[0])) || FAILED(hr = d11->CreateBuffer(&sbd, nullptr, &g.sdSt[1]))) why = "seed staging";
                else g.pcGpu = true;
            }
            if (g.meter) veyra::log::info("pushcore", g.pcGpu ? std::string(g.alignDbl ? "TEST ONLY GPU meter align: the GPU seed objects are ready (double set)" : "TEST ONLY GPU meter align: the GPU seed objects are ready (float control set)")
                : std::format("TEST ONLY GPU meter align: no GPU seed objects: {} (0x{:08x})", why ? why : "?", uint32_t(hr)));
            else veyra::log::info("pushcore", g.pcGpu ? std::string("TEST ONLY grain merge =2: the seed is the GPU phasecorr (double), no CPU wait")
                : std::format("TEST ONLY grain merge =2: the seed is the CPU phasecorr (waits on the means): {} (0x{:08x})", why, uint32_t(hr)));
        }
        g.init = true;
        if (g.meter) return true;
        veyra::log::info("pushcore", std::format("TEST ONLY PUSHMPC_TEST_GRAIN_MERGE=2: the chain arm (seed, GPU align, GPU warp, merge) on the tile ({},{}) {}; the rest of the centre frame as =1", g.cx, g.cy, C));
        return true;
    }
    bool gm2Init() { return gm2Init(gm2); }
    // P516 (step 3b part 2): the align chain factored out of gm2Run, on any state: seeded neighbour codes -> centre / neighbour pyramids ->
    // levels 3..0 -> 2 refine passes -> GaPix (+ seed) into fl[n] (C x C RG32, n = 0 / 1 = the neighbours src[1] / src[2]). src[k] + (oy[k], ox[k])
    // = the source of crop k (0 = centre); only GaCodesIn reads the origin. seed: the integer seeds in the constants, or null = the =2 arm's GPU
    // seed (Sd at t4, ci2 / px2). centre: the centre's unseeded codes if the caller has them (the =2 arm), else made here. The caller saves and
    // restores the CS state and sets g.next. The =2 arm (gm2) runs the same code, the same calls and pool order as before P516.
    // P588g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_MEDDUMP=path (FULL arm): the chain runs' Fm (the previous level's field) and Gm (the median candidate)
    // per neighbour and level (the first 40 runs), appended as {u32 n, l, PNY, PNX; float2 Fm[PNY*PNX]; float2 Gm} after the median dispatch (blocking Map: a test-only stall)
    void gm2MedDump(Gm2State& g, int n, int l, uint32_t pny, uint32_t pnx) {
        static const char* path = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_MEDDUMP"); static int left = 6 * 40;   // the first 40 chain runs (both neighbours, levels 2..0)
        if (!path || !*path || left <= 0) return; const bool say = left > 6 * 40 - 6; --left;
        const uint32_t N = pny * pnx; std::vector<uint32_t> rec{uint32_t(n), uint32_t(l), pny, pnx}; rec.resize(4 + 2 * N + 2);
        auto rd = [&](ID3D11Buffer* b, UINT bytes, void* dst) { D3D11_BUFFER_DESC d{}; d.ByteWidth = bytes; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Buffer> s; if (FAILED(d11->CreateBuffer(&d, nullptr, &s))) return false; D3D11_BOX bx{0, 0, 0, bytes, 1, 1};
            imm->CopySubresourceRegion(s.Get(), 0, 0, 0, 0, b, 0, &bx); D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(imm->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
            std::memcpy(dst, m.pData, bytes); imm->Unmap(s.Get(), 0); return true; };
        if (!rd(g.fm.b.Get(), N * 8, rec.data() + 4) || !rd(g.gmd.b.Get(), 8, rec.data() + 4 + 2 * N)) { veyra::log::warn("pushcore", "TEST ONLY grain median dump: read-back failed"); return; }
        if (FILE* f = std::fopen(path, "ab")) { std::fwrite(rec.data(), 4, rec.size(), f); std::fclose(f); }
        if (say) veyra::log::info("pushcore", std::format("TEST ONLY grain median dump: neighbour {} level {} ({} x {} tiles) written (first run; up to 40 runs)", n, l, pnx, pny));
    }
    // P594g TEST ONLY (MEDSYN=1): overwrite Fm (N float2) with distinct values (rank - N/2) / 16 + (rank^2 mod 97 + c) / 4096 + offset (uneven), shuffled per component by a fixed LCG
    void gm2MedSyn(Gm2State& g, int n, int l, uint32_t N) {
        static int left = 6 * 40; static int no = 0; if (left <= 0) return; --left; const int r = no++;
        std::vector<float> v(size_t(N) * 2); uint64_t st = 0x9E3779B97F4A7C15ull ^ (uint64_t(r) << 20) ^ (uint64_t(n) << 8) ^ uint64_t(l);
        auto rnd = [&] { st = st * 6364136223846793005ull + 1442695040888963407ull; return uint32_t(st >> 33); };
        for (int c = 0; c < 2; ++c) { std::vector<float> a(N); const float off = float(int(rnd() % 64u) - 32) / 8.0f;
            for (uint32_t i = 0; i < N; ++i) a[i] = float(int(i) - int(N / 2)) / 16.0f + float((uint64_t(i) * i) % 97u + uint32_t(c)) / 4096.0f + off;   // strictly increasing, uneven spacing
            for (uint32_t i = N; i > 1; --i) std::swap(a[i - 1], a[rnd() % i]);
            for (uint32_t i = 0; i < N; ++i) v[size_t(i) * 2 + c] = a[i]; }
        D3D11_BOX bx{0, 0, 0, N * 8, 1, 1}; imm->UpdateSubresource(g.fm.b.Get(), 0, &bx, v.data(), 0, 0);
        if (r == 0) veyra::log::info("pushcore", std::format("TEST ONLY grain median KNOWN-ANSWER field (MEDSYN=1): Fm overwritten with {} distinct shuffled values per component before the median (first 40 runs; output invalid)", N));
    }
    void gm2Chain(Gm2State& g, ID3D11ShaderResourceView* const src[3], const unsigned oy[3], const unsigned ox[3], Gm2Tex* centre, const int (*seed)[2], int rf, Gm2Tex* fl[2]) {
        namespace gq = pushmpc::grainmerge;
        const uint32_t W = g.cw, H = g.ch; rf = std::clamp(rf, 1, kGm2RC);   // P560: W x H = the chain's size (the 512 crop unless FULL)
        const UINT nu = g.alignDbl ? 8 : 7;
        ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
        auto run = [&](ID3D11ComputeShader* cs, const gq::AlignConsts& c, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, ID3D11ShaderResourceView* p, ID3D11ShaderResourceView* su,
                       ID3D11UnorderedAccessView* ao, ID3D11UnorderedAccessView* po, UINT gx, UINT gy, UINT gz) {
            imm->UpdateSubresource(g.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, g.cbA.GetAddressOf());
            ID3D11ShaderResourceView* sv[4] = {a, b, p, su}; ID3D11UnorderedAccessView* uv[8] = {ao, g.bq.u.Get(), g.cl.u.Get(), g.be.u.Get(), g.fm.u.Get(), po, g.gmd.u.Get(), g.wd.u.Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, nu, uv, nullptr); imm->Dispatch(gx, gy, gz); ++gmPD; ++gmPU; gmPG += uint64_t(gx) * gy * gz;   // P545 counts
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, nu, nuu, nullptr);
        };
        auto dset = [&](gq::AlignConsts& c, double lam, int refine) {   // notes-p512 gpuchain dset(): the double PEND bits + the refine flag
            if (!g.alignDbl) return; const double p = 1e-3 + lam * 256.0; uint64_t u; std::memcpy(&u, &p, 8); c.pc0 = unsigned(u); c.pc1 = unsigned(u >> 32); c.pad0 = refine;
        };
        static const bool blOld = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_BLOCK_OLD"); return e && std::strcmp(e, "1") == 0; }();   // P562 TEST ONLY: the old GaBlock (A/B)
        auto bS = [&](int R) { return !g.alignDbl && !blOld && g.blS && R >= 1 && R <= 8; };   // P562 B1: group-shared block sums (bit-identical)
        static const bool pkOld = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_PICK_OLD"); return e && std::strcmp(e, "1") == 0; }();   // P564 TEST ONLY: the serial GaPick (A/B)
        auto pick = [&](const gq::AlignConsts& c, ID3D11ShaderResourceView* pc, uint32_t nx, uint32_t ny, int R) {   // P564 A2: parallel pick (bit-identical)
            // P565: GaPickP only on dispatches with few cells (4K L3/L2); serial GaPick fills the GPU above that (P564 profile: L1 32K cells 1.07x, L0 130K 2.5x slower parallel)
            constexpr uint64_t kPkMaxCells = 16384;
            const int nn = (2 * R + 1) * (2 * R + 1); const uint32_t L = (uint64_t(nx) * ny <= kPkMaxCells) ? (nn > 128 ? 64u : nn > 32 ? 16u : 0u) : 0u;
            ID3D11ComputeShader* cs = (!g.alignDbl && !pkOld && L) ? (L == 64 ? g.pkP64.Get() : g.pkP16.Get()) : nullptr;
            {   // P565 TEST ONLY: name the pick kernel once per (set, cells, R): the per-level choice is visible in the log
                static std::mutex mx; static std::set<std::tuple<int, uint32_t, uint32_t, int>> seen;
                const int set = g.alignDbl ? 2 : g.meter ? 1 : 0; std::lock_guard<std::mutex> lk(mx);
                if (seen.size() < 64 && seen.insert({set, nx, ny, R}).second)
                    veyra::log::info("pushcore", std::format("TEST ONLY grain pick ({}): {}x{} = {} cells, R {}: {}", set == 2 ? "double meter set" : set == 1 ? "float meter control set" : "float merge set",
                        nx, ny, uint64_t(nx) * ny, R, cs ? std::format("GaPickP {} lanes (<= {} cells)", L, kPkMaxCells) : g.alignDbl ? std::string("GaPick (double)") : pkOld ? std::string("GaPick serial (PUSHMPC_TEST_GRAIN_PICK_OLD=1)") : std::format("GaPick serial ({})", nn > 32 ? std::format("> {} cells", kPkMaxCells) : std::string("R <= 2"))));
            }
            if (!cs) { run(g.pk.Get(), c, nullptr, nullptr, pc, nullptr, nullptr, nullptr, (nx + 7) / 8, (ny + 7) / 8, 1); return; }
            const uint32_t G = (nx * ny + (64 / L) - 1) / (64 / L);
            run(cs, c, nullptr, nullptr, pc, nullptr, nullptr, nullptr, std::min<uint32_t>(G, 32768u), (G + 32767u) / 32768u, 1);
        };
        auto R32 = DXGI_FORMAT_R32_FLOAT, RG32 = DXGI_FORMAT_R32G32_FLOAT;
        auto codes = [&](int k, int sy, int sx) -> Gm2Tex& { gq::AlignConsts c = gq::MakeAlignConsts(H, W, 1, 0, 1, 0, false); c.SY = float(sy); c.SX = float(sx); c.OY = oy[k]; c.OX = ox[k];
            Gm2Tex& o = gm2Mk(g, W, H, R32); run(g.ci.Get(), c, nullptr, nullptr, nullptr, src[k], o.u.Get(), nullptr, (W + 7) / 8, (H + 7) / 8, 1); return o; };
        auto gauss = [&](const Gm2Tex& i) -> Gm2Tex& { gq::AlignConsts c = gq::MakeAlignConsts(i.h, i.w, 1, 0, 1, 0, false); Gm2Tex& t = gm2Mk(g, i.w, i.h, R32); Gm2Tex& o = gm2Mk(g, i.w, i.h, R32);
            run(g.gh.Get(), c, i.s.Get(), nullptr, nullptr, nullptr, t.u.Get(), nullptr, (i.w + 7) / 8, (i.h + 7) / 8, 1); run(g.gv.Get(), c, t.s.Get(), nullptr, nullptr, nullptr, o.u.Get(), nullptr, (i.w + 7) / 8, (i.h + 7) / 8, 1); return o; };
        auto bmean = [&](const Gm2Tex& i) -> Gm2Tex& { uint32_t w = i.w / 2, h = i.h / 2; gq::AlignConsts c = gq::MakeAlignConsts(h, w, 1, 0, 1, 0, false); Gm2Tex& o = gm2Mk(g, w, h, R32);
            run(g.bm.Get(), c, i.s.Get(), nullptr, nullptr, nullptr, o.u.Get(), nullptr, (w + 7) / 8, (h + 7) / 8, 1); return o; };
        gmPMark(3);   // P545 TEST ONLY profile marks (no-op unless on)
        if (!centre) centre = &codes(0, 0, 0);
        // the seeded inputs: GPU seed straight from Sd (t4, GA_SD_SEED) or the integers in the constants
        auto codesS = [&](int n) -> Gm2Tex& {
            if (seed) return codes(1 + n, seed[n][0], seed[n][1]);
            gq::AlignConsts c = gq::MakeAlignConsts(H, W, 1, 0, 1, 0, false); c.OY = oy[1 + n]; c.OX = ox[1 + n]; Gm2Tex& o = gm2Mk(g, W, H, R32); ID3D11ShaderResourceView* s4 = g.sdS[n].Get();
            imm->CSSetShaderResources(4, 1, &s4); run(g.ci2.Get(), c, nullptr, nullptr, nullptr, src[1 + n], o.u.Get(), nullptr, (W + 7) / 8, (H + 7) / 8, 1);
            imm->CSSetShaderResources(4, 1, nul); return o; };
        // P609g TEST ONLY (FULLDUMP dump frame only): Call (k, bv, sv) per tile after each pick -> <prefix>.calls<n>.bin in the reference's --alignf layout
        // {int32 ny, nx, R; int32 k[T]; f32 bv[T]; f32 sv[T]} (blocking read-back: a test-only stall); the first record of a neighbour truncates its file
        bool cdFirst[2] = {true, true};
        auto callDump = [&](int n, uint32_t ny, uint32_t nx, int R) { if (g.callDump.empty()) return; const uint32_t T = ny * nx; std::vector<float> v(size_t(T) * 4);
            D3D11_BUFFER_DESC d{}; d.ByteWidth = T * 16; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ComPtr<ID3D11Buffer> st; bool ok = SUCCEEDED(d11->CreateBuffer(&d, nullptr, &st));
            if (ok) { D3D11_BOX bx{0, 0, 0, T * 16, 1, 1}; imm->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, g.cl.b.Get(), 0, &bx); D3D11_MAPPED_SUBRESOURCE m{};
                ok = SUCCEEDED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)); if (ok) { std::memcpy(v.data(), m.pData, size_t(T) * 16); imm->Unmap(st.Get(), 0); } }
            if (!ok) { veyra::log::warn("pushcore", "TEST ONLY grain pick dump (P609g): read-back failed"); return; }
            std::vector<int32_t> k(T); std::vector<float> bv(T), sv(T); for (uint32_t t = 0; t < T; ++t) { k[t] = int32_t(v[size_t(t) * 4]); bv[t] = v[size_t(t) * 4 + 1]; sv[t] = v[size_t(t) * 4 + 2]; }
            if (FILE* f = std::fopen((g.callDump + ".calls" + std::to_string(n) + ".bin").c_str(), cdFirst[n] ? "wb" : "ab")) { const int32_t h[3] = {int32_t(ny), int32_t(nx), R};
                std::fwrite(h, 4, 3, f); std::fwrite(k.data(), 4, T, f); std::fwrite(bv.data(), 4, T, f); std::fwrite(sv.data(), 4, T, f); std::fclose(f); cdFirst[n] = false; } };
        // P619g (R3a item 2): the FULL chain is cut into submits (imm->Flush) per dispatch group: centre pyramid, each neighbour pyramid, each level,
        // each refine iteration, the pix pass. Output unchanged (a Flush only hands the queued work to the GPU). PUSHMPC_TEST_GRAIN_MERGE_NOSPLIT=1 = one submit (A/B for R2).
        static const bool noSplit = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_NOSPLIT"); return e && std::strcmp(e, "1") == 0; }();
        auto split = [&] { if (g.full && !noSplit) { imm->Flush(); ++g.splits; } };
        // the centre pyramid (once), then per neighbour: seeded neighbour pyramid, align chain, refine, pix + seed
        Gm2Tex* lt[4]; lt[0] = &gauss(*centre); for (int l = 1; l < 4; ++l) lt[l] = &bmean(gauss(*lt[l - 1]));
        split();
        for (int n = 0; n < 2; ++n) {
            gmPMark(3);
            Gm2Tex* ln[4]; ln[0] = &gauss(codesS(n)); for (int l = 1; l < 4; ++l) ln[l] = &bmean(gauss(*ln[l - 1]));
            split();
            for (int l = 3; l >= 0; --l) {
                gmPMark(7 - l);
                const uint32_t lw = lt[l]->w, lh = lt[l]->h; const gq::AlignConsts c0 = gq::MakeAlignConsts(lh, lw, 4, 1.0, 0.98, 0, false);   // P560: per-axis (crop: 512 >> l both)
                const int nc = l == 3 ? 1 : 3; Gm2Tex* P[3] = {};
                if (l == 3) { P[0] = &gm2Mk(g, c0.NX, c0.NY, RG32); const float z[4] = {}; imm->ClearUnorderedAccessViewFloat(P[0]->u.Get(), z); ++gmPCp; }
                else {
                    gmPS(l, 0);
                    if (g.full) {   // P560 TEST ONLY stand-in: the median of a strided subsample (<= 1024 tiles, one group); P588g: MEDIAN=exact = the exact median of all N
                        gq::AlignConsts cs = c0; const uint32_t N = c0.PNY * c0.PNX; cs.pa1 = (N + 1023) / 1024;
                        if (!g.medLogged) veyra::log::info("pushcore", grainMergeMedExact() ? std::format("TEST ONLY grain merge FULL: EXACT median at level {}: {} tiles (radix select, one group)", l, N)
                            : std::format("TEST ONLY grain merge FULL: median STAND-IN at level {}: {} tiles, stride {}, {} samples", l, N, cs.pa1, (N + cs.pa1 - 1) / cs.pa1));
                        if (l == 0) g.medLogged = true;
                        if (grainMergeMedSyn()) gm2MedSyn(g, n, l, N);   // P594g TEST ONLY known-answer field
                        run(g.meS.Get(), cs, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, 1, 1, 1);
                        gm2MedDump(g, n, l, c0.PNY, c0.PNX); }
                    else run(g.me.Get(), c0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, 1, 1, 1);
                    gmPS(l, 1); for (int k = 0; k < 3; ++k) { P[k] = &gm2Mk(g, c0.NX, c0.NY, RG32); gq::AlignConsts cc = c0; cc.CI = k;
                        run(g.ca.Get(), cc, nullptr, nullptr, nullptr, nullptr, nullptr, P[k]->u.Get(), (c0.NX + 7) / 8, (c0.NY + 7) / 8, 1); }
                }
                for (int k = 0; k < nc; ++k) {   // search (gpuchain's): warp_bil by the candidate, block sums, pick
                    const int R = l == 3 ? kGm2RC : rf, nn = 2 * R + 1; gq::AlignConsts c = gq::MakeAlignConsts(lh, lw, R, l == 3 ? 0.0 : 1.0, 0.98, k, l == 0); dset(c, l == 3 ? 0.0 : 1.0, 0);
                    Gm2Tex& wn = gm2Mk(g, lw, lh, R32);
                    gmPS(l, 2); run(g.wb.Get(), c, nullptr, ln[l]->s.Get(), P[k]->s.Get(), nullptr, wn.u.Get(), nullptr, (lw + 7) / 8, (lh + 7) / 8, 1);
                    gmPS(l, 3); if (bS(R)) run(g.blS.Get(), c, lt[l]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, (lw / 8 + 7) / 8, (lh / 8 + 7) / 8, 1);
                    else run(g.bl.Get(), c, lt[l]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, (lw / 8 + 7) / 8, (lh / 8 + 7) / 8, UINT(nn * nn));
                    gmPS(l, 4); pick(c, P[k]->s.Get(), c.NX, c.NY, R); callDump(n, c.NY, c.NX, R);
                }
                const gq::AlignConsts cm = gq::MakeAlignConsts(lh, lw, 1, 0, 1, 0, false);
                gmPS(l, 5); run(g.md.Get(), cm, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, (cm.NX + 7) / 8, (cm.NY + 7) / 8, 1);
                split();
            }
            gmPMark(8);
            gq::AlignConsts cr = gq::MakeAlignConsts(H, W, 1, 0.0, 1.0, 0, true); dset(cr, 0.0, 1); const uint32_t NY = cr.NY, NX = cr.NX;
            Gm2Tex* Fc = &gm2Mk(g, NX, NY, RG32); { gq::AlignConsts c = cr; c.CI = 0; run(g.fd.Get(), c, nullptr, nullptr, nullptr, nullptr, nullptr, Fc->u.Get(), (NX + 7) / 8, (NY + 7) / 8, 1); }
            for (int it = 0; it < 2; ++it) {
                Gm2Tex& wn = gm2Mk(g, W, H, R32);
                run(g.wc.Get(), cr, nullptr, ln[0]->s.Get(), Fc->s.Get(), nullptr, wn.u.Get(), nullptr, (W + 7) / 8, (H + 7) / 8, 1);
                if (bS(1)) run(g.blS.Get(), cr, lt[0]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, (W / 8 + 7) / 8, (H / 8 + 7) / 8, 1);
                else run(g.bl.Get(), cr, lt[0]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, (W / 8 + 7) / 8, (H / 8 + 7) / 8, 9);
                pick(cr, Fc->s.Get(), NX, NY, 1); callDump(n, NY, NX, 1);
                Gm2Tex& Fn = gm2Mk(g, NX, NY, RG32); gq::AlignConsts c = cr; c.CI = 1; run(g.fd.Get(), c, nullptr, nullptr, nullptr, nullptr, nullptr, Fn.u.Get(), (NX + 7) / 8, (NY + 7) / 8, 1); Fc = &Fn;
                split();
            }
            gmPMark(9);
            fl[n] = &gm2Mk(g, W, H, RG32); gq::AlignConsts cp = cr;
            if (seed) { cp.SY = float(seed[n][0]); cp.SX = float(seed[n][1]); run(g.px.Get(), cp, nullptr, nullptr, Fc->s.Get(), nullptr, nullptr, fl[n]->u.Get(), (W + 7) / 8, (H + 7) / 8, 1); }
            else { ID3D11ShaderResourceView* s4 = g.sdS[n].Get(); imm->CSSetShaderResources(4, 1, &s4);
                run(g.px2.Get(), cp, nullptr, nullptr, Fc->s.Get(), nullptr, nullptr, fl[n]->u.Get(), (W + 7) / 8, (H + 7) / 8, 1); imm->CSSetShaderResources(4, 1, nul); }
            split();
        }
    }
    // P516 (step 3b part 2, TEST ONLY, PUSHMPC_TEST_GPU_METER_ALIGN=1): once per process, the first triplet whose staging reaches state 2: tile
    // kGmATile of it through the meter's CPU align (ref::fe::phasecorr + align, RC/RF = kMeterRC/kMeterRF, run here on the staging read with a
    // blocking Map: a test-only stall) and through gm2Chain on gmA (double kernels) from the DEFAULT copy (dsrv) with the CPU's integer seeds;
    // the flows (fy, fx per pixel, neighbour slot 0 then slot 2) compared bit for bit and logged; PUSHMPC_TEST_GPU_METER_ALIGN_DUMP=path writes
    // path.gpu / path.cpu / path.gpu4 (the negative control: the same chain with RF 4). The worker's own CPU meter is unchanged.
    // P517: PUSHMPC_TEST_GPU_METER_ALIGN_TILES = "all" (tiles 0..15) or a list of tile numbers (unset: tile 5, P516); _TRIPLETS = N (default 1):
    // the first N triplets whose staging reaches state 2. With TILES set, the dumps are per tile: path.s<shot>.p<triplet>.t<j>.<ext>.
    static constexpr int kGmATile = 5;
    static const std::vector<int>& gmATiles() { static const std::vector<int> v = [] { std::vector<int> r; const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_TILES");
        if (!e || !*e) { r.push_back(kGmATile); return r; }
        if (std::string(e) == "all") { for (int j = 0; j < pushmpc::grainmeter::kGrid * pushmpc::grainmeter::kGrid; ++j) r.push_back(j); return r; }
        for (const char* p = e; *p;) { char* q = nullptr; const long v2 = std::strtol(p, &q, 10); if (q == p) { ++p; continue; }
            if (v2 >= 0 && v2 < pushmpc::grainmeter::kGrid * pushmpc::grainmeter::kGrid) r.push_back(int(v2)); p = q; }
        if (r.empty()) r.push_back(kGmATile); return r; }(); return v; }
    static bool gmATilesSet() { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_TILES"); return e && *e; }
    static int gmATriplets() { static const int n = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_TRIPLETS"); const int v = e ? std::atoi(e) : 1; return std::clamp(v, 1, 64); }(); return n; }
    int gmADone = 0; Gm2State gmF;   // gmF: the gate's negative control (the float align kernels on the same source; TEST ONLY)
    void gmADrive(GmStage& st) {
        namespace gm = pushmpc::grainmeter; namespace fe = pushmpc::grainmeter::ref::fe;
        static_assert(kGm2C == gm::kTile, "the chain's crop size is the meter tile");
        ++gmADone;
        if (!gmAInit() || !st.dsrv || !st.tex) return;
        const uint32_t C = kGm2C;
        static const std::string dump = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_DUMP"); return e ? std::string(e) : std::string(); }();
        // the CPU side: the three tiles converted as Worker::Convert, then the meter's own phasecorr + align
        D3D11_MAPPED_SUBRESOURCE m{};
        if (const HRESULT hr = imm->Map(st.tex.Get(), 0, D3D11_MAP_READ, 0, &m); FAILED(hr)) {
            veyra::log::warn("pushcore", std::format("TEST ONLY GPU meter align: staging Map failed 0x{:08x}, no gate", uint32_t(hr))); return; }
        const bool nv = gmFormat == DXGI_FORMAT_NV12; const size_t bpp = nv ? 1 : 2;
        const std::vector<int>& tiles = gmATiles(); std::vector<std::array<fe::Img, 3>> ims(tiles.size());
        for (size_t ti = 0; ti < tiles.size(); ++ti) for (int s = 0; s < gm::kSlots; ++s) {
            const int j = tiles[ti]; fe::Img& o = ims[ti][s]; o.H = o.W = gm::kTile; o.v.resize(size_t(gm::kTile) * gm::kTile);
            const size_t y0 = size_t(s) * 2048 + size_t(j / gm::kGrid) * gm::kTile, x0 = size_t(j % gm::kGrid) * gm::kTile * bpp;
            for (int y = 0; y < gm::kTile; ++y) { const uint8_t* p = static_cast<const uint8_t*>(m.pData) + (y0 + y) * m.RowPitch + x0; float* q = o.v.data() + size_t(y) * gm::kTile;
                for (int x = 0; x < gm::kTile; ++x) { if (nv) q[x] = float(uint32_t(p[x]) << 2); else { const uint16_t u = uint16_t(p[2 * x] | (p[2 * x + 1] << 8)); q[x] = float(u >> 6); } } }
        }
        imm->Unmap(st.tex.Get(), 0);
        if (nv) { veyra::log::info("pushcore", "TEST ONLY GPU meter align: NV12 capture, the GA_NV12 set is not built yet, no gate"); return; }
        ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[7] = {}; ID3D11UnorderedAccessView* oldUav[8] = {};
        imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, 7, oldSrv); imm->CSGetUnorderedAccessViews(0, 8, oldUav);
        D3D11_TEXTURE2D_DESC sd{}; sd.Width = C; sd.Height = C; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_R32G32_FLOAT; sd.SampleDesc = {1, 0};
        sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> rb; bool ok = SUCCEEDED(d11->CreateTexture2D(&sd, nullptr, &rb));
        std::shared_ptr<gm::TripFlows> feedFl; if (gpuMeterFlowsFeed() && tiles.size() == size_t(gm::kTiles)) feedFl = std::make_shared<gm::TripFlows>(gm::kTiles);   // P520
        for (size_t ti = 0; ti < tiles.size() && ok; ++ti) {
        const int j = tiles[ti]; const std::array<fe::Img, 3>& im = ims[ti];
        int seed[2][2] = {}; double gap[2] = {}; std::vector<float> cpu; cpu.reserve(size_t(4) * C * C); std::vector<double> es[2];
        using clk = std::chrono::steady_clock; auto ms = [](clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };   // P518: per-tile wall clock (info)
        const auto tC0 = clk::now();
        for (int k = 0; k < 2; ++k) {   // frontUnit's order: neighbour 0 = slot 0, neighbour 1 = slot 2
            const fe::Img& N = im[k == 0 ? 0 : 2]; const auto s = fe::phasecorr(im[1], N, &gap[k]); seed[k][0] = s.first; seed[k][1] = s.second;
            std::vector<fe::Rec> rec; const auto f = fe::align(im[1], N, s.first, s.second, fe::kMeterRC, fe::kMeterRF, rec, &es[k]);
            for (size_t i = 0; i < f.first.size(); ++i) { cpu.push_back(f.first[i]); cpu.push_back(f.second[i]); }
        }
        const auto tC1 = clk::now();
        // the GPU side: gm2Chain on gmA from the DEFAULT copy, origin = the tile in each slot; CS state saved / restored as gm2Run
        ID3D11ShaderResourceView* const src[3] = {st.dsrv.Get(), st.dsrv.Get(), st.dsrv.Get()};
        const unsigned ty = unsigned((j / gm::kGrid) * gm::kTile), tx = unsigned((j % gm::kGrid) * gm::kTile);
        const unsigned oy[3] = {2048 + ty, ty, 2 * 2048 + ty}, ox[3] = {tx, tx, tx};   // crop 0 = centre (slot 1), 1 = slot 0, 2 = slot 2
        bool nullSeed = false;   // P518: true = gm2Chain's GPU-seed path (seed = nullptr: ci2 / px2 read Sd from the seed stage)
        auto chain = [&](Gm2State& gs, int rf, std::vector<float>& out) {
            Gm2Tex* fl[2] = {}; gs.next = 0; gm2Chain(gs, src, oy, ox, nullptr, nullSeed ? nullptr : seed, rf, fl);
            out.clear(); out.reserve(size_t(4) * C * C);
            for (int n = 0; n < 2 && ok && !gs.broken; ++n) { imm->CopyResource(rb.Get(), fl[n]->t.Get()); D3D11_MAPPED_SUBRESOURCE mp{};
                if (FAILED(imm->Map(rb.Get(), 0, D3D11_MAP_READ, 0, &mp))) { ok = false; break; }
                for (uint32_t y = 0; y < C; ++y) { const float* r = reinterpret_cast<const float*>(static_cast<const uint8_t*>(mp.pData) + size_t(y) * mp.RowPitch); out.insert(out.end(), r, r + 2 * C); }
                imm->Unmap(rb.Get(), 0); }
        };
        const auto tG0 = clk::now();
        std::vector<float> gpu, gpu4, gpuF; if (ok) chain(gmA, fe::kMeterRF, gpu); const size_t k0 = gmA.next; const auto tG1 = clk::now(); if (ok) chain(gmA, 4, gpu4);
        // P518: the GPU seed on gmA (codes from dsrv at the tile origin -> GaQuarterMean -> the double phasecorr kernels -> Sd), read back and
        // compared with fe::phasecorr; its textures come from gmA's pool after the chain's (k0), so the pool order stays the same every tile
        int gsd[2][2] = {}; double ggp[2] = {}; bool gOk = false; std::vector<float> gpuN; double tS = 0, tN = 0;
        if (ok && gmA.pcGpu && !gmA.broken) {
            namespace gq = pushmpc::grainmerge; const auto tS0 = clk::now(); const UINT n = C / 4; gmA.next = k0;
            ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
            Gm2Tex* qm[3] = {};
            for (int k = 0; k < 3; ++k) {
                gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.OY = oy[k]; c.OX = ox[k]; Gm2Tex& o = gm2Mk(gmA, C, C, DXGI_FORMAT_R32_FLOAT);
                imm->UpdateSubresource(gmA.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(gmA.ci.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmA.cbA.GetAddressOf());
                { ID3D11ShaderResourceView* sv[4] = {nullptr, nullptr, nullptr, src[k]}; ID3D11UnorderedAccessView* uv[1] = {o.u.Get()};
                  imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch((C + 7) / 8, (C + 7) / 8, 1);
                  ++gmPD; ++gmPU; gmPG += uint64_t((C + 7) / 8) * ((C + 7) / 8);
                  imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
                gq::AlignConsts cq = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(gmA, C / 4, C / 4, DXGI_FORMAT_R32_FLOAT);
                imm->UpdateSubresource(gmA.cbA.Get(), 0, nullptr, &cq, 0, 0); imm->CSSetShader(gmA.qm.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmA.cbA.GetAddressOf());
                { ID3D11ShaderResourceView* sv[1] = {o.s.Get()}; ID3D11UnorderedAccessView* uv[1] = {m.u.Get()};
                  imm->CSSetShaderResources(0, 1, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch((C / 4 + 7) / 8, (C / 4 + 7) / 8, 1);
                  ++gmPD; ++gmPU; gmPG += uint64_t((C / 4 + 7) / 8) * ((C / 4 + 7) / 8);
                  imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
                qm[k] = &m;
            }
            auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
                const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(gmA.cbP.Get(), 0, nullptr, cb, 0, 0);
                imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmA.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); };
            for (int k = 0; k < 2; ++k) {   // as gm2Run: a = the centre means, b = the neighbour's (k = 0: slot 0, k = 1: slot 2)
                ID3D11ShaderResourceView* sv[4] = {qm[0]->s.Get(), qm[1 + k]->s.Get(), gmA.winS.Get(), gmA.twS.Get()};
                ID3D11UnorderedAccessView* uv[3] = {gmA.pcBU.Get(), gmA.pcMnU.Get(), gmA.sdU[k].Get()};
                imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
                pc(gmA.pcMean.Get(), 0, 0, 0, 2, 1); pc(gmA.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
                pc(gmA.pcFft.Get(), 0, 0, 0, n, 2); pc(gmA.pcFft.Get(), 0, 1, 0, n, 2);
                pc(gmA.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
                pc(gmA.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gmA.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
                pc(gmA.pcArg.Get(), 0, 0, 0, 1, 1);
                imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 3, nuu, nullptr);
                imm->CopyResource(gmA.sdSt[k].Get(), gmA.sdB[k].Get());
            }
            gOk = true; for (int k = 0; k < 2 && gOk; ++k) { D3D11_MAPPED_SUBRESOURCE mp{};
                if (FAILED(imm->Map(gmA.sdSt[k].Get(), 0, D3D11_MAP_READ, 0, &mp))) { gOk = false; break; }
                uint32_t u[4]; std::memcpy(u, mp.pData, 16); imm->Unmap(gmA.sdSt[k].Get(), 0); gsd[k][0] = int(u[0]); gsd[k][1] = int(u[1]); std::memcpy(&ggp[k], &u[2], 8); }
            const auto tS1 = clk::now(); tS = ms(tS0, tS1);
            if (gOk) { nullSeed = true; chain(gmA, fe::kMeterRF, gpuN); nullSeed = false; }   // the null-seed path: ci2 / px2 read Sd (t4)
            tN = ms(tS1, clk::now());
            if (feedFl && gOk && ok && !gmA.broken && gpuN.size() == size_t(4) * C * C) gmAFlowsOf(gpuN, gsd, ggp, (*feedFl)[size_t(j)]);   // P520: the worker's GPU flows
        }
        if (ok && !gmF.init && !gmF.broken) { gmF.meter = true; gmF.alignDbl = false; gm2Init(gmF); }
        if (ok && gmF.init && !gmF.broken) chain(gmF, fe::kMeterRF, gpuF);
        if (!ok || gmA.broken || gpu.size() != cpu.size() || gpu4.size() != cpu.size()) { veyra::log::warn("pushcore", std::format("TEST ONLY GPU meter align: tile {}: the GPU run or its read-back failed, no gate", j)); ok = false; break; }
        auto ndiff = [&](const std::vector<float>& a) { size_t n = 0; for (size_t i = 0; i < a.size(); ++i) n += std::memcmp(&a[i], &cpu[i], 4) != 0; return n; };
        size_t moved = 0; for (size_t i = 0; i < gpu.size(); ++i) moved += gpu[i] != float(seed[(i / 2) / (size_t(C) * C)][i % 2]);
        const bool sdEq = gsd[0][0] == seed[0][0] && gsd[0][1] == seed[0][1] && gsd[1][0] == seed[1][0] && gsd[1][1] == seed[1][1];
        const std::string sdl = !gOk ? std::string("GPU seed: n/a") : std::format("GPU seed slot 0 {} {} slot 2 {} {}: {} (gap bits {}); null-seed (GPU seed) chain vs CPU align: {} differ",
            gsd[0][0], gsd[0][1], gsd[1][0], gsd[1][1], sdEq ? "EQUAL" : "DIFFER",
            std::memcmp(ggp, gap, sizeof gap) == 0 ? std::string("equal") : std::format("differ: GPU {} {} CPU {} {}", ggp[0], ggp[1], gap[0], gap[1]),
            gpuN.size() == cpu.size() ? std::format("{}", ndiff(gpuN)) : std::string("n/a"));
        std::string edge; for (int k = 0; k < 2; ++k) { edge += k ? " | slot 2:" : " slot 0:"; for (double e : es[k]) edge += std::format(" {:.2f}", e); }
        veyra::log::info("pushcore", std::format("TEST ONLY GPU meter align gate: shot {} triplet {} tile {}: seeds slot 0 {} {} slot 2 {} {}; GPU (double, RF {}) vs CPU align: {} of {} floats differ; "
            "negative control RF 4: {} differ, float kernels: {} differ; values off the seed: {}; CPU search-edge % per level (3..0):{}; {}; ms CPU {:.1f} GPU RF8 chain {:.1f} GPU seed {:.1f} null-seed chain {:.1f}", st.shot, st.triplet, j, seed[0][0], seed[0][1], seed[1][0], seed[1][1],
            fe::kMeterRF, ndiff(gpu), gpu.size(), ndiff(gpu4), gpuF.size() == cpu.size() ? std::format("{}", ndiff(gpuF)) : std::string("n/a"), moved, edge, sdl, ms(tC0, tC1), ms(tG0, tG1), tS, tN));
        if (gOk && gpuN.size() == size_t(4) * C * C) {   // P521 G3m: fe::frontUnit(full) vs fe::frontUnitFlows(GPU seed, null-seed flows, full), every output bitwise
            gm::TileFlows tf; gmAFlowsOf(gpuN, gsd, ggp, tf);   // a separate copy: frontUnitFlows moves its flows out (feedFl stays intact)
            const fe::Unit u0 = fe::frontUnit(im[1], im[0], im[2], true); const fe::Unit u1 = fe::frontUnitFlows(im[1], im[0], im[2], tf.seed, tf.gap, tf.fl, true);
            auto cnt = [](const auto& x, const auto& y) -> size_t { if (x.size() != y.size()) return std::max<size_t>(1, std::max(x.size(), y.size()));
                size_t n = 0; for (size_t i = 0; i < x.size(); ++i) n += std::memcmp(&x[i], &y[i], sizeof x[i]) != 0; return n; };
            auto all = [&](const fe::Unit& x, const fe::Unit& y, std::string* txt) {
                const std::vector<int> sx{x.seed[0][0], x.seed[0][1], x.seed[1][0], x.seed[1][1]}, sy{y.seed[0][0], y.seed[0][1], y.seed[1][0], y.seed[1][1]};
                const std::vector<double> gx{x.pcgap[0], x.pcgap[1]}, gy{y.pcgap[0], y.pcgap[1]};
                const std::pair<const char*, size_t> f[] = {{"seed", cnt(sx, sy)}, {"gap", cnt(gx, gy)}, {"fb", cnt(x.fb, y.fb)}, {"em", cnt(x.em, y.em)}, {"fm", cnt(x.fm, y.fm)},
                    {"pb", cnt(x.pb, y.pb)}, {"ge", cnt(x.ge, y.ge)}, {"lvl", cnt(x.lvl, y.lvl)}, {"S", cnt(x.S, y.S)}, {"Avg", cnt(x.Avg.v, y.Avg.v)}, {"W0", cnt(x.W[0].v, y.W[0].v)},
                    {"W1", cnt(x.W[1].v, y.W[1].v)}, {"hpG", cnt(x.hpG.v, y.hpG.v)}, {"fl", cnt(x.fl[0][0], y.fl[0][0]) + cnt(x.fl[0][1], y.fl[0][1]) + cnt(x.fl[1][0], y.fl[1][0]) + cnt(x.fl[1][1], y.fl[1][1])}};
                size_t n = 0; for (const auto& [nm, c] : f) { n += c; if (txt) *txt += std::format(" {} {}", nm, c); } return n; };
            std::string txt; const size_t nd = all(u0, u1, &txt);
            fe::Unit pert = u0; size_t np = 0; if (!pert.W[0].v.empty()) { uint32_t b; std::memcpy(&b, &pert.W[0].v[777], 4); b ^= 1u; std::memcpy(&pert.W[0].v[777], &b, 4); np = all(u0, pert, nullptr); }
            const size_t nid = all(u0, u0, nullptr);
            veyra::log::info("pushcore", std::format("TEST ONLY GPU meter align G3m: shot {} triplet {} tile {}: frontUnit (CPU, full) vs frontUnitFlows (GPU seed, null-seed flows, full): {} differ "
                "(per field:{}); sizes fb {} em {} S {} hpG {}; self-test identity {} differ, perturbed copy (1 bit of W0) {} differ", st.shot, st.triplet, j, nd, txt, u0.fb.size(), u0.em.size(), u0.S.size(), u0.hpG.v.size(), nid, np));
        }
        const std::string base = gmATilesSet() ? dump + std::format(".s{}.p{}.t{}", st.shot, st.triplet, j) : dump;
        if (!dump.empty()) for (const auto& [ext, v] : {std::pair<const char*, const std::vector<float>*>{".gpu", &gpu}, {".cpu", &cpu}, {".gpu4", &gpu4}, {".gpuf", &gpuF}, {".gpun", &gpuN}}) {
            if (FILE* f = std::fopen((base + ext).c_str(), "wb")) { std::fwrite(v->data(), 4, v->size(), f); std::fclose(f); } }
        }   // tiles
        if (feedFl) { int n = 0; for (const auto& f : *feedFl) n += f.ok; st.flows = feedFl;
            veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: {} of {} tiles' flows (GPU seed + null-seed chain, from the gate) go to the worker", st.shot, st.triplet, n, gm::kTiles)); }
        imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, 7, oldSrv); imm->CSSetUnorderedAccessViews(0, 8, oldUav, nullptr);
        for (auto* v : oldSrv) if (v) v->Release();
        for (auto* v : oldUav) if (v) v->Release();
    }
    // P520: a chain read-back (fy, fx per pixel, neighbour slot 0 then slot 2, C x C each) + the GPU seeds -> the worker's per-tile flows
    static void gmAFlowsOf(const std::vector<float>& v, const int sd[2][2], const double gp[2], pushmpc::grainmeter::TileFlows& o) {
        const size_t n = v.size() / 4;
        for (int k = 0; k < 2; ++k) { o.seed[k][0] = sd[k][0]; o.seed[k][1] = sd[k][1]; o.gap[k] = gp[k]; o.fl[k][0].resize(n); o.fl[k][1].resize(n);
            const float* p = v.data() + size_t(k) * 2 * n; for (size_t i = 0; i < n; ++i) { o.fl[k][0][i] = p[2 * i]; o.fl[k][1][i] = p[2 * i + 1]; } }
        o.ok = true;
    }
    // P520 (step 3c, TEST ONLY, PUSHMPC_TEST_GPU_METER_FLOWS=1 without _TILES): at a triplet's last copy, all 16 tiles through the GPU seed stage
    // + the null-seed chain on gmA (double), attached to the staging for the worker. No CPU reference here (the gate is gmADrive).
    // Pool order: one warm-up chain (zero seeds) fixes where the seed stage starts.
    // P532: no blocking read-back any more. The seeds and flows are copied into a never-wait ring (3 entries, tagged with shot + triplet + staging);
    // gmAFeedPoll maps them with DO_NOT_WAIT at later submits, a short thread unpacks them off the submit thread, and the flows are attached to their
    // staging when ready (the staging waits for them). A shot that ended before the map succeeded drops the triplet (logged).
    size_t gmAK0 = 0, gmFK0 = 0;   // P541: gmFK0 = the same pool mark for the float control set
    static int gmAFeedFloat() { static const int f = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_FLOAT"); return !e ? 0 : std::strcmp(e, "1") == 0 ? 1 : std::strcmp(e, "alt") == 0 ? 2 : 0; }(); return f; }
    struct GmAFeedEnt { ComPtr<ID3D11Texture2D> fl; ComPtr<ID3D11Buffer> sd; int state = 0; /* 0 free, 1 recorded, 2 mapped (unpacking), 3 unpacked */
                        uint64_t shot = 0; int triplet = -1; int stage = -1; uint64_t rec = 0, mapAt = 0; int misses = 0; double recMs = 0, mapMs = 0; int nOk = 0;
                        std::shared_ptr<pushmpc::grainmeter::TripFlows> out; std::thread th; std::atomic<int> done{0};
                        ComPtr<ID3D11Query> qd, q0, q1; bool qOn = false, qFloat = false; uint64_t qShot = 0; int qTriplet = -1;   // P537 TEST ONLY: the feed chain's GPU time (timestamps, read never-wait)
                        std::vector<ComPtr<ID3D11Query>> pq; std::vector<int> pg; std::vector<std::array<uint64_t, 4>> pc; size_t pn = 0; int pTiles = 0;   // P545 TEST ONLY: per-pass marks
                        ~GmAFeedEnt() { if (th.joinable()) th.join(); } };
    static constexpr int kGmAFeedRing = 3;
    GmAFeedEnt gmAF[kGmAFeedRing];
    uint64_t gmAFDropped = 0;
    void gmAFeedFree(GmAFeedEnt& e) {
        if (e.th.joinable()) e.th.join();
        if (e.state >= 2 && e.fl) imm->Unmap(e.fl.Get(), 0);
        e.state = 0; e.stage = -1; e.triplet = -1; e.out.reset(); e.done.store(0); e.misses = 0;
    }
    void gmAFeedReset() { for (auto& e : gmAF) gmAFeedFree(e); }
    static int gmAFeedWrong() { static const int w = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_FLOWS_WRONG"); return !e ? 0 : std::strcmp(e, "rf4") == 0 ? 1 : std::strcmp(e, "zero") == 0 ? 2 : 0; }(); return w; }
    static const std::vector<int>& gmAFeedDrop() { static const std::vector<int> r = [] { std::vector<int> r; const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_FLOWS_DROP");
            for (const char* p = e ? e : ""; *p;) { char* q = nullptr; const long v2 = std::strtol(p, &q, 10); if (q == p) { ++p; continue; } r.push_back(int(v2)); p = q; } return r; }(); return r; }
    // P545 TEST ONLY: PUSHMPC_TEST_GPU_METER_PROFILE=1: timestamp marks at each pass group of the feed chain (inside the P537 disjoint pair) with
    // CPU counts (Dispatch calls, copies + clears, constant-buffer updates, thread groups); one line per group when read. _PROFILE_TILES=N: only the
    // first N tiles are recorded (the triplet then gets no GPU flows: the worker's CPU path). Unset: no marks, no change.
    static bool gmProfOn() { static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_PROFILE")); return on; }
    static int gmProfTiles() { static const int n = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_PROFILE_TILES"); const int v = e ? std::atoi(e) : 0; return v > 0 ? std::min(v, pushmpc::grainmeter::kTiles) : pushmpc::grainmeter::kTiles; }(); return n; }
    static constexpr const char* kGmPName[13] = {"seed-input (codes + quarter mean)", "phasecorr seed", "seed copy", "codes + pyramid", "search L3 (coarsest, R 8)", "search L2", "search L1",
                                                 "search L0 (full)", "refine (2 iterations)", "pix (flows out)", "flows copy to ring", "warm-up chain (first triplet)", "end"};
    // P548 TEST ONLY: PUSHMPC_TEST_GPU_METER_PROFILE_SPLIT=1 (with _PROFILE=1): a mark before each search kernel (me, ca, warp, block sums, pick, md) per level;
    // group 13 + level * 6 + kernel. Unset: the P545 marks only.
    static constexpr int kGmPN = 13 + 4 * 6;
    static bool gmProfSplit() { static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_PROFILE_SPLIT")); return on; }
    void gmPS(int l, int k) { if (gmProfE && (gmProfSplit() || gm2PSplit)) gmPMark(13 + l * 6 + k); }
    bool gm2PSplit = false;   // P561 TEST ONLY: the =2 arm's split profile (PUSHMPC_TEST_GRAIN_MERGE_PROFILE=split) is recording
    static std::string gmPNm(int g) { static constexpr const char* kk[6] = {"me (1 group)", "ca (candidates)", "warp", "block sums", "pick", "md"};
        static constexpr const char* m2[8] = {"m2 crop copies + seed codes + quarter means", "m2 phasecorr seed (GPU)", "m2 warp (2 neighbours)", "m2 merge pass 0", "m2 merge pass 1", "m2 merge pass 2", "m2 merge pass 3", "m2 end"};
        return g < 13 ? std::string(kGmPName[g]) : g < kGmPN ? std::format("L{} {}", (g - 13) / 6, kk[(g - 13) % 6]) : std::string(m2[std::clamp(g - kGmPN, 0, 7)]); }
    GmAFeedEnt* gmProfE = nullptr; uint64_t gmPD = 0, gmPCp = 0, gmPU = 0, gmPG = 0;   // dispatches, copies + clears, cb updates, thread groups
    void gmPMark(int grp) {
        if (!gmProfE) return; GmAFeedEnt& e = *gmProfE;
        if (e.pn >= e.pq.size()) { D3D11_QUERY_DESC qt{D3D11_QUERY_TIMESTAMP, 0}; ComPtr<ID3D11Query> q; if (FAILED(d11->CreateQuery(&qt, &q))) { gmProfE = nullptr; e.pn = 0; return; }
            e.pq.push_back(q); e.pg.push_back(0); e.pc.push_back({}); }
        imm->End(e.pq[e.pn].Get()); e.pg[e.pn] = grp; e.pc[e.pn] = {gmPD, gmPCp, gmPU, gmPG}; ++e.pn;
    }
    void gmAFeed(GmStage& st) {
        namespace gm = pushmpc::grainmeter; namespace fe = pushmpc::grainmeter::ref::fe; namespace gq = pushmpc::grainmerge;
        if (gmFormat != DXGI_FORMAT_P010 && mcTiles() && !mcTNv12Logged) { mcTNv12Logged = true; veyra::log::info("pushcore", "TEST ONLY meter (c) tile-local (P790g): off on NV12 (no GPU feed there); meter (a) stays on the CPU"); }
        if (gmFormat != DXGI_FORMAT_P010 || !gmAInit() || !st.dsrv || !gmA.pcGpu || gmA.broken) return;   // NV12: the GA_NV12 set is not built yet
        // P521 TEST ONLY controls (read once, default off): PUSHMPC_TEST_GPU_METER_FLOWS_WRONG=rf4 (the feed chain at RF 4) | zero (flows 0, seeds kept);
        // PUSHMPC_TEST_GPU_METER_FLOWS_DROP=<tile list> (those tiles get no flows: the worker's CPU fallback). P532: applied at the unpack (rf4 at the record).
        const int wrong = gmAFeedWrong();
        // P541 TEST ONLY: PUSHMPC_TEST_GPU_METER_FLOAT=1 (every triplet) | alt (odd triplets): the chain on the P517 float-kernel control set gmF
        // (the align set without GA_DOUBLE; phasecorr seed kernels unchanged), decision data only; unset = gmA (double), unchanged
        const int fm = gmAFeedFloat(); const bool flt = fm == 1 || (fm == 2 && (st.triplet & 1));
        if (flt && !gmF.init && !gmF.broken) { gmF.meter = true; gmF.alignDbl = false; gm2Init(gmF); }
        if (flt && (!gmF.init || gmF.broken || !gmF.pcGpu)) { veyra::log::info("pushcore", "TEST ONLY GPU meter flows: CONTROL float set not available, no GPU flows"); return; }
        Gm2State& G = flt ? gmF : gmA; size_t& K0 = flt ? gmFK0 : gmAK0;
        const auto t0 = Clock::now(); const uint32_t C = kGm2C;
        int ei = -1; for (int i = 0; i < kGmAFeedRing; ++i) if (gmAF[i].state == 0) { ei = i; break; }
        if (ei < 0) { veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: no free feed ring entry, no GPU flows (the worker's CPU path)", st.shot, st.triplet)); return; }
        GmAFeedEnt& e = gmAF[ei];
        bool ok = true;
        if (!e.fl) { D3D11_TEXTURE2D_DESC sd{}; sd.Width = C * 2 * gm::kGrid; sd.Height = C * gm::kGrid; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_R32G32_FLOAT; sd.SampleDesc = {1, 0};
            sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ok = SUCCEEDED(d11->CreateTexture2D(&sd, nullptr, &e.fl)); }
        if (ok && !e.sd) { D3D11_BUFFER_DESC bd{}; bd.ByteWidth = UINT(16 * 2 * gm::kTiles); bd.Usage = D3D11_USAGE_STAGING; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ok = SUCCEEDED(d11->CreateBuffer(&bd, nullptr, &e.sd)); }
        if (!ok) { e.fl.Reset(); e.sd.Reset(); veyra::log::warn("pushcore", "TEST ONLY GPU meter flows: no feed ring staging, no GPU flows"); return; }
        ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[7] = {}; ID3D11UnorderedAccessView* oldUav[8] = {};
        imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, 7, oldSrv); imm->CSGetUnorderedAccessViews(0, 8, oldUav);
        ID3D11ShaderResourceView* const src[3] = {st.dsrv.Get(), st.dsrv.Get(), st.dsrv.Get()};
        ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
        int nRec = 0;
        bool qRec = false;   // P537 TEST ONLY: timestamp pair around the 16-tile chain (read in gmAFeedPoll with DONOTFLUSH)
        if (!e.qOn) {
            if (!e.qd) { D3D11_QUERY_DESC qdd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, qt{D3D11_QUERY_TIMESTAMP, 0};
                if (FAILED(d11->CreateQuery(&qdd, &e.qd)) || FAILED(d11->CreateQuery(&qt, &e.q0)) || FAILED(d11->CreateQuery(&qt, &e.q1))) { e.qd.Reset(); e.q0.Reset(); e.q1.Reset(); } }
            if (e.qd) { imm->Begin(e.qd.Get()); imm->End(e.q0.Get()); qRec = true; }
        }
        const bool prof = qRec && gmProfOn(); const int nT = gmProfOn() ? gmProfTiles() : gm::kTiles;   // P545 TEST ONLY
        if (prof) { gmProfE = &e; e.pn = 0; e.pTiles = nT; gmPD = gmPCp = gmPU = gmPG = 0; }
        for (int j = 0; j < nT && !G.broken; ++j) {
            const unsigned ty = unsigned((j / gm::kGrid) * gm::kTile), tx = unsigned((j % gm::kGrid) * gm::kTile);
            const unsigned oy[3] = {2048 + ty, ty, 2 * 2048 + ty}, ox[3] = {tx, tx, tx};   // crop 0 = centre (slot 1), 1 = slot 0, 2 = slot 2
            if (K0 == 0) { gmPMark(11); GmAFeedEnt* pe = std::exchange(gmProfE, nullptr);
                const int z[2][2] = {}; Gm2Tex* f0[2] = {}; G.next = 0; gm2Chain(G, src, oy, ox, nullptr, z, fe::kMeterRF, f0); K0 = G.next; gmProfE = pe; }
            gmPMark(0);
            const UINT n = C / 4; G.next = K0; Gm2Tex* qm[3] = {};
            for (int k = 0; k < 3; ++k) {   // as gmADrive (P518): codes at the tile origin -> GaQuarterMean
                gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.OY = oy[k]; c.OX = ox[k]; Gm2Tex& o = gm2Mk(G, C, C, DXGI_FORMAT_R32_FLOAT);
                imm->UpdateSubresource(G.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(G.ci.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, G.cbA.GetAddressOf());
                { ID3D11ShaderResourceView* sv[4] = {nullptr, nullptr, nullptr, src[k]}; ID3D11UnorderedAccessView* uv[1] = {o.u.Get()};
                  imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch((C + 7) / 8, (C + 7) / 8, 1);
                  ++gmPD; ++gmPU; gmPG += uint64_t((C + 7) / 8) * ((C + 7) / 8);
                  imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
                gq::AlignConsts cq = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(G, C / 4, C / 4, DXGI_FORMAT_R32_FLOAT);
                imm->UpdateSubresource(G.cbA.Get(), 0, nullptr, &cq, 0, 0); imm->CSSetShader(G.qm.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, G.cbA.GetAddressOf());
                { ID3D11ShaderResourceView* sv[1] = {o.s.Get()}; ID3D11UnorderedAccessView* uv[1] = {m.u.Get()};
                  imm->CSSetShaderResources(0, 1, sv); imm->CSSetUnorderedAccessViews(0, 1, uv, nullptr); imm->Dispatch((C / 4 + 7) / 8, (C / 4 + 7) / 8, 1);
                  ++gmPD; ++gmPU; gmPG += uint64_t((C / 4 + 7) / 8) * ((C / 4 + 7) / 8);
                  imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 8, nuu, nullptr); }
                qm[k] = &m;
            }
            auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
                const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(G.cbP.Get(), 0, nullptr, cb, 0, 0);
                imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, G.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); ++gmPD; ++gmPU; gmPG += uint64_t(gx) * gy; };
            for (int k = 0; k < 2; ++k) {
                gmPMark(1);
                ID3D11ShaderResourceView* sv[4] = {qm[0]->s.Get(), qm[1 + k]->s.Get(), G.winS.Get(), G.twS.Get()};
                ID3D11UnorderedAccessView* uv[3] = {G.pcBU.Get(), G.pcMnU.Get(), G.sdU[k].Get()};
                imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
                pc(G.pcMean.Get(), 0, 0, 0, 2, 1); pc(G.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
                pc(G.pcFft.Get(), 0, 0, 0, n, 2); pc(G.pcFft.Get(), 0, 1, 0, n, 2);
                pc(G.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
                pc(G.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(G.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
                pc(G.pcArg.Get(), 0, 0, 0, 1, 1);
                imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 3, nuu, nullptr);
                gmPMark(2);
                const D3D11_BOX sb{0, 0, 0, 16, 1, 1};   // P532: this tile's seed k into the ring entry (byte offset (2 j + k) x 16), no Map
                imm->CopySubresourceRegion(e.sd.Get(), 0, UINT(16 * (2 * j + k)), 0, 0, G.sdB[k].Get(), 0, &sb); ++gmPCp;
            }
            Gm2Tex* f2[2] = {}; G.next = 0; gm2Chain(G, src, oy, ox, nullptr, nullptr, wrong == 1 ? 4 : fe::kMeterRF, f2);   // null seed: ci2 / px2 read Sd (P521: rf4 = the wrong-flows control)
            if (G.broken) break;
            gmPMark(10);
            for (int k = 0; k < 2; ++k) {   // P532: flow k of tile j at x = ((j % 4) * 2 + k) * C, y = (j / 4) * C, no Map
                imm->CopySubresourceRegion(e.fl.Get(), 0, UINT(((j % gm::kGrid) * 2 + k) * C), UINT((j / gm::kGrid) * C), 0, f2[k]->t.Get(), 0, nullptr); ++gmPCp; }
            if (mcTiles() && mcTilesReady())   // P790g TEST ONLY: flow k of tile j into the (c) flow atlas cell ((j % 4) * 512, (j / 4) * 512)
                for (int k = 0; k < 2; ++k) imm->CopySubresourceRegion(mcT.ta[1 + k].t.Get(), 0, UINT((j % gm::kGrid) * C), UINT((j / gm::kGrid) * C), 0, f2[k]->t.Get(), 0, nullptr);
            ++nRec;
        }
        if (mcTiles() && mcT.ok && nRec == gm::kTiles && !G.broken) mcTileRun(st);   // P790g TEST ONLY: warps + (c) passes on the atlas (binds its own CS state)
        if (prof) { gmPMark(12); gmProfE = nullptr; }
        if (qRec) { imm->End(e.q1.Get()); imm->End(e.qd.Get()); e.qOn = true; e.qShot = st.shot; e.qTriplet = st.triplet; e.qFloat = flt; }
        gmTsWatch = 5; gmTsRec = gmSubmits;   // P537 TEST ONLY: time this submit() call and the next 4
        imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, 7, oldSrv); imm->CSSetUnorderedAccessViews(0, 8, oldUav, nullptr);
        for (auto* v : oldSrv) if (v) v->Release();
        for (auto* v : oldUav) if (v) v->Release();
        if (nRec != gm::kTiles) { veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: {} after {} tile(s), no GPU flows", st.shot, st.triplet,
            nT < gm::kTiles ? "PROFILE tile limit (CONTROL)" : "GPU chain broken", nRec)); return; }
        e.state = 1; e.shot = st.shot; e.triplet = st.triplet; e.stage = int(&st - gmStage); e.rec = gmSubmits; e.mapAt = 0; e.misses = 0; e.mapMs = 0; e.nOk = 0; e.out.reset(); e.done.store(0);
        e.recMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        st.feedEnt = ei; st.flows.reset();
        std::string ctl = wrong == 1 ? "; CONTROL wrong flows rf4" : wrong == 2 ? "; CONTROL wrong flows zero" : "";
        if (fm) ctl += flt ? "; CONTROL float chain" : "; double chain (float control alt)";
        if (!gmAFeedDrop().empty()) { ctl += "; CONTROL dropped tiles"; for (int t : gmAFeedDrop()) ctl += std::format(" {}", t); }
        veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: 16 tiles recorded into feed ring entry {} at submit {} (never-wait, ring of {}); submit-thread record {:.3f} ms{}",
            st.shot, st.triplet, ei, gmSubmits, kGmAFeedRing, e.recMs, ctl));
    }
    // P532 TEST ONLY: the feed ring's never-wait maps (called each submit before the capture read-backs; gmShot = the current shot)
    void gmAFeedPoll(uint64_t gmShot) {
        namespace gm = pushmpc::grainmeter;
        for (int i = 0; i < kGmAFeedRing; ++i) {
            GmAFeedEnt& e = gmAF[i];
            if (e.qOn) {   // P537 TEST ONLY: the feed chain's GPU time, never-wait
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{}; UINT64 a = 0, b = 0;
                if (imm->GetData(e.qd.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                    imm->GetData(e.q0.Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && imm->GetData(e.q1.Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) {
                    e.qOn = false;
                    veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed chain GPU time {:.3f} ms ({}; freq {}), read at submit {}; chain {}",
                        e.qShot, e.qTriplet, (dj.Frequency && b >= a) ? double(b - a) * 1000.0 / double(dj.Frequency) : -1.0, dj.Disjoint ? "DISJOINT, invalid" : "valid", dj.Frequency, gmSubmits, e.qFloat ? "float" : "double"));
                    if (e.pn >= 2 && dj.Frequency) {   // P545 TEST ONLY: per-pass profile (intervals between marks, attributed to the earlier mark's group)
                        std::vector<UINT64> ts(e.pn); bool ok = true;
                        for (size_t i = 0; i < e.pn && ok; ++i) ok = imm->GetData(e.pq[i].Get(), &ts[i], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
                        if (ok) {
                            double ms[kGmPN] = {}; uint64_t cnt[kGmPN][4] = {}; int nm[kGmPN] = {}; double tot = 0;
                            for (size_t i = 0; i + 1 < e.pn; ++i) { const int gI = std::clamp(e.pg[i], 0, kGmPN - 1); const double d = ts[i + 1] >= ts[i] ? double(ts[i + 1] - ts[i]) * 1000.0 / double(dj.Frequency) : 0.0;
                                ms[gI] += d; tot += d; ++nm[gI]; for (int c = 0; c < 4; ++c) cnt[gI][c] += e.pc[i + 1][c] - e.pc[i][c]; }
                            const double head = ts[0] >= a ? double(ts[0] - a) * 1000.0 / double(dj.Frequency) : 0.0, tail = b >= ts[e.pn - 1] ? double(b - ts[e.pn - 1]) * 1000.0 / double(dj.Frequency) : 0.0;
                            for (int gI = 0; gI < kGmPN; ++gI) if (nm[gI] && gI != 12)
                                veyra::log::info("pushcore", std::format("TEST ONLY GPU meter profile: shot {} triplet {} chain {} tiles {}: group {} | {} | GPU {:.3f} ms | share {:.1f} % | dispatches {} | copies+clears {} | cb updates {} | thread groups {} | intervals {}",
                                    e.qShot, e.qTriplet, e.qFloat ? "float" : "double", e.pTiles, gI, gmPNm(gI), ms[gI], tot > 0 ? 100.0 * ms[gI] / tot : 0.0, cnt[gI][0], cnt[gI][1], cnt[gI][2], cnt[gI][3], nm[gI]));
                            veyra::log::info("pushcore", std::format("TEST ONLY GPU meter profile: shot {} triplet {} chain {} tiles {}: SUM {:.3f} ms over {} marks; head {:.3f} ms, tail {:.3f} ms; chain {:.3f} ms",
                                e.qShot, e.qTriplet, e.qFloat ? "float" : "double", e.pTiles, tot, e.pn, head, tail, b >= a ? double(b - a) * 1000.0 / double(dj.Frequency) : -1.0));
                        } else veyra::log::info("pushcore", std::format("TEST ONLY GPU meter profile: shot {} triplet {}: marks not ready with the pair, no profile", e.qShot, e.qTriplet));
                    }
                    e.pn = 0;
                }
            }
            if (e.state == 0) continue;
            GmStage* st = (e.stage >= 0 && e.stage < int(std::size(gmStage))) ? &gmStage[e.stage] : nullptr;
            if (!st || st->feedEnt != i || st->state != 2 || st->shot != e.shot || st->triplet != e.triplet) {   // its staging was dropped or reused
                veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed ring entry {} freed (its staging is gone)", e.shot, e.triplet, i));
                if (st && st->feedEnt == i) st->feedEnt = -1;
                gmAFeedFree(e); continue;
            }
            if (e.state == 1 && e.shot != gmShot) {   // the shot ended before the map succeeded: never feed its flows (or its triplet) into a later shot
                ++gmAFDropped;
                veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {} DROPPED: the shot ended (now shot {}) before its flows were read back ({} submit(s) after the record, {} not ready); {} dropped",
                    e.shot, e.triplet, gmShot, gmSubmits - e.rec, e.misses, gmAFDropped));
                gmEndState(e.shot, e.triplet, "dropped-shot-ended");
                st->feedEnt = -1; st->state = 0; st->flows.reset(); gmAFeedFree(e); continue;
            }
            if (e.state == 1 && gmSubmits >= e.rec + gmReleaseN()) {   // P541 TEST ONLY: its map never succeeded: free the entry, the staging goes on (CPU path)
                veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed ring entry {} released after {} submit(s) ({} not ready, N {}); the staging goes on without GPU flows",
                    e.shot, e.triplet, i, gmSubmits - e.rec, e.misses, gmReleaseN()));
                st->feedEnt = -1; st->flows.reset(); gmAFeedFree(e); continue;
            }
            if (e.state == 2 && gmSubmits >= e.rec + gmReleaseN() && gmSubmits == e.rec + gmReleaseN())   // P541 TEST ONLY: one waiting line (the unpack always finishes)
                veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed ring entry {} still unpacking {} submit(s) after the record", e.shot, e.triplet, i, gmSubmits - e.rec));
            if (e.state == 1) {
                if (gmSubmits <= e.rec) continue;
                const auto t0 = Clock::now();
                D3D11_MAPPED_SUBRESOURCE mf{}, ms{};
                HRESULT hr = imm->Map(e.fl.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mf);
                if (hr == DXGI_ERROR_WAS_STILL_DRAWING) { ++e.misses; e.mapMs += std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); continue; }
                if (SUCCEEDED(hr)) {
                    const HRESULT h2 = imm->Map(e.sd.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &ms);
                    if (h2 == DXGI_ERROR_WAS_STILL_DRAWING) { imm->Unmap(e.fl.Get(), 0); ++e.misses; e.mapMs += std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); continue; }
                    if (FAILED(h2)) { imm->Unmap(e.fl.Get(), 0); hr = h2; }
                }
                if (FAILED(hr)) {
                    veyra::log::warn("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: feed Map failed 0x{:08x}, no GPU flows (the worker's CPU path)", e.shot, e.triplet, uint32_t(hr)));
                    st->feedEnt = -1; e.state = 0; gmAFeedFree(e); continue;
                }
                std::array<uint32_t, 4 * 2 * gm::kTiles> seeds{}; std::memcpy(seeds.data(), ms.pData, sizeof(seeds)); imm->Unmap(e.sd.Get(), 0);
                e.state = 2; e.mapAt = gmSubmits; e.done.store(0);
                const uint8_t* base = static_cast<const uint8_t*>(mf.pData); const size_t pitch = mf.RowPitch; const int wrong = gmAFeedWrong(); const std::vector<int> drop = gmAFeedDrop();
                GmAFeedEnt* ep = &e;
                e.th = std::thread([ep, base, pitch, seeds, wrong, drop] {   // the unpack, off the submit thread (the entry stays mapped until it is done)
                    const uint32_t C = kGm2C; auto fl = std::make_shared<gm::TripFlows>(gm::kTiles); int nOk = 0;
                    std::vector<float> v; v.reserve(size_t(4) * C * C);
                    for (int j = 0; j < gm::kTiles; ++j) {
                        int gsd[2][2] = {}; double ggp[2] = {};
                        for (int k = 0; k < 2; ++k) { const uint32_t* u = seeds.data() + 4 * (2 * j + k); gsd[k][0] = int(u[0]); gsd[k][1] = int(u[1]); std::memcpy(&ggp[k], &u[2], 8); }
                        v.clear();
                        for (int k = 0; k < 2; ++k) { const size_t x0 = size_t((j % gm::kGrid) * 2 + k) * C * 8, y0 = size_t(j / gm::kGrid) * C;
                            for (uint32_t y = 0; y < C; ++y) { const float* r = reinterpret_cast<const float*>(base + (y0 + y) * pitch + x0); v.insert(v.end(), r, r + 2 * C); } }
                        if (wrong == 2) std::fill(v.begin(), v.end(), 0.0f);   // P521 TEST ONLY: the zero-flows control (seeds kept)
                        if (std::find(drop.begin(), drop.end(), j) != drop.end()) continue;   // P521 TEST ONLY: this tile falls back to the CPU in the worker
                        gmAFlowsOf(v, gsd, ggp, (*fl)[size_t(j)]); ++nOk;
                    }
                    ep->out = fl; ep->nOk = nOk; ep->done.store(1, std::memory_order_release);
                });
                e.mapMs += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                continue;   // attached at a later submit, when the unpack is done
            }
            if (e.state == 2 && e.done.load(std::memory_order_acquire)) {
                const auto t0 = Clock::now();
                e.th.join(); imm->Unmap(e.fl.Get(), 0); e.state = 3;
                st->flows = std::move(e.out); st->feedEnt = -1;
                const double attMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                veyra::log::info("pushcore", std::format("TEST ONLY GPU meter flows: shot {} triplet {}: {} of {} tiles' flows (GPU seed + null-seed chain, feed only) go to the worker; "
                    "mapped {} submit(s) after the record ({} not ready), attached {} submit(s) after the record (unpacked off the submit thread); "
                    "submit-thread time in the feed {:.3f} ms (record {:.3f} + map {:.3f} + attach {:.3f})",
                    e.shot, e.triplet, e.nOk, gm::kTiles, e.mapAt - e.rec, e.misses, gmSubmits - e.rec, e.recMs + e.mapMs + attMs, e.recMs, e.mapMs, attMs));
                e.state = 0; gmAFeedFree(e);
            }
        }
    }
    // s = this frame's ring count (centre = s - 1, neighbours s - 2 / s); called inside grainMergeRun after the =1 passes, before its state restore
    // P561 TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_PROFILE = outer (a disjoint + timestamp pair around gm2Run's GPU work) | 1 (+ the pass-group marks:
    // seed, phasecorr, codes + pyramid, search L3..L0, refine, pix, warp, merge passes) | split (+ the P548 per-kernel marks per level). A ring of 4
    // entries read never-wait (DONOTFLUSH) at later calls; a busy entry = that frame is not recorded (counted). One log line per frame. Unset: nothing.
    static int gm2ProfMode() { static const int m = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_PROFILE"); if (!e || !*e) return 0;
        return std::strcmp(e, "outer") == 0 ? 1 : std::strcmp(e, "split") == 0 ? 3 : std::strcmp(e, "1") == 0 ? 2 : 0; }(); return m; }
    static constexpr int kGm2PRing = 4;
    GmAFeedEnt gm2PE[kGm2PRing]; uint64_t gm2PNext = 0, gm2PSkip = 0, gm2PDone = 0;
    void gm2ProfPoll(uint32_t FW, uint32_t FH) {
        for (auto& e : gm2PE) {
            if (!e.qOn) continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            if (imm->GetData(e.qd.Get(), &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            uint64_t t0 = 0, t1 = 0; bool ok = imm->GetData(e.q0.Get(), &t0, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && imm->GetData(e.q1.Get(), &t1, 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            std::vector<uint64_t> ts(e.pn); for (size_t i = 0; i < e.pn && ok; ++i) ok = imm->GetData(e.pq[i].Get(), &ts[i], 8, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            if (!ok) continue;
            e.qOn = false; ++gm2PDone;
            const double f = dj.Frequency ? 1000.0 / double(dj.Frequency) : 0.0;
            std::string ln = std::format("TEST ONLY grain merge profile (P561): frame {} {}x{} mode {} disjoint {} | outer {:.4f} ms", e.qShot, FW, FH, gm2ProfMode(), dj.Disjoint ? 1 : 0, t1 >= t0 ? double(t1 - t0) * f : -1.0);
            double ms[kGmPN + 8] = {}; uint64_t dp[kGmPN + 8] = {}, tg[kGmPN + 8] = {}; int nm[kGmPN + 8] = {}; double tot = 0;
            for (size_t i = 0; i + 1 < e.pn; ++i) { const int g = std::clamp(e.pg[i], 0, kGmPN + 7); const double d = ts[i + 1] >= ts[i] ? double(ts[i + 1] - ts[i]) * f : 0.0;
                ms[g] += d; tot += d; ++nm[g]; dp[g] += e.pc[i + 1][0] - e.pc[i][0]; tg[g] += e.pc[i + 1][3] - e.pc[i][3]; }
            ln += std::format(" | marks {} sum {:.4f} ms", e.pn, tot);
            for (int g = 0; g < kGmPN + 8; ++g) if (nm[g]) ln += std::format(" | g{} {} = {:.4f} ms d {} tg {} n {}", g, gmPNm(g), ms[g], dp[g], tg[g], nm[g]);
            veyra::log::info("pushcore", ln);
        }
    }
    // P632g: gm2Run's preamble (crop origin knob, size check, FULL sizing, init, no-GPU-seed fallback), shared with gm2SeedOnly; false = gm2Run returns
    bool gm2Ready(uint32_t vw, uint32_t vh) {
        if (gm2.broken) return false;
        if (!gm2.init && !gm2.cxySet) { gm2.cxySet = true;   // P584g TEST ONLY: crop origin knob (even; must fit, else =1 as for a small picture)
            if (const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_CROP_XY")) { unsigned x = 0, y = 0; if (std::sscanf(e, "%u %u", &x, &y) == 2) { gm2.cx = x & ~1u; gm2.cy = y & ~1u;
                veyra::log::info("pushcore", std::format("TEST ONLY PUSHMPC_TEST_GRAIN_MERGE_CROP_XY (P584g): the =2 crop / seed tile at ({},{})", gm2.cx, gm2.cy)); } }
            // P753g TEST ONLY (with PUSHMPC_TEST_GRAIN_METER_C=1, CROP_XY unset): a picture >= 512 x 512 that the default seed tile does not fit
            // (e.g. 2048x858 scope) gets the seed tile moved inside it, so the frame-wide chain and meter (c) run; the default origin is kept where it fits
            else if (grainMeterCTest() && vw >= kGm2C && vh >= kGm2C && (vw < gm2.cx + kGm2C || vh < gm2.cy + kGm2C)) {
                gm2.cx = std::min(gm2.cx, vw - kGm2C) & ~1u; gm2.cy = std::min(gm2.cy, vh - kGm2C) & ~1u;
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge =2 (P753g): seed tile moved inside the {}x{} picture to ({},{})", vw, vh, gm2.cx, gm2.cy)); } }
        if (!grainMergeTileOnly() || vw < gm2.cx + kGm2C || vh < gm2.cy + kGm2C) {
            if (!gm2.logged) { gm2.logged = true; veyra::log::info("pushcore", std::format("TEST ONLY grain merge =2: runs as =1 here ({}): the frame-wide tile grid is R7b-6",
                !grainMergeTileOnly() ? "PUSHMPC_TEST_GRAIN_MERGE_TILE=1 not set" : "picture smaller than the meter tile")); }
            return false;
        }
        if (!gm2.init && grainMergeFull()) { gm2.full = true; gm2.cw = vw; gm2.ch = vh; }   // P560 TEST ONLY: buffers sized once for the full picture
        if (!gm2.init && !gm2Init()) return false;
        if (gm2.full && !gm2.pcGpu) {   // P560: the CPU-seed ring fallback is not built: the crop arm runs (logged once)
            gm2.full = false; gm2.cw = gm2.ch = kGm2C; veyra::log::info("pushcore", "TEST ONLY grain merge FULL: not run (no GPU phasecorr seed; the CPU-seed ring is not built), the crop arm runs"); }
        return true;
    }
    // P632g TEST ONLY (CUT=g): this centre's GPU phasecorr seeds of both neighbours on the tile, as gm2Run makes them (crops, unseeded codes, quarter
    // means, pcMean..pcArg -> sdB[0] (t-1), sdB[1] (t+1)); no read-back, no staging copy. Binds its own state (the caller re-binds its constants).
    bool gm2SeedOnly(uint64_t s, uint32_t vw, uint32_t vh) {
        namespace gq = pushmpc::grainmerge;
        if (!gm2Ready(vw, vh) || !gm2.pcGpu || gm2.broken || !gm2.pcSub) return false;
        const uint32_t C = kGm2C; const UINT nu = gm2.alignDbl ? 8 : 7, n = C / 4;
        const int ic = int((s - 1) % 3), ip = int((s - 2) % 3), in = int(s % 3);
        const D3D11_BOX box{gm2.cx, gm2.cy, 0, gm2.cx + C, gm2.cy + C, 1};
        imm->CopySubresourceRegion(gm2.crop[0].Get(), 0, 0, 0, 0, gmm.ring[ic].Get(), 0, &box);
        imm->CopySubresourceRegion(gm2.crop[1].Get(), 0, 0, 0, 0, gmm.ring[ip].Get(), 0, &box);
        imm->CopySubresourceRegion(gm2.crop[2].Get(), 0, 0, 0, 0, gmm.ring[in].Get(), 0, &box);
        gm2.next = 0;
        ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
        auto run = [&](ID3D11ComputeShader* cs, const gq::AlignConsts& c, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* su, ID3D11UnorderedAccessView* ao, UINT gx, UINT gy) {
            imm->UpdateSubresource(gm2.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbA.GetAddressOf());
            ID3D11ShaderResourceView* sv[4] = {a, nullptr, nullptr, su}; ID3D11UnorderedAccessView* uv[8] = {ao, gm2.bq.u.Get(), gm2.cl.u.Get(), gm2.be.u.Get(), gm2.fm.u.Get(), nullptr, gm2.gmd.u.Get(), gm2.wd.u.Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, nu, uv, nullptr); imm->Dispatch(gx, gy, 1);
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, nu, nuu, nullptr);
        };
        const auto R32 = DXGI_FORMAT_R32_FLOAT; Gm2Tex* qmt[3] = {}; Gm2Tex* raw[3] = {};
        ID3D11UnorderedAccessView* oldUav[8] = {}; imm->CSGetUnorderedAccessViews(0, nu, oldUav);   // the host's u0..u7 (the caller keeps only u0..u3)
        for (int k = 0; k < 3; ++k) {   // the pool order of gm2Run (gm2Mk hands out by call index): the 3 codes first, then the 3 quarter means
            gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.SY = 0.0f; c.SX = 0.0f;
            raw[k] = &gm2Mk(C, C, R32); run(gm2.ci.Get(), c, nullptr, gm2.cropV[k].Get(), raw[k]->u.Get(), (C + 7) / 8, (C + 7) / 8);
        }
        for (int k = 0; k < 3; ++k) {
            gq::AlignConsts c4 = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(C / 4, C / 4, R32);
            run(gm2.qm.Get(), c4, raw[k]->s.Get(), nullptr, m.u.Get(), (C / 4 + 7) / 8, (C / 4 + 7) / 8); qmt[k] = &m;
        }
        auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
            const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(gm2.cbP.Get(), 0, nullptr, cb, 0, 0);
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); };
        for (int k = 0; k < 2; ++k) {
            ID3D11ShaderResourceView* sv[4] = {qmt[0]->s.Get(), qmt[1 + k]->s.Get(), gm2.winS.Get(), gm2.twS.Get()};
            ID3D11UnorderedAccessView* uv[3] = {gm2.pcBU.Get(), gm2.pcMnU.Get(), gm2.sdU[k].Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
            pc(gm2.pcMean.Get(), 0, 0, 0, 2, 1); pc(gm2.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
            pc(gm2.pcFft.Get(), 0, 0, 0, n, 2); pc(gm2.pcFft.Get(), 0, 1, 0, n, 2);
            pc(gm2.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
            pc(gm2.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gm2.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
            pc(gm2.pcArg.Get(), 0, 0, 0, 1, 1);
            { ID3D11UnorderedAccessView* u3 = gm2.sfU[k].Get(); imm->CSSetUnorderedAccessViews(3, 1, &u3, nullptr); pc(gm2.pcSub.Get(), 0, 0, 0, 1, 1); }   // P641g: sub-pixel seed
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
        }
        imm->CSSetUnorderedAccessViews(0, nu, oldUav, nullptr); for (auto* v : oldUav) if (v) v->Release();
        static bool sfLogged = false;   // P644g TEST ONLY: one blocking read-back of the float seed (and the integer seed), first call only
        static const bool sfAll = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_SEEDLOG"); return e && std::strcmp(e, "1") == 0; }();   // P647g TEST ONLY: =1 logs every call
        if (!sfLogged || sfAll) {
            sfLogged = true; D3D11_BUFFER_DESC sbd{}; sbd.ByteWidth = 16; sbd.Usage = D3D11_USAGE_STAGING; sbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Buffer> st; float f[2][4] = {}; int q[2][2] = {}; bool rd = SUCCEEDED(d11->CreateBuffer(&sbd, nullptr, &st));
            for (int k = 0; rd && k < 2; ++k) {
                D3D11_MAPPED_SUBRESOURCE mp{};
                imm->CopyResource(st.Get(), gm2.sfB[k].Get()); if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &mp))) { rd = false; break; }
                std::memcpy(f[k], mp.pData, 16); imm->Unmap(st.Get(), 0);
                imm->CopyResource(st.Get(), gm2.sdB[k].Get()); if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &mp))) { rd = false; break; }
                std::memcpy(q[k], mp.pData, 8); imm->Unmap(st.Get(), 0);
            }
            veyra::log::info("pushcore", rd ? std::format("grain merge cut guard (P644g): centre {}: float seed (sy, sx) W0 ({:.3f}, {:.3f}) W1 ({:.3f}, {:.3f}); integer seed W0 ({}, {}) W1 ({}, {})",
                s - 1, f[0][0], f[0][1], f[1][0], f[1][1], q[0][0], q[0][1], q[1][0], q[1][1]) : std::string("grain merge cut guard (P644g): float seed read-back failed"));
        }
        return true;
    }
    // P712g TEST ONLY (R7a): meter (c) block table (PushCoreGrain.h kHlslMc). Own shaders, constants and textures (not the gm2 pool, so the pool's
    // call order is unchanged); a compile failure or no doubles logs once and turns only this off. Binds t0-t6, u0-u3, b0 (gm2Run restores them).
    struct McState { bool tried = false, ok = false; ComPtr<ID3D11ComputeShader> avg, gh, gv, hp, blk; ComPtr<ID3D11Buffer> cb, rec;
        ComPtr<ID3D11UnorderedAccessView> recU; Gm2Tex t[10]; uint32_t w = 0, h = 0; uint64_t runs = 0;
        // P723g TEST ONLY (R7b): staging ring for the table, mapped with DO_NOT_WAIT (oldest first; no free slot = a counted miss), host derivation
        ComPtr<ID3D11Buffer> ring[4]; bool busy[4] = {}; uint64_t rf[4] = {}; uint64_t miss = 0, got = 0; std::unique_ptr<pushmpc::grainmeter::McDerived> dv;
        // P728g TEST ONLY (R7b-2): per slot shot + triplet (-1 = the dump frame, not a centre: derived and logged, never fed); own worker (same meter() + Levels())
        uint64_t rs[4] = {}; int rt[4] = {}; uint64_t dShot = 0, lastShot = 0, dropped = 0, fed = 0, refused = 0; int dTrip = -1; Clock::time_point t0{};
        Clock::time_point rt0[4]{};   // P735g: per slot shot start (the shot clock's first frame with METER=1, else the first dispatch)
        std::unique_ptr<pushmpc::grainmeter::Worker> wk;
        // P790g TEST ONLY (C_TILES): the tile-local instance's own kernels and atlases (0 Gc R32_UINT, 1 FA / 2 FB R32G32 flows, 3 W0 / 4 W1 R32)
        ComPtr<ID3D11ComputeShader> wt, gct; Gm2Tex ta[5]; } mc, mcT;   // mc = frame-wide (c) on the remover's flows; mcT = P790g tile-local (c)
    bool mcNoDoublesLogged = false;   // P728g: once per session (McState is reset on a size change)
    bool mcTNv12Logged = false;   // P790g
    bool mcTDumped = false;   // P800g: the tile dump once per session (outside McState, which the close resets)
    // P728g TEST ONLY: deliver ring slots oldest first; block = false: DO_NOT_WAIT (a slot still drawing stops the walk), true: close-time blocking map
    int mcPoll(McState& mc, bool block) {   // P790g: the instance is a parameter (mc = frame-wide, mcT = tile-local); logic unchanged
        namespace gm = pushmpc::grainmeter; int n = 0;
        if (!mc.ok) return 0;
        for (;;) {
            int s = -1; for (int i = 0; i < 4; ++i) if (mc.busy[i] && (s < 0 || mc.rf[i] < mc.rf[s])) s = i;
            if (s < 0) break;
            D3D11_MAPPED_SUBRESOURCE m{}; const HRESULT hr = imm->Map(mc.ring[s].Get(), 0, D3D11_MAP_READ, block ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) break;
            mc.busy[s] = false; if (FAILED(hr)) { ++mc.miss; continue; }
            gm::McDerive(static_cast<const double*>(m.pData), *mc.dv); imm->Unmap(mc.ring[s].Get(), 0); ++mc.got; ++n;
            std::string fate = "not fed (dump frame, no triplet)";
            if (mc.rt[s] >= 0 && mc.rs[s] < mc.lastShot) { ++mc.dropped; fate = std::format("dropped (shot {} older than shot {})", mc.rs[s], mc.lastShot); }
            else if (mc.rt[s] >= 0 && mc.wk) {
                std::vector<gm::ref::Block> b; b.reserve(size_t(mc.dv->nflat));
                for (int i = 0; i < 6400; ++i) if (mc.dv->flat[i]) b.push_back({mc.dv->pb[i], mc.dv->fm[i], mc.dv->ge[i], mc.dv->lvl[i], int64_t(gm::kCentre[mc.rt[s]]), int64_t(i / 400)});
                if (mc.wk->SubmitBlocks(mc.rs[s], mc.rt[s], std::move(b), mc.rt0[s])) { ++mc.fed; mc.lastShot = mc.rs[s]; fate = std::format("fed shot {} triplet {}", mc.rs[s], mc.rt[s]); }
                else { ++mc.refused; fate = "refused (worker full)"; }
            }
            veyra::log::info("pushcore", std::format("TEST ONLY meter (c) host derivation (P723g): frame {} flat {} fnv {:08x}; delivered {} misses {}; P728g {} {}; fed {} dropped {} refused {}",
                mc.rf[s], mc.dv->nflat, gm::McFnv(*mc.dv), mc.got, mc.miss, block ? "close drain" : "ring", fate, mc.fed, mc.dropped, mc.refused));
        }
        return n;
    }
    // P790g: mcRun split into mcInit (kernels, buffers, textures of one instance; once per size) + the passes; the tile instance mcT also gets
    // McWarpT / McGcT and its 5 atlases. Returns the instance's ok.
    bool mcInit(McState& mc, uint32_t W, uint32_t H) {
        namespace gq = pushmpc::grainmerge; namespace gm = pushmpc::grainmeter;
        if (!mc.tried || mc.w != W || mc.h != H) {
            mc = McState{}; mc.tried = true; mc.w = W; mc.h = H;
            D3D11_FEATURE_DATA_DOUBLES fdd{};
            if (FAILED(d11->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &fdd, sizeof fdd)) || !fdd.DoublePrecisionFloatShaderOps) {
                if (!mcNoDoublesLogged) veyra::log::info("pushcore", "TEST ONLY meter (c): this GPU has no double-precision shader support, so meter (c) stays off and the grain levels keep coming from meter (a)");
                mcNoDoublesLogged = true; return false; }
            const D3D_SHADER_MACRO nvd[2] = {{"GM_NV12", "1"}, {nullptr, nullptr}};
            HRESULT hr = S_OK;
            auto comp = [&](const char* ep, ComPtr<ID3D11ComputeShader>& o) { ComPtr<ID3DBlob> b, err;
                if (FAILED(hr = D3DCompile(gq::kHlslMc, std::strlen(gq::kHlslMc), "PushCoreGrainMc", gmm.nv12 ? nvd : nullptr, nullptr, ep, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err))) {
                    veyra::log::info("pushcore", std::format("TEST ONLY meter (c) GPU table: {} compile failed 0x{:08x} {}, off", ep, uint32_t(hr), err ? std::string(static_cast<const char*>(err->GetBufferPointer()), err->GetBufferSize()) : std::string()));
                    return false; }
                return SUCCEEDED(hr = d11->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &o)); };
            if (!comp("McAvg", mc.avg) || !comp("McGH", mc.gh) || !comp("McGV", mc.gv) || !comp("McHp", mc.hp) || !comp("McBlock", mc.blk)) return false;
            const bool tl = &mc == &mcT;   // P790g TEST ONLY: the tile-local instance's own kernels
            if (tl && (!comp("McWarpT", mc.wt) || !comp("McGcT", mc.gct))) return false;
            D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(gq::McConsts); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(d11->CreateBuffer(&bd, nullptr, &mc.cb))) return false;
            D3D11_BUFFER_DESC rb{}; rb.ByteWidth = 6400 * 11 * 8; rb.Usage = D3D11_USAGE_DEFAULT; rb.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            rb.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; rb.StructureByteStride = 8;
            if (FAILED(d11->CreateBuffer(&rb, nullptr, &mc.rec)) || FAILED(d11->CreateUnorderedAccessView(mc.rec.Get(), nullptr, &mc.recU))) return false;
            for (auto& r : mc.ring) { D3D11_BUFFER_DESC d{}; d.ByteWidth = 6400 * 11 * 8; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(d11->CreateBuffer(&d, nullptr, &r))) return false; }
            mc.dv = std::make_unique<gm::McDerived>();
            for (auto& x : mc.t) { D3D11_TEXTURE2D_DESC d{}; d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R32_FLOAT; d.SampleDesc = {1, 0};
                d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                if (FAILED(d11->CreateTexture2D(&d, nullptr, &x.t)) || FAILED(d11->CreateShaderResourceView(x.t.Get(), nullptr, &x.s)) || FAILED(d11->CreateUnorderedAccessView(x.t.Get(), nullptr, &x.u))) return false;
                x.w = W; x.h = H; }
            for (int i = 0; tl && i < 5; ++i) { Gm2Tex& x = mc.ta[i]; D3D11_TEXTURE2D_DESC d{}; d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc = {1, 0};
                d.Format = i == 0 ? DXGI_FORMAT_R32_UINT : i < 3 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32_FLOAT;   // FA / FB: the feed flows' format (copied in)
                d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (i == 1 || i == 2 ? 0u : UINT(D3D11_BIND_UNORDERED_ACCESS));
                if (FAILED(d11->CreateTexture2D(&d, nullptr, &x.t)) || FAILED(d11->CreateShaderResourceView(x.t.Get(), nullptr, &x.s))
                    || ((i == 0 || i > 2) && FAILED(d11->CreateUnorderedAccessView(x.t.Get(), nullptr, &x.u)))) return false;
                x.w = W; x.h = H; }
            mc.ok = true; veyra::log::info("pushcore", std::format("TEST ONLY meter (c) GPU table (P712g): on, {}x{}, 16 tiles x 400 blocks{}", W, H,
                tl ? "; P790g TILE-LOCAL atlas of 16 cells of 512 (meter (a)'s tiles, seeds and feed flows; warp clamped at each tile's edge)" : ""));
        }
        return mc.ok;
    }
    bool mcTilesReady() { return mcInit(mcT, 2048, 2048); }   // P790g TEST ONLY: the atlas = the capture stage's 4 x 4 cells of 512
    // P790g TEST ONLY: in gmAFeed after the 16-tile loop (the flow atlases filled): the centre slot as codes (McGcT), the two neighbours warped per
    // cell (McWarpT, slot 0 = t-1 with FA, slot 2 = t+1 with FB), then the (c) passes on the atlas into mcT's ring tagged with the staging's shot/triplet.
    // Dump: with PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP set, the triplet whose centre index equals DUMP_FRAME (prefix + ".tiles").
    void mcTileRun(GmStage& st) {
        namespace gq = pushmpc::grainmerge; namespace gm = pushmpc::grainmeter;
        constexpr uint32_t A = 2048; gq::McConsts c{}; c.W = A; c.H = A;
        ID3D11ShaderResourceView* const nul[7] = {}; ID3D11UnorderedAccessView* const nuu[5] = {};
        auto one = [&](ID3D11ComputeShader* cs, uint32_t row, ID3D11ShaderResourceView* fa, ID3D11UnorderedAccessView* u0, ID3D11UnorderedAccessView* u4) {
            c.pad0 = row; imm->UpdateSubresource(mcT.cb.Get(), 0, nullptr, &c, 0, 0);
            ID3D11ShaderResourceView* sv[4] = {st.dsrv.Get(), nullptr, nullptr, fa}; ID3D11UnorderedAccessView* uv[5] = {u0, nullptr, nullptr, nullptr, u4};
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, mcT.cb.GetAddressOf()); imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 5, uv, nullptr);
            imm->Dispatch(A / 8, A / 8, 1); imm->CSSetShaderResources(0, 7, nul); imm->CSSetUnorderedAccessViews(0, 5, nuu, nullptr); };
        one(mcT.gct.Get(), 2048, nullptr, nullptr, mcT.ta[0].u.Get());
        one(mcT.wt.Get(), 0, mcT.ta[1].s.Get(), mcT.ta[3].u.Get(), nullptr);
        one(mcT.wt.Get(), 4096, mcT.ta[2].s.Get(), mcT.ta[4].u.Get(), nullptr);
        static const char* mdp = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP");
        const bool dumpNow = !mcTDumped && mdp && *mdp && st.triplet >= 0 && st.triplet < gm::kTriplets && uint64_t(gm::kCentre[st.triplet]) == gmm.dumpFrame;
        if (dumpNow) mcTDumped = true;   // P800g: once (was every shot's matching triplet: a blocking read-back per shot)
        const std::string pre = dumpNow ? std::string(mdp) + ".tiles" : std::string();
        mcRun(mcT, mcT.ta[0].s.Get(), mcT.ta[3].s.Get(), mcT.ta[4].s.Get(), mcT.ta[1].s.Get(), mcT.ta[2].s.Get(), A, A, dumpNow ? pre.c_str() : nullptr, gmSubmits, st.shot, st.triplet,
              st.triplet >= 0 && st.triplet < gm::kTriplets ? uint64_t(gm::kCentre[st.triplet]) : 0, true);
        if (!dumpNow) return;
        // P818g TEST ONLY (dump frame only): the self-test's inputs, blocking read-back. <prefix>.gc/.fa/.fb/.w0/.w1.raw = mcT.ta[0..4] (Gc codes R32_UINT,
        // FA / FB flows R32G32_FLOAT (x = fy, y = fx), W0 / W1 R32_FLOAT); <prefix>.stage.raw = the capture stage's luma plane (slot 0 = t-1 rows 0-2047,
        // slot 1 = centre 2048-4095, slot 2 = t+1 4096-6143; P010 2 bytes, NV12 1 byte). Each file: u32 w, h, DXGI format, bytes per pixel, then h packed rows.
        bool ok = true;
        auto rb = [&](ID3D11Texture2D* t, uint32_t bpp, const char* ext) {
            if (!t) { ok = false; return; }
            D3D11_TEXTURE2D_DESC d{}; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
            ComPtr<ID3D11Texture2D> sx; D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(d11->CreateTexture2D(&d, nullptr, &sx))) { ok = false; return; }
            imm->CopyResource(sx.Get(), t); if (FAILED(imm->Map(sx.Get(), 0, D3D11_MAP_READ, 0, &m))) { ok = false; return; }
            const uint32_t hd[4] = {d.Width, d.Height, uint32_t(d.Format), bpp}; const size_t rw = size_t(d.Width) * bpp;
            std::vector<uint8_t> v(16 + rw * d.Height); std::memcpy(v.data(), hd, 16);
            for (uint32_t y = 0; y < d.Height; ++y) std::memcpy(v.data() + 16 + size_t(y) * rw, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, rw);
            imm->Unmap(sx.Get(), 0);
            if (FILE* f = std::fopen((pre + ext).c_str(), "wb")) { ok = std::fwrite(v.data(), 1, v.size(), f) == v.size() && ok; std::fclose(f); } else ok = false; };
        rb(mcT.ta[0].t.Get(), 4, ".gc.raw"); rb(mcT.ta[1].t.Get(), 8, ".fa.raw"); rb(mcT.ta[2].t.Get(), 8, ".fb.raw");
        rb(mcT.ta[3].t.Get(), 4, ".w0.raw"); rb(mcT.ta[4].t.Get(), 4, ".w1.raw"); rb(st.dtex.Get(), gmFormat == DXGI_FORMAT_P010 ? 2u : 1u, ".stage.raw");
        veyra::log::info("pushcore", std::format("TEST ONLY tile-dump inputs (P818g) of shot {} triplet {}: {}", st.shot, st.triplet, ok ? "written" : "FAILED"));
    }
    void mcRun(McState& mc, ID3D11ShaderResourceView* g, ID3D11ShaderResourceView* w0, ID3D11ShaderResourceView* w1, ID3D11ShaderResourceView* f0, ID3D11ShaderResourceView* f1,
               uint32_t W, uint32_t H, const char* dump, uint64_t frame, uint64_t shot = 0, int trip = -1, uint64_t idx = 0, bool cells = false) {
        namespace gq = pushmpc::grainmerge; namespace gm = pushmpc::grainmeter;
        if (W < uint32_t(gm::kTile) || H < uint32_t(gm::kTile)) return;
        if (!mcInit(mc, W, H)) return;
        if (!mc.wk) { mc.t0 = Clock::now(); mc.wk = std::make_unique<gm::Worker>([](const std::string& l) { veyra::log::info("pushcore", "meter (c): " + l); },
                                                                  [] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST); }); }
        veyra::log::info("pushcore", std::format("TEST ONLY meter (c) dispatch (P728g): centre {} shot {} index {} triplet {} ({})", frame, shot, idx, trip,
            grainMeterTest() ? "shot clock" : "no shot clock: one shot from the stream start"));
        gq::McConsts c{}; c.W = W; c.H = H; const double third = 1.0 / 3.0; std::memcpy(c.TH, &third, 8);
        for (int j = 0; j < gm::kTiles; ++j) { int x = 0, y = 0; gm::TileOrigin(int(W), int(H), j, x, y); c.TO[j][0] = uint32_t(x); c.TO[j][1] = uint32_t(y);
            if (cells) { c.TO[j][0] = uint32_t((j % gm::kGrid) * gm::kTile); c.TO[j][1] = uint32_t((j / gm::kGrid) * gm::kTile); } }   // P790g: the atlas cell of tile j
        auto taps = [&](double sg) { int n = 0; float k[32] = {}; gq::GaussTaps(sg, k, n); c.NT = uint32_t(n); c.R = uint32_t(n / 2); for (int i = 0; i < 16; ++i) c.KT[i][0] = i < n ? k[i] : 0.0f;
            imm->UpdateSubresource(mc.cb.Get(), 0, nullptr, &c, 0, 0); };
        ID3D11ShaderResourceView* const nul[7] = {}; ID3D11UnorderedAccessView* const nuu[4] = {};
        auto go = [&](ID3D11ComputeShader* cs, std::array<ID3D11ShaderResourceView*, 7> sv, std::array<ID3D11UnorderedAccessView*, 4> uv, UINT gx, UINT gy) {
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, mc.cb.GetAddressOf()); imm->CSSetShaderResources(0, 7, sv.data()); imm->CSSetUnorderedAccessViews(0, 4, uv.data(), nullptr);
            imm->Dispatch(gx, gy, 1); imm->CSSetShaderResources(0, 7, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr); };
        const UINT gx = (W + 7) / 8, gy = (H + 7) / 8;
        Gm2Tex& A = mc.t[0]; Gm2Tex& D0 = mc.t[1]; Gm2Tex& D1 = mc.t[2]; Gm2Tex& T = mc.t[3]; Gm2Tex& G15 = mc.t[4]; Gm2Tex& G20 = mc.t[5];
        Gm2Tex& Q = mc.t[6]; Gm2Tex& P0 = mc.t[7]; Gm2Tex& P1 = mc.t[8];
        taps(1.5);
        go(mc.avg.Get(), {g, w0, w1}, {A.u.Get(), D0.u.Get(), D1.u.Get()}, gx, gy);
        auto gauss = [&](Gm2Tex& in, Gm2Tex& out) { go(mc.gh.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, in.s.Get()}, {T.u.Get()}, gx, gy);
            go(mc.gv.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, T.s.Get()}, {out.u.Get()}, gx, gy); };
        gauss(A, G15);
        taps(2.0);
        gauss(A, G20);
        gauss(D0, Q); go(mc.hp.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, D0.s.Get(), Q.s.Get()}, {P0.u.Get()}, gx, gy);
        gauss(D1, Q); go(mc.hp.Get(), {nullptr, nullptr, nullptr, nullptr, nullptr, D1.s.Get(), Q.s.Get()}, {P1.u.Get()}, gx, gy);
        go(mc.blk.Get(), {g, P0.s.Get(), P1.s.Get(), f0, f1, G15.s.Get(), G20.s.Get()}, {nullptr, nullptr, nullptr, mc.recU.Get()}, 6400 / 64, 1);
        ++mc.runs;
        { int s = -1; for (int i = 0; i < 4 && s < 0; ++i) if (!mc.busy[i]) s = i;   // P723g: queue this frame's table; no free slot = a miss
          if (s < 0) ++mc.miss; else { imm->CopyResource(mc.ring[s].Get(), mc.rec.Get()); mc.busy[s] = true; mc.rf[s] = frame; mc.rs[s] = shot; mc.rt[s] = trip;
            mc.rt0[s] = grainMeterTest() && gmShotT0 != Clock::time_point{} ? gmShotT0 : mc.t0; } }
        if (!dump) return;
        // TEST ONLY blocking read-back: <prefix>.mc.bin = 6400 records x 11 doubles (gx1 gy1 gx2 gy2 sp se sl f0y f0x f1y f1x), tile-major (j, by, bx);
        // <prefix>.mcavg.f32 = Avg, <prefix>.mcp0.f32 = P0 (full frame, float32) for localising a G-BIT miss
        bool ok = true; const std::string pre = dump;
        auto wr = [&](const char* ext, const void* p, size_t n) { if (FILE* f = std::fopen((pre + ext).c_str(), "wb")) { ok = ok && std::fwrite(p, 1, n, f) == n; std::fclose(f); } else ok = false; };
        { D3D11_BUFFER_DESC d{}; d.ByteWidth = 6400 * 11 * 8; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ComPtr<ID3D11Buffer> st;
          D3D11_MAPPED_SUBRESOURCE m{};
          if (FAILED(d11->CreateBuffer(&d, nullptr, &st))) ok = false;
          else { imm->CopyResource(st.Get(), mc.rec.Get()); if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) ok = false; else { wr(".mc.bin", m.pData, 6400 * 11 * 8);
              // P723g: the same host derivation on the blocking read; <prefix>.mcd.bin = the McDerived struct bytes (em f64[6400], flat u8[6400], fm f32[6400],
              // pb ge lvl f64[6400] each, thr f64[16], nflat i32 + padding)
              auto dd = std::make_unique<gm::McDerived>(); gm::McDerive(static_cast<const double*>(m.pData), *dd); imm->Unmap(st.Get(), 0);
              wr(".mcd.bin", dd.get(), sizeof(gm::McDerived));
              veyra::log::info("pushcore", std::format("TEST ONLY meter (c) host derivation dump (P723g) of frame {}: flat {} fnv {:08x} size {}", frame, dd->nflat, gm::McFnv(*dd), sizeof(gm::McDerived))); } } }
        for (int k = 0; k < 2 && ok; ++k) { Gm2Tex& x = k == 0 ? A : P0; D3D11_TEXTURE2D_DESC d{}; x.t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> st; D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(d11->CreateTexture2D(&d, nullptr, &st))) { ok = false; break; }
            imm->CopyResource(st.Get(), x.t.Get()); if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) { ok = false; break; }
            std::vector<uint8_t> v(size_t(W) * 4 * H); for (uint32_t y = 0; y < H; ++y) std::memcpy(v.data() + size_t(y) * W * 4, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, W * 4);
            imm->Unmap(st.Get(), 0); wr(k == 0 ? ".mcavg.f32" : ".mcp0.f32", v.data(), v.size()); }
        veyra::log::info("pushcore", std::format("TEST ONLY meter (c) GPU table dump (P712g) of centre frame {}: {}", frame, ok ? "written" : "FAILED"));
    }
    void gm2Run(uint64_t s, uint32_t vw, uint32_t vh, int rf = kGm2RF) {
        namespace gq = pushmpc::grainmerge;
        if (!gm2Ready(vw, vh)) return;
        if (gm2.full && gm2.runs == 0) veyra::log::info("pushcore", std::format("TEST ONLY grain merge FULL (P560): the =2 chain on the full frame {}x{}; seed = the GPU phasecorr of the tile ({},{}) {} (no wait) applied frame-wide; median = {}; output = the whole shown luma", vw, vh, gm2.cx, gm2.cy, kGm2C, grainMergeMedExact() ? "EXACT (MEDIAN=exact)" : "strided STAND-IN"));
        if (gm2.full && gm2.runs == 0 && grainMergeProduct()) veyra::log::info("pushcore", std::format("grain merge =2: PRODUCT path (P619g): the aligned FULL chain with the EXACT median on {} (crop arm and stand-in are TEST arms, TILE=1)", gmm.nv12 ? "NV12 (8-bit)" : "P010"));
        const bool full = gm2.full; const uint32_t FW = gm2.cw, FH = gm2.ch;   // P560: the merge's size (512 x 512 unless FULL)
        const uint32_t C = kGm2C; rf = std::clamp(rf, 1, kGm2RC); const UINT nu = gm2.alignDbl ? 8 : 7;
        // host / =1 state of every slot this arm binds (t0-t6, u0-u6 (u7 with the double kernels), b0, the shader)
        ComPtr<ID3D11ComputeShader> oldCs; ComPtr<ID3D11Buffer> oldCb; ID3D11ShaderResourceView* oldSrv[7] = {}; ID3D11UnorderedAccessView* oldUav[8] = {};
        imm->CSGetShader(&oldCs, nullptr, nullptr); imm->CSGetConstantBuffers(0, 1, &oldCb); imm->CSGetShaderResources(0, 7, oldSrv); imm->CSGetUnorderedAccessViews(0, nu, oldUav);
        const int ic = int((s - 1) % 3), ip = int((s - 2) % 3), in = int(s % 3);   // crop 0 = centre, 1 = t-1, 2 = t+1
        GmAFeedEnt* pe = nullptr;   // P561 TEST ONLY profile entry (null: not recording)
        if (const int pm = gm2ProfMode()) {
            gm2ProfPoll(FW, FH);
            GmAFeedEnt& e = gm2PE[gm2PNext % kGm2PRing];
            if (e.qOn) { if (++gm2PSkip <= 3) veyra::log::info("pushcore", std::format("TEST ONLY grain merge profile: frame {} not recorded (ring entry busy)", s - 1)); }
            else {
                if (!e.qd) { D3D11_QUERY_DESC qdd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, qt{D3D11_QUERY_TIMESTAMP, 0};
                    if (FAILED(d11->CreateQuery(&qdd, &e.qd)) || FAILED(d11->CreateQuery(&qt, &e.q0)) || FAILED(d11->CreateQuery(&qt, &e.q1))) { e.qd.Reset(); e.q0.Reset(); e.q1.Reset(); } }
                if (e.qd) { pe = &e; imm->Begin(e.qd.Get()); imm->End(e.q0.Get()); e.pn = 0; gmPD = gmPCp = gmPU = gmPG = 0;
                    if (pm >= 2) { gmProfE = &e; gm2PSplit = pm == 3; } }
            }
            gmPMark(kGmPN + 0);
        }
        const D3D11_BOX box{gm2.cx, gm2.cy, 0, gm2.cx + C, gm2.cy + C, 1};
        imm->CopySubresourceRegion(gm2.crop[0].Get(), 0, 0, 0, 0, gmm.ring[ic].Get(), 0, &box);
        imm->CopySubresourceRegion(gm2.crop[1].Get(), 0, 0, 0, 0, gmm.ring[ip].Get(), 0, &box);
        imm->CopySubresourceRegion(gm2.crop[2].Get(), 0, 0, 0, 0, gmm.ring[in].Get(), 0, &box);
        gm2.next = 0;
        ID3D11UnorderedAccessView* const nuu[8] = {}; ID3D11ShaderResourceView* const nul[7] = {};
        auto run = [&](ID3D11ComputeShader* cs, const gq::AlignConsts& c, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, ID3D11ShaderResourceView* p, ID3D11ShaderResourceView* su,
                       ID3D11UnorderedAccessView* ao, ID3D11UnorderedAccessView* po, UINT gx, UINT gy, UINT gz) {
            imm->UpdateSubresource(gm2.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbA.GetAddressOf());
            ID3D11ShaderResourceView* sv[4] = {a, b, p, su}; ID3D11UnorderedAccessView* uv[8] = {ao, gm2.bq.u.Get(), gm2.cl.u.Get(), gm2.be.u.Get(), gm2.fm.u.Get(), po, gm2.gmd.u.Get(), gm2.wd.u.Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, nu, uv, nullptr); imm->Dispatch(gx, gy, gz); ++gmPD; gmPG += uint64_t(gx) * gy * gz;   // P561 counts
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, nu, nuu, nullptr);
        };
        auto R32 = DXGI_FORMAT_R32_FLOAT;
        auto codes = [&](int k, int sy, int sx) -> Gm2Tex& { gq::AlignConsts c = gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false); c.SY = float(sy); c.SX = float(sx);
            Gm2Tex& o = gm2Mk(C, C, R32); run(gm2.ci.Get(), c, nullptr, nullptr, nullptr, gm2.cropV[k].Get(), o.u.Get(), nullptr, (C + 7) / 8, (C + 7) / 8, 1); return o; };
        // seed: 4x4 means of the centre and the unseeded neighbours, read back (waits), the reference phasecorr on the CPU
        Gm2Tex* raw[3] = {&codes(0, 0, 0), &codes(1, 0, 0), &codes(2, 0, 0)};
        std::vector<float> q[3]; Gm2Tex* qmt[3] = {};
        static const bool seedCheck = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_SEEDCHECK"); return e && std::strcmp(e, "1") == 0; }();
        const bool gpuSeed = gm2.pcGpu, cpuSeed = !gpuSeed || seedCheck;   // seedCheck (TEST ONLY): also the waiting CPU seed, compared with the GPU's
        for (int k = 0; k < 3; ++k) {
            gq::AlignConsts c = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(C / 4, C / 4, R32);
            run(gm2.qm.Get(), c, raw[k]->s.Get(), nullptr, nullptr, nullptr, m.u.Get(), nullptr, (C / 4 + 7) / 8, (C / 4 + 7) / 8, 1);   // run() unbinds the UAV after
            if (cpuSeed) imm->CopyResource(gm2.qs[k].Get(), m.t.Get());
            qmt[k] = &m;
        }
        int gseed[2][2] = {}; double ggap[2] = {}; bool gHave = false; uint64_t gFrame = 0;
        gmPMark(kGmPN + 1);   // P561 TEST ONLY (no-op unless profiling)
        if (gpuSeed) {
            const UINT n = C / 4;
            if (gm2.sdPending && !seedCheck) {   // the previous frame's seeds, lagged and without waiting (log only)
                bool ok = true; for (int k = 0; k < 2 && ok; ++k) { D3D11_MAPPED_SUBRESOURCE mp{};
                    if (FAILED(imm->Map(gm2.sdSt[k].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mp))) { ok = false; break; }
                    uint32_t u[4]; std::memcpy(u, mp.pData, 16); imm->Unmap(gm2.sdSt[k].Get(), 0); gseed[k][0] = int(u[0]); gseed[k][1] = int(u[1]); std::memcpy(&ggap[k], &u[2], 8); }
                if (ok) { gHave = true; gFrame = gm2.sdFrame; }
            }
            auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
                const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(gm2.cbP.Get(), 0, nullptr, cb, 0, 0);
                imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); ++gmPD; gmPG += uint64_t(gx) * gy; };
            for (int k = 0; k < 2; ++k) {   // a = the centre means, b = the neighbour's (PcSeedFromMeans(q[0], q[1 + k]))
                ID3D11ShaderResourceView* sv[4] = {qmt[0]->s.Get(), qmt[1 + k]->s.Get(), gm2.winS.Get(), gm2.twS.Get()};
                ID3D11UnorderedAccessView* uv[3] = {gm2.pcBU.Get(), gm2.pcMnU.Get(), gm2.sdU[k].Get()};
                imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
                pc(gm2.pcMean.Get(), 0, 0, 0, 2, 1); pc(gm2.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
                pc(gm2.pcFft.Get(), 0, 0, 0, n, 2); pc(gm2.pcFft.Get(), 0, 1, 0, n, 2);
                pc(gm2.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
                pc(gm2.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gm2.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
                pc(gm2.pcArg.Get(), 0, 0, 0, 1, 1);
                imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, 3, nuu, nullptr);
                imm->CopyResource(gm2.sdSt[k].Get(), gm2.sdB[k].Get());
            }
            gm2.sdPending = true; gm2.sdFrame = s - 1;
            if (seedCheck) {   // TEST ONLY: wait for this frame's GPU seeds (the gate against the CPU seed below)
                bool ok = true; for (int k = 0; k < 2 && ok; ++k) { D3D11_MAPPED_SUBRESOURCE mp{};
                    if (FAILED(imm->Map(gm2.sdSt[k].Get(), 0, D3D11_MAP_READ, 0, &mp))) { ok = false; break; }
                    uint32_t u[4]; std::memcpy(u, mp.pData, 16); imm->Unmap(gm2.sdSt[k].Get(), 0); gseed[k][0] = int(u[0]); gseed[k][1] = int(u[1]); std::memcpy(&ggap[k], &u[2], 8); }
                gHave = ok; gFrame = s - 1;
            }
        }
        for (int k = 0; k < 3 && cpuSeed; ++k) {
            D3D11_MAPPED_SUBRESOURCE mp{};
            if (const HRESULT hr = imm->Map(gm2.qs[k].Get(), 0, D3D11_MAP_READ, 0, &mp); FAILED(hr)) {
                veyra::log::warn("pushcore", std::format("TEST ONLY grain merge =2: means Map failed 0x{:08x}, chain arm off", uint32_t(hr))); gm2.broken = true; break; }
            q[k].resize(size_t(C / 4) * (C / 4));
            for (uint32_t y = 0; y < C / 4; ++y) std::memcpy(&q[k][size_t(y) * (C / 4)], static_cast<const uint8_t*>(mp.pData) + size_t(y) * mp.RowPitch, (C / 4) * 4);
            imm->Unmap(gm2.qs[k].Get(), 0);
        }
        if (!gm2.broken) {
            int seed[2][2] = {}; double gap[2] = {};
            if (cpuSeed) for (int n = 0; n < 2; ++n) gq::PcSeedFromMeans(q[0].data(), q[1 + n].data(), int(C / 4), int(C / 4), seed[n][0], seed[n][1], &gap[n]);
            if (gpuSeed && seedCheck && (gm2.runs < 8 || s - 1 == 4)) {
                const bool eq = gHave && gseed[0][0] == seed[0][0] && gseed[0][1] == seed[0][1] && gseed[1][0] == seed[1][0] && gseed[1][1] == seed[1][1];
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge =2 seed check: centre ring frame {} GPU t-1 {} {} t+1 {} {}, CPU t-1 {} {} t+1 {} {}: {}",
                    s - 1, gseed[0][0], gseed[0][1], gseed[1][0], gseed[1][1], seed[0][0], seed[0][1], seed[1][0], seed[1][1], eq ? "EQUAL" : "DIFFER"));
            }
            // P516: the chain (seeded codes, pyramids, levels, refine, pix) is gm2Chain; the =2 arm: its crops, origin 0, the centre codes made above
            Gm2Tex* fl[2] = {};
            ID3D11ShaderResourceView* const srcC[3] = {gm2.cropV[0].Get(), gm2.cropV[1].Get(), gm2.cropV[2].Get()};
            ID3D11ShaderResourceView* const srcF[3] = {gmm.ringV[ic].Get(), gmm.ringV[ip].Get(), gmm.ringV[in].Get()};   // P560 FULL: the ring frames, origin 0
            ID3D11ShaderResourceView* const* src = full ? srcF : srcC;
            { const unsigned o0[3] = {};
              static const char* cdp = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP");   // P609g TEST ONLY: the dump frame's pick records (as the P598g dump's condition)
              gm2.callDump = (full && cdp && *cdp && s - 1 == gmm.dumpFrame) ? std::string(cdp) : std::string();
              const uint64_t sp0 = gm2.splits; gm2Chain(gm2, src, o0, o0, full ? nullptr : raw[0], gpuSeed ? nullptr : seed, rf, fl); gm2.callDump.clear();
              if (full && !gm2.splitLogged) { gm2.splitLogged = true; veyra::log::info("pushcore", std::format("grain merge FULL (P619g): the chain ran as {} submits (one per dispatch group){}", gm2.splits - sp0 + 1, gm2.splits == sp0 ? " (NOSPLIT=1: one submit)" : "")); } }
            // warp (gpuwarp's order) + the 4 merge passes with float Ws on the crop, into the crop out (centre crop first: chroma)
            double st2[6]; gq::MergeStrength(gmm.sd, gmm.sdPinned || !grainMeterTest(), st2);   // P551: same strength as the main merge
            gq::Consts mc = gq::MakeConsts(st2, FW, FH);
            if (mc.s2[3][3] != gm2.lastW) { gm2.lastW = mc.s2[3][3]; veyra::log::info("pushcore", std::format("TEST ONLY grain merge =2 crop strength: level {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} | consts sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
                gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5], mc.s2[0][3], mc.s2[1][3], mc.s2[2][3], mc.s2[3][3], mc.s2[4][3], mc.s2[5][3])); }
            mc.pad0 = gmm.epConsumed; mc.pad1 = (!gmm.sdPinned && grainMeterTest()) ? 1u : 0u;   // P530: the epoch gate on the crop too (as the main merge; t7 = cutS bound above)
            imm->UpdateSubresource(gm2.cbM.Get(), 0, nullptr, &mc, 0, 0);
            Gm2Tex* ws[2] = {&gm2Mk(FW, FH, R32), &gm2Mk(FW, FH, R32)};
            auto pass = [&](ID3D11ComputeShader* cs, ID3D11ShaderResourceView* const sv[7], ID3D11UnorderedAccessView* const uv[3]) {
                imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbM.GetAddressOf()); imm->CSSetShaderResources(0, 7, sv); imm->CSSetUnorderedAccessViews(0, 3, uv, nullptr);
                imm->Dispatch((FW + 7) / 8, (FH + 7) / 8, 1); ++gmPD; gmPG += uint64_t((FW + 7) / 8) * ((FH + 7) / 8); imm->CSSetShaderResources(0, 7, nul); imm->CSSetUnorderedAccessViews(0, 3, nuu, nullptr); };
            gmPMark(kGmPN + 2);
            for (int n = 0; n < 2; ++n) { ID3D11ShaderResourceView* sv[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, src[1 + n], fl[n]->s.Get()};
                ID3D11UnorderedAccessView* uv[3] = {nullptr, nullptr, ws[n]->u.Get()}; pass(gm2.warp.Get(), sv, uv); }
            if (grainMeterCTest()) {   // P712g TEST ONLY: meter (c) block table on the remover's flows (never gated on levels); dump on the FULLDUMP frame
                (void)mcPoll(this->mc, false);   // P728g: the ring poll every frame, separate from the dispatch
                // P728g: dispatch only on capture-triplet centres (ShotClock index kCentre; the merge runs before the capture in a submit, so the centre s - 1
                // has index gmClock.k - 1) or the dump frame; without PUSHMPC_TEST_GRAIN_METER the clock never runs: one shot from the stream start, index s - 1
                static const char* mdp = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP");
                const bool clk = grainMeterTest(); const uint64_t shot = clk ? gmClock.shot : 1, idx = clk ? (gmClock.k ? gmClock.k - 1 : ~0ull) : s - 1;
                int trip = -1; for (int t = 0; t < pushmpc::grainmeter::kTriplets; ++t) if (idx == uint64_t(pushmpc::grainmeter::kCentre[t])) trip = t;
                if (trip >= 0 && shot == this->mc.dShot && trip == this->mc.dTrip) trip = -1;   // at most once per (shot, triplet) (a frozen clock never re-dispatches)
                const bool dumpNow = mdp && *mdp && s - 1 == gmm.dumpFrame;
                if (full && (trip >= 0 || dumpNow) && !mcTiles()) {   // P790g: C_TILES=1 dispatches the tile-local (c) from gmAFeed instead
                    if (trip >= 0) { this->mc.dShot = shot; this->mc.dTrip = trip; }   // this->: a local Consts named mc shadows the member here
                    mcRun(this->mc, src[0], ws[0]->s.Get(), ws[1]->s.Get(), fl[0]->s.Get(), fl[1]->s.Get(), FW, FH, dumpNow ? mdp : nullptr, s - 1, shot, trip, idx);
                }
            }
            Gm2Tex* tf[3] = {&gm2Mk(FW, FH, DXGI_FORMAT_R32G32B32A32_FLOAT), &gm2Mk(FW, FH, DXGI_FORMAT_R32G32B32A32_FLOAT), &gm2Mk(FW, FH, DXGI_FORMAT_R32G32B32A32_FLOAT)};
            if (!full) imm->CopyResource(gm2.outT.Get(), gm2.crop[0].Get());
            ID3D11ShaderResourceView* g = src[0]; ID3D11ShaderResourceView* w0 = ws[0]->s.Get(); ID3D11ShaderResourceView* w1 = ws[1]->s.Get();
            if (full && gmm.cutPend) {   // P620g: the cut statistic on the WARPED neighbours (thresholds unchanged), then the epoch + read-back on it; mf[3] reads it (t7)
                const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU3.Get(), z);
                ID3D11ShaderResourceView* sv[3] = {g, w0, w1}; ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, gmm.cutU.Get()};
                imm->CSSetShader(gm2.cutW.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbM.GetAddressOf()); imm->CSSetShaderResources(0, 3, sv); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
                imm->Dispatch((FW + 15) / 16, (FH + 15) / 16, 1); ++gmPD;
                imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->Dispatch(1, 1, 1);   // P529 epoch on this statistic (cbM carries the same CN / CK)
                imm->CSSetShaderResources(0, 3, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
                cutCopy(s);
            }
            gmPMark(kGmPN + 3);
            { ID3D11ShaderResourceView* a[7] = {g, w0, w1, nullptr, nullptr}; ID3D11UnorderedAccessView* u[3] = {tf[0]->u.Get(), nullptr, nullptr}; pass(gm2.mf[0].Get(), a, u); }
            gmPMark(kGmPN + 4);
            { ID3D11ShaderResourceView* a[7] = {g, w0, w1, tf[0]->s.Get(), nullptr}; ID3D11UnorderedAccessView* u[3] = {tf[1]->u.Get(), nullptr, nullptr}; pass(gm2.mf[1].Get(), a, u); }
            gmPMark(kGmPN + 5);
            { ID3D11ShaderResourceView* a[7] = {g, w0, w1, tf[1]->s.Get(), nullptr}; ID3D11UnorderedAccessView* u[3] = {tf[2]->u.Get(), nullptr, nullptr}; pass(gm2.mf[2].Get(), a, u); }
            gmPMark(kGmPN + 6);
            imm->CSSetShaderResources(7, 1, gmm.cutS.GetAddressOf());   // P527: the crop merge's last pass reads the frame's cut flag too
            { ID3D11ShaderResourceView* a[7] = {g, w0, w1, tf[2]->s.Get(), tf[1]->s.Get()}; ID3D11UnorderedAccessView* u[3] = {nullptr, full ? gmm.shownU.Get() : gm2.outU.Get(), nullptr}; pass(gm2.mf[3].Get(), a, u); }   // P560 FULL: straight into the shown luma
            if (!gm2.broken && !full) imm->CopySubresourceRegion(gmm.shown.Get(), 0, gm2.cx, gm2.cy, 0, gm2.outT.Get(), 0, nullptr);
            ++gm2.runs;
            // P598g TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP=prefix (FULL arm): the reference gate's per-stage dump of centre frame DUMP_FRAME (blocking
            // read-backs: a test-only stall, own textures, not the pool): .frames.f32 = GaCodesIn (seed 0) of t-1, centre, t+1 (the --mergeR order), .seeds.txt =
            // this frame's Sd buffers + cut flag + pad0/pad1, .fl.f32 = fl[0], fl[1] (RG32), .ws.f32 = ws[0], ws[1], .out.u16 = the shown luma, .ring.u16 = the raw centre luma
            static const char* fdp = std::getenv("PUSHMPC_TEST_GRAIN_MERGE_FULLDUMP");
            if (full && !gm2.broken && fdp && *fdp && s - 1 == gmm.dumpFrame) {
                const std::string pre = fdp; bool okd = true; std::vector<uint8_t> v;
                auto rdT = [&](ID3D11Texture2D* t, uint32_t rowBytes, uint32_t rows) { D3D11_TEXTURE2D_DESC d{}; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0;
                    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; ComPtr<ID3D11Texture2D> st; if (FAILED(d11->CreateTexture2D(&d, nullptr, &st))) return false;
                    imm->CopyResource(st.Get(), t); D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
                    v.resize(size_t(rowBytes) * rows); for (uint32_t y = 0; y < rows; ++y) std::memcpy(v.data() + size_t(y) * rowBytes, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, rowBytes);
                    imm->Unmap(st.Get(), 0); return true; };
                auto rdB = [&](ID3D11Buffer* b, UINT bytes, void* dst) { D3D11_BUFFER_DESC d{}; d.ByteWidth = bytes; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    ComPtr<ID3D11Buffer> st; if (FAILED(d11->CreateBuffer(&d, nullptr, &st))) return false; D3D11_BOX bx{0, 0, 0, bytes, 1, 1};
                    imm->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, b, 0, &bx); D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(imm->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
                    std::memcpy(dst, m.pData, bytes); imm->Unmap(st.Get(), 0); return true; };
                auto put = [&](const char* ext, bool app) { if (!okd) return; if (FILE* f = std::fopen((pre + ext).c_str(), app ? "ab" : "wb")) { std::fwrite(v.data(), 1, v.size(), f); std::fclose(f); } else okd = false; };
                for (int j = 0; j < 3 && okd; ++j) { const int k = j == 0 ? 1 : j == 1 ? 0 : 2;
                    D3D11_TEXTURE2D_DESC d{}; d.Width = FW; d.Height = FH; d.MipLevels = 1; d.ArraySize = 1; d.Format = R32; d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT;
                    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS; ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11UnorderedAccessView> u;
                    if (FAILED(d11->CreateTexture2D(&d, nullptr, &t)) || FAILED(d11->CreateUnorderedAccessView(t.Get(), nullptr, &u))) { okd = false; break; }
                    gq::AlignConsts c = gq::MakeAlignConsts(FH, FW, 1, 0, 1, 0, false); c.SY = 0.0f; c.SX = 0.0f; c.OY = 0; c.OX = 0;
                    run(gm2.ci.Get(), c, nullptr, nullptr, nullptr, src[k], u.Get(), nullptr, (FW + 7) / 8, (FH + 7) / 8, 1);
                    okd = rdT(t.Get(), FW * 4, FH); put(".frames.f32", j > 0); }
                for (int n = 0; n < 2 && okd; ++n) { okd = rdT(fl[n]->t.Get(), FW * 8, FH); put(".fl.f32", n > 0); }
                for (int n = 0; n < 2 && okd; ++n) { okd = rdT(ws[n]->t.Get(), FW * 4, FH); put(".ws.f32", n > 0); }
                if (okd) { okd = rdT(gmm.shown.Get(), FW * (gmm.nv12 ? 1 : 2), FH); put(".out.u16", false); }   // P655g: NV12 = 1 byte a sample (same names)
                if (okd) { okd = rdT(gmm.ring[ic].Get(), FW * (gmm.nv12 ? 1 : 2), FH); put(".ring.u16", false); }
                uint32_t sdv[2][4] = {}, cut[4] = {};
                for (int n = 0; n < 2 && okd; ++n) okd = rdB(gm2.sdB[n].Get(), 16, sdv[n]);
                if (okd) okd = rdB(gmm.cutB.Get(), 16, cut);
                if (okd) if (FILE* f = std::fopen((pre + ".seeds.txt").c_str(), "wb")) { double gp[2]; std::memcpy(&gp[0], &sdv[0][2], 8); std::memcpy(&gp[1], &sdv[1][2], 8);
                    std::fprintf(f, "frame %llu W %u H %u\nseed0 %d %d gap %.6f\nseed1 %d %d gap %.6f\ncut %u %u %u %u pad0 %u pad1 %u\nsD %.9g %.9g %.9g %.9g %.9g %.9g\n",
                        (unsigned long long)(s - 1), FW, FH, int(sdv[0][0]), int(sdv[0][1]), gp[0], int(sdv[1][0]), int(sdv[1][1]), gp[1], cut[0], cut[1], cut[2], cut[3], mc.pad0, mc.pad1,
                        mc.s2[0][3], mc.s2[1][3], mc.s2[2][3], mc.s2[3][3], mc.s2[4][3], mc.s2[5][3]); std::fclose(f); }
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge FULL reference dump (P598g) of centre frame {}: {}", s - 1, okd ? "written" : "FAILED"));
            }
            if (gpuSeed && (gm2.runs <= 3 || s - 1 == 4))
                veyra::log::info("pushcore", gHave ? std::format("TEST ONLY grain merge =2: GPU seeds (read back late: centre ring frame {}) t-1 {} {} (gap {:.4f}), t+1 {} {} (gap {:.4f}), tile pasted at frame {}",
                    gFrame, gseed[0][0], gseed[0][1], ggap[0], gseed[1][0], gseed[1][1], ggap[1], s - 1) : std::format("TEST ONLY grain merge =2: centre ring frame {}, GPU seeds not read back yet, tile pasted", s - 1));
            else if (gm2.runs <= 3 || s - 1 == 4)
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge =2: centre ring frame {} seeds t-1 {} {} (gap {:.4f}), t+1 {} {} (gap {:.4f}), tile pasted",
                    s - 1, seed[0][0], seed[0][1], gap[0], seed[1][0], seed[1][1], gap[1]));
        }
        if (pe) { gmPMark(kGmPN + 7); gmProfE = nullptr; gm2PSplit = false; imm->End(pe->q1.Get()); imm->End(pe->qd.Get()); pe->qOn = true; pe->qShot = s - 1; ++gm2PNext; }   // P561 TEST ONLY
        imm->CSSetShader(oldCs.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, oldCb.GetAddressOf()); imm->CSSetShaderResources(0, 7, oldSrv); imm->CSSetUnorderedAccessViews(0, nu, oldUav, nullptr);
        for (auto* v : oldSrv) if (v) v->Release();
        for (auto* v : oldUav) if (v) v->Release();
    }
    // ---- fast start, Route B (PUSHCORE_FLAG_QUICK_VSR, PushCoreQuickVsr.h) ----
    pushmpc::QuickVsr qvsr;
    uint32_t qvsrSrcW = 0, qvsrSrcH = 0;   // the source size before the video processor (stream holds the scaled size)
    // The quick graph asked for Route B: when upscaling is wanted, the source gets larger, this is an NVIDIA adapter and
    // the driver's VSR answers the check, the video processor scales into the ingress ring and the graph runs on the SR
    // target size with its own SR stage off. Otherwise nothing changes (the caller's settings, e.g. NVIDIA Image Scaling).
    void setupQuickVsr() {
        if (!(flags & PUSHCORE_FLAG_QUICK_VSR)) return;
        auto skip = [](const std::string& why) { veyra::log::info("quick-vsr", "not used: " + why); };
        if (!haveSettings || !settings.sr) return skip("no upscaling asked for");
        if (!ctx.adapter().isNvidia) return skip("not an NVIDIA GPU");
        const auto target = settings.srTarget == PUSHCORE_SR_TARGET_1440P ? veyra::pipeline::SrTarget::Qhd
                          : settings.srTarget == PUSHCORE_SR_TARGET_5K ? veyra::pipeline::SrTarget::Uhd5K : veyra::pipeline::SrTarget::Uhd4K;
        const auto e = veyra::pipeline::srStageExtents({stream.width, stream.height}, target).evaluated;
        if (e.width <= stream.width || e.height <= stream.height) return skip("the source is already at the target size");
        const auto t = Clock::now();
        if (!qvsr.init(d11.Get(), imm.Get(), stream.width, stream.height, e.width, e.height, stream.format == PUSHCORE_INPUT_P010,
                       stream.range, stream.matrix, stream.transfer)) {
            veyra::log::info("quick-vsr", std::format("not used ({:.0f} ms): {}", msSince(t), qvsr.why()));
            qvsr.reset();
            return;
        }
        qvsrSrcW = stream.width; qvsrSrcH = stream.height;
        stream.width = e.width; stream.height = e.height;           // the graph's source is the scaled picture
        frame->width = int(e.width); frame->height = int(e.height);
        settings.sr = 0;                                            // its SR is done; the graph keeps frame generation etc.
        veyra::log::info("quick-vsr", std::format("on in {:.0f} ms: {}", msSince(t), qvsr.why()));
    }
    // ---- held-frame re-timing (PushCoreSettings.heldFrames; HeldFrames.h, PushCoreHeld.h) ----
    pushmpc::HeldDetector held;
    bool heldEligible = false;             // the test pass initialised on this device
    bool warming = false;                  // warmUp(): synthetic frames go straight to the graph
    bool swapOpen = false;                 // P290: opened by a seamless swap (pushcore_swap_next_open), next to a playing graph
    bool warmReduced = false;              // P290 (a2): the swap's warm-up frame-generation groups run midpoint only
    bool fastAsked = false;                // P477: this graph asked the engine for the VFG fast model (it may still decline it)
    // P494: the one "fast model live" state for admission AND the stats (vfgFastLoaded): loaded (fastAsked after vfgFastReady)
    // on a graph whose running route is VFG, so the admitted level 3 and the reported rung-2 state can never disagree
    bool fastLive() const { return fastAsked && runFg == PUSHCORE_FG_VFG; }
    pushmpc::held::Retimer retimer;
    pushmpc::held::HeldRatio heldRatio{240};
    // round 16 (HeldFrames.h RepeatCadence): a repeat the strict test misses (a 24p-in-29.97 pulldown repeat coded with
    // noise) is held for the re-timing and the route gate, but no evidence of drawn animation (heldRatio, evidence)
    pushmpc::held::RepeatCadence repeatCad;
    bool repeatOf(bool compared, const pushmpc::held::DiffStats& d) {
        static const bool noRepeat = testOff("repeat");   // TEST ONLY (round 17): no repeat is taken
        const bool r = repeatCad.Push(compared, d, compared && pushmpc::held::IsHeld(d)) && !noRepeat;
        if (r && repeatCad.Repeats() == 1 && !flashOnly()) veyra::log::info("pushcore", std::format("held-frame test: a phase-locked repeat found (mean change {:.2f} codes, under half of the frames before it): repeated frames are re-timed as held from here", d.meanCodes()));
        return r;
    }
    struct Pending {
        uint32_t slot = 0; uint64_t seq = 0; int64_t pts = 0; uint32_t flags = 0; uint64_t copyValue = 0;
        bool compared = false, haveTiming = false;
        bool compared2 = false;            // also tested against the frame two before (held2: the live inserted-frame test)
        uint64_t test11 = 0;               // round 7: fence11 after this frame's compares (testRead's CPU wait; 0: none)
        pushmpc::held::TransientRead tread;   // the route not armed: the first compare's result, kept while the second is not in (HeldFrames.h)
        PushCoreSubmitTiming timing{};
    };
    pushmpc::HeldDetector held2;           // s against s - 2 (whole-frame numbers only)
    bool held2Ok = false;
    int prevIngestSlot2 = -1;              // the slot of the frame two before (-1: a discontinuity between)
    std::deque<Pending> pendingIn;         // ingested, the test result not read yet
    Pending gmQPending;                    // P686g TEST ONLY (route Q): the q held frame's queue entry, built at its own ingest
    std::map<uint64_t, Pending> waiting;   // tested: waiting for the next distinct frame, or for the graph
    struct ReadyGraph { uint64_t seq; uint32_t multiplier, gap; };
    std::deque<ReadyGraph> readyGraph;     // to the graph, in order, when it has a slot
    static constexpr size_t kMaxQueued = pushmpc::held::kLookahead + pushmpc::held::kCascadeLookahead + 3;   // waiting held frames + the repair's lookahead (the cascade: 6) + tested + new (12; 9 before)
    int prevIngestSlot = -1;              // the ingress slot of the source frame before (the test's reference)
    int pumpError = PUSHCORE_OK;           // a graph failure while canSubmit fed the graph: the next submit returns it
    uint64_t ingestSeq = 0;
    Clock::time_point lastIngest{};
    bool heldLogged = false;
    // Animation Auto (heldFrames 1): the route (this queue, the planner, the hold compose, the source repair) runs only
    // while held drawings are found (HeldFrames.h RouteGate); until then frames go to the graph as with Animation Off and
    // only the held-frame test runs (heldDetecting), its results read later without a wait. Animation On (heldFrames 2):
    // armed from the first frame (not on the quick-start graph: once the full setup takes over). The gate lives as long as
    // the instance (a reload or a seek keeps what it measured); a full
    // graph after a quick start begins with the quick graph's (round 8, pushcore_routeHandover).
    pushmpc::held::RouteGate routeGate;
    // Round 8: the quick-start graph (PUSHCORE_FLAG_QUICK_GRAPH): the gate measures, the route never arms (HeldFrames.h
    // RouteArmed); pushcore_routeHandover hands the gate to the full graph (carryPending: the full graph's first frame logs
    // where it starts) or ends the quick role when no full graph comes (armLogPending: an arm then is logged at the next frame)
    bool quickGraph = false;
    bool carryPending = false, armLogPending = false;
    // round 12b: what a full graph's open sees of this instance's gate before the handover (the live quick graphs,
    // gQuickLive below; HeldFrames.h QuickGateArmedFor): the host's device and whether the gate is armed now
    const void* hostDevice = nullptr;
    std::atomic<bool> gateArmedNow{false};
    void gateMirror() { gateArmedNow.store(routeGate.Armed(), std::memory_order_relaxed); }
    struct DetPending { uint64_t seq = 0; bool compared = false; int64_t pts = 0; uint64_t test11 = 0; };
    std::deque<DetPending> detPending;     // disarmed: tested frames whose result is not read yet (source order)
    bool routeWaitLogged = false;
    bool routeProofLogged = false;         // "first held frame re-timed" once per arming (a live proof; the totals come at teardown)
    void routeProof(uint64_t seq, int64_t pts, const char* how) {
        if (routeProofLogged) return;
        routeProofLogged = true;
        veyra::log::info("pushcore", std::format("held-frame route: first held frame re-timed since it armed: source frame {} (pts {:.3f} s), {}", seq, double(pts) / 1e7, how));
    }
    bool heldDetecting() const { return heldEligible && haveSettings && settings.heldFrames != 0 && fg && multiplier >= 2 && !warming; }
    // P40: Animation Off's flash / impact test only (PUSHCORE_HELD_FLASH_ONLY): the held test and the transient queue run,
    // nothing of the route does (no arming, planner work, re-timing, source repair, sign hold, line art, held-share stats)
    bool flashOnly() const { return haveSettings && uint32_t(settings.heldFrames) == pushmpc::held::kHeldFlashOnly; }
    bool heldRoute() const { return haveSettings && settings.heldFrames != 0 && !flashOnly(); }
    bool routeArmed() const { return pushmpc::held::RouteArmed(haveSettings, haveSettings ? settings.heldFrames : 0u, routeGate.Armed(), quickGraph); }
    bool retimingOn() const { return heldDetecting() && routeArmed(); }
    bool holdActive() const { return holdOn && retimingOn(); }   // the planner's hold plans (the armed route)
    // The live flash / impact hold (PushCoreSettings.holdFlags transients + PUSHCORE_HOLD_LIVE_TRANSIENTS, Auto's default):
    // while the route is not armed the frames still pass the queue, with only the whole-frame transient test
    // (HoldPlan.h DetectTransientLite on the held test's numbers) and two frames of look-ahead (HeldFrames.h
    // TransientReady): no planner, no re-timing, no source repair, no block match.
    bool transientsWanted() const {
        using namespace pushmpc::held;
        return holdOn && !holdSplit && (holdFlg[0] & kHoldTransients) && (holdFlg[0] & kHoldLiveTransients) && holdMode[0] != AnimMode::Off;
    }
    bool queueOn() const { return heldDetecting() && (routeArmed() || transientsWanted()); }
    bool transientOnly() const { return queueOn() && !routeArmed(); }
    bool composeOn() const { return holdOn && queueOn(); }
    std::map<uint64_t, pushmpc::held::FrameStat> tStat;          // per frame: the whole-frame numbers (pumpHeld, source order)
    std::map<uint64_t, pushmpc::held::TransientMarks> tMarks;    // per frame: its transient marks (needs s+1, s+2)
    // P40 (HoldPlan.h StillBefore): the marks that pass the still gate (what is held) and the gate's verdict per frame (the
    // armed route asks it too where the content is not drawn); tMarks stay ungated (the gate leaves their steps out)
    std::map<uint64_t, pushmpc::held::TransientMarks> tGated;
    std::map<uint64_t, bool> tStill;
    static constexpr size_t kTransientKeep = size_t(pushmpc::held::kStillLookback) + 8;
    uint64_t tLastStat = 0; bool tAnyStat = false;
    uint64_t tHeldPairs = 0, tFlashPairs = 0, tInsertPairs = 0, tPairs = 0; bool tLogged = false;
    uint64_t tMarked = 0, tReleased = 0, tArmedReleased = 0;   // P40: marked frames, of them released by the still gate; armed route pairs released
    bool markedAt(uint64_t q) const {
        if (auto a = tMarks.find(q); a != tMarks.end() && (a->second.flash || a->second.insert)) return true;
        if (q == 0) return false;
        auto b = tMarks.find(q - 1);
        return b != tMarks.end() && b->second.flash2;
    }
    void transientPush(uint64_t seq, const pushmpc::held::FrameStat& f) {
        using namespace pushmpc::held;
        tStat[seq] = f; tLastStat = seq; tAnyStat = true;
        if (seq >= 3) {   // the marks of seq - 2 (needs seq - 3 .. seq)
            FrameStat w[4];
            for (int k = 0; k < 4; ++k) { auto it = tStat.find(seq - 3 + uint64_t(k)); if (it != tStat.end()) w[k] = it->second; }
            const uint64_t s = seq - 2;
            const TransientMarks m = DetectTransientLite(w);
            tMarks[s] = m;
            // P40: the still gate on the shot before s (frames s-1, s-2, ... newest first; the one past the last for its mean)
            FrameStat back[kStillLookback + 1]; bool marked[kStillLookback + 1]; int n = 0;
            for (uint64_t q = s; q > 0 && n <= kStillLookback; ) {
                --q;
                auto it = tStat.find(q);
                if (it == tStat.end()) break;
                back[n] = it->second; marked[n] = markedAt(q); ++n;
            }
            const StillVerdict v = StillBefore(back, marked, n);
            tStill[s] = v.still;
            tGated[s] = v.still ? m : TransientMarks{};
            if (m.flash || m.flash2 || m.insert) {
                ++tMarked;
                if (!v.still && ++tReleased <= 10)
                    veyra::log::info("pushcore", std::format("transient released at source frame {} ({}): the shot before it was not near-still ({} clean pairs, median change {:.1f} codes, moved blocks {:.0f} %{}): interpolated, not held",
                        s, m.flash ? "a flash" : m.flash2 ? "a two-frame flash" : "an inserted frame", v.pairs, std::isnan(v.codes) ? 0.0 : double(v.codes),
                        std::isnan(v.blocks) ? 0.0 : 100.0 * v.blocks, v.pairs < kStillMinHistory ? ", too few since the last cut" : v.age > kStillStale ? ", too long since the last clean pair" : ""));
            }
        }
        while (tStat.size() > kTransientKeep) tStat.erase(tStat.begin());
        while (tMarks.size() > kTransientKeep) tMarks.erase(tMarks.begin());
        while (tGated.size() > 8) tGated.erase(tGated.begin());
        while (tStill.size() > 16) tStill.erase(tStill.begin());
    }
    // P40: the armed route, content not drawn (pulled-down live action): a whole-picture hold only where the still gate let
    // the pair's frames through (its plans come from the planner's own transient test; the gate's verdict is this one)
    void stillFilter(uint64_t seq, pushmpc::held::HoldPlan& p) {
        using namespace pushmpc::held;
        if (!p.whole || !(p.kinds & (HoldPlan::Flash | HoldPlan::Insert))) return;
        auto at = [&](uint64_t q) { auto it = tStill.find(q); return it != tStill.end() && it->second; };
        if ((seq >= 1 && at(seq - 1)) || at(seq)) return;
        p.whole = false; p.nearest = false; p.kinds = uint8_t(p.kinds & ~(HoldPlan::Flash | HoldPlan::Insert));
        ++tArmedReleased;
    }
    // the hold plan of the pair ending at seq, from the marks of seq - 2 .. seq (missing = none), as the still gate let them
    pushmpc::held::HoldPlan transientPlan(uint64_t seq) const {
        using namespace pushmpc::held;
        auto mk = [&](uint64_t q) { auto it = tGated.find(q); return it == tGated.end() ? TransientMarks{} : it->second; };
        HoldPlan p;
        TransientHold(holdMode[0], holdFlg[0], false, seq >= 2 ? mk(seq - 2) : TransientMarks{}, seq >= 1 ? mk(seq - 1) : TransientMarks{}, mk(seq), p);
        return p;
    }
    // the caller's stream clock (PushCoreSubmitTiming.streamNow100ns), extrapolated: the deadline rule (HeldFrames.h PastDeadline)
    bool haveClock = false; double clockStreamMs = 0; Clock::time_point clockWall{};
    bool anySent = false; double lastSentPtsMs = 0;              // the newest source frame given to the graph
    // P343 (diagnostic only, P342's late bursts): when each source frame was submitted (by pts), and the generated outputs'
    // lead on the caller's stream clock when poll hands them out (pts - stream now). The lateness itself is measured by the
    // host at its deliverer (PushMpcFilter's frames CSV), which this engine cannot see: an output whose lead is more than
    // kLateDiagDropMs under this graph's running median lead is logged (rate-limited), joinable on its source index
    std::map<int64_t, Clock::time_point> ingestWallOf;
    std::deque<double> leadHist;
    uint64_t lateDiagLines = 0, lateDiagGraphBase = 0, lateDiagSeen = 0; Clock::time_point lateDiagLast{};
    // P419 (log-only): per-phase times of one poll, one line when a poll took longer than 20 ms (+ its own timeout; at most 4/s);
    // TEST ONLY: PUSHMPC_TEST_STALL_LOG_MS lowers the threshold (0 = every poll, timeout not added)
    double p419Compose = 0, p419Resolve = 0, p419Open = 0; Clock::time_point p419Last{};
    static double p419Ms(Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); }
    static double p419Threshold() { static const double t = [] { const char* e = std::getenv("PUSHMPC_TEST_STALL_LOG_MS"); return e && *e ? std::atof(e) : 20.0; }(); return t; }
    static constexpr double kLateDiagDropMs = 4.0;
    void lateDiag(uint64_t sourceIndex, double toGraphMs, Clock::time_point handoff, uint32_t subframe, int64_t pts100ns) {
        if (!haveClock) return;
        const double now = clockStreamMs + std::chrono::duration<double, std::milli>(Clock::now() - clockWall).count();
        const double lead = double(pts100ns) / 1e4 - now;
        leadHist.push_back(lead);
        while (leadHist.size() > 64) leadHist.pop_front();
        if (leadHist.size() < 16) return;
        std::vector<double> v(leadHist.begin(), leadHist.end());
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        const double med = v[v.size() / 2];
        if (lead >= med - kLateDiagDropMs) return;
        ++lateDiagSeen;
        const auto t = Clock::now();
        if (lateDiagLines - lateDiagGraphBase >= 12 && std::chrono::duration<double, std::milli>(t - lateDiagLast).count() < 250.0) return;
        ++lateDiagLines; lateDiagLast = t;
        veyra::log::info("pushcore", std::format("late-output diag: generated output of source frame {} (subframe {}, pts {:.3f} ms) handed out {:.2f} ms ahead of its time on the stream clock, {:.2f} ms less than this graph's median lead {:.2f} ms; submit -> graph hand-off {} ms, graph hand-off -> handed out {:.2f} ms; GPU queue wait (submit to GPU start) not measurable: the stage timestamps are durations without a CPU-clock start ({} such outputs this graph)",
            sourceIndex, subframe, double(pts100ns) / 1e4, lead, med - lead, med,
            toGraphMs >= 0 ? std::format("{:.2f}", toGraphMs) : std::string("unknown"),
            handoff == Clock::time_point{} ? -1.0 : std::chrono::duration<double, std::milli>(t - handoff).count(), lateDiagSeen));
    }
    // aheadMs: the same rule that much earlier (the flash test's reads: one source interval before the release); P343: the
    // release itself comes HeldFrames.h ReleaseMarginMs earlier (one output interval + 2 ms), the reads stay one source
    // interval ahead of that
    double releaseMarginMs() const { return pushmpc::held::ReleaseMarginMs(sourceIntervalMs(), multiplier); }
    // P361 (HeldFrames.h DeadlineLeadMs): the measured graph hand-off -> first generated output handed out, per batch, this
    // graph only (cleared with the graph's cost windows); not cleared at the arm: the measure starts at the hand-off, so
    // the held queue does not change it, and the arm is where it is needed
    std::deque<double> handoutHist; double handoutP95 = 0; bool leadLogged = false, leadCapLogged = false;
    uint64_t planDeadlineGone = 0; Clock::time_point planDeadlineLast{};   // P361: frames that went at the deadline without their plan (per graph)
    void noteHandout(Clock::time_point handoff) {
        if (handoff == Clock::time_point{}) return;
        handoutHist.push_back(std::chrono::duration<double, std::milli>(Clock::now() - handoff).count());
        while (handoutHist.size() > 32) handoutHist.pop_front();
        std::vector<double> v(handoutHist.begin(), handoutHist.end());
        const size_t k = std::min(v.size() - 1, size_t(0.95 * double(v.size())));
        std::nth_element(v.begin(), v.begin() + k, v.end());
        handoutP95 = v[k];
    }
    void clearHandout() { handoutHist.clear(); handoutP95 = 0; leadLogged = leadCapLogged = false; }
    double deadlineLeadMs() {
        const double g = costFull.pct(0.95), si = sourceIntervalMs();
        bool capped = false;
        const double lead = pushmpc::held::DeadlineLeadMs(g, handoutP95, handoutHist.size(), si > 0 ? 2.0 * si : 100.0, &capped);
        if (handoutHist.size() >= pushmpc::held::kLeadMinSamples && (!leadLogged || (capped && !leadCapLogged))) {
            leadLogged = true; leadCapLogged |= capped;
            veyra::log::info("pushcore", std::format("deadline lead (this graph): measured graph hand-off -> handed out p95 {:.1f} ms ({} batches), graph p95 {:.1f} ms: using {:.1f} ms ({}){}",
                handoutP95, handoutHist.size(), g, lead, lead > std::max(0.0, g) ? "the measured hand-off" : "the graph p95",
                capped ? std::format("; the measured part capped at {:.1f} ms (two source intervals)", si > 0 ? 2.0 * si : 100.0) : std::string()));
        }
        return lead;
    }
    bool pastDeadline(double aheadMs = 0.0) {
        if (!haveClock || !queuedFrames()) return false;
        double head = std::numeric_limits<double>::max();
        for (const auto& p : pendingIn) head = std::min(head, double(p.pts) / 1e4);
        for (const auto& kv : waiting) head = std::min(head, double(kv.second.pts) / 1e4);
        if (repJob.active) head = std::min(head, double(repJob.p.pts) / 1e4);   // round 7: the frame whose repair is under way
        const double now = clockStreamMs + std::chrono::duration<double, std::milli>(Clock::now() - clockWall).count();
        const double cost = deadlineLeadMs();   // P361: graph p95 or the measured hand-off p95, the larger
        return pushmpc::held::PastDeadline(now, (cost > 0 ? cost : 0.0) + std::max(0.0, aheadMs), anySent, lastSentPtsMs, head, releaseMarginMs());
    }
    uint64_t deadlineFlushes = 0, deadlineGraphBase = 0; bool inDeadline = false;   // base: the count at this graph's start (round 12's per-graph line)
    // a pump's final: the frames waiting for look-ahead go as they are once their deadline is reached
    bool pumpFinal() {
        const bool d = pastDeadline();
        if (d && !inDeadline) {
            if (deadlineFlushes++ < 3)
                veyra::log::info("pushcore", std::format("queue: the presentation deadline reached with {} source frames waiting (stream clock + deadline lead {:.1f} ms (graph p95 {:.1f}) + release margin {:.2f} ms at the last frame given to the graph): they go as they are",
                    queuedFrames(), deadlineLeadMs(), costFull.pct(0.95), releaseMarginMs()));
            if (retimingOn() && deadlineFlushes - deadlineGraphBase <= 6) deadlineSnapshot();
        }
        inDeadline = d;
        return d;
    }
    // Round 14 (log only; F2L-anime60 W11: the armed full graph reached the deadline with 11-12 frames waiting, F2 never):
    // what the queue's head (its oldest frame) waited for when the presentation deadline came, on the armed route; the
    // first 6 per graph. The order is pumpHeld's: its test read, then the re-timer's look-ahead, then its plan (and the
    // cascade's future ends), then the frame's source repair under way, then a graph slot.
    void deadlineSnapshot() {
        const char* why = "nothing (it goes at this pump)";
        uint64_t headSeq = 0; double headPts = 0; bool have = false;
        auto consider = [&](uint64_t s, int64_t pts) { if (!have || double(pts) / 1e4 < headPts) { headSeq = s; headPts = double(pts) / 1e4; have = true; } };
        for (const auto& p : pendingIn) consider(p.seq, p.pts);
        for (const auto& kv : waiting) consider(kv.second.seq, kv.second.pts);
        if (repJob.active) consider(repJob.p.seq, repJob.p.pts);
        bool inPending = false; for (const auto& p : pendingIn) inPending |= p.seq == headSeq;
        if (!have) why = "no frame";
        else if (repJob.active && repJob.p.seq == headSeq) why = "its source repair (span work under way)";
        else if (inPending) why = held.pending(headSeq) ? "its test read (the GPU result not in yet)" : "its test read (no result)";
        else if (readyGraph.empty() || readyGraph.front().seq != headSeq) why = "the re-timer (its look-ahead frames)";
        else if ((repairMode() || holdActive()) && !planReady(headSeq, false)) why = "its plan (or a plan of a future end)";
        else if (graph && !graph->nextFrameSlotAvailable()) why = "a graph slot";
        size_t jobs = 0; uint64_t lq = 0, ld = 0; bool aq = false, ad = false;
        { std::lock_guard<std::mutex> lk(planMx); jobs = planJobs.size(); lq = lastQueued; ld = lastPlanDone; aq = anyQueued; ad = anyPlanDone; }
        const double now = clockStreamMs + std::chrono::duration<double, std::milli>(Clock::now() - clockWall).count();
        veyra::log::info("pushcore", std::format("queue at the presentation deadline (this graph's {}): head source frame {} (pts {:.3f} s, stream clock {:.3f} s) waits for {}; "
            "{} not read yet, {} waiting, {} to the graph, repair under way {}; planner: {} job(s) queued, classified up to {}, planned up to {}; graph p95 {:.1f} ms, deadline lead {:.1f} ms",
            deadlineFlushes - deadlineGraphBase, headSeq, headPts / 1e3, now / 1e3, why, pendingIn.size(), waiting.size(), readyGraph.size(), repJob.active ? "yes" : "no",
            jobs, aq ? std::to_string(lq) : std::string("none"), ad ? std::to_string(ld) : std::string("none"), costFull.pct(0.95), deadlineLeadMs()));
    }
    // the frame whose repair is under way (round 7, repJob) counts: it is queued until it went to the graph
    size_t queuedFrames() const { return pendingIn.size() + waiting.size() + (repJob.active ? 1u : 0u); }
    bool slotQueued(uint32_t slot) const { return pushmpc::held::IngressSlotQueued(slot, pendingIn, waiting, repJob.active, repJob.p.slot); }
    void clearHeldQueues() { if (gmHeld.on && gmHeld.q) gmHeldDrop("queues cleared");   // P686g: the q held frame's slot/seq context dies with the queue
        srcRing.Reset(); pendingIn.clear(); waiting.clear(); readyGraph.clear(); detPending.clear(); gmSkipPts = INT64_MIN; retimer.Reset(); prevIngestSlot = prevIngestSlot2 = -1; tStat.clear(); tMarks.clear(); tGated.clear(); tStill.clear(); tAnyStat = false; tLastStat = 0; anySent = false; repJob = {}; repSeq.Reset(); layIn = {}; clearRegions(); }

    // ---- per-region re-timing: source repair (HeldFrames.h PlanRepairs, PushCoreRegion.h) ----
    // Before a source frame goes to the graph, each part of it that is held between two of its drawings (d0 < s < d1, both
    // in the queue: the lookahead) is replaced by the span stream's frame of the pair d0 -> d1 at the part's phase, inside
    // the part's mask. The span stream is a second VFG effect at the source size (SDK timestep mode), fed with RGBA copies
    // of the ingress slots. The graph then runs on the repaired source as usual, at any multiplier.
    // The span stream: a second VFG effect (NVIDIA, the graph on VFG), else PushFlow (any D3D12 GPU with its runtime:
    // the graph on DLSS-G, PushFlow, FSR, NVOF or AMD FRC; pack / infer / resolve at any t). spanVfgOk: a span stream runs.
    veyra::pipeline::VfgBackend spanVfg;
    veyra::pushflow::PushFlowBackend spanFlow;
    bool spanIsFlow = false;
    bool spanVfgOk = false, repairLogged = false;
    uint32_t repairLines = 0;   // round 6b: the first 40 lay-ins per instance logged (the harness reads the renderer's Deliver times around them)
    // The lazy VFG Low span stream (HeldFrames.h LowSpanPolicy): made on a worker thread (the submit thread never waits for
    // an effect load) once the budget keeps dropping spans and >= 1 GB of video memory is free; released when idle.
    veyra::pipeline::VfgBackend spanLow;
    std::thread spanLowInit;
    std::atomic<int> spanLowState{0};                          // 0 none, 1 being made, 2 ready, 3 failed (not again in this graph)
    std::atomic<double> spanLowLoadMs{0.0};
    pushmpc::held::LowSpanPolicy lowPolicy;
    uint32_t spanQuality = 0, spanW = 0, spanH = 0; DXGI_FORMAT spanFmt = DXGI_FORMAT_UNKNOWN;
    uint64_t lowPairA = UINT64_MAX, lowPairB = UINT64_MAX; int lowParity = 0;
    uint64_t lowMade = 0, lowReleased = 0, lowParts = 0; bool lowMemLogged = false, lowLazyLogged = false;
    uint64_t freeVideoMemory() const { uint64_t b = 0, u = 0; return ctx.videoMemoryInfo(b, u) && b > u ? b - u : 0; }
    bool lowReady() const { return spanLowState.load(std::memory_order_acquire) == 2 && !spanLowInit.joinable(); }
    void lowSpanRelease(const char* why) {
        if (spanLowInit.joinable()) spanLowInit.join();
        if (spanLowState.load() == 2) { spanLow.shutdown(); ++lowReleased; veyra::log::info("pushcore", std::format("source repair: VFG Low span stream released ({}; {} Low parts so far)", why, lowParts)); }
        if (spanLowState.load() != 3) spanLowState = 0;
        lowPairA = lowPairB = UINT64_MAX; lowParity = 0;
    }
    // once per source frame on the submit thread: finish a load, make or release the Low stream
    void lowSpanPoll() {
        using namespace pushmpc::held;
        if (!spanVfgOk || spanIsFlow || spanMid) return;
        lowPolicy.Frame();
        const int st = spanLowState.load(std::memory_order_acquire);
        if ((st == 2 || st == 3) && spanLowInit.joinable()) {
            spanLowInit.join();
            if (st == 2) { ++lowMade; lowPolicy.Created(); }
            veyra::log::info("pushcore", st == 2 ? std::format("source repair: VFG Low span stream made in {:.0f} ms (the budget dropped {} spans in the last {} frames)", spanLowLoadMs.load(), lowPolicy.RecentDrops(), kLowWindow)
                                                 : std::string("source repair: the VFG Low span stream did not start (spans over the budget stay dropped)"));
            return;
        }
        if (st == 2) { if (lowPolicy.WantRelease(true)) lowSpanRelease("no Low part for a while"); return; }
        if (st != 0 || spanQuality == 0 || lowPolicy.RecentDrops() < kLowWantDrops) return;
        const uint64_t freeB = freeVideoMemory();
        if (!lowPolicy.WantCreate(spanQuality > 0, false, false, freeB)) {
            if (!lowMemLogged) { lowMemLogged = true; veyra::log::info("pushcore", std::format("source repair: no VFG Low span stream ({} MB of video memory free, needs {} MB)", freeB >> 20, kLowMinFreeBytes >> 20)); }
            return;
        }
        // Round 17: not while playing. Two offline captures stopped for good (no output, no log line, until killed 10 min
        // later), each right after this worker's VFG Low initialise had logged its start while the submit thread kept
        // issuing span work on the main stream (MEASURED twice on TV anime, x6, at the same scene; the cause inside the
        // VFG / CUDA calls is INFERRED, not isolated). The Low stream is made only in the open (lowSpanEager); spans over
        // the budget stay dropped (the frame as it is). PUSHMPC_LOW_LAZY=1 (TEST ONLY) brings the lazy make back.
        static const bool lazyOk = [] { const char* e = std::getenv("PUSHMPC_LOW_LAZY"); return e && std::atoi(e) == 1; }();
        if (!lazyOk) {
            if (!lowLazyLogged) { lowLazyLogged = true; veyra::log::info("pushcore", "source repair: spans over the budget are dropped; no VFG Low span stream is made while playing (round 17: only in the open)"); }
            return;
        }
        spanLowState = 1;
        spanLowInit = std::thread([this] {
            const auto t = Clock::now();
            const bool ok = spanLow.initialize(ctx, runtimeDir, spanW, spanH, spanFmt, veyra::pipeline::FrameBatch::Capacity, 0u, false, false);
            if (!ok) spanLow.shutdown();
            spanLowLoadMs = msSince(t);
            spanLowState.store(ok ? 2 : 3, std::memory_order_release);
        });
    }
    // Round 12b (HeldFrames.h LowSpanPolicy::WantEager, EagerLowWanted): the Low stream made in the full graph's open,
    // right after its main span stream and before its first frame, when the quick-start graph's gate (the evidence the
    // handover carries) found held drawings: then this graph arms from its first frame, and the lazy make above landed
    // 0.65-1.0 s after that arm, inside drops while the host's output queue was down to 1 (first arms, windows 4-10). The
    // open runs while the quick graph still plays. Made here on the open's thread (the lazy make's worker is for the
    // submit thread, which must never wait); the lazy make stays for every other case, and the idle release applies.
    uint64_t lowEager = 0;
    void lowSpanEager(bool quickGateArmed) {
        using namespace pushmpc::held;
        if (!spanVfgOk || spanIsFlow || spanMid) return;   // as the lazy make: a VFG span stream only
        const bool exists = spanLowState.load(std::memory_order_acquire) != 0 || spanLowInit.joinable();
        const bool want = EagerLowWanted(haveSettings, haveSettings ? settings.heldFrames : 0u, quickGateArmed, quickGraph, spanQuality > 0, exists, kLowMinFreeBytes);
        if (!want) return;   // live action, no quick graph's evidence, Low already, or the main stream at Low itself
        const uint64_t freeB = freeVideoMemory();
        if (!EagerLowWanted(haveSettings, settings.heldFrames, quickGateArmed, quickGraph, spanQuality > 0, exists, freeB)) {
            veyra::log::info("pushcore", std::format("source repair: no VFG Low span stream with the open ({} MB of video memory free, needs {} MB): it is made later if the budget drops spans",
                freeB >> 20, kLowMinFreeBytes >> 20));
            return;
        }
        const auto t = Clock::now();
        if (!spanLow.initialize(ctx, runtimeDir, spanW, spanH, spanFmt, veyra::pipeline::FrameBatch::Capacity, 0u, false, false)) {
            spanLow.shutdown();
            veyra::log::info("pushcore", "source repair: the VFG Low span stream did not start with the open (it is tried again if the budget drops spans)");
            return;
        }
        spanLowLoadMs = msSince(t);
        spanLowState.store(2, std::memory_order_release);
        ++lowMade; ++lowEager; lowPolicy.Created();
        veyra::log::info("pushcore", std::format("source repair: VFG Low span stream made in {:.0f} ms (with the full graph's open: the quick graph's gate found held drawings, so this graph arms from its first frame)",
            spanLowLoadMs.load()));
    }
    pushmpc::RegionRepair repairPass;
    std::map<uint64_t, pushmpc::held::CellGrid> gridOf;
    std::map<uint64_t, pushmpc::held::RegionFrame> regionOf;   // seq -> its change against seq - 1
    std::map<uint64_t, uint32_t> slotOf;                       // seq -> ingress slot (while it is alive)
    std::map<uint64_t, bool> whollyHeld;                       // seq -> the whole frame repeats the one before (strict test, or a phase-locked repeat)
    std::set<uint64_t> repeatSeq;                              // planner thread: the phase-locked repeats among them (round 16)
    uint64_t repeatMovers = 0;                                 // planner thread: repeats with a mover of their own, planned per cell (round 16)
    pushmpc::held::NoiseFloor noiseFloor;                      // the clip's cell noise: the change threshold follows it
    pushmpc::held::CadenceEvidence evidence{240};              // the live-action gate for partly held frames
    pushmpc::held::CadenceEvidence partialEvidence{240};       // round 17: exact partial holds only (DrawnEvidence)
    struct RgbSlot { ComPtr<ID3D12Resource> res; ComPtr<ID3D11Texture2D> tex; uint64_t seq = UINT64_MAX; uint64_t readyValue11 = 0; };
    std::vector<RgbSlot> rgbSlots; uint32_t rgbNext = 0;
    RgbSlot repSlots[pushmpc::RegionRepair::kMaxParts];        // the span stream's frames of this source frame's parts
    // Midpoint-only span streams (2x black boxes; HeldFrames.h PlanMidpoints): AMD AMF FRC (AMD driver) or FSR 3.1 frame
    // generation (any D3D12 GPU, the pair call of the combined patch's anime FSR hunks), where neither VFG nor PushFlow's runtime runs.
    // Twos exact (t 0.5); threes from the pair's midpoint M (cached for both held frames): mid(d0, M) 0.25 / mid(M, d1) 0.75.
    int spanMid = 0;                                           // 0 none, 1 AMD FRC, 2 FSR 3.1
    veyra::gfx::AmfFrcBackend spanFrc;
#ifdef VEYRA_FSR_PAIR_API
    veyra::gfx::FsrFgPresenter spanFsr;
#endif
#if defined(VEYRA_FSR_PAIR_API) && defined(PUSHMPC_NVOF_LINE_PASS) && PUSHMPC_NVOF_LINE_PASS >= 2
#define PUSHMPC_SPAN_LINE 1
    // line art on the FSR midpoint stream (the combined patch's NVOF line hunks, PushMpcLinePass::composePair): FidelityFX blends two
    // drawings 50/50 at a hard jump; per tile the doubled lines become the older drawing's (no motion here: FSR estimates
    // its own). With the Line art setting, on animation, while the budget has room.
    veyra::pipeline::PushMpcLinePass spanLine;
    veyra::pipeline::DescriptorStager spanLineStager;
    bool spanLineOk = false;
    uint64_t spanLineCalls = 0;
#endif
    ComPtr<ID3D12Resource> fsrMotion, fsrDepth;                // zero motion (R16G16 float) and depth (R32 float): FSR estimates its own flow
    RgbSlot midSlot; uint64_t midA = UINT64_MAX, midB = UINT64_MAX;   // the cached midpoint of the pair (midA, midB)
    uint64_t midLast = UINT64_MAX;                             // the picture the midpoint stream holds as its previous input (a key)
    int64_t midPts = 0;
    uint64_t midCalls = 0, midApprox = 0;                      // midpoint calls; parts at an approximate phase (threes)
    double midErrSum = 0;                                      // their phase error (sum, in spans)
    // ---- the planner thread: classification (CompareRegions) and PlanRepairs off the submit thread (3-4 + 2-9 ms per
    // source frame, measured offline). It owns gridOf, regionOf, whollyHeld, noiseFloor and cadenceHist; the submit thread
    // queues jobs and takes finished plans. A seek bumps planEpoch: the thread then starts over.
    // repeat (round 16): a phase-locked repeat (HeldFrames.h RepeatCadence): wholly held for the plan, no evidence of drawings
    // drawn (round 19): the submit thread's drawn-animation evidence (holdAnimNow) when it queued the frame: the planner reads
    // it from the job, not from the live flag (which the submit thread has moved on by then, by a number of frames that
    // depends on timing)
    struct PlanJob { uint64_t seq = 0, epoch = 0; bool plan = false, wholly = false, repeat = false, drawn = false; int64_t pts = INT64_MIN; pushmpc::held::CellGrid grid; };
    struct PlanResult { std::vector<pushmpc::held::RepairGroup> groups; bool wholly = false, repeat = false; float cellPx = 1.f; pushmpc::held::HoldPlan hold[2]; };
    std::thread planner;
    std::mutex planMx;
    std::condition_variable planCv;
    std::deque<PlanJob> planJobs;
    std::map<uint64_t, PlanResult> plans;
    uint64_t planEpoch = 0, lastQueued = 0, lastPlanQueued = 0; bool anyQueued = false, anyPlanQueued = false, planStop = false;
    uint64_t firstQueued = 0;                  // the first frame classified in this epoch
    uint64_t lastPlanDone = 0; bool anyPlanDone = false;   // the newest plan the planner finished in this epoch (planMx)
    // round 14 (log only): the planner thread's own time per job and its longest backlog, this graph (read after stopPlanner)
    uint64_t plClassN = 0, plPlanN = 0; double plClassMs = 0, plClassMax = 0, plPlanMs = 0, plPlanMax = 0; size_t plBacklogMax = 0;
    pushmpc::held::CellCadence cadenceHist;
    pushmpc::held::PlanStats planStats = [] { pushmpc::held::PlanStats p; const char* e = std::getenv("PUSHMPC_REPAIR_TRACE"); p.trace = e && std::atoi(e) == 1; return p; }();   // planner thread (round 16: parts held as drawn); read after stopPlanner
    // ---- anime round 5: the hold compose (HoldPlan.h, PushCoreHold.h) ----
    // Per side (two only with the verdict split PUSHMPC_SPLIT): the animation mode and hold flags. holdOn: plans are made
    // (planner thread: block match, objects, transients, plans; submit thread: compose after the graph, before egress).
    pushmpc::HoldCompose holdPass;
    bool holdOn = false, holdSplit = false;
    pushmpc::held::AnimMode holdMode[2]{};
    uint32_t holdFlg[2]{};
    uint64_t holdSwapAt = UINT64_MAX;                            // PUSHMPC_AB_SWAP=<source frame>: the sides swap there
    std::atomic<float> holdCellPx{4.f}, holdCoverW{1.f}, holdCoverH{1.f};
    std::map<uint64_t, float> meanOf;                           // planner thread: grid means
    std::map<uint64_t, std::vector<pushmpc::held::ObjectClass>> objOf;
    std::map<uint64_t, pushmpc::held::TransientMarks> marksOf;
    std::map<uint64_t, std::array<pushmpc::held::HoldPlan, 2>> holdOf;
    std::vector<int16_t> slidX, slidY;
    pushmpc::held::ShowClassifier showClass;
    std::atomic<uint32_t> animClassNow{0};
    std::atomic<bool> holdAnimNow{false};
    std::atomic<double> holdMatchMs{0.0};                       // planner CPU per pair for the block match (running mean)
    std::map<uint64_t, std::pair<float, float>> camFixOf;      // planner thread: MatchBlocks' camera correction per pair (compose warp)
    pushmpc::held::FilmTimeDetector filmTime;                  // P9 (off unless PUSHCORE_HOLD_FILM_TIME): 24p-grid drawings in 29.97
    std::map<uint64_t, float> filmSwitchOf;                    // per pair: the drawn layer's film-time switch t (-1: none)
    std::map<uint64_t, int64_t> ptsOf;                         // planner thread: the frames' submitted pts (100 ns)
    // the pair (seq - 1, seq)'s own interval from the submitted timestamps (a VFR file tagged 29.97 has 1/24 s frames in
    // its 23.976 body); the stream's rate when a timestamp is missing or not increasing
    double pairIntervalMs(uint64_t seq) const {
        const auto a = ptsOf.find(seq - 1), b = ptsOf.find(seq);
        if (seq == 0 || a == ptsOf.end() || b == ptsOf.end() || a->second == INT64_MIN || b->second == INT64_MIN || b->second <= a->second) return sourceIntervalMs();
        return double(b->second - a->second) / 10000.0;
    }
    std::atomic<uint64_t> holdScrollPairs{0};                   // pairs with a scrolling layer (credits; ScrollPair), planner thread
    // Budget (research §9), round 16 (the user's decision 8): the multiplier drops first, line-art protection and the sign
    // hold stay: they are shed only at 2x, the lowest multiplier (HeldFrames.h HoldShed). holdShedPairs counts the pairs
    // without them.
    static constexpr double kHoldReserveMs = 1.5;                // line-art compose at 8x 4K (1-2 ms) + sign FIND (0.3-0.6 ms), priors
    std::atomic<bool> holdShed{false};
    uint64_t holdShedPairs = 0;
    uint64_t holdCutPairs = 0, holdNoPlanPairs = 0;   // round 17: pairs across a scene cut / with no plan (nothing composed)
    bool holdOverLogged = false;
    void holdBudget() {
        const double graphP95 = costFull.pct(0.95), interval = sourceIntervalMs();
        if (graphP95 <= 0) return;
        const bool shed = holdShed.load(std::memory_order_relaxed);
        const bool now = pushmpc::held::HoldShed(shed, graphP95, kHoldReserveMs, interval, multiplier);
        if (now && !shed)
            veyra::log::info("pushcore", std::format("budget: line-art protection and sign hold off (graph p95 {:.1f} ms + {:.1f} ms over 85 % of {:.1f} ms at {}x, the lowest multiplier)", graphP95, kHoldReserveMs, interval, multiplier));
        else if (!now && shed)
            veyra::log::info("pushcore", std::format("budget: line-art protection and sign hold back (graph p95 {:.1f} ms, {}x)", graphP95, multiplier));
        else if (!now && !holdOverLogged && multiplier > 2 && graphP95 + kHoldReserveMs > 0.85 * interval) {
            holdOverLogged = true;   // once per graph: the multiplier is the host's to lower (decision 8), the extras stay
            veyra::log::info("pushcore", std::format("budget: graph p95 {:.1f} ms + {:.1f} ms over 85 % of {:.1f} ms at {}x: line-art protection and sign hold stay on (the multiplier drops first)", graphP95, kHoldReserveMs, interval, multiplier));
        }
        holdShed = now;
    }
    std::map<uint64_t, std::array<pushmpc::held::HoldPlan, 2>> holdReady;   // submit thread: plans taken with their frame
    ID3D12Resource* holdPrevReal = nullptr;
    uint64_t holdPairs = 0, holdFrames = 0, holdFlashes = 0, holdLineFrames = 0, holdFail = 0, holdGated = 0;
    uint64_t holdUnexplPairs = 0;   // P55: pairs with an unexplained object (pop-in, smear) held (the close log)
    uint64_t holdAfterLayIn = 0;   // P51: plans whose camera was scaled after a whole-frame lay-in (CameraAfterLayIn)
    bool holdRepairWanted() const { return pushmpc::held::HoldRepairWanted(holdOn, holdMode[0], holdMode[1]); }
    // P44: Camera only without a running source repair (P51: it runs the repair for whole-frame plans where a span stream
    // exists): the drawn evidence comes from the hold-only path (pushDrawnEvidence)
    bool cameraOnlyEvidence() const { return pushmpc::held::CameraOnlyEvidence(holdOn, holdMode[0], holdMode[1]); }
    bool holdRetimeWanted() const { return !holdOn || (holdMode[0] == pushmpc::held::AnimMode::Full && holdMode[1] == pushmpc::held::AnimMode::Full); }
    std::atomic<float> planThr{pushmpc::held::kCellChangeCodes}, planNoise{0.f};
    ComPtr<ID3D11Texture2D> repairOut;                         // NV12 / P010 with plane UAVs
    uint64_t pairA = UINT64_MAX, pairB = UINT64_MAX; int pairParity = 0;   // what the span stream holds now
    ComPtr<ID3D12CommandAllocator> regionAlloc[8];
    uint64_t regionAllocValue[8]{};
    ComPtr<ID3D12GraphicsCommandList> regionList;
    uint32_t regionListNext = 0, regionCurAlloc = 0;
    uint64_t repairedFrames = 0, repairedParts = 0, repairedWholly = 0, repairSubstitutions = 0, repairShifted = 0, repairCarved = 0;
    uint64_t partlyKept = 0;   // round 18: partly held frames the repair left as they are (LayInAllowed), for the close line
    uint64_t partsKept = 0;    // round 18: per-cell parts of wholly held frames left as they are (LayInPart)
    uint64_t repairWhy[10]{};  // spans / frames not repaired: gate (no animation evidence), budget (graph over it), no part, no RGB copy, capture, generate, copy, composite; 8: budget (one new span per frame); 9: redrawn (held as drawn, round 16)
    // the repair's GPU time: D3D12 timestamps around its span-stream work, per repaired frame (16 in flight)
    ComPtr<ID3D12QueryHeap> repairQueries; ComPtr<ID3D12Resource> repairQueryBuf; const uint64_t* repairQueryMap = nullptr;
    uint64_t repairQueryValue[16]{}; uint32_t repairQueryNext = 0; int repairQueryCur = -1; double tsPerMs = 0;
    CostWindow costRepair;
    // The route's other GPU work (PushCoreStats route block, round 6): the hold compose per composed pair and the
    // held-frame / flash test per tested frame, D3D11 timestamps (PushCoreTimer11.h), and what the source frames given to
    // the graph carried (repaired, composed) over the last 3 s, for the shares. Measured only: nothing here is estimated.
    CostWindow costCompose, costTest;
    pushmpc::GpuTimer11 routeTimer;
    uint8_t routeTimerKind[pushmpc::GpuTimer11::kSlots]{};   // 1 compose, 2 test
    // the stage block (PushCoreStats, measured only): GPU ms per stage of this stream; the test span's mid point splits the
    // held-frame test from the flash test, a compose span's class says what the pair carried (stagecost::kLine / kWhole / kMask)
    pushmpc::stagecost::Set stage;
    uint8_t routeTimerClass[pushmpc::GpuTimer11::kSlots]{};
    bool stageLogOn = [] { const char* e = std::getenv("PUSHMPC_STAGE_TIMING"); return e && std::atoi(e) == 1; }();   // the "stage cost" line every 5 s
    Clock::time_point stageLogNext{};
    void stageLog(const char* why) {
        veyra::log::info("pushcore", stage.line(why, deband.pctMs(0.5), deband.pctMs(0.95), deband.samples()));
    }
    std::set<uint64_t> repairedSeq;                          // repaired source frames not given to the graph yet
    bool lastComposed = false;                               // composeHolds: the pair it was given got a compose pass
    struct GraphMark { Clock::time_point t; bool repaired, composed; };
    std::deque<GraphMark> graphMarks;                        // per source frame given to the graph (the last 3 s)
    void routeTimes() {
        routeTimer.collectMid(imm.Get(), [&](int i, double ms, double midMs) {
            (routeTimerKind[i] == 1 ? costCompose : costTest).push(ms);
            if (routeTimerKind[i] == 1) stage.pushCompose(ms, routeTimerClass[i]); else stage.pushTest(ms, midMs);
        });
    }
    void markGraphFrame(uint64_t seq, bool composed) {
        const auto now = Clock::now();
        graphMarks.push_back({now, repairedSeq.erase(seq) != 0, composed});
        const auto cut = now - std::chrono::seconds(3);
        while (!graphMarks.empty() && (graphMarks.front().t < cut || graphMarks.size() > 4096)) graphMarks.pop_front();
    }
    std::pair<float, float> routeShares() const {   // repaired, composed: share of the source frames given to the graph in the last 3 s
        const auto cut = Clock::now() - std::chrono::seconds(3);
        uint32_t n = 0, r = 0, c = 0;
        for (const auto& m : graphMarks) if (m.t >= cut) { ++n; r += m.repaired; c += m.composed; }
        return n ? std::pair<float, float>{float(r) / float(n), float(c) / float(n)} : std::pair<float, float>{0.f, 0.f};
    }
    double pendingRepairMs = 0;   // the repair queued for the frame that goes to the graph next (admission's queue prediction)
    std::map<std::tuple<uint64_t, uint64_t, uint64_t>, uint8_t> spanDecision;   // (d0, d1, pair start) -> SpanRoute for the whole span (drop, main, Low)
    std::map<uint64_t, std::pair<float, uint64_t>> wholeLaidOf;   // P51 (submit thread): source frame -> (t, d1) of its whole-frame lay-in
    std::vector<uint8_t> routes;                               // repairWith: the route (SpanRoute) of each kept part
    std::set<uint64_t> repairedAhead;                          // frames repaired as a future end (the cascade), not yet at the graph
    uint64_t cascadeEnds = 0, cascadeMissed = 0;               // future ends repaired first / without a plan in time
    // The repair of the frame taken for the graph (round 7's structure, RepairSequence.h): the frame (repJob: out of the
    // waiting map, its ingress slot still in use), the sequence of its steps (repSeq: the cascade's future ends, then
    // itself) and the lay-in of the step just run (layIn). Each lay-in goes on the host's D3D11 context right after a GPU
    // wait for its span work (ID3D11DeviceContext4::Wait on the D3D12 fence): the CPU never waits, the graph's queue stays
    // fed. Round 10: the deferred lay-in (round 7, test-only since round 9: the CPU waited for the span work before the
    // lay-in) is removed. Measured A-B-A on c108bec (run 20261130-042038, anime2s at 4K x10, the full graph armed):
    // deferred 85.0 / 106.4 fps steady against 220.1 fps with the GPU wait (the span work sits on the graph's own D3D12
    // queue behind every queued frame generation group, so the CPU wait let that queue run empty; inferred from the code);
    // the Deliver stalls after lay-ins came on both paths (24 of 27 deferred, 27 of 28 with the wait). In window 3 (run
    // 20261130-063711, RP2-defer) it stopped all output 0.6 s after its first lay-ins, while the lazy VFG Low span stream
    // was being made: 0 frames delivered for the rest of the 20 s clip, and no engine log line after it.
    struct RepairJob { bool active = false; Pending p; ReadyGraph r{}; PlanResult plan; bool own = false; };
    RepairJob repJob;
    pushmpc::held::RepairSequence repSeq;
    struct LayIn {
        uint64_t seq = 0; bool own = false;        // the frame it writes into (own: repJob.p, else a cascade end in waiting)
        uint32_t slot = 0;
        std::vector<std::vector<uint8_t>> masks;   // the parts' cell masks
        float shifts[2 * pushmpc::RegionRepair::kMaxParts] = {};
        uint32_t produced = 0, mw = 0, mh = 0, groups = 0;
        uint64_t firstFrom = 0, firstTo = 0;       // the first part's pair (the first-repair log line)
        float cellPx = 1.f, firstT = 0.f;
        bool wholly = false; int64_t pts = 0;
    };
    LayIn layIn;
    uint64_t layIns = 0;   // lay-ins issued (the teardown line)
    bool layInLogged = false;
    // which path the lay-in takes, once per instance (the harness reads it; one path since round 10)
    void layInPathLog() {
        if (layInLogged) return;
        layInLogged = true;
        veyra::log::info("pushcore", "source repair lay-in: the GPU wait (the D3D11 context waits on the GPU for the span work; shipped)");
    }
    // the full cascade (research P8); PUSHMPC_REPAIR_CASCADE=0 turns it off (the queue then still looks 6 ahead)
    bool cascadeOn() const { const char* e = std::getenv("PUSHMPC_REPAIR_CASCADE"); return !(e && std::atoi(e) == 0); }
    // Repair mode (VFG, the span stream running): held frames are repaired in place and every source frame goes to the
    // graph with k outputs; nothing is dropped and no pair spans more than one source frame.
    bool repairMode() const { return retimingOn() && spanVfgOk && repairPass.ready(); }
    bool repairOn() const { return repairMode(); }
    // The live-action gate for PARTLY held frames (a wholly held frame is always repaired): animation repeats its drawings
    // to the noise floor, live action never does (HeldFrames.h CadenceEvidence). Round 18: Animation On (heldFrames 2) arms
    // the route but no longer opens this gate (HeldFrames.h ContentGate): the content decides as in Auto.
    // Round 17 (HeldFrames.h DrawnEvidence): the held drawings must include exact PARTIAL holds (a part held between two
    // of its own drawing steps while the rest of the picture changes: layers). Wholly held frames alone are no proof of
    // drawn animation (MEASURED: a game capture with irregular dropped frames gave 289 wholly held frames and 0 exact
    // partial holds in 518; TV anime 20 of 230 frames; a 24p-in-29.97 anime pan 0 of 480: its repeats keep their own rule;
    // round 19, a part's cells counted as they are: the game 3 of 515, that anime 52 of 314)
    bool animationGate() { const bool e = evidence.Animation(); return pushmpc::held::ContentGate(settings.heldFrames, e, partialEvidence.Size(), partialEvidence.Ratio()); }
    bool repairDetailOff() const { const char* e = std::getenv("PUSHMPC_REPAIR_DETAIL"); return e && std::atoi(e) == 0; }
    bool repairEnvOff() const { const char* e = std::getenv("PUSHMPC_REGION_REPAIR"); return e && std::atoi(e) == 0; }
    // Round 17: the held test is strict everywhere. Its tolerant form (small parts may change: a mouth, a blink) let the
    // re-timer drop such a frame where no span stream runs, so its new drawing was never shown at its own slot (MEASURED:
    // every real-slot change of that path was such a drop). A frame with a real change now goes to the graph as it is.
    bool heldTolerant() const { return false; }
    // this graph will run the source repair (decided before the build: the graph is then built at k)
    bool repairPlanned() const {
        if (!heldRoute() || !heldEligible || repairEnvOff()) return false;
        return vfgSpanStream() || veyra::pushflow::runtimeInstalled(runtimeDir) || midStreamPossible();
    }
    // the span stream is NVIDIA VFG's when this graph runs native VFG (tryFg = the running method of the fallback chain; the
    // repair needs FG on: at FG off tryFg is none and neither the repair nor its stream runs); P832: RTX 20 / GTX run
    // DirectML VFG, no NvVFX span stream there
    bool vfgSpanStream() const { return tryFg == PUSHCORE_FG_VFG && ctx.adapter().vendorId == 0x10DE && !pushmpc::dmlvfg::NvidiaNoNativeVfg(0x10DE, family); }
    // a midpoint span stream can start: AMD FRC on an AMD GPU with the AMF runtime, else FSR 3.1's pair call
    bool midStreamPossible() const {
        if (ctx.adapter().vendorId == 0x1002 && veyra::gfx::AmfFrcBackend::runtimeInstalled()) return true;
#ifdef VEYRA_FSR_PAIR_API
        return true;
#else
        return false;
#endif
    }
    // the source frame interval: measured from the submitted timestamps (per segment), the stream's nominal rate only until
    // 8 steps exist (a "29.97" tag on a 24p body would make the budget 33 ms instead of 42 ms)
    pushmpc::content::IntervalMeter intervalMeter;   // submit thread
    std::atomic<double> measuredIntervalMs{0.0};
    double sourceIntervalMs() const {
        const double m = measuredIntervalMs.load(std::memory_order_relaxed);
        if (m > 1.0) return m;
        return stream.fpsNum > 0 && stream.fpsDen > 0 ? 1000.0 * double(stream.fpsDen) / double(stream.fpsNum) : 1000.0 / 23.976;
    }
    void clearRegions() {
        { std::lock_guard<std::mutex> lk(planMx); ++planEpoch; planJobs.clear(); plans.clear(); anyQueued = anyPlanQueued = anyPlanDone = false; lastQueued = lastPlanQueued = lastPlanDone = firstQueued = 0; }
        slotOf.clear(); spanDecision.clear(); repairedAhead.clear(); pairA = pairB = UINT64_MAX; lowPairA = lowPairB = UINT64_MAX; for (auto& r : rgbSlots) r.seq = UINT64_MAX;
    }
    AVFrame* frame = nullptr;
    veyra::pipeline::ColorDescription color;
    bool dvP5Logged = false;

    // ---- egress ----
    uint32_t egressMode = PUSHCORE_EGRESS_DIRECT;
    std::unordered_map<ID3D12Resource*, ComPtr<ID3D11Texture2D>> opened;  // direct: graph pool in D3D11
    struct OutSlot { ComPtr<ID3D12Resource> res; ComPtr<ID3D11Texture2D> tex; uint64_t releaseValue = 0; bool held = false; };
    std::vector<OutSlot> outSlots;        // copy mode ring
    uint32_t outNext = 0;
    static constexpr uint32_t kCopyLists = 8;
    ComPtr<ID3D12CommandAllocator> copyAlloc[kCopyLists];
    uint64_t copyAllocValue[kCopyLists]{};
    ComPtr<ID3D12GraphicsCommandList> copyList;
    uint32_t copyNext = 0;

    // ---- frames ----
    // a hold compose decided when the pair went to the graph (composeHolds); deferred: issued when the batch is polled and
    // the GPU has it (HoldDefer.h), from these
    struct HoldJob {
        bool pending = false;                     // deferred, not composed yet: the batch's outputs wait for it
        std::array<pushmpc::held::HoldPlan, 2> hp;
        bool hold[2]{}, line[2]{}; uint32_t side[2]{};
        ID3D12Resource* realNow = nullptr;        // the batch's own real frame (B)
        int snap = -1;                            // the snapshot slot holding the previous real frame (A)
        uint64_t done11 = 0;                      // fence11 value after the deferred compose (the outputs' ready value)
    };
    struct Batch {
        veyra::pipeline::EnhanceGraph::FrameOutputs out;
        uint64_t sourceIndex = 0;
        int64_t realPts = 0;
        uint64_t readyValue = 0;          // fence12 value covering every list of this batch
        uint32_t next = 0;
        // Intel VPL (after the graph): the frames between the previous real frame and this one, handed out before it
        bool vplReset = false, vplStarted = false, vplDone = false;
        std::vector<pushmpc::VplEgress::Gen> vplGen;
        uint64_t vplReady = 0; int64_t prevPts = 0; uint32_t vplNext = 0; int32_t fgLevel = 0;
        HoldJob hold;
        double toGraphMs = -1;                // P343 (diagnostic): the frame's submit to pushcore -> its hand-off to the graph
        Clock::time_point handoff{};          // P343: when it was given to the graph (wall clock)
        bool handoutSampled = false;          // P361: its first generated output went into the deadline lead's history
    };
    std::deque<Batch> batches;
    // the deferred hold compose (round 6b, HoldDefer.h): the previous-real snapshots and their D3D12 copy lists
    pushmpc::held::SnapshotRing holdSnapRing{4};
    struct HoldSnap { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D12Resource> res; UINT w = 0, h = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN; };
    std::array<HoldSnap, 4> holdSnaps;
    ComPtr<ID3D12CommandAllocator> holdCopyAlloc[4]; ComPtr<ID3D12GraphicsCommandList> holdCopyList;
    uint64_t holdCopyAllocValue[4]{}; uint32_t holdCopyNext = 0;
    uint64_t holdJobSeq = 0, holdDeferred = 0, holdDeferFallback = 0;
    uint64_t composeAfter11 = 0;      // copy egress: the D3D12 copies of composed outputs wait for this fence11 value
    int holdDeferCached = -1;
    // the test-only switch for the A/B (harness -Step mpchold): PUSHMPC_HOLD_DEFER=0 or HKCU\Software\PushMPC\Test
    // HoldDefer 0 keeps the old path (a GPU wait on the host's D3D11 context); ships on
    bool holdDeferOn() {
        if (holdDeferCached < 0) {
            int v = 1;
            if (const char* e = std::getenv("PUSHMPC_HOLD_DEFER")) v = std::atoi(e) != 0 ? 1 : 0;
            else {
                DWORD d = 1, sz = sizeof(d);
                if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"HoldDefer", RRF_RT_REG_DWORD, nullptr, &d, &sz) == ERROR_SUCCESS) v = d != 0 ? 1 : 0;
            }
            holdDeferCached = v;
            veyra::log::info("pushcore", v ? std::string("hold compose: deferred (issued once the GPU has the pair; no GPU wait on the host's D3D11 context)")
                                           : std::string("hold compose: TEST ONLY (PUSHMPC_HOLD_DEFER 0 / Test HoldDefer 0): the old path, a GPU wait on the host's D3D11 context"));
        }
        return holdDeferCached != 0;
    }
    struct Lease { std::shared_ptr<veyra::pipeline::FrameLease> graphLease; uint32_t kind = 0, parity = 0; int outSlot = -1; int xefgSlot = -1, vplSlot = -1; };
    std::map<uint64_t, Lease> leases;
    uint64_t nextLease = 1;
    // G10: the XeFG route (fgBackend XEFG): the stage (it owns the outputs), pushcore's own cut guard on the real frames
    // handed to XeFG, copies of the last real frames (the guard holds A / B over a cut pair's generated frames)
    std::unique_ptr<pushmpc::xess::XefgStage> xefg;
    std::unique_ptr<veyra::pipeline::CutGuard> xguard;
    static constexpr uint32_t kXReal = 4, kXLists = 8;
    ComPtr<ID3D12Resource> xreal[kXReal]; uint64_t xrealSeq[kXReal]{}; uint64_t xguardSeq[2]{};
    ComPtr<ID3D12CommandAllocator> xalloc[kXLists]; uint64_t xallocValue[kXLists]{}; ComPtr<ID3D12GraphicsCommandList> xlist; uint32_t xnext = 0;
    int64_t xlastPts = INT64_MIN; uint64_t xseq = 0, xholds = 0, xholdsSkipped = 0, xlastGraphSource = 0;
    bool srXessFailed = false;              // XeSS SR did not start in this instance: FSR from then on
    bool xessSrOn = false;                  // XeSS SR runs in the graph built last
    uint64_t sequence = 0, submittedCount = 0;
    bool haveReal = false, needReset = true;

    PushCoreStats st{};
    std::deque<PushCoreGpuTiming> timings;
    std::deque<double> ivsrMs, vplMs;    // Intel VSR blit GPU ms, VPL ms per source frame (wall time of its job)
    std::string error, description;

    // ------------------------------------------------------------------------------------------
    int fail(std::string message) {
        error = std::move(message);
        if (checkDeviceLost()) error = "device lost: " + error;
        veyra::log::error("pushcore", error);
        return deviceLost ? PUSHCORE_DEVICE_LOST : PUSHCORE_ERROR;
    }
    // P71 (Veyra 2.2.3 FenceEventWait): pushcore's CPU waits on the shared auto-reset waitEvent (FenceWait.h). A wake is
    // no proof: an earlier poll wait that timed out leaves its registration armed and sets the event later. The completed
    // value decides; 25 ms slices notice a removed device at once instead of after 10 s.
    pushmpc::fence::Wait waitFence(ID3D12Fence* f, uint64_t value, DWORD ms) {
        return pushmpc::fence::WaitFor(f, waitEvent, value, ms, pushmpc::fence::AliveOf(ctx.initialized() ? ctx.device() : nullptr));
    }
    // A command allocator may be reset once the fence value of its last list is reached. false = not reached in 10 s, or
    // the device is lost: the allocator is NOT reset (the GPU may still execute its lists) and the caller fails the call.
    bool allocatorFree(uint64_t value, const char* what) {
        if (!value) return true;
        const auto w = waitFence(fence12.Get(), value, 10000);
        if (w == pushmpc::fence::Wait::Done) return true;
        if (w == pushmpc::fence::Wait::Lost) checkDeviceLost();
        veyra::log::error("pushcore", std::format("{}: the wait for fence value {} {} (completed {}): its allocator is not reset", what, value,
                                                  pushmpc::fence::WaitName(w), fence12->GetCompletedValue()));
        return false;
    }
    // TDR or driver reset: either device reports a removed reason.
    bool checkDeviceLost() {
        if (deviceLost) return true;
        HRESULT r12 = S_OK, r11 = S_OK;
        if (ctx.initialized() && ctx.device()) r12 = ctx.device()->GetDeviceRemovedReason();
        if (d11) r11 = d11->GetDeviceRemovedReason();
        if (FAILED(r12) || FAILED(r11)) {
            deviceLost = true;
            veyra::log::error("pushcore", std::format("device removed: D3D12 reason 0x{:08X}, D3D11 reason 0x{:08X}", unsigned(r12), unsigned(r11)));
        }
        return deviceLost;
    }
    bool hrFail(HRESULT hr, const char* what) {
        if (SUCCEEDED(hr)) return false;
        fail(std::format("{} failed hr=0x{:08X}", what, unsigned(hr)));
        return true;
    }

    // PushFPS's simple video page (qml/Veyra/WatchPage.qml) on a fresh install, switch by switch (see
    // measured): the bridge starts from EnhancementSettings{} with nrRuntime Ampere, in
    // List chain mode (runtimeOrder = nullopt); "smoother" sets multiplier (the FG node on) and content Auto; "sharper"
    // sr on with the current videoSrQuality (standard RTX VSR family); Neural Rendering ("AI picture enhancement") turns the list's NR
    // node on with its default parameters (one layer: flat fields, nrLayerCount 0) and PushQuickSetup's look writes
    // model.tone/structure; "SDR to HDR" videoHdr.enabled with VideoHdrSettings' defaults. One deliberate difference:
    // the frame generation backend is NVIDIA VFG (PushFPS's fresh default on NVIDIA is DLSS-G, which PushMPC does not
    // ship; VFG is the video interpolation and goes up to 16X here: 8X in the SDK multiplier mode, above in its timestep mode).
    bool buildFromPushMpc(veyra::engine::EnhancementSettings& s, std::optional<veyra::engine::ChainRuntimeOrder>& order) {
        using namespace veyra::engine;
        s = EnhancementSettings{};
        s.nrRuntime = NrRuntime::Ampere;
        const uint32_t vendor = ctx.adapter().vendorId;
        const bool nvidia = vendor == 0x10DE, amd = vendor == 0x1002;
        // P591 (P573/P582): the engine's DirectML VFG route (2.2.4 vfgPerfOptimized, default true) stays off on NVIDIA until its
        // DML gates pass, so routing cannot flip silently; engines without the field (g6eng) compile this away
        PinVfgPerfOptimized(s, nvidia);
        // frame generation method (tryFg: the asked-for one, or the next of the fallback chain); the optical flow provider
        // is not set here: one motion rule (logic/auto/motion.h) names it below, once SR and NR are known
        uint32_t cap = PUSHCORE_MAX_MULTIPLIER;   // VFG
        switch (tryFg) {
        case PUSHCORE_FG_NONE:
            // FG off: nothing starts (enableFg off). The engine still needs a backend value: VFG, which reads no optical flow
            // (motionUsesFlow) and is the FG-off row of the default method, so every saved method gives that same graph
            s.frameGenerationBackend = FrameGenerationBackend::Vfg;
            cap = 1;
            break;
        case PUSHCORE_FG_DLSSG:
            // DLSS-G on video: it estimates motion itself (either flow gives it the same picture), the refined motion kept;
            // MFG up to 6x (native on RTX 50, AdaMfgUnlock on RTX 40, AmpereMfgUnlock / DlssgTransfusion on RTX 30, all automatic)
            s.frameGenerationBackend = FrameGenerationBackend::Dlss;
            s.fgMotionRefine = true;
            s.dlssgLite = settings.fgLite != 0 && family == PUSHCORE_FAMILY_RTX50;
            cap = 6;
            break;
        case PUSHCORE_FG_PUSHFLOW:
            s.frameGenerationBackend = FrameGenerationBackend::PushFlow;
            cap = PUSHCORE_MAX_MULTIPLIER;   // flow once above 4x (the PushFlow 16x hunks of patches/engine/veyra-2.2.4-pushmpc.patch)
            break;
        case PUSHCORE_FG_XEFG:
            // G10: PushFPS's XeSS present-sink mode (the graph makes the real frames at the output size and the motion its
            // XeSS presenter gives XeFG: the refined optical flow, FidelityFX on any GPU, NVIDIA's on NVIDIA); pushcore's
            // XefgStage then runs XeFG on its headless swap chain. 2x..8x (above the runtime's own ceiling: the MFG unlock)
            s.frameGenerationBackend = FrameGenerationBackend::XeSS;
            s.fgMotionRefine = true;
            cap = 8;
            break;
        case PUSHCORE_FG_NVOF:
            // NVIDIA's optical-flow hardware as the motion, FSR 3.1's interpolation and warp (T5b, unlock NvofWarp): the
            // flow runs on the NVOFA engine, the refined vectors feed FidelityFX frame interpolation; 2x
            s.frameGenerationBackend = FrameGenerationBackend::Fsr;
            s.fgMotionRefine = true;
            cap = 2;
            break;
        case PUSHCORE_FG_FSR:
            // FSR 4 ML frame generation on RX 9000 (PushFPS's default there), FSR 3.1 elsewhere; FidelityFX flow
            s.frameGenerationBackend = family == PUSHCORE_FAMILY_RDNA4 ? FrameGenerationBackend::Fsr4 : FrameGenerationBackend::Fsr;
            s.fgMotionRefine = true;
            cap = 2;
            break;
        case PUSHCORE_FG_AMDFRC:
            s.frameGenerationBackend = FrameGenerationBackend::AmdFrc;
            cap = 2;
            break;
        case PUSHCORE_FG_VPL:
            // Intel VPL AI frame interpolation runs after the graph (VplEgress, buildGraphOnce); the graph itself makes no
            // frames (multiplier 1 below)
            s.frameGenerationBackend = FrameGenerationBackend::PushFlow;
            cap = 4;
            break;
        case PUSHCORE_FG_HELIXFG:
            // HelixSR frame generation: PushFPS's direct DLSS-G provider path (Anr) on HelixSR's provider DLL, fed like
            // DLSS-G (refined motion, NVIDIA's motion convention); up to 6x
            s.frameGenerationBackend = FrameGenerationBackend::Anr;
            s.fgMotionRefine = true;
            cap = 6;
            break;
        default:
            s.frameGenerationBackend = FrameGenerationBackend::Vfg;
            // P633: AMD / Intel / other GPUs ask for the DirectML backend explicitly (not Veyra's AMD-only reroute), at most 8x,
            // only where it is allowed (files + unlock on or its self-test pending); else Vfg as before (cleared below: !nvidia)
            if (dmlVfgAllowed()) { s.frameGenerationBackend = FrameGenerationBackend::AmdVfg; cap = pushmpc::dmlvfg::RungCap(true, cap); }
            break;
        }
        cap = std::min(cap, tryMultiplierCap);
        // VFG: the NvVFX model (0..2); PushFlow: its tier (EnhancementSettings keeps PushFlow's tier in vfgQuality)
        // (E-ABI EXT_VFG_MIXED bit 0 lifts the VFG clamp to the mixed tiers 3-5; eabi is resolved again below with the SR facts)
        eabi = pushmpc::eabi::Resolve(settings, false, tryFg == PUSHCORE_FG_VFG, true);
        s.vfgQuality = tryFg == PUSHCORE_FG_PUSHFLOW ? std::min<uint32_t>(settings.fgTier, 2u) : std::min<uint32_t>(settings.vfgQuality, eabi.vfgQualityCap);
        s.vfgQuality = pushmpc::dmlvfg::ClampQuality(s.frameGenerationBackend == FrameGenerationBackend::AmdVfg, s.vfgQuality);   // P633/P639: 1..2, no mixed tiers
        s.multiplier = settings.multiplier >= 2 && tryFg != PUSHCORE_FG_NONE ? std::min<uint32_t>(settings.multiplier, cap) : 1u;
        if (settingsProbe) { if (vplOn || vplWanted) s.multiplier = 1; }   // a live settings check: the stages stay as built
        else {
            vplWanted = tryFg == PUSHCORE_FG_VPL && s.multiplier >= 2;
            if (vplWanted) { vplWant = s.multiplier; s.multiplier = 1; }
        }
        if (s.multiplier > 1) s.content = ContentRate::Auto;   // WatchPage ensureVideoCadence (ignored for files)
        // held-frame re-timing: the graph is built with the multiplier the longest re-timed span can use (HeldFrames.h
        // BuildMultiplier; the engine's batch capacity and the method's cap bound it); each pair then asks for its own
        // With the source repair (VFG) every source frame goes to the graph with k outputs: no larger graph and no long
        // re-timed calls (those came in bursts: at 5x a span of three was one call of 15 outputs, p99 92 ms per call, and
        // inside such a span the outputs fell to a third of the rate). The larger graph stays for the other methods.
        retimeK = 0;
        if (s.multiplier >= 2 && heldRoute() && !repairPlanned()) {
            const uint32_t build = pushmpc::held::BuildMultiplier(s.multiplier, std::min<uint32_t>(cap, veyra::pipeline::FrameBatch::Capacity));
            if (build > s.multiplier) {
                veyra::log::info("pushcore", std::format("held-frame re-timing: graph built for {}x (spans of held frames), {}x per source frame", build, s.multiplier));
                retimeK = s.multiplier; s.multiplier = build;
            }
        }
        s.sr = settings.sr != 0;
        if (settings.srQuality >= 1 && settings.srQuality <= 4) s.videoSrQuality = settings.srQuality;
        // the upscaler: RTX VSR, or AMD FSR / NVIDIA Image Scaling (any GPU; on a non-NVIDIA GPU RTX VSR becomes FSR)
        runSr = settings.srMethod;
        // the anime upscaler: in the RTX VSR slot (standard quality); without its files or after a failure RTX VSR / FSR
        if (runSr == PUSHCORE_SR_METHOD_PMML) {
            const std::string miss = animeSrFailed ? std::string("it stopped earlier in this stream") : pushmpc::animeSrMissing(settings.animeSrModel, nvidia && rtxFamily(family));
            if (!miss.empty()) {
                veyra::log::warn("pushcore", std::format("anime upscaler {} not used: {}", pushmpc::animeSrModelId(settings.animeSrModel), miss));
                runSr = PUSHCORE_SR_METHOD_RTX;
            }
        }
        // G11: on an RX 7000 / 9000 "RTX VSR" (or ZLUDA VSR asked for by name) runs through ZLUDA when the unlock is on
        // (its self-test passed, or forced on) and it has not failed in this instance; else FSR, as on any non-NVIDIA GPU
        if (!nvidia && (runSr == PUSHCORE_SR_METHOD_RTX || runSr == PUSHCORE_SR_METHOD_ZLUDA_VSR))
            runSr = zvsr && zvsr->elig.files && zvsr->decision.on && !zludaFailed ? PUSHCORE_SR_METHOD_ZLUDA_VSR : PUSHCORE_SR_METHOD_FSR;
        if (nvidia && runSr == PUSHCORE_SR_METHOD_ZLUDA_VSR) runSr = PUSHCORE_SR_METHOD_RTX;   // NVIDIA runs RTX VSR natively
        // Intel VSR: the driver's video processor before the graph, to PushFPS's SR size (srStageExtents); the graph runs
        // without its own upscaler. Not an Intel GPU, or the stage does not start: FSR (NIS without the FidelityFX files).
        if (settingsProbe) { if (ivsrOn) s.sr = false; else if (runSr == PUSHCORE_SR_METHOD_IVSR) runSr = ivsrFallback; }
        else { ivsrOn = false; ivsrNote.clear(); }
        if (!settingsProbe && runSr == PUSHCORE_SR_METHOD_IVSR) {
            std::string why;
            const auto target = settings.srTarget == PUSHCORE_SR_TARGET_1440P ? veyra::pipeline::SrTarget::Qhd
                              : settings.srTarget == PUSHCORE_SR_TARGET_5K ? veyra::pipeline::SrTarget::Uhd5K : veyra::pipeline::SrTarget::Uhd4K;
            const auto ext = veyra::pipeline::srStageExtents({stream.width, stream.height}, target);
            if (!s.sr || !ext.enlarges()) {
                why = "nothing to upscale"; s.sr = false;   // Intel VSR only enlarges (no artifact reduction at the source size)
            } else if (vendor != 0x8086) {
                why = "not an Intel GPU";
            } else if (pmu::ReadUnlockMode(pmu::Unlock::IntelVsr) == pmu::UnlockMode::Off) {
                why = "switched off (PUSHMPC_DISABLE_INTELVSR / Unlocks IntelVsr = 0)";
            } else if (ensureBridge(why)) {
                const DXGI_FORMAT f = stream.format == PUSHCORE_INPUT_P010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
                const bool bt709 = stream.matrix != AVCOL_SPC_BT470BG && stream.matrix != AVCOL_SPC_SMPTE170M;
                if (ivsr.init(bridge, stream.width, stream.height, ext.evaluated.width, ext.evaluated.height, f, bt709, stream.range != AVCOL_RANGE_JPEG,
                              kIngressSlots, why)) {
                    ivsrOn = true; ivsrW = ext.evaluated.width; ivsrH = ext.evaluated.height;
                    s.sr = false;   // the graph gets the upscaled frame
                    ivsrNote = std::format("Intel VSR {}x{} -> {}x{} (driver video processor, super resolution on)", stream.width, stream.height, ivsrW, ivsrH);
                    veyra::log::info("pushcore", ivsrNote);
                }
            }
            if (!ivsrOn && s.sr) {
                const std::filesystem::path fsr = veyra::runtime::localDataDirectory() / L"amd" / L"fidelityfx";
                runSr = fileExists(fsr / L"amd_fidelityfx_upscaler_dx12.dll") ? PUSHCORE_SR_METHOD_FSR : PUSHCORE_SR_METHOD_NIS;
                ivsrFallback = runSr;
                veyra::log::warn("pushcore", std::format("Intel VSR did not start ({}): {} instead", why, runSr == PUSHCORE_SR_METHOD_FSR ? "FSR" : "NIS"));
            }
        }
        if (runSr == PUSHCORE_SR_METHOD_ZLUDA_VSR) {
            // the standard RTX VSR family at the asked tier (videoSrQuality 1..4); the graph hands the pass to the worker
            if (!veyra::engine::ngxVideoSr(s.videoSrQuality)) s.videoSrQuality = 4;
        } else if (runSr == PUSHCORE_SR_METHOD_FSR) {
            s.videoSrQuality = kVideoSrFsr;   // FidelityFX picks FSR 4.1 (ML / INT8) where the driver offers it
        } else if (runSr == PUSHCORE_SR_METHOD_NIS) {
            s.videoSrQuality = kVideoSrPushNis;   // PushFPS NisPass (engine id 100); Veyra's NisScaler keeps kVideoSrNis
        }
        if (runSr == PUSHCORE_SR_METHOD_XESS) {
            // G10: Intel XeSS SR in the graph's temporal upscaler slot (FSR's: the same flow motion, depth, reset rule and
            // frame time), through FsrSrBackend's provider override, set around the graph's initialize. It did not start in
            // this instance, or this build has no slot for it: FSR (the same graph settings)
            if (srXessFailed || !pushmpc::xess::srProviderBuilt()) runSr = PUSHCORE_SR_METHOD_FSR;
            s.videoSrQuality = kVideoSrFsr;
        }
        // RTX VSR model family (PushFPS's videoSrQualityFor: the tier keeps its meaning, the family picks the model).
        // High bitrate / streaming run on NVIDIA Video Effects (VfxSrBackend), from runtime\nvidia-vfg.
        if (runSr == PUSHCORE_SR_METHOD_RTX && (settings.srFamily == PUSHCORE_SR_FAMILY_HIGH_BITRATE || settings.srFamily == PUSHCORE_SR_FAMILY_STREAMING)) {
            if (veyra::pipeline::VfxSrBackend::runtimeAvailable(runtimeDir)) {
                const auto family = settings.srFamily == PUSHCORE_SR_FAMILY_STREAMING ? VideoSrFamily::Streaming : VideoSrFamily::HighBitrate;
                s.videoSrQuality = videoSrQualityFor(family, videoSrTier(s.videoSrQuality));
            } else {
                veyra::log::warn("pushcore", "RTX VSR style needs the Video Effects VideoSuperRes files (runtime\\nvidia-vfg): standard family kept");
            }
        }
        s.srTarget = settings.srTarget == PUSHCORE_SR_TARGET_1440P ? veyra::pipeline::SrTarget::Qhd
                   : settings.srTarget == PUSHCORE_SR_TARGET_5K ? veyra::pipeline::SrTarget::Uhd5K : veyra::pipeline::SrTarget::Uhd4K;
        // E-ABI (PushCoreSettings.extMask): each engine field only when its bit is set, else the engine default as before.
        // Smart SR / deblur only for RTX VSR on a real NVIDIA adapter (runSr RTX: not ZLUDA, not the anime route, whose
        // graphs fake nvidiaAdapter later); deblur only at the source size (an upscale keeps the asked SR).
        {
            const bool rtxReal = nvidia && runSr == PUSHCORE_SR_METHOD_RTX && s.sr;
            const bool enlarges = veyra::pipeline::srStageExtents({stream.width, stream.height}, s.srTarget).enlarges();
            eabi = pushmpc::eabi::Resolve(settings, rtxReal, tryFg == PUSHCORE_FG_VFG, enlarges);
            const uint32_t m = eabi.mask;
            if (m & PUSHCORE_EXT_VFG_FLOW) s.vfgFlowResolution = eabi.vfgFlowRes;
            if (m & PUSHCORE_EXT_VFG_HIGH_FLOW) s.vfgHighFlowResolution = eabi.vfgHighFlowRes;
            if (m & PUSHCORE_EXT_VSR_STRENGTH) s.vsrStrength = eabi.vsrStrength;
            if (m & PUSHCORE_EXT_SMART_SR) s.smartSr = eabi.smartSr;
            if (m & PUSHCORE_EXT_DEBLUR) s.videoSrQuality = videoSrQualityFor(VideoSrFamily::Deblur, eabi.deblurTier);
            if (m & PUSHCORE_EXT_FSR_RCAS) s.fsrSrSharpness = eabi.fsrSharpness;
            if (m & PUSHCORE_EXT_NIS_SHARP) s.nisSharpness = eabi.nisSharpness;
            if (m & PUSHCORE_EXT_FG_GUARDS) { s.fgAntiFlicker = eabi.antiFlicker; s.fgBorderGuard = eabi.borderGuard; }
            if (m & PUSHCORE_EXT_HUD_PROTECT) s.hudProtect = HudProtectMode(eabi.hudProtect);
            if (m & PUSHCORE_EXT_VIDEO_DENOISE) s.videoDenoiseEnabled = eabi.videoDenoise;
            if (settings.extMask != 0)
                veyra::log::info("pushcore", std::format("E-ABI: asked {:#x}, applied {:#x}: VFG flow {} / high {}, VFG quality cap {}, fast fallback {}, VSR strength {}, "
                    "Smart SR {}, deblur {}, FSR RCAS {}, NIS {}, anti-flicker {}, border guard {}, HUD protect {}, video denoise {}",
                    settings.extMask, m, eabi.vfgFlowRes, eabi.vfgHighFlowRes, eabi.vfgQualityCap, eabi.fastFallback, eabi.vsrStrength, eabi.smartSr, eabi.deblurTier,
                    eabi.fsrSharpness, eabi.nisSharpness, eabi.antiFlicker, eabi.borderGuard, eabi.hudProtect, eabi.videoDenoise));
            if ((settings.extMask & (PUSHCORE_EXT_SMART_SR | PUSHCORE_EXT_DEBLUR)) & ~m)
                veyra::log::info("pushcore", std::format("E-ABI: Smart SR / deblur not applied ({})", !rtxReal ? "needs RTX VSR on an NVIDIA GPU" : enlarges ? "deblur: an upscale is needed" : "value out of range"));
        }
        s.nr = settings.nr != 0;
        // PushFPS's default NR runtime (Ampere) is the community SF build (RTX 20-50); without it NVIDIA's original NR
        // runtime (RTX 50). On AMD the AMD NR runtimes, routed by the adapter as PushFPS does: lmxxf on RX 9000, the
        // RedDuke ZLUDA worker process on RX 7000 (NrRuntime::LmxxfAmd = "AMD NR auto").
        if (amd) {
            s.nrRuntime = NrRuntime::LmxxfAmd;
        } else {
            const std::filesystem::path rt(runtimeDir);
            if (!std::filesystem::exists(rt / L"nr-ampere" / L"nvngx_dlssnr.dll") && std::filesystem::exists(rt / L"nr-original" / L"nvngx_dlssnr.dll")) {
                s.nrRuntime = NrRuntime::NvidiaOriginal;
                if (s.nr) veyra::log::info("pushcore", "NR runtime: NVIDIA's original (the community SF slot is not installed)");
            }
        }
        // What a non-NVIDIA GPU cannot run (PushFPS's disableUnsupportedNvidiaEffects): RTX Video HDR, NVIDIA NR on a
        // card without an AMD NR provider, VFG / DLSS-G (the fallback chain moves past them before this point)
        if (!nvidia) {
            if (settings.videoHdr) veyra::log::info("pushcore", std::format("RTX Video HDR needs NVIDIA: off ({}'s own SDR to HDR shader runs in the filter)", pm::names::kProductNameA));
            settings.videoHdr = 0;
            if (s.nr && !amd) { s.nr = false; veyra::log::info("pushcore", "Neural Rendering needs NVIDIA RTX or AMD RX 7000 / 9000: off"); }
            if (s.frameGenerationBackend == FrameGenerationBackend::Vfg || s.frameGenerationBackend == FrameGenerationBackend::Dlss) s.multiplier = 1;
        }
        const auto nrd = pushmpc::eabi::ResolveNr(settings);   // tone / structure 0..1 (else 1); the dials only with EXT_NR_DIALS
        if (s.nr) {
            s.model.tone = nrd.tone;
            s.model.structure = nrd.structure;
            if (nrd.dials) {
                s.model.intensity = nrd.intensity; s.model.skin = nrd.skin; s.model.style = nrd.style; s.model.autoMask = nrd.autoMask;
                s.model.performance = nrd.performance;
                s.residual.total = nrd.residual;
                s.nrTemporal = nrd.temporal;
                s.nrPolicy = veyra::pipeline::NrSizePolicy(nrd.size);
                if (nrd.bad)
                    veyra::log::warn("pushcore", std::format("NR dials out of range (engine default used): mask {:#x} (intensity 1, skin 2, residual 4, style 8, auto mask 16, temporal 32, size 64, model 128)", nrd.bad));
            }
        }
        // the optical flow provider: ONE rule over this graph's motion consumers (logic/auto/motion.h; traits + cost as data)
        {
            namespace mo = pm::motion;
            mo::Facts f;
            f.fg = mo::activeFg(tryFg, s.multiplier);
            f.temporalSr = s.sr && (runSr == PUSHCORE_SR_METHOD_FSR || runSr == PUSHCORE_SR_METHOD_XESS);
            f.nrTemporal = s.nr && s.nrTemporal;   // NR at the engine's own extent (0)
            f.nr = s.nr;
            f.guardFlow = guardFlowMode() == 1;   // wanted; the rule's per-method table says if it is read. Mode 2 (calibration): after the rule
            const uint32_t srcW = ivsrOn ? ivsrW : stream.width, srcH = ivsrOn ? ivsrH : stream.height, fw = guardFlowWidth();
            if (srcW > fw) { f.guardW = fw; f.guardH = std::max(64u, ((srcH * fw / srcW) + 1u) & ~1u); }
            const mo::Plan plan = mo::decide(mo::needs(f), mo::Caps{ nvidia }, mo::m2bPrior());
            s.opticalFlowBackend = plan.provider == mo::Provider::Nvidia ? OpticalFlowBackend::Nvidia : OpticalFlowBackend::AmdFidelityFx;
            if (!settingsProbe) motionPlan = plan;   // a live settings check leaves the built graph's plan as built
        }
        s.videoHdr.enabled = settings.videoHdr != 0;
        if (settings.videoHdrPeak >= 400 && settings.videoHdrPeak <= 2000) s.videoHdr.peakNits = settings.videoHdrPeak;   // PushMPC's HDR boost
        order.reset();
        if (const auto e = s.validate(); !e.empty()) { fail(std::string(pm::names::kProductNameA) + " settings invalid: " + e); return false; }
        veyra::log::info("pushcore", std::format("{} settings: SR {} (videoSrQuality {}, target {}), FG {} {} (quality/tier {}), NR {} (runtime {}, tone {:.2f} structure {:.2f}{}), RTX Video HDR {}, cut guard {}, Subtitle Hold {}, HUD Lock {}",
            pm::names::kProductNameA, s.sr, s.videoSrQuality, int(s.srTarget), fgName(tryFg), s.multiplier, s.vfgQuality, s.nr, nrRuntimeName(s.nrRuntime), s.model.tone, s.model.structure,
            s.nr && nrd.dials ? std::format(", dials: intensity {:.2f} skin {:.2f} style {} auto mask {} residual {:.2f} temporal {} size {} model {}",
                s.model.intensity, s.model.skin, s.model.style, s.model.autoMask, s.residual.total, s.nrTemporal ? "on" : "off", int(s.nrPolicy), s.model.performance ? "B" : "A") : std::string(),
            s.videoHdr.enabled ? std::format("on, peak {} cd/m2", s.videoHdr.peakNits) : std::string("off"), settings.cutGuard ? "on" : "VFG only", settings.subtitleHold == 2 ? "Auto (while burned-in text is found)" : settings.subtitleHold ? "on" : "off",
            settings.hudLock == 2 ? "Auto (while a static overlay over a moving picture is found)" : settings.hudLock ? "on" : "off")
            // round 17: the held-frame route's setting on every graph (a log that ends early still says it)
            + (flashOnly() ? ", held frames: Animation Off (flash / impact test only)" : settings.heldFrames >= 2 ? ", held frames: Animation On" : settings.heldFrames == 1 ? ", held frames: (Animation Auto)" : ", held frames: Animation Off")
            // grain removal: settings plumbing only, nothing acts on it yet
            + std::format(", grain removal {} (strength {:.2f}; pass not in this build)", settings.grainRemoval == 2 ? "Auto" : settings.grainRemoval ? "on" : "off", settings.grainStrength));
        return true;
    }

    bool loadSettings(veyra::engine::EnhancementSettings& s, std::optional<veyra::engine::ChainRuntimeOrder>& order) {
        if (haveSettings) return buildFromPushMpc(s, order);
        if (dataDir.empty()) return true;
        auto session = veyra::engine::ChainSession::initial(s);
        veyra::engine::ChainSessionStore store(std::filesystem::path(dataDir) / L"chain-session.v1");
        if (!store.load(session)) { fail("chain session not loaded: " + narrow(store.error())); return false; }
        const auto& configuration = session.configurations[size_t(session.active)];
        configuration.apply(s);
        PinVfgPerfOptimized(s, ctx.adapter().vendorId == 0x10DE);   // P591: the chain-session path too
        order = veyra::engine::runtimeOrder(configuration.chain);
        return true;
    }

    // D3D12 device, fences, ingress state. Graph and egress come from buildGraph.
    int openDevices(ID3D11Device* device) {
        d11 = device;
        if (FAILED(d11.As(&d11_1)) || FAILED(d11.As(&d11_5))) return fail("D3D11 device lacks ID3D11Device5 (Windows 10 1703+ shared fences)");
        d11->GetImmediateContext(&imm);
        if (FAILED(imm.As(&imm4))) return fail("D3D11 immediate context lacks ID3D11DeviceContext4");
        ComPtr<IDXGIDevice> dxgiDevice; ComPtr<IDXGIAdapter> adapter; DXGI_ADAPTER_DESC ad{};
        if (FAILED(d11.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&ad)))
            return fail("cannot read the D3D11 device's adapter");
        const uint64_t luid = (uint64_t(uint32_t(ad.AdapterLuid.HighPart)) << 32) | ad.AdapterLuid.LowPart;
        // Any DirectX 12 GPU (PushMPC 0.6): NVIDIA RTX runs the NGX stages; AMD, Intel and GTX run FSR / NIS, PushFlow,
        // FSR FG and AMD FRC, and the AMD NR runtimes (the graph skips the NGX core for them)
        family = familyOf(ad.VendorId, ad.Description);
        veyra::log::info("pushcore", std::format("adapter vendor 0x{:04X} device 0x{:04X} family {} ({})", ad.VendorId, ad.DeviceId, family, narrow(ad.Description)));
        // G11: RTX VSR through ZLUDA (RX 7000 / 9000): the unlock's decision, and its self-test in the background when this
        // adapter + driver has no result yet (only while a player has PushMPC open; FSR until it has passed)
        if (ad.VendorId == 0x1002 && pmu::ZludaEligibleFamily(family)) {
            DXGI_ADAPTER_DESC1 d1{};
            if (findAdapter(luid, d1)) {
                zvsr = pushmpc::zludaVsrState(d1, family, driverVersionOf(d1.AdapterLuid), std::filesystem::path(runtimeDir), moduleDirectory());
                veyra::log::info("pushcore", "unlock " + narrow(zvsr->decision.why) + (zvsr->elig.why.empty() ? std::string() : " [" + zvsr->elig.why + "]"));
                if (zvsr->decision.runSelfTest) {
                    std::string why;
                    const uint32_t scale = std::clamp<uint32_t>(stream.height ? (2160u + stream.height - 1) / stream.height : 2u, 1u, 4u);
                    if (!pushmpc::zludaVsrStartSelfTest(*zvsr, stream.width, stream.height, scale, why)) veyra::log::info("pushcore", "ZludaVsr self-test not started: " + why);
                }
            }
        }
        {
            wchar_t v[64]{};
            if (GetEnvironmentVariableW(L"CUDA_CACHE_DISABLE", v, 64) && wcscmp(v, L"0") != 0)
                veyra::log::warn("pushcore", "CUDA_CACHE_DISABLE is set (the user's own value, kept): RTX 30 VFG recompiles its kernels every session");
            if (GetModuleHandleW(L"nvcuda.dll")) veyra::log::info("pushcore", "nvcuda.dll was loaded before pushcore: CUDA_CACHE_MAXSIZE applies only if CUDA was not initialised yet");
            GetEnvironmentVariableW(L"CUDA_CACHE_MAXSIZE", v, 64);
            veyra::log::info("pushcore", "CUDA_CACHE_MAXSIZE=" + narrow(v));
        }

        veyra::Status status = veyra::Status::Ok;
        veyra::gfx::DeviceContextDesc dd;
        dd.commandSlotCount = 6;     // PreviewGpuSession::initialize
        dd.requiredLuid = luid;
        if (!ctx.initialize(dd, status)) return fail(std::format("no D3D12 device on adapter LUID {:016X}", luid));
        if (ctx.adapter().luid != luid) return fail("D3D12 device is on a different adapter");
        // one command list per generated frame plus the rest of the graph, two source frames in flight: 16 slots were enough
        // for 8x, VFG 16x needs 32 (with 16 the ring wrapped inside one source frame and submit waited on the GPU: 35 ms at 16x)
        if (!ring.initialize(ctx.device(), ctx.directQueue(), ctx.fence(), ctx.fenceEvent(), 16 + 2 * (PUSHCORE_MAX_MULTIPLIER - 8), status))
            return fail("command ring did not start");
        // PushFPS playback (PreviewGpuSession::initialize) raises the process GPU scheduling class to its
        // "gpuPriority" preference, High when unset (the default). Same here, for parity under GPU contention.
        // pushcore_close puts the host process back to Normal when the last instance closes.
        veyra::gfx::requestGpuPriority(veyra::gfx::GpuPriority::High);
        {
            const auto gp = veyra::gfx::gpuPriorityStatus();
            veyra::log::info("pushcore", std::format("GPU scheduling priority class requested {} actual {} state {}", int(gp.requested), gp.actual, int(gp.state)));
        }

        // D3D11 -> D3D12 fence (PushFPS createInteropFence).
        HANDLE h = nullptr;
        if (hrFail(d11_5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence11)), "ID3D11Device5::CreateFence(shared)")) return PUSHCORE_ERROR;
        if (hrFail(fence11->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &h), "ID3D11Fence::CreateSharedHandle")) return PUSHCORE_ERROR;
        HRESULT hr = ctx.device()->OpenSharedHandle(h, IID_PPV_ARGS(&fence11in12));
        CloseHandle(h);
        if (hrFail(hr, "D3D12 OpenSharedHandle(D3D11 fence)")) return PUSHCORE_ERROR;
        // D3D12 -> D3D11 fence.
        if (hrFail(ctx.device()->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence12)), "D3D12 CreateFence(shared)")) return PUSHCORE_ERROR;
        h = nullptr;
        if (hrFail(ctx.device()->CreateSharedHandle(fence12.Get(), nullptr, GENERIC_ALL, nullptr, &h), "D3D12 CreateSharedHandle(fence)")) return PUSHCORE_ERROR;
        hr = d11_5->OpenSharedFence(h, IID_PPV_ARGS(&fence12in11));
        CloseHandle(h);
        if (hrFail(hr, "ID3D11Device5::OpenSharedFence")) return PUSHCORE_ERROR;
        waitEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        readEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        frame = av_frame_alloc();
        if (!frame) return fail("no AVFrame");
        frame->format = AV_PIX_FMT_D3D11;
        frame->width = int(stream.width); frame->height = int(stream.height);
        frame->color_range = AVColorRange(stream.range);
        frame->colorspace = AVColorSpace(stream.matrix);
        frame->color_primaries = AVColorPrimaries(stream.primaries);
        frame->color_trc = AVColorTransferCharacteristic(stream.transfer);
        // EnhanceGraph::process av_frame_clone()s hardware frames: it must be reference counted.
        frame->buf[0] = av_buffer_create(&gDummy, 1, noFree, nullptr, AV_BUFFER_FLAG_READONLY);
        if (!frame->buf[0]) return fail("no AVBuffer");
        frame->data[0] = &gDummy;
        color = describeColor(stream);
        veyra::log::info("pushcore", std::format("devices ready adapter={} luid={:016X} (D3D11 and D3D12 on the same adapter)",
                                                 narrow(ctx.adapter().description), luid));
        // Deband: prepared for every 8-bit SDR stream (shaders compiled once, so switching it on later is immediate);
        // 10-bit and HDR sources rarely band and are left untouched.
        const bool hdrTransfer = stream.transfer == AVCOL_TRC_SMPTE2084 || stream.transfer == AVCOL_TRC_ARIB_STD_B67;
        if (stream.format == PUSHCORE_INPUT_NV12 && !hdrTransfer) {
            debandEligible = deband.init(d11.Get());
            if (!debandEligible) veyra::log::warn("pushcore", "deband pass unavailable: " + deband.why());
        }
        // Held-frame test: prepared for every stream (8-bit and 10-bit); it runs only while re-timing is asked for
        heldEligible = held.init(d11.Get());
        if (heldEligible) { (void)readFenceOn(); (void)readAheadOn(); }   // log how a test read waits (the -Step mpcread / mpcstart switch proofs)
        if (!heldEligible) veyra::log::warn("pushcore", "held-frame test unavailable (no re-timing): " + held.why());
        // the second pass (s against s - 2) for the live inserted-frame test; without it only flashes are found there
        held2Ok = heldEligible && held2.init(d11.Get());
        if (heldEligible && !routeTimer.ready() && !routeTimer.init(d11.Get())) veyra::log::info("pushcore", "held-frame route: no D3D11 timestamps (the test and the hold compose are not timed)");
        return PUSHCORE_OK;
    }

    // DLSS-G on the community port (RTX 20 / GTX 16: unlock TuringDlssg, the only DLSS-G there; RTX 30: unlock AmpereDlssg,
    // next to Transfusion): allowed while its self-test is pending or passed; the first DLSS-G graph on the port on a new
    // adapter + driver is the self-test (recordPortSelfTest)
    static constexpr uint64_t kPortSelfTestFrames = 240;
    bool portGraph = false, portRecorded = false, portGuardSet = false;
    uint64_t portValidGenerated = 0;
    LUID adapterLuid() const { const uint64_t v = ctx.adapter().luid; LUID l{}; l.LowPart = DWORD(v & 0xFFFFFFFFu); l.HighPart = LONG(v >> 32); return l; }
    pmu::Unlock portUnlock() const { return portUnlockFor(ctx.adapter().vendorId, ctx.adapter().deviceId, family); }
    bool portDlssgAllowed() const {
        const pmu::Unlock u = portUnlock();
        if (u == pmu::Unlock::Count) return false;
        const pmu::UnlockDecision d = portDlssgDecision(u, ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid(), pmport::PortFilesPresent(runtimeDir));
        return d.on || d.runSelfTest;
    }
    std::wstring adapterKey() const { return pmu::SelfTestKey(ctx.adapter().vendorId, ctx.adapter().deviceId, driverVersionOf(adapterLuid())); }
    // the port's self-test and its crash guard: adapter + driver + port version (a new port version tests again)
    std::wstring portKey() const { return portSelfTestKey(ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid()); }
    // an RTX 30 backend's record (runs, fails, crashes, timing) and crash guard: Transfusion per adapter + driver, the port
    // per adapter + driver + port version (a crash or timing of one port version never steers the choice under another)
    std::wstring routeKey(pmu::DlssgRoute r) const { return r == pmu::DlssgRoute::Port ? portKey() : adapterKey(); }
    void recordPortSelfTest(bool pass, const std::string& why) {
        if (portRecorded) return;
        portRecorded = true;
        const pmu::Unlock u = portUnlock();
        if (portGuardSet) { setPortRunning(u, {}); portGuardSet = false; }
        const std::wstring key = portKey();
        // an earlier result for this adapter + driver stands (written once; a new driver tests again)
        if (pmu::ReadSelfTest(u, key).known) return;
        pmu::WriteSelfTest(u, key, pass, std::wstring(why.begin(), why.end()));
        veyra::log::info("pushcore", std::format("self-test {}: {} ({})", narrow(pmu::UnlockName(u)), pass ? "pass" : "FAIL", why));
    }

    // HelixSR self-tests (frame generation: 240 valid generated frames; HLX FSR 4: 240 frames with the FSR upscaler
    // measured), each with the crash guard of the port's self-test (SelfTest\<Name> "Running")
    struct CommunityTest { pmu::Unlock u; bool active = false, recorded = false, guard = false; uint64_t count = 0, seen = 0; };
    CommunityTest helixFgTest{pmu::Unlock::HelixFg}, hlxFsrTest{pmu::Unlock::HlxFsr4};
    bool helixFgGraph = false, hlxGraph = false;
    // P633: DirectML VFG's self-test (unlock DmlVfg): 240 valid generated frames, the same crash guard
    CommunityTest dmlVfgTest{pmu::Unlock::DmlVfg};
    bool dmlVfgGraph = false;
    bool dmlVfgAllowed() const {
        // P832: NVIDIA only without native VFG (RTX 20, GTX), or under the test switch
        if ((ctx.adapter().vendorId == 0x10DE && !pushmpc::dmlvfg::NvidiaNoNativeVfg(0x10DE, family) && !dmlVfgTestAny()) || ctx.adapter().isSoftware) return false;
        return dmlVfgDecide(ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid(), runtimeDir, family).available;
    }
    bool communityAllowed(pmu::Unlock u, bool files) const {
        const pmu::UnlockDecision d = communityDecision(u, ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid(), files, L"not installed");
        return d.on || d.runSelfTest;
    }
    bool helixFgAllowed() const { return helixFgGpu(ctx.adapter().vendorId, family) && communityAllowed(pmu::Unlock::HelixFg, pmhelix::FgPresent(veyra::runtime::localDataDirectory())); }
    // false: an earlier self-test of this unlock ended the process (recorded as a failure now)
    bool testBegin(CommunityTest& t) {
        t.active = true; t.count = 0; t.seen = 0;
        if (t.recorded || t.guard) return true;
        const std::wstring key = adapterKey();
        if (pmu::ReadSelfTest(t.u, key).known) return true;
        if (portRunningKey(t.u) == key) { testRecord(t, false, "an earlier self-test did not finish (the player closed unexpectedly)"); setPortRunning(t.u, {}); return false; }
        setPortRunning(t.u, key);
        t.guard = true;
        return true;
    }
    void testRecord(CommunityTest& t, bool pass, const std::string& why) {
        if (t.recorded) return;
        t.recorded = true;
        if (t.guard) { setPortRunning(t.u, {}); t.guard = false; }
        const std::wstring key = adapterKey();
        if (pmu::ReadSelfTest(t.u, key).known) return;
        pmu::WriteSelfTest(t.u, key, pass, std::wstring(why.begin(), why.end()));
        veyra::log::info("pushcore", std::format("self-test {}: {} ({})", narrow(pmu::UnlockName(t.u)), pass ? "pass" : "FAIL", why));
    }
    void testEnd(CommunityTest& t) {   // clean close before a result: not a failure, the next open tests again
        if (t.guard && !t.recorded) { setPortRunning(t.u, {}); t.guard = false; }
        t.active = false;
    }

    // RTX 30: which DLSS-G backend runs (pmu::ChooseDlssgRoute), its per-backend record (runs, fails, crashes, GPU ms per
    // generated frame at 4K), and the crash guard of the backend whose graph runs. One backend per process (gDlssgLatch).
    pmu::DlssgRoute routeGraph = pmu::DlssgRoute::None;   // the backend of the current graph (RTX 30 DLSS-G only)
    pmu::DlssgRoute routeForce = pmu::DlssgRoute::None;   // this build attempt: the other backend after a failed start
    uint32_t routeTried = 0;                              // bit 1 << route: backends that failed to start in this open
    bool routeCrashesChecked = false;
    std::vector<double> routeSamples;                     // fgBatchMs / (M - 1) at 4K, full-batch frames of this graph
    bool transfusionUsable() const {
        wchar_t v[4]{};
        if (GetEnvironmentVariableW(L"VEYRA_DISABLE_AMPERE_MFG_UNLOCK", v, 4) > 0 && gDlssgLatch.load() != int(pmu::DlssgRoute::Port)) return false;
        return fileExists(std::filesystem::path(runtimeDir) / L"nvngx_dlssg.dll");
    }
    pmu::DlssgRouteChoice chooseRoute(bool wantLite) {
        if (!routeCrashesChecked) {   // a backend's graph was running when its process ended: count a crash, once
            routeCrashesChecked = true;
            for (pmu::DlssgRoute r : { pmu::DlssgRoute::Transfusion, pmu::DlssgRoute::Port }) {
                const std::wstring key = routeKey(r);   // a port guard of another port version: cleared, not counted
                std::wstring running;
                pmu::DlssgRouteRecord rec = pmu::ReadDlssgRoute(r, key, &running);
                if (running.empty() || gDlssgLatch.load() != int(pmu::DlssgRoute::None)) continue;
                if (running == key) { ++rec.crashes; pmu::WriteDlssgRoute(r, key, rec); veyra::log::warn("pushcore", std::format("DLSS-G backend {}: the last player process ended while it ran (crash {})", narrow(pmu::DlssgRouteName(r)), rec.crashes)); }
                pmu::SetDlssgRouteRunning(r, {});
            }
        }
        pmu::DlssgRouteInputs in;
        const pmu::UnlockDecision pd = portDlssgDecision(pmu::Unlock::AmpereDlssg, ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid(), pmport::PortFilesPresent(runtimeDir));
        in.portUsable = pd.on || pd.runSelfTest;
        in.portPassed = pd.on && !pd.runSelfTest;
        in.portForced = pmu::ReadUnlockMode(pmu::Unlock::AmpereDlssg) == pmu::UnlockMode::On;
        in.transfusionUsable = transfusionUsable();
        in.wantLite = wantLite;
        in.latch = pmu::DlssgRoute(gDlssgLatch.load());
        in.transfusion = pmu::ReadDlssgRoute(pmu::DlssgRoute::Transfusion, adapterKey());
        std::wstring portStored;
        const std::wstring pkey = portKey();
        in.port = pmu::ReadDlssgRoute(pmu::DlssgRoute::Port, pkey, nullptr, &portStored);
        static std::atomic<bool> portDropLogged{false};   // the dropped older record: one line per process
        if (const std::wstring drop = pmu::PortRouteDropWhy(portStored, pkey, adapterKey(), portVersionW()); !drop.empty() && !portDropLogged.exchange(true))
            veyra::log::info("pushcore", "RTX 30 DLSS-G backend: " + narrow(drop));
        pmu::DlssgRouteChoice c = pmu::ChooseDlssgRoute(in);
        if (routeForce != pmu::DlssgRoute::None) { c.route = routeForce; c.lite = wantLite && routeForce == pmu::DlssgRoute::Port; c.why = L"the other backend after a failed start"; }
        veyra::log::info("pushcore", std::format("RTX 30 DLSS-G backend: {}{} ({})", narrow(pmu::DlssgRouteName(c.route)), c.lite ? " FG Lite" : "", narrow(c.why)));
        return c;
    }
    // the other backend may still start in this process after `failed` did not start
    pmu::DlssgRoute otherRouteAfterFailure(pmu::DlssgRoute failed) const {
        if (failed == pmu::DlssgRoute::None) return pmu::DlssgRoute::None;
        const pmu::DlssgRoute other = failed == pmu::DlssgRoute::Port ? pmu::DlssgRoute::Transfusion : pmu::DlssgRoute::Port;
        if (routeTried & (1u << int(other))) return pmu::DlssgRoute::None;
        const int latch = gDlssgLatch.load();
        if (latch != int(pmu::DlssgRoute::None) && latch != int(other)) return pmu::DlssgRoute::None;   // the failed one already touched the process
        if (failed == pmu::DlssgRoute::Transfusion && !veyra::ngx::FgCompatibilitySession::processHealthy()) return pmu::DlssgRoute::None;
        if (other == pmu::DlssgRoute::Port && !portDlssgAllowed()) return pmu::DlssgRoute::None;
        if (other == pmu::DlssgRoute::Transfusion && !transfusionUsable()) return pmu::DlssgRoute::None;
        return other;
    }
    void routeFailed(const std::string& why) {
        if (routeGraph == pmu::DlssgRoute::None) return;
        const std::wstring key = routeKey(routeGraph);
        pmu::DlssgRouteRecord rec = pmu::ReadDlssgRoute(routeGraph, key);
        ++rec.fails;
        pmu::WriteDlssgRoute(routeGraph, key, rec);
        pmu::SetDlssgRouteRunning(routeGraph, {});
        routeTried |= 1u << int(routeGraph);
        veyra::log::warn("pushcore", std::format("DLSS-G backend {} did not start ({}; fails {})", narrow(pmu::DlssgRouteName(routeGraph)), why, rec.fails));
        routeGraph = pmu::DlssgRoute::None;
    }
    // a DLSS-G graph on the port or an RTX 30 backend failed: the port's self-test result and the backend's record
    void dlssgFailed(const std::string& why) {
        if (portGraph) recordPortSelfTest(false, why);
        routeFailed(why);
    }
    // clean end of an RTX 30 backend's graph: clear its crash guard, store the measurement (>= 120 full-batch frames)
    void routeGraphEnded() {
        if (routeGraph == pmu::DlssgRoute::None) return;
        const std::wstring key = routeKey(routeGraph);
        pmu::SetDlssgRouteRunning(routeGraph, {});
        if (routeSamples.size() >= 120) {
            std::vector<double> v = routeSamples;
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            const double med = v[v.size() / 2];
            pmu::DlssgRouteRecord rec = pmu::ReadDlssgRoute(routeGraph, key);
            rec.msPerGen = rec.runs == 0 || rec.msPerGen <= 0 ? med : rec.msPerGen * 0.5 + med * 0.5;
            ++rec.runs;
            pmu::WriteDlssgRoute(routeGraph, key, rec);
            veyra::log::info("pushcore", std::format("DLSS-G backend {}: {:.3f} ms per generated frame at 4K over {} frames (run {}, average {:.3f})",
                                                     narrow(pmu::DlssgRouteName(routeGraph)), med, v.size(), rec.runs, rec.msPerGen));
        }
        routeSamples.clear();
        routeGraph = pmu::DlssgRoute::None;
    }

    // the scene-cut guard (every backend); TEST ONLY (the cost study's guard-off arm): PUSHMPC_CUT_GUARD=0, never set by a host
    bool cutGuardWanted() const {
        if (const char* e = std::getenv("PUSHMPC_CUT_GUARD"); e && *e == '0' && std::atoi(e) == 0) return false;
        return !haveSettings || settings.cutGuard != 0;
    }
    // the guard's flow: 0 none, 1 NVIDIA's (cutGuard 3; the motion rule's input), 2 FidelityFX's on any GPU (TEST ONLY
    // calibration, applied after the rule); PUSHMPC_CUT_FLOW=0/1/2 overrides
    int guardFlowMode() const {
        if (!cutGuardWanted()) return 0;
        int m = (!haveSettings || (settings.cutGuard & 2) != 0) ? 1 : 0;
        if (const char* e = std::getenv("PUSHMPC_CUT_FLOW")) m = std::atoi(e);
        return m;
    }
    pm::motion::Plan motionPlan;   // the motion rule's answer for the graph being built (buildFromPushMpc)
    // The frame generation methods to try, in order, with a multiplier cap each: the asked-for one first, then the
    // next best this GPU can run, and at the end no frame generation (the open must
    // not fail because of one backend: the rest of the picture work still runs).
    std::vector<std::pair<uint32_t, uint32_t>> fallbackChain() const {
        std::vector<std::pair<uint32_t, uint32_t>> c;
        const uint32_t m = std::clamp<uint32_t>(settings.multiplier, 1, PUSHCORE_MAX_MULTIPLIER);
        if (m < 2) { c.push_back({pm::motion::activeFg(settings.fgBackend, m), 1}); return c; }   // FG off: no method, nothing to fall back from
        const bool nvidia = ctx.adapter().vendorId == 0x10DE, amd = ctx.adapter().vendorId == 0x1002;
        auto add = [&](uint32_t b, uint32_t cap) {
            // P633: DirectML VFG on AMD / Intel / other; P832: and on NVIDIA without native VFG (RTX 20, GTX)
            if (b == PUSHCORE_FG_VFG && (!nvidia || pushmpc::dmlvfg::NvidiaNoNativeVfg(0x10DE, family)) && !dmlVfgAllowed()) return;
            if ((b == PUSHCORE_FG_DLSSG || b == PUSHCORE_FG_NVOF) && !nvidia) return;
            if (b == PUSHCORE_FG_DLSSG && portUnlock() == pmu::Unlock::TuringDlssg && !portDlssgAllowed()) return;
            if (b == PUSHCORE_FG_VPL && ctx.adapter().vendorId != 0x8086) return;
            if (b == PUSHCORE_FG_HELIXFG && !helixFgAllowed()) return;
            for (const auto& e : c) if (e.first == b && e.second == cap) return;
            c.push_back({b, cap});
        };
        switch (settings.fgBackend) {
        case PUSHCORE_FG_DLSSG: add(PUSHCORE_FG_DLSSG, 8); if (m > 4) add(PUSHCORE_FG_DLSSG, 4); if (m > 2) add(PUSHCORE_FG_DLSSG, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); break;
        case PUSHCORE_FG_PUSHFLOW: add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_HELIXFG, 6); add(PUSHCORE_FG_FSR, 2); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        // G10: XeFG at the asked multiplier, at 4x / 2x when more does not start (the MFG unlock refused), then PushFlow, FSR FG
        case PUSHCORE_FG_XEFG: add(PUSHCORE_FG_XEFG, 8); if (m > 4) add(PUSHCORE_FG_XEFG, 4); if (m > 2) add(PUSHCORE_FG_XEFG, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        case PUSHCORE_FG_FSR: add(PUSHCORE_FG_FSR, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        case PUSHCORE_FG_AMDFRC: add(PUSHCORE_FG_AMDFRC, 2); add(PUSHCORE_FG_FSR, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); break;
        case PUSHCORE_FG_NVOF: add(PUSHCORE_FG_NVOF, 2); add(PUSHCORE_FG_FSR, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); break;
        case PUSHCORE_FG_VPL: add(PUSHCORE_FG_VPL, 8); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); break;
        case PUSHCORE_FG_HELIXFG: add(PUSHCORE_FG_HELIXFG, 8); if (m > 2) add(PUSHCORE_FG_HELIXFG, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        default: add(PUSHCORE_FG_VFG, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_DLSSG, 6); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        }
        c.push_back({PUSHCORE_FG_NONE, 1});
        return c;
    }
    veyra::engine::FailedBackend lastFailed = veyra::engine::FailedBackend::None;
    pmu::DlssgRoute lastRouteFailed = pmu::DlssgRoute::None;   // RTX 30: the backend whose start just failed
    uint32_t builtFg = ~0u, builtSr = ~0u, builtTier = ~0u; bool builtGuard = true, builtSubtitles = false, builtHeld = false, builtHud = false; int32_t builtAnimMode = 0; uint32_t builtHoldFlags = 0;
    bool builtIntelSr = false, settingsProbe = false; uint32_t builtIntelTarget = 0, builtIntelMult = 0;   // Intel VSR / VPL rebuild test; probe = no stage side effects
    int buildGraph() {
        builtFg = settings.fgBackend; builtSr = settings.srMethod; builtTier = settings.fgTier; builtGuard = settings.cutGuard != 0; builtSubtitles = settings.subtitleHold != 0; builtHeld = settings.heldFrames != 0; builtAnimMode = settings.animationMode; builtHoldFlags = settings.holdFlags; builtAnimeSr = settings.animeSrModel; builtHud = settings.hudLock != 0;
        builtIntelSr = settings.sr != 0; builtIntelTarget = settings.srTarget; builtIntelMult = settings.multiplier;
        if (!haveSettings) { tryFg = PUSHCORE_FG_VFG; tryMultiplierCap = PUSHCORE_MAX_MULTIPLIER; const int r = buildGraphOnce(); runFg = fg ? PUSHCORE_FG_VFG : PUSHCORE_FG_NONE; return r; }
        const auto chain = fallbackChain();
        std::string notes;
        fgFellBack = false;
        routeTried = 0; routeForce = pmu::DlssgRoute::None;
        for (size_t i = 0; i < chain.size(); ++i) {
            tryFg = chain[i].first; tryMultiplierCap = chain[i].second;
            lastFailed = veyra::engine::FailedBackend::None;
            lastRouteFailed = pmu::DlssgRoute::None;
            const int r = buildGraphOnce();
            routeForce = pmu::DlssgRoute::None;
            if (r == PUSHCORE_OK) {
                runFg = fg || vplOn ? tryFg : PUSHCORE_FG_NONE;
                fgFellBack = i > 0;
                fgNote = notes.empty() ? std::string() : notes + std::string(fgName(runFg));
                if (fgFellBack) veyra::log::warn("pushcore", "frame generation fallback: " + fgNote);
                return r;
            }
            if (deviceLost || i + 1 == chain.size()) return r;
            // only a frame generation failure moves down the chain; anything else is the open's error, as before
            if (lastFailed != veyra::engine::FailedBackend::Fg && lastFailed != veyra::engine::FailedBackend::NgxCore && lastFailed != veyra::engine::FailedBackend::OpticalFlow) return r;
            // RTX 30 DLSS-G: the other backend first (when this process may still take it), then the rest of the chain
            if (tryFg == PUSHCORE_FG_DLSSG && lastRouteFailed != pmu::DlssgRoute::None) {
                const pmu::DlssgRoute other = otherRouteAfterFailure(lastRouteFailed);
                lastRouteFailed = pmu::DlssgRoute::None;
                if (other != pmu::DlssgRoute::None) {
                    veyra::log::warn("pushcore", std::format("DLSS-G did not start on {}: trying {}", narrow(pmu::DlssgRouteName(other == pmu::DlssgRoute::Port ? pmu::DlssgRoute::Transfusion : pmu::DlssgRoute::Port)), narrow(pmu::DlssgRouteName(other))));
                    teardownGraph();
                    error.clear();
                    routeForce = other;
                    --i;
                    continue;
                }
            }
            notes += std::format("{}{} did not start ({}); ", fgName(tryFg), chain[i].second < std::min<uint32_t>(settings.multiplier, PUSHCORE_MAX_MULTIPLIER) ? std::format(" at {}x", std::min(settings.multiplier, chain[i].second)) : std::string(), error);
            veyra::log::warn("pushcore", std::format("{} did not start (failed backend {}): trying {}", fgName(tryFg), int(lastFailed), fgName(chain[i + 1].first)));
            teardownGraph();
            error.clear();
        }
        return PUSHCORE_ERROR;
    }
    // Graph in PushFPS's playback configuration, plus egress for its output pool.
    int buildGraphOnce() {
        using namespace veyra;
        engine::EnhancementSettings s;
        std::optional<engine::ChainRuntimeOrder> order;
        if (!loadSettings(s, order)) return PUSHCORE_ERROR;
        loadedSettings = s; loadedOrder = order;
        options = engine::PlayerOptions::from(s, order);
        if (cfgSr >= 0) options.sr = cfgSr != 0;
        if (cfgFg >= 0) options.fg = cfgFg != 0;
        if (cfgMultiplier >= 2) options.fgMultiplier = uint32_t(std::clamp(cfgMultiplier, 2, int(PUSHCORE_MAX_MULTIPLIER)));
        if (options.settings.frameGenerationBackend == engine::FrameGenerationBackend::AmdVfg)   // P633: DirectML VFG at most 8x
            options.fgMultiplier = std::min(options.fgMultiplier, pushmpc::dmlvfg::kMaxMultiplier);
        if (cfgVfgQuality >= 0) options.settings.vfgQuality = pushmpc::dmlvfg::ClampQuality(options.settings.frameGenerationBackend == engine::FrameGenerationBackend::AmdVfg, uint32_t(cfgVfgQuality));   // P639
        // XeSS presents on its own swap chain: only pushcore's XeFG route (XefgStage, the headless shim) takes it
        const bool xefgRoute = options.fg && engine::presentSinkFrameGeneration(options.settings.frameGenerationBackend);
        if (xefgRoute && !(haveSettings && tryFg == PUSHCORE_FG_XEFG))
            return fail("the saved frame generation method presents on its own (XeSS) and cannot feed a renderer");

        const bool hdrTransfer = stream.transfer == AVCOL_TRC_SMPTE2084 || stream.transfer == AVCOL_TRC_ARIB_STD_B67;
        gd = {};
        // Intel VSR before the graph: the graph's source is the upscaled frame
        const uint32_t srcW = ivsrOn ? ivsrW : stream.width, srcH = ivsrOn ? ivsrH : stream.height;
        frame->width = int(srcW); frame->height = int(srcH);
        gd.sourceWidth = srcW; gd.sourceHeight = srcH;
        initCostWindows();
        // EngineController: hdrInput = the source's colour is on the HDR path (PQ/HLG)
        gd.hdrInput = hdrTransfer;
        gd.highQualityPresentation = true;   // EngineController: every source (presenter only)
        gd.captureBitDepth = stream.format == PUSHCORE_INPUT_P010 ? 10 : 8;
        engine::StageRequest r;              // EngineController stageRequest() for an ordinary file
        r.nr = options.nr; r.sr = options.sr; r.fg = options.fg; r.fgMultiplier = options.fgMultiplier;
        r.width = srcW; r.height = srcH;
        r.stillImage = false; r.exportJob = false; r.liveSource = false; r.uncompressedSource = false;
        r.nvidiaAdapter = ctx.adapter().isNvidia; r.amdNr = ctx.adapter().vendorId == 0x1002;   // AMD: NR on the AMD runtimes
        // G11: RTX VSR through ZLUDA: the RTX VSR stage is described as on NVIDIA (describeStages keeps RTX VSR qualities
        // only for an NVIDIA adapter); every NVIDIA-only FG / HDR choice was already taken out in buildFromPushMpc
        const bool zludaRun = haveSettings && runSr == PUSHCORE_SR_METHOD_ZLUDA_VSR && options.sr && zvsr;
        if (zludaRun) r.nvidiaAdapter = true;
        r.nodeOrder = options.nodeOrder ? &*options.nodeOrder : nullptr;
        const bool animeRun = haveSettings && runSr == PUSHCORE_SR_METHOD_PMML && options.sr;
        if (animeRun) r.nvidiaAdapter = true;   // the RTX VSR stage is described; the anime upscaler takes it (externalSr)
        // PushFPS Crosshair Hold / Subtitle Hold: process-wide switches PushFPS's UI sets (PushOverlay.h), read by
        // describeStages. Crosshair Hold is never for video; Subtitle Hold follows PushMPC's setting, set right before each
        // graph is described (instances in one process describe their graphs one at a time, under the open / reload path).
        veyra::pipeline::overlay::setWanted(false);
        // Anime round 5 (item 4): the sign hold is that Subtitle Hold pass over the whole picture with PushFPS's text gate
        // (the anime signs hunks of patches/engine/veyra-2.2.4-pushmpc.patch: overlay::signZoneFor / signGate), for PUSHCORE_HOLD_SIGNS; it composes only
        // while the picture is animation and the budget has room (signsPoll below).
        signsOn = haveSettings && (settings.holdFlags & PUSHCORE_HOLD_SIGNS) != 0 && heldRoute();
#ifdef PUSHFPS_ANIME_SIGNS
        veyra::pipeline::overlay::setSignsWanted(signsOn);
#ifdef PUSHFPS_SIGN_GATE_CHOICE
        // which text gate (patches/engine/veyra-2.2.4-pushmpc.patch): the caller's per-class choice
        veyra::pipeline::overlay::setSignsStrict((settings.holdFlags & PUSHCORE_HOLD_SIGNS_STRICT) != 0);
#endif
#else
        signsOn = false;   // a PushFPS without the anime signs hunks: no sign zone
#endif
        veyra::pipeline::overlay::setSubtitlesWanted(haveSettings && (settings.subtitleHold != 0 || signsOn));
        // item 6: NVOF FG line-art protection (the NVOF line hunks of patches/engine/veyra-2.2.4-pushmpc.patch: PushMpcLinePass after FidelityFX's blend);
        // the graph makes it only for NVOF FG, it composes on animation while the budget has room (signsPoll below)
        lineNvofOn = haveSettings && (settings.holdFlags & PUSHCORE_HOLD_LINE_ART) != 0 && heldRoute();
#ifdef PUSHMPC_NVOF_LINE_PASS
        veyra::pipeline::lineart::setWanted(lineNvofOn);
#else
        lineNvofOn = false;
#endif
        subtitleState.store(0, std::memory_order_relaxed); subtitlePixels.store(0, std::memory_order_relaxed);
        srPlain.store(false, std::memory_order_relaxed);
        subAutoInit = false; subCompose = false; subOnRun = subOffRun = 0; signsCompose = false; lineNvofCompose = true;
        hudState.store(0, std::memory_order_relaxed); hudPixels.store(0, std::memory_order_relaxed); hudMoving.store(0, std::memory_order_relaxed);
        hudAutoInit = false; hudCompose = false; hudPoll = hudOnRun = hudOffRun = 0;
        engine::describeStages(r, options.snapshot(), gd);
        gd.noFeatures = false;
        gd.runtimeAbsPath = runtimeDir;
        // DLSS-G through the community port (RTX 20 / GTX 16 always; RTX 30 when pmu::ChooseDlssgRoute picks it): its
        // runtime folder goes first in NGX's search path (patch hunk EnhanceGraphDesc::pushMpcDlssgDirectory); the port's
        // backend is installed once per process, before NGX starts
        portGraph = false;
        routeGraph = pmu::DlssgRoute::None;
        routeSamples.clear();
        const pmu::Unlock pu = portUnlock();
        if (options.fg && options.settings.frameGenerationBackend == engine::FrameGenerationBackend::Dlss && pu != pmu::Unlock::Count) {
            bool usePort = pu == pmu::Unlock::TuringDlssg, lite = false;
            if (pu == pmu::Unlock::AmpereDlssg) {
                const pmu::DlssgRouteChoice rc = chooseRoute(haveSettings && settings.fgLite != 0);
                if (rc.route == pmu::DlssgRoute::None) { lastFailed = engine::FailedBackend::Fg; return fail("RTX 30 DLSS-G: " + narrow(rc.why)); }
                usePort = rc.route == pmu::DlssgRoute::Port;
                lite = rc.lite;
                routeGraph = rc.route;
                pmu::SetDlssgRouteRunning(routeGraph, routeKey(routeGraph));   // crash guard of this backend (the port's with its version)
            }
            if (usePort) {
                const std::wstring pkey = portKey();
                if (!portRecorded && !portGuardSet && !pmu::ReadSelfTest(pu, pkey).known) {
                    if (portRunningKey(pu) == pkey) {
                        recordPortSelfTest(false, "an earlier self-test did not finish (the player closed unexpectedly)");
                        setPortRunning(pu, {});
                        lastFailed = engine::FailedBackend::Fg;
                        lastRouteFailed = routeGraph;
                        routeFailed("an earlier self-test did not finish");
                        return fail("DLSS-G port: an earlier self-test did not finish");
                    }
                    setPortRunning(pu, pkey);
                    portGuardSet = true;
                }
                const auto& port = pmport::EnsurePort(runtimeDir, veyra::runtime::logsDirectory() / L"dlssg-port.log", 5, lite);
                if (port.touched) gDlssgLatch.store(int(pmu::DlssgRoute::Port));
                const bool hostOk = pu == pmu::Unlock::TuringDlssg ? port.turingHost : true;
                if (!port.installed || !hostOk) {
                    const std::string why = port.installed ? "the port's backend did not detect a Turing GPU" : port.why;
                    lastFailed = engine::FailedBackend::Fg;
                    lastRouteFailed = routeGraph;
                    recordPortSelfTest(false, why);
                    routeFailed(why);
                    return fail("DLSS-G port: " + why);
                }
                if (port.lite != lite)
                    veyra::log::info("pushcore", std::format("DLSS-G port: FG Lite {} was asked for, the port runs preset {} in this process (the change applies at the next player start)",
                                                             lite ? "on" : "off", port.lite ? "C" : "A"));
                // RTX 30: Transfusion's in-process path (FgCompatibilitySession) stays off in a process that runs the port
                if (pu == pmu::Unlock::AmpereDlssg) SetEnvironmentVariableW(L"VEYRA_DISABLE_AMPERE_MFG_UNLOCK", L"1");
                gd.pushMpcDlssgDirectory = pmport::PortRuntimeDir(runtimeDir).wstring();
                portGraph = true;
            }
        }
        // HelixSR frame generation: the provider's root (anr\nvngx_dlssg.dll) and DLSS-G's motion convention (patch hunk
        // EnhanceGraphDesc::pushMpcDirectFgRoot / pushMpcDirectFgNvidiaMotion); the first graph on this adapter + driver is
        // its self-test
        dmlVfgGraph = false;
        if (options.fg && options.settings.frameGenerationBackend == engine::FrameGenerationBackend::AmdVfg) {
            if (!testBegin(dmlVfgTest)) { lastFailed = engine::FailedBackend::Fg; return fail("DirectML VFG: an earlier self-test did not finish"); }
            dmlVfgGraph = true;
            // P832: an NVIDIA card without native VFG (RTX 20, GTX): the engine's DirectML VFG eligibility needs the host's word
            // (patch hunk EnhanceGraphDesc::pushMpcNoNativeVfg); RTX 30+ under the test switch keeps the engine's own knob
            gd.pushMpcNoNativeVfg = pushmpc::dmlvfg::NvidiaNoNativeVfg(ctx.adapter().vendorId, family);
        }
        helixFgGraph = false;
        if (options.fg && tryFg == PUSHCORE_FG_HELIXFG && options.settings.frameGenerationBackend == engine::FrameGenerationBackend::Anr) {
            if (!testBegin(helixFgTest)) { lastFailed = engine::FailedBackend::Fg; return fail("HelixSR frame generation: an earlier self-test did not finish"); }
            gd.pushMpcDirectFgRoot = helixRoot().wstring();
            gd.pushMpcDirectFgNvidiaMotion = true;
            helixFgGraph = true;
        }
        // HLX FSR 4 as the FSR upscaler on RX 5000 / GTX (one folder per process, PUSHMPC_FSR_SR_DIR, patch hunk in
        // FsrSrBackend); after a failed self-test the process goes back to AMD's FidelityFX DLL (FSR 3.1 there)
        hlxGraph = false;
        {
            const int hk = hlxFsr4Kind(ctx.adapter().vendorId, family);
            const bool wantHlx = hk && options.sr && runSr == PUSHCORE_SR_METHOD_FSR && gHlxFsr4Process.load() != 2 && !hlxFsrTest.recorded
                                 ? communityAllowed(pmu::Unlock::HlxFsr4, hlxFsr4Files(hk)) : (hk && options.sr && runSr == PUSHCORE_SR_METHOD_FSR && gHlxFsr4Process.load() == 1);
            if (wantHlx && testBegin(hlxFsrTest)) {
                SetEnvironmentVariableW(L"PUSHMPC_FSR_SR_DIR", hlxFsr4Dir(hk).wstring().c_str());
                gHlxFsr4Process.store(1);
                hlxGraph = true;
                veyra::log::info("pushcore", std::format("FSR upscaling: HLX FSR 4 {} (HelixSR {})", hk == 2 ? "Full" : "Lite", pmhelix::kVersion));
            } else if (gHlxFsr4Process.load() == 2) {
                SetEnvironmentVariableW(L"PUSHMPC_FSR_SR_DIR", nullptr);
            }
        }
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
        animeSr.reset();
        if (animeRun) { animeSr = std::make_shared<pushmpc::AnimeSr>(settings.animeSrModel, ctx.adapter().vendorId == 0x10DE && rtxFamily(family)); gd.externalSr = animeSr; }
#endif
        // initializePreview(), file branch:
        gd.vfgAsyncSubmission = options.settings.frameGenerationBackend == engine::FrameGenerationBackend::Vfg;
        // P583: the per-pair fast model for files, on by default (not on the quick-start graph; PUSHMPC_TEST_VFG_FAST=0 = off).
        // A coarse pre-filter before the graph and its primary model allocate; the engine's own VRAM check decides.
        {
            const uint64_t outW = gd.srOutputWidth ? gd.srOutputWidth : gd.sourceWidth, outH = gd.srOutputHeight ? gd.srOutputHeight : gd.sourceHeight;
            const bool fastOn = pmvfgfast::FastModelEnabled(vfgFastKnob(), quickGraph, options.fg);
            fastAsked = pmvfgfast::FastModelWanted(fastOn, gd.vfgAsyncSubmission, gd.vfgQuality,
                                                   engine::vfgMixedQuality(gd.vfgQuality), freeVideoMemory() >> 20, outW * outH);
            if (options.fg && gd.vfgAsyncSubmission)
                veyra::log::info("pushcore", std::format("VFG fast model: asked={} quality={} output={}x{} freeMB={}{}", fastAsked, gd.vfgQuality, outW, outH,
                                                         freeVideoMemory() >> 20, quickGraph ? " (quick-start graph: the full graph loads it)" : !fastOn ? " (off: PUSHMPC_TEST_VFG_FAST=0, TEST ONLY)" : ""));
        }
        // live 2X sources only; E-ABI EXT_VFG_MIXED bit 1: Veyra's own rule (EngineController: async VFG, High at >= 3x or
        // auto-regulate, multiplier >= 2). rel/1.0 merge: either source asks for the fast fallback; only the P477 test path
        // counts in fastAsked / fastLive() (no host sets the E-ABI bit yet).
        const bool eabiFastFallback = haveSettings && (eabi.mask & PUSHCORE_EXT_VFG_MIXED) && eabi.fastFallback && gd.vfgAsyncSubmission
                                      && (options.settings.vfgAutoRegulate || (options.settings.vfgQuality == 2 && options.settings.multiplier >= 3))
                                      && options.settings.multiplier >= 2;
        gd.vfgFastFallback = fastAsked || eabiFastFallback;
        gd.nrReusePreview = true;
        gd.videoHdr = options.settings.videoHdr;
        // EngineController: hdrOutput = settings.useHdrPreview(hdrInput, displayHdrActive()); the display state is the
        // renderer's (its swap chain is HDR10 when Windows HDR is on and MPC-VR's HDR passthrough allows it)
        gd.hdrOutput = options.settings.useHdrPreview(gd.hdrInput, stream.displayHdr != 0);
        if (gd.hdrOutput && gd.hdrOutputMode != engine::HdrOutputMode::Hdr10) {
            // MPC-VR's HDR swap chain is HDR10 (PQ, BT.2020); PushFPS's scRGB FP16 mode would need an FP16 swap
            // chain. With FG on PushFPS outputs HDR10 anyway (EnhanceGraph::hdr10Output).
            veyra::log::info("pushcore", "saved HDR output mode scRGB replaced by HDR10 (MPC-VR presents HDR10)");
            gd.hdrOutputMode = engine::HdrOutputMode::Hdr10;
        }
        gd.nrAutoPoolLayer.reset();
        gd.shareableOutputs = (flags & PUSHCORE_FLAG_EGRESS_COPY) == 0 && !xefgRoute;   // XeFG: XefgStage's outputs are what D3D11 sees
        gd.pushMpcCutGuard = cutGuardWanted();   // the scene-cut guard for every backend
        if (!gd.pushMpcCutGuard && (!haveSettings || settings.cutGuard != 0))
            veyra::log::warn("pushcore", "scene-cut guard off: TEST ONLY switch PUSHMPC_CUT_GUARD=0");
        // PushFPS Live HUD Lock (PushHudLock): the graph's frame generation only (not XeFG / VPL, which generate outside it).
        // PushFPS's still rule (hudStill, "can soften camera pans") stays off for video.
        // Route C: the engine has both locks; ours is desc.pushHudLock (pushHudLock*() accessors), Veyra's HudLock / Dynamic HUD /
        // Subtitle Hold / HUD protect stay off (their desc fields keep Veyra's meaning and must not be set from our settings).
        gd.pushHudLock = haveSettings && settings.hudLock != 0;
        gd.hudLock = false; gd.dynamicHud = false; gd.subtitleHold = false;
        gd.hudProtect = haveSettings && (eabi.mask & PUSHCORE_EXT_HUD_PROTECT) ? engine::HudProtectMode(eabi.hudProtect) : engine::HudProtectMode::Off;   // E-ABI
        gd.hudStill = false;
        // its optical flow: what the motion rule served (buildFromPushMpc); a host without PushMPC settings keeps the session's
        // provider (the guard takes NVIDIA's flow only, as in the rule's table). TEST ONLY after the rule: PUSHMPC_CUT_FLOW=2
        // = FidelityFX's flow on any GPU (calibration)
        {
            const int flowMode = guardFlowMode();
            const bool served = haveSettings ? pm::motion::served(motionPlan, pm::motion::Consumer::CutGuard)
                                             : flowMode == 1 && gd.opticalFlowBackend == engine::OpticalFlowBackend::Nvidia;
            gd.pushMpcGuardFlow = served || flowMode == 2;
            if (flowMode == 2) gd.opticalFlowBackend = engine::OpticalFlowBackend::AmdFidelityFx;
            // the rule's extent when only the guard takes the flow; any NR keeps the engine's extent while non-temporal NR
            // still reads the flow (the engine's nrMotion default, held until a picture check)
            if (haveSettings && served && motionPlan.w && !options.settings.nr) { gd.flowWidth = motionPlan.w; gd.flowHeight = motionPlan.h; }
        }
        if (options.fg && options.settings.frameGenerationBackend == engine::FrameGenerationBackend::AmdFrc) preferSystemD3dCompiler();

        fg = options.fg;
        graphMultiplier = fg ? options.fgMultiplier : 1;
        multiplier = fg && retimeK >= 2 && retimeK < graphMultiplier ? retimeK : graphMultiplier;
        retimer.Configure(multiplier, graphMultiplier);
        clearHeldQueues();
        hdrIn = gd.hdrInput; hdrOut = gd.hdrOutput;
        resolveHdrHint();
        veyra::log::info("display-color", std::format("hdrInput={} hdrOutput={} displayHdr={} forceSdrPreview={} hdrOutputMode={} hdrMetadataHint={} hdrCurve={} videoHdr={} masteringPeak={} maxCLL={} maxFALL={}",
            gd.hdrInput, gd.hdrOutput, stream.displayHdr, options.settings.forceSdrPreview, int(gd.hdrOutputMode), hdrHint, hdrCurveOn,
            gd.videoHdr.enabled, stream.masteringPeakNits, stream.maxCllNits, stream.maxFallNits));
        gd.enableFg = fg;
        gd.fgMultiplier = fg ? graphMultiplier : gd.fgMultiplier;   // the built multiplier (re-timed spans ask for up to it)

        if (!cache) {
            // first graph of this instance: take the process-wide warm cache when nobody else holds it
            if (!(flags & PUSHCORE_FLAG_NO_WARM_CACHE) && !gSharedCacheUser) {
                if (!gSharedCache) gSharedCache = new veyra::ngx::NgxCoreCache();
                gSharedCacheUser = this;
                sharedCache = true;
                cache = gSharedCache;
                gSharedDevice = ctx.device();
            } else {
                cache = &ownCache;
            }
        }
        // G11: the worker takes the graph's RTX VSR pass (the external SR hunks of patches/engine/veyra-2.2.4-pushmpc.patch: EnhanceGraphDesc::externalSr)
        zludaSr.reset();
        if (zludaRun) { zludaSr = std::make_shared<pushmpc::ZludaVsrSr>(*zvsr); gd.externalSr = zludaSr; }
        graph = std::make_unique<pipeline::EnhanceGraph>(ctx, ring, cache);
        const auto t = Clock::now();
        // G10: XeSS SR takes the graph's temporal upscaler slot while this graph initialises
        const bool xessSr = haveSettings && runSr == PUSHCORE_SR_METHOD_XESS && options.sr;
#ifdef VEYRA_FSRSR_PROVIDER_OVERRIDE
        if (xessSr) gfx::FsrSrBackend::setProviderOverride(static_cast<const gfx::FsrSrBackend::ProviderOverride*>(pushmpc::xess::srProvider(settings.srQuality)));
#endif
        const bool started = graph->initialize(gd) && graph->createViews();
        // P477: asked is not loaded (the engine declines the fast model on its own VRAM check): admit level 3 and book
        // code 5 only when the second model is really there; otherwise every pair stays on today's levels 0..2
        if (fastAsked && started) {
            fastAsked = graph->vfgFastReady();
            veyra::log::info("pushcore", std::format("VFG fast model: loaded={}", fastAsked));
        } else fastAsked = false;
#ifdef VEYRA_FSRSR_PROVIDER_OVERRIDE
        if (xessSr) gfx::FsrSrBackend::setProviderOverride(nullptr);
#endif
        if (!started) {
            lastFailed = graph->failedBackend();
            if (zludaRun && lastFailed == engine::FailedBackend::Sr) {
                // RTX VSR through ZLUDA did not start (worker refused / missing / timed out): FSR in its place, for this instance
                veyra::log::warn("pushcore", "RTX VSR through ZLUDA did not start (" + zludaSr->error() + "): FSR upscaling instead");
                zludaFailed = true;
                graph->shutdown(); graph.reset(); zludaSr.reset();
                return buildGraphOnce();
            }
            if (lastFailed == engine::FailedBackend::Fg || lastFailed == engine::FailedBackend::NgxCore) {
                lastRouteFailed = routeGraph;
                dlssgFailed(std::format("the DLSS-G graph did not start (failed backend {})", int(lastFailed)));
                if (helixFgGraph) testRecord(helixFgTest, false, std::format("HelixSR frame generation did not start (failed backend {})", int(lastFailed)));
                if (dmlVfgGraph) testRecord(dmlVfgTest, false, std::format("DirectML VFG did not start (failed backend {})", int(lastFailed)));
            }
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
            if (animeRun && !animeSrFailed && lastFailed == engine::FailedBackend::Sr) {   // the anime upscaler did not start: again without it
                animeSrFailed = true;
                veyra::log::warn("pushcore", std::format("anime upscaler {} did not start ({}): RTX VSR / FSR instead", pushmpc::animeSrModelId(settings.animeSrModel), animeSr ? animeSr->error() : std::string()));
                teardownGraph();
                error.clear();
                return buildGraphOnce();
            }
#endif
            return fail(std::format("enhancement graph did not start (failed backend {})", int(graph->failedBackend())));
        }
        xessSrOn = xessSr && graph->fsrSrEnabled();
        if (xessSr && !graph->fsrSrEnabled()) {
            // XeSS SR did not start on this GPU (no runtime, no preset for this scale, a driver refusal): FSR in its place
            veyra::log::warn("pushcore", "XeSS SR did not start (see xess-sr): FSR upscaling instead");
            srXessFailed = true;
            graph->shutdown(); graph.reset();
            return buildGraphOnce();
        }
        graph->recordGpuTimings();
        // RTX 30: a Transfusion graph that started has patched this process: it keeps Transfusion from here on
        if (routeGraph == pmu::DlssgRoute::Transfusion && fg && graph->fgEnabled()) gDlssgLatch.store(int(pmu::DlssgRoute::Transfusion));
        if (fg && !graph->fgEnabled() && !xefgRoute) {
            lastFailed = engine::FailedBackend::Fg;
            lastRouteFailed = routeGraph;
            dlssgFailed("DLSS-G did not start");
            if (helixFgGraph) testRecord(helixFgTest, false, "HelixSR frame generation did not start");
            if (dmlVfgGraph) testRecord(dmlVfgTest, false, "DirectML VFG did not start");
            return fail("frame generation did not start");
        }
        if (xefgRoute) {
            // G10: XeFG on the headless swap chain at the output size, on the graph's queue
            if (!graph->xessEnabled()) { lastFailed = engine::FailedBackend::Fg; return fail("the graph did not start in XeSS present-sink mode"); }
            pushmpc::xess::XefgConfig xc;
            xc.device = ctx.device(); xc.queue = ring.queue(); xc.d3d11 = d11_1.Get();
            xc.width = graph->workWidth(); xc.height = graph->workHeight(); xc.format = graph->outputFormat(); xc.hdr10 = graph->hdr10Output();
            xc.multiplier = multiplier;
            xefg = std::make_unique<pushmpc::xess::XefgStage>();
            std::string why;
            if (!xefg->init(xc, why)) { xefg.reset(); lastFailed = engine::FailedBackend::Fg; return fail("XeFG did not start: " + why); }
            if (!initXefgGuard()) veyra::log::warn("pushcore", "XeFG: the cut guard did not start (no hold on cuts; XeFG's own scene-change detection stays)");
        }
        if (haveSettings && settings.activeArea[2] > settings.activeArea[0] && settings.activeArea[3] > settings.activeArea[1])
            graph->setCutGuardActiveArea(settings.activeArea[0], settings.activeArea[1], settings.activeArea[2], settings.activeArea[3]);
        graph->setCutGuardSameShot(cutGuardSameShot());
        if (fg && graph->cutGuardActive())
            veyra::log::info("pushcore", cutGuardSameShot() ? "cut guard: a brightness step inside the same shot (flash, lightning) is interpolated, not cut (Flash protection off)"
                                                           : "cut guard: brightness steps decided by the cut rules alone (Flash protection On)");
        cutGuardOn = fg && graph->cutGuardActive();
        // Intel VPL frame interpolation after the graph (its frames at the graph's output size and format); not starting
        // is a frame generation failure: the fallback chain moves on (VPL -> PushFlow -> FSR FG)
        vplOn = false;
        if (vplWanted) {
            std::string why;
            const double fps = stream.fpsNum > 0 && stream.fpsDen > 0 ? double(stream.fpsNum) / stream.fpsDen : 24.0;
            if (pmu::ReadUnlockMode(pmu::Unlock::VplFi) == pmu::UnlockMode::Off) why = "switched off (PUSHMPC_DISABLE_VPLFI / Unlocks VplFi = 0)";
            else if (vpl.setCutGuardSameShot(cutGuardSameShot()), ensureBridge(why) && vpl.init(bridge, ctx.device(), ring.queue(), d11_1.Get(), fence11.Get(), fence12.Get(), graph->workWidth(), graph->workHeight(),
                                                   graph->outputFormat(), vplWant, fps, !haveSettings || settings.cutGuard != 0, why)) {
                vplOn = true;
                multiplier = vpl.multiplier();
                cutGuardOn = vpl.cutGuardActive();
                veyra::log::info("pushcore", "frame generation: " + vpl.describe());
            }
            if (!vplOn) { lastFailed = engine::FailedBackend::Fg; return fail("Intel VPL frame interpolation did not start: " + why); }
        }
        descMult = multText();
        description = std::format(
            "source {}x{} {}{} -> output {}x{} {}; SR {} (videoSrQuality {}); FG {} {} {} (quality/tier {}, async {}, cut guard {}); NR {}; egress {}; GPU family {}",
            stream.width, stream.height, stream.format == PUSHCORE_INPUT_P010 ? "P010" : "NV12",
            !gd.hdrInput ? "" : stream.transfer == AVCOL_TRC_ARIB_STD_B67 ? " HLG" : " PQ",
            graph->workWidth(), graph->workHeight(),
            graph->hdr10Output() ? "HDR10 (PQ BT.2020)" : gd.hdrInput ? "SDR (PushFPS BT.2390 tone map)" : "SDR",
            graph->srEnabled() ? "on" : "off", gd.videoSrQuality, fg ? "on" : "off",
            engine::frameGenerationBackendName(options.settings.frameGenerationBackend), descMult, gd.vfgQuality,
            gd.vfgAsyncSubmission ? 1 : 0, fg ? (cutGuardOn ? "on" : "off") : "-", graph->nrEnabled() ? "on" : "off",
            gd.shareableOutputs ? "direct (shared graph pool)" : "copy ring", family);
        if (ivsrOn) description += "; " + ivsrNote;
        if (vplOn) description += "; " + vpl.describe();
        if (zludaRun) description += std::format("; upscaler RTX VSR through ZLUDA ({})", graph->externalSrActive() ? "worker running" : "not active");
        // route C: the refusal ladder's last step (8-bit NGX VSR refused, no Video Effects) resizes plainly; say so, not RTX VSR
        srPlain.store(graph->pushMpcSrPlain(), std::memory_order_relaxed);
        if (graph->pushMpcSrPlain()) description += "; upscaler plain resize (RTX VSR refused 8-bit textures, Video Effects unavailable)";
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
        if (animeRun) description += std::format("; upscaler {} ({})", animeSr->name(), graph->externalSrActive() ? animeSr->describe() : std::string("not active"));
#endif
        veyra::log::info("pushcore", std::format("graph ready in {:.0f} ms: {}", msSince(t), description));
        const int er = buildEgress();
        // P44: initHold before initRepair: holdRepairWanted() reads holdOn, which only initHold sets for this graph (before,
        // initRepair read the graph before's value: a cold open ran the source repair in Camera only, a warm reload did not)
        if (er == PUSHCORE_OK) { initHoldModes(); initHold(); initRepair(); }
        return er;
    }

    // P55 (the user's decision 2026-12-03, "interpolate onsets too"): while Flash protection is not On (holdFlags without
    // PUSHCORE_HOLD_TRANSIENTS), the cut guard does not cut a brightness step inside the same shot (VfgShotChange.hlsl rule
    // 8: the jump into a flash, lightning or a muzzle flash is interpolated like the rest of the shot). With Flash protection
    // On the guard decides exactly as before and the flash hold holds the flash.
    bool cutGuardSameShot() const { return !haveSettings || (settings.holdFlags & PUSHCORE_HOLD_TRANSIENTS) == 0; }
    // G10: pushcore's own cut guard for the XeFG route (the graph's guard does not run in present-sink mode): every real
    // frame handed to XeFG is copied (xreal ring) and tested against the one before; a cut pair's generated frames are then
    // replaced on the GPU by the pair's real frames (predicated copies), as the guard does for every other method.
    bool initXefgGuard() {
        xguard.reset();
        for (auto& r : xreal) r.Reset();
        for (auto& s : xrealSeq) s = 0;
        xguardSeq[0] = xguardSeq[1] = 0;
        if (haveSettings && settings.cutGuard == 0) return true;   // switched off: no guard, nothing to warn about
        auto g = std::make_unique<veyra::pipeline::CutGuard>();
        if (!g->initialize(ctx.device(), graph->workWidth(), graph->workHeight(), graph->outputFormat(), true, "xefg")) return false;
        g->setSameShot(cutGuardSameShot());
        if (haveSettings && settings.activeArea[2] > settings.activeArea[0] && settings.activeArea[3] > settings.activeArea[1])
            g->setActiveArea(settings.activeArea[0], settings.activeArea[1], settings.activeArea[2], settings.activeArea[3]);
        for (auto& r : xreal) {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = graph->workWidth(); td.Height = graph->workHeight();
            td.DepthOrArraySize = 1; td.MipLevels = 1; td.Format = graph->outputFormat(); td.SampleDesc.Count = 1;
            if (FAILED(ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)))) return false;
        }
        for (auto& a : xalloc) if (!a && FAILED(ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) return false;
        if (!xlist) {
            if (FAILED(ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, xalloc[0].Get(), nullptr, IID_PPV_ARGS(&xlist)))) return false;
            xlist->Close();
        }
        xguard = std::move(g);
        return true;
    }
    // nullptr: the allocator's last list may still run (allocatorFree) or the reset failed; the caller fails the call
    ID3D12GraphicsCommandList* xBegin() {
        const uint32_t a = xnext++ % kXLists;
        if (!allocatorFree(xallocValue[a], "XeFG route list")) return nullptr;
        if (FAILED(xalloc[a]->Reset()) || FAILED(xlist->Reset(xalloc[a].Get(), nullptr))) return nullptr;
        return xlist.Get();
    }
    void xEnd() {
        xlist->Close();
        ID3D12CommandList* lists[] = {xlist.Get()};
        ring.queue()->ExecuteCommandLists(1, lists);
        ring.queue()->Signal(fence12.Get(), ++value12);
        xallocValue[(xnext - 1) % kXLists] = value12;
    }
    static void xBarrier(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER br{}; br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; br.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
        l->ResourceBarrier(1, &br);
    }

    // G10: one source frame on the XeFG route: the graph's real frame (and its motion) to XeFG; the graph lease goes as soon
    // as the copies are queued (same queue, in order)
    int submitXefg(Batch& b, bool reset) {
        using namespace veyra::pipeline;
        if (b.out.batch.count < 1) return fail("XeFG route: the graph made no real frame");
        for (int spin = 0; !graph->resolveFrame(b.out, 0) && spin < 2000; ++spin) Sleep(0);
        auto& f = b.out.batch.frames[0];
        if (!f.lease || !f.lease->texture) return fail("XeFG route: no real frame texture");
        ID3D12Resource* real = f.lease->texture.Get();
        const uint32_t parity = f.lease->slot;
        const uint64_t seq = ++xseq;
        // the motion PushFPS's XeSS presenter gives XeFG, with its reset rule (no valid motion, or not from the frame before)
        const bool motionOk = graph->presentMotionValid(parity) && graph->motionPreviousSource(parity) == xlastGraphSource;
        xlastGraphSource = f.identity.sourceFrameId ? f.identity.sourceFrameId : xlastGraphSource;
        const bool xreset = reset || !motionOk || xlastPts == INT64_MIN;
        if (xguard) {
            auto* l = xBegin();
            if (!l) return fail("XeFG route: the copy list could not be reset");
            ID3D12Resource* copy = xreal[seq % kXReal].Get();
            xBarrier(l, real, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xBarrier(l, copy, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyResource(copy, real);
            xBarrier(l, real, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            xBarrier(l, copy, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xguard->captureAndTest(l, copy, unsigned(seq & 1), !xreset);
            xBarrier(l, copy, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            xEnd();
            xguard->submitted(fence12.Get(), value12);
            xrealSeq[seq % kXReal] = seq; xguardSeq[seq & 1] = seq;
        }
        const float frameMs = xlastPts != INT64_MIN && b.realPts > xlastPts ? float(double(b.realPts - xlastPts) / 10000.0) : 0.0f;
        std::string why;
        if (!xefg->submit(real, graph->presentMotion(parity), xreset, xreset ? 0.0f : frameMs, b.realPts, seq, why)) return fail("XeFG: " + why);
        xlastPts = b.realPts;
        xsource[seq % kXSource] = b.sourceIndex;
        f.lease.reset();   // the copies into XeFG's back buffer and the guard's ring are queued before any later graph work
        return PUSHCORE_OK;
    }
    static constexpr uint32_t kXSource = 64;
    uint64_t xsource[kXSource]{};   // XeFG sequence -> pushcore source index

    // G10: the XeFG route's outputs: what XeFG presented (captured by the shim), with the guard's hold on cut pairs, made
    // ready for D3D11 on fence12 (one Wait + Signal on the graph queue per poll)
    int pollXefg(PushCoreFrame* frames, uint32_t capacity, uint32_t& count) {
        std::vector<pushmpc::xess::XefgStage::Output> outs;
        pushmpc::xess::XefgStage::Output o;
        while (count + outs.size() < capacity && xefg->take(o)) {
            if (o.dropped) { ++st.skippedGenerated; continue; }
            outs.push_back(o);
        }
        if (outs.empty()) return PUSHCORE_OK;
        uint64_t waitV = 0; ID3D12Fence* waitF = nullptr;
        for (const auto& x : outs) if (x.fenceValue > waitV) { waitV = x.fenceValue; waitF = x.fence; }
        if (waitF) ring.queue()->Wait(waitF, waitV);
        bool any = false;
        ID3D12GraphicsCommandList* l = nullptr;
        for (const auto& x : outs) {
            if (!x.generated || !xguard) continue;
            const uint64_t k = x.sourceIndex;   // the pair (k-1, k)
            ID3D12Resource* a = xreal[(k - 1) % kXReal].Get();
            ID3D12Resource* bb = xreal[k % kXReal].Get();
            if (k < 2 || xrealSeq[(k - 1) % kXReal] != k - 1 || xrealSeq[k % kXReal] != k || xguardSeq[k & 1] != k) { ++xholdsSkipped; continue; }
            if (!l && !(l = xBegin())) return fail("XeFG route: the hold list could not be reset");
            xBarrier(l, x.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            xBarrier(l, a, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xBarrier(l, bb, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            xguard->holdOnCut(l, x.resource, a, unsigned(k & 1), bb, 2 * x.subframe > x.groupSize);
            xBarrier(l, x.resource, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            xBarrier(l, a, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            xBarrier(l, bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            ++xholds; any = true;
        }
        if (any) xEnd();
        else if (hrFail(ring.queue()->Signal(fence12.Get(), ++value12), "D3D12 Signal(XeFG outputs)")) return PUSHCORE_ERROR;
        for (const auto& x : outs) {
            PushCoreFrame& f = frames[count];
            f = {};
            f.texture = x.texture;
            f.readyFence = fence12in11.Get();
            f.readyValue = value12;
            f.kind = x.generated ? PUSHCORE_FRAME_GENERATED : PUSHCORE_FRAME_REAL;
            f.pts100ns = x.pts100ns;
            f.sourceIndex = xsource[x.sourceIndex % kXSource];
            f.subframe = x.subframe;
            f.width = graph->workWidth(); f.height = graph->workHeight();
            Lease le; le.kind = f.kind; le.xefgSlot = int(x.slot);
            f.lease = nextLease++;
            leases.emplace(f.lease, std::move(le));
            ++count; ++st.outputs;
            if (x.generated) ++st.generated; else ++st.real;
        }
        return PUSHCORE_OK;
    }

    // AMD FRC's AMF runtime needs the system's d3dcompiler_47.dll: an old copy (Qt's in Veyra's folder; MPC-HC ships its
    // own D3DCompiler_47.dll too) made its Init fail (result 18). Loaded here by full path from System32 before AMF
    // starts; when another copy is already in the process, AMF may still get that one (logged; untested on AMD here).
    void preferSystemD3dCompiler() {
        HMODULE loaded = GetModuleHandleW(L"d3dcompiler_47.dll");
        wchar_t path[MAX_PATH]{};
        if (loaded) GetModuleFileNameW(loaded, path, MAX_PATH);
        const std::filesystem::path sys = system32() / L"d3dcompiler_47.dll";
        if (loaded && _wcsicmp(path, sys.c_str()) != 0)
            veyra::log::warn("amd-frc", "d3dcompiler_47.dll already loaded from " + narrow(path) + ": loading System32's too; AMF may use the first one");
        if (!LoadLibraryExW(sys.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
            veyra::log::warn("amd-frc", std::format("System32 d3dcompiler_47.dll did not load (error {})", GetLastError()));
        else veyra::log::info("amd-frc", "d3dcompiler_47.dll from System32 loaded before AMF");
    }
    // VideoPresenter::applyHdrMetadata: the HDR10 metadata hint goes out only when the user's PushFPS setting asks for
    // it (off by default: PushFPS then clears the swap chain's metadata) and the output is HDR10.
    void resolveHdrHint() {
        using namespace veyra::engine;
        HdrCurveSettings curve; HdrMetadataSettings meta;
        resolveHdrTuning(gd.hdrCurve, gd.hdrMetadata, curve, meta);
        hdrCurveOn = gd.hdrOutput && curve.enabled;
        const bool hdr10 = gd.hdrOutput && (gd.enableFg || gd.hdrOutputMode == HdrOutputMode::Hdr10);
        const bool forced = meta.masteringPeakNits || meta.maxCllNits || meta.maxFallNits;
        hdrHint = meta.enabled && hdr10 && (gd.hdrInput || forced);
        hdrMeta = {};
        if (!hdrHint) return;
        HdrSourceMetadata src;
        src.observe(1, gd.hdrInput, stream.masteringPeakNits, stream.maxCllNits, stream.maxFallNits);
        auto light = resolveHdrMetadataLuminance(meta, src);
        if (curve.enabled && curve.peakCapNits) { light.cll = std::min(light.cll, curve.peakCapNits); light.fall = std::min(light.fall, light.cll); }
        hdrMeta.RedPrimary[0] = 35400; hdrMeta.RedPrimary[1] = 14600;     // BT.2020 + D65, as PushFPS sends them
        hdrMeta.GreenPrimary[0] = 8500; hdrMeta.GreenPrimary[1] = 39850;
        hdrMeta.BluePrimary[0] = 6550; hdrMeta.BluePrimary[1] = 2300;
        hdrMeta.WhitePoint[0] = 15635; hdrMeta.WhitePoint[1] = 16450;
        hdrMeta.MaxMasteringLuminance = light.peak; hdrMeta.MinMasteringLuminance = light.minX10000;
        hdrMeta.MaxContentLightLevel = uint16_t(light.cll); hdrMeta.MaxFrameAverageLightLevel = uint16_t(light.fall);
    }

    int buildEgress() {
        opened.clear(); outSlots.clear(); outNext = 0;
        egressMode = gd.shareableOutputs ? PUSHCORE_EGRESS_DIRECT : PUSHCORE_EGRESS_COPY;
        if (xessSrOn) description += std::format("; upscaler {} (Intel XeSS SR)", graph->fsrSrProviderVersion());
        if (xefg) {   // XeFG route: XefgStage's captured outputs are the egress (shared textures, one copy each)
            cutGuardOn = xguard != nullptr;
            description += std::format("; {} on a headless swap chain, cut guard {}", xefg->description(), xguard ? "on (hold on cuts)" : "off");
            veyra::log::info("pushcore", std::format("egress: XeFG's {} captured output textures; {}", xefg->slotCount(), description));
            return PUSHCORE_OK;
        }
        if (egressMode == PUSHCORE_EGRESS_DIRECT) {
            // Open the whole pool now so the hot path never creates handles.
            std::vector<ID3D12Resource*> pool{graph->videoFrameResource(0), graph->videoFrameResource(1)};
            for (uint32_t i = 0; i < veyra::pipeline::kGeneratedPoolSlots; ++i) pool.push_back(graph->generatedFrameResource(i));
            for (auto* r : pool)
                if (r && r->GetDesc().Width == graph->workWidth() && r->GetDesc().Height == graph->workHeight() && !openDirect(r))
                    return PUSHCORE_ERROR;
            veyra::log::info("pushcore", std::format("egress direct: {} graph output textures opened in D3D11", opened.size()));
            return PUSHCORE_OK;
        }
        const uint32_t count = 2 * graphMultiplier + 2;
        outSlots.resize(count);
        for (auto& slot : outSlots) {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            td.Width = graph->workWidth(); td.Height = graph->workHeight(); td.DepthOrArraySize = 1; td.MipLevels = 1;
            td.Format = graph->outputFormat(); td.SampleDesc.Count = 1;
            td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;   // D3D11 refuses to open it otherwise
            if (hrFail(ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &td, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                             IID_PPV_ARGS(&slot.res)), "egress ring texture")) return PUSHCORE_ERROR;
            HANDLE h = nullptr;
            if (hrFail(ctx.device()->CreateSharedHandle(slot.res.Get(), nullptr, GENERIC_ALL, nullptr, &h), "egress ring handle")) return PUSHCORE_ERROR;
            const HRESULT hr = d11_1->OpenSharedResource1(h, IID_PPV_ARGS(&slot.tex));
            CloseHandle(h);
            if (hrFail(hr, "D3D11 OpenSharedResource1(egress ring)")) return PUSHCORE_ERROR;
        }
        if (!copyList) {
            for (auto& a : copyAlloc)
                if (hrFail(ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)), "copy allocator")) return PUSHCORE_ERROR;
            if (hrFail(ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, copyAlloc[0].Get(), nullptr, IID_PPV_ARGS(&copyList)), "copy list"))
                return PUSHCORE_ERROR;
            copyList->Close();
        }
        veyra::log::info("pushcore", std::format("egress copy ring: {} shared textures", count));
        return PUSHCORE_OK;
    }

    bool openDirect(ID3D12Resource* r) {
        if (opened.count(r)) return true;
        HANDLE h = nullptr;
        HRESULT hr = ctx.device()->CreateSharedHandle(r, nullptr, GENERIC_ALL, nullptr, &h);
        if (hrFail(hr, "D3D12 CreateSharedHandle(graph output)")) return false;
        ComPtr<ID3D11Texture2D> t;
        hr = d11_1->OpenSharedResource1(h, IID_PPV_ARGS(&t));
        CloseHandle(h);
        if (hrFail(hr, "D3D11 OpenSharedResource1(graph output)")) return false;
        opened.emplace(r, std::move(t));
        return true;
    }

    // ------------------------------------------------------------------------------------------
    // Re-timing: a source frame is taken while pushcore's own queue (frames waiting for their test result, for the next
    // distinct frame, or for the graph) has room and the ingress slot is not one of them; the graph is fed from the
    // queue (pumpHeld). Without it: the graph's own slot rule, as before.
    // ---- the drain before a reload (pushcore_drain; HeldFrames.h DrainGate) ----
    pushmpc::held::DrainGate drainGate;
    Clock::time_point drainStart{};
    uint64_t drainFrom = 0;
    // what a reload would drop: the outputs not handed out yet (PushCoreStats.pendingFrames)
    uint64_t pendingOut() const {
        uint64_t pending = 0;
        for (const auto& b : batches) pending += b.out.batch.count - b.next;
        if (xefg) pending += xefg->pending();   // G10: what XeFG still owes (presented by its own thread)
        return pending + queuedFrames() + (gmHeld.on ? 1u : 0u);   // + the source frames pushcore still holds for re-timing (+ P418's held test frame)
    }
    int drain(bool on) {
        using A = pushmpc::held::DrainGate::Answer;
        if (!graph) return fail("not open");
        if (!on) {
            if (drainGate.On()) veyra::log::info("pushcore", std::format("drain: ended without a reload after {:.0f} ms (source frames are taken again)", msSince(drainStart)));
            drainGate.End();
            return PUSHCORE_OK;
        }
        if (!drainGate.On()) {
            drainGate.Start(); drainStart = Clock::now(); drainFrom = pendingOut();
            veyra::log::info("pushcore", std::format("drain: {} source frame(s) queued and {} output(s) to hand out go out first; no new source frame until the reload",
                queuedFrames(), drainFrom - std::min<uint64_t>(drainFrom, queuedFrames())));
        }
        (void)gmHeldHandOn("drain", false);   // P423 TEST ONLY: the seamless swap's drain takes the held frame along (pendingOut counts it)
        // the queued frames go to the graph as they are (the graph takes them as its slots free; the polls go on with it)
        if (queuedFrames()) { PumpSiteScope site(pumpSite, kSiteDrain); const int r = pumpHeld(true); if (r != PUSHCORE_OK) return r; }
        const A a = drainGate.Step(pendingOut());
        if (a == A::Done && drainFrom) { veyra::log::info("pushcore", std::format("drain: done in {:.0f} ms ({} frame(s) out)", msSince(drainStart), drainFrom)); drainFrom = 0; }
        return a == A::Busy ? PUSHCORE_BUSY : PUSHCORE_OK;
    }

    bool canSubmit() {
        if (!graph) return false;
        if (drainGate.HoldsSubmits()) return false;   // draining before a reload: nothing new goes in
        if (pumpError != PUSHCORE_OK) return true;   // submit reports it
        if (!queueOn()) {
            if (queuedFrames() && (pumpError = pumpHeld(true)) != PUSHCORE_OK) return true;   // the queue switched off: the queue first
            return queuedFrames() == 0 && graph->nextFrameSlotAvailable() && (!xefg || xefg->canSubmit());
        }
        { PumpSiteScope site(pumpSite, kSiteCanSubmit); const bool dl = pumpFinal(); if ((pumpError = pumpHeld(dl, false, dl)) != PUSHCORE_OK) return true; }   // P351: the deadline alone
        // the pump may have disarmed the route (routeFeed): this frame then takes submit's direct path, so the graph's
        // slot rule applies, as in the !queueOn() branch above (P147: Q1X "slot=0 still leased" crash)
        if (!queueOn()) {
            const bool ok = queuedFrames() == 0 && graph->nextFrameSlotAvailable() && (!xefg || xefg->canSubmit());
            // P181 evidence (no behaviour change; queuedFrames, nextFrameSlotAvailable and slotQueued are const reads): the
            // window the fix closes was reached; refused = the slot rule (queue or graph slot) said no, oldYes = the armed
            // answer before the fix would have let the frame in (the xefg term is common to both answers)
            ++canSubmitQueueOff;
            if (queuedFrames() != 0 || !graph->nextFrameSlotAvailable()) {
                ++canSubmitQueueOffRefused;
                if (queuedFrames() < kMaxQueued && !slotQueued(uint32_t(inIndex % kIngressSlots))) ++canSubmitQueueOffOldYes;
                if (canSubmitQueueOffRefused <= 3)
                    veyra::log::info("pushcore", std::format("canSubmit: its own pump switched the queue off and the slot rule refused ({} frame(s) queued, graph slot {}): not ready, the host retries (count {}, {} the answer before the fix let in)",
                        queuedFrames(), graph->nextFrameSlotAvailable() ? "free" : "busy", canSubmitQueueOffRefused, canSubmitQueueOffOldYes));
            }
            return ok;
        }
        // the flash test alone (route not armed) holds at most its look-ahead + the frame being tested + the new one
        const size_t cap = transientOnly() ? size_t(pushmpc::held::kTransientLookahead) + 3 : kMaxQueued;
        if (gmQHeldN()) {   // P686g (decision 2): the q held frame counts toward the cap (11 + 1 held) and its slot is not the next one
            const uint32_t next = uint32_t(inIndex % kIngressSlots);
            const bool base = !slotQueued(next) && (!xefg || xefg->canSubmit());
            const bool ok = base && queuedFrames() + 1 < cap && next != gmHeld.slot;
            if (!ok && base && queuedFrames() < cap) ++gmQHeldRefused;   // the answer without the held frame would have let it in
            return ok;
        }
        return queuedFrames() < cap && !slotQueued(uint32_t(inIndex % kIngressSlots)) && (!xefg || xefg->canSubmit());   // the ring (17) keeps d0 alive behind the queue
    }

    bool ensureIngress(ID3D11Texture2D* src) {
        D3D11_TEXTURE2D_DESC sd{};
        src->GetDesc(&sd);
        const DXGI_FORMAT want = stream.format == PUSHCORE_INPUT_P010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        if (sd.Format != want && !(want == DXGI_FORMAT_P010 && sd.Format == DXGI_FORMAT_P016)) {
            fail(std::format("input texture format {} does not match the stream", int(sd.Format)));
            return false;
        }
        // Route B: the ring holds the video processor's output (the SR target size), whatever the decoder's surface size
        const UINT wantW = qvsr.active() ? qvsr.outWidth() : sd.Width, wantH = qvsr.active() ? qvsr.outHeight() : sd.Height;
        if (wantW == inW && wantH == inH && sd.Format == inFormat && inSlots[0].tex) return true;
        if (inSlots[0].tex) ring.drainQueue();
        for (auto& slot : inSlots) {
            if (slot.tex) qvsr.forget(slot.tex.Get());
            slot = {};
            D3D11_TEXTURE2D_DESC d{};
            d.Width = wantW; d.Height = wantH; d.MipLevels = 1; d.ArraySize = 1;
            d.Format = sd.Format == DXGI_FORMAT_P016 ? DXGI_FORMAT_P010 : sd.Format;
            d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (qvsr.active() ? D3D11_BIND_RENDER_TARGET : 0u);   // the processor's output view
            d.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
            if (hrFail(d11->CreateTexture2D(&d, nullptr, &slot.tex), "ingress ring texture")) return false;
            ComPtr<IDXGIResource1> dr; HANDLE h = nullptr;
            HRESULT hr = slot.tex.As(&dr);
            if (SUCCEEDED(hr)) hr = dr->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &h);
            if (hrFail(hr, "ingress ring handle")) return false;
            hr = ctx.device()->OpenSharedHandle(h, IID_PPV_ARGS(&slot.res));
            CloseHandle(h);
            if (hrFail(hr, "D3D12 OpenSharedHandle(ingress ring)")) return false;
        }
        inW = wantW; inH = wantH; inFormat = sd.Format;
        veyra::log::info("pushcore", std::format("ingress ring: {} shared textures {}x{} format {} (source mips {} array {})",
                                                 kIngressSlots, inW, inH, int(inFormat), sd.MipLevels, sd.ArraySize));
        return true;
    }


    // FG admission (M2b). The renderer decides the level from what it observes at the presenter (generated frames
    // presented late) and passes it with each submit: 0 = the full group, 1 = the 2X midpoint only (PushFPS's
    // "reduced group": a presentable midpoint instead of a whole-group hole, history kept), 2 = no generated frame
    // (history kept; for VFG PushFPS turns a budget Seed into exactly this Skip). A predictive version after
    // EngineController::admitFg (deadline vs predicted GPU cost) was tried first: its cost predictions were too
    // pessimistic under other GPU load and halved the rate at 1.0x where nothing would have been late; measured in the release tests.
    // The measured stage costs are still collected and logged ("fg-admission") for diagnosis.
    Clock::time_point lastAdmitLog{};
    struct AdmitContext { bool clock = false; int32_t level = 0; double queuedMs = 0; };
    AdmitContext admitCtx;
    veyra::pipeline::EnhanceGraph::FgDecision admit(const veyra::pipeline::FrameBatch& batch, bool warmingHistory) {
        using D = veyra::pipeline::EnhanceGraph::FgDecision;
        if (Clock::now() - lastAdmitLog > std::chrono::seconds(10)) {
            lastAdmitLog = Clock::now();
            veyra::log::info("fg-admission", std::format("source={} level={} queuedMs={:.1f} measured GPU per pair (p75, last 20 s): full {:.1f} ms (n={}), midpoint-only {:.1f} ms (n={}); pairs full {} reduced {} none {}",
                batch.identity.sourceFrameId, admitCtx.level, admitCtx.queuedMs, costFull.q75(), costFull.size(), costReduced.q75(), costReduced.size(),
                st.fgFull, st.fgReduced, st.fgSkipped));
        }
        // levels 0..2 as before (VfgFastModel.h AdmitLevel, checked equal in held_test); level 3 (only with fastAsked) runs
        // the pair on the fast model, never a step-down
        switch (pmvfgfast::AdmitLevel(warming && warmReduced, admitCtx.clock, warmingHistory, int(multiplier), admitCtx.level, fastLive())) {
        case pmvfgfast::Admit::Evaluate: return D::Evaluate;
        case pmvfgfast::Admit::Reduced: return D::Reduced;
        case pmvfgfast::Admit::FastForBudget: return D::FastForBudget;
        case pmvfgfast::Admit::Skip: break;
        }
        return D::Skip;
    }

    void collectTimings() {
        if (!graph) return;
        cutsSeen.store(cutBase + graph->cutGuardCuts() + (vplOn ? vpl.cuts() : 0), std::memory_order_relaxed);
        if (ivsrOn) for (double v : ivsr.takeTimings()) { if (ivsrMs.size() < 64) ivsrMs.push_back(v); }
        if (zludaSr && !zludaFailed && graph->externalSrLost()) {
            // G11: the ZLUDA worker stopped mid-stream: the graph resizes plainly from that frame on (never a black frame);
            // the next rebuild (any settings change, applySettingsLive below) runs FSR
            zludaFailed = true;
            veyra::log::warn("pushcore", "RTX VSR through ZLUDA stopped (" + zludaSr->error() + "): FSR from the next graph rebuild");
        }
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
        if (animeSr && !animeSrFailed && graph->externalSrLost()) {
            // the anime upscaler stopped mid-stream: plain resize from that frame on, RTX VSR / FSR from the next rebuild
            animeSrFailed = true;
            veyra::log::warn("pushcore", std::format("anime upscaler {} stopped ({}): RTX VSR / FSR from the next graph rebuild", animeSr->name(), animeSr->error()));
        }
#endif
        cutsSeen.store(cutBase + graph->cutGuardCuts() + (vplOn ? vpl.cuts() : 0), std::memory_order_relaxed);   // P525: keeps the VPL route's cuts (the store above)
        for (const auto& t : graph->takeGpuTimings()) {
            using veyra::diagnostics::GpuStage;
            // round 15a: a pair given to the graph before a live multiplier change was made at the old multiplier: its
            // timing is not this multiplier's (the cost windows, the stage block and the hosts' learned costs)
            if (t.identity.sourceFrameId <= liveTimingsUpTo) { decisionOf.erase(t.identity.sourceFrameId); gapOf.erase(t.identity.sourceFrameId); continue; }
            auto ms = [&](GpuStage s) { const auto& g = t.gpu[size_t(s)]; return g.state == veyra::diagnostics::SampleState::Measured && g.milliseconds ? *g.milliseconds : -1.0; };
            PushCoreGpuTiming p{};
            p.sourceFrameId = t.identity.sourceFrameId;
            p.colorMs = ms(GpuStage::Color); p.srMs = ms(GpuStage::Sr); p.fgBatchMs = ms(GpuStage::FgBatch); p.fg1Ms = ms(GpuStage::Fg1);
            p.graphMs = veyra::diagnostics::graphExecutionSpanMs(t).value_or(-1.0);
            p.nrMs = ms(GpuStage::Nr);
            if (p.nrMs < 0) {
                double sum = -1;
                for (GpuStage l : {GpuStage::NrLayer0, GpuStage::NrLayer1, GpuStage::NrLayer2, GpuStage::NrLayer3})
                    if (const double v = ms(l); v >= 0) sum = (sum < 0 ? 0 : sum) + v;
                p.nrMs = sum;
            }
            p.videoHdrMs = ms(GpuStage::VideoHdr);
            // the stages outside the graph: Intel VSR (bridge timestamps) as the upscaler, Intel VPL as the frame generation
            if (ivsrOn && p.srMs < 0 && !ivsrMs.empty()) { p.srMs = ivsrMs.front(); ivsrMs.pop_front(); }
            if (vplOn && p.fgBatchMs < 0 && !vplMs.empty()) { p.fgBatchMs = vplMs.front(); p.fg1Ms = p.fgBatchMs; vplMs.pop_front(); }
            if (auto c = decisionOf.find(p.sourceFrameId); c != decisionOf.end() && (c->second == 4 || (c->second == 3 && p.fgBatchMs > 0))) {
                // P71 (cold_groups.h): the reset pair's seed group and the groups right after it (a seek, a reload, the
                // first frame) ran cold: not the stream's cost. Kept out of the cost windows, the stage block and the hosts'
                // timings (Auto's learned costs), as round 15a does for pairs made at the old multiplier.
                if (coldGroupsKept++ < 16)
                    veyra::log::info("pushcore", std::format("warm-up: {} of source frame {} after a reset: colour {:.2f}, SR {:.2f}, FG {:.2f} ms (not counted in the costs)",
                                                             c->second == 3 ? "seed group" : "frame generation group", p.sourceFrameId, p.colorMs, p.srMs, p.fgBatchMs));
                decisionOf.erase(c); gapOf.erase(p.sourceFrameId);
                continue;
            }
            // the stage block: the graph's stages of this source frame, its optical flow (the graph measures it; the
            // per-frame sample has no field for it) and what of the execution span no stage covers
            stage.pushGraph(p.colorMs, p.srMs, ms(GpuStage::Flow), p.fgBatchMs, p.fg1Ms, p.videoHdrMs, p.nrMs, p.graphMs);
            stage.pushNext({ ms(GpuStage::Fg2), ms(GpuStage::Fg3), ms(GpuStage::Fg4), ms(GpuStage::Fg5), ms(GpuStage::Fg6), ms(GpuStage::Fg7) });
            if (hlxGraph && !hlxFsrTest.recorded) {   // HLX FSR 4's self-test: the FSR upscaler measured on 240 frames
                ++hlxFsrTest.seen;
                if (p.srMs > 0 && ++hlxFsrTest.count == kPortSelfTestFrames) testRecord(hlxFsrTest, true, std::format("HLX FSR 4 upscaled {} frames", kPortSelfTestFrames));
                else if (hlxFsrTest.seen >= 2 * kPortSelfTestFrames && hlxFsrTest.count == 0) {
                    testRecord(hlxFsrTest, false, "HLX FSR 4 did not run (the FSR upscaler did not start with it)");
                    gHlxFsr4Process.store(2);   // later graphs in this process: AMD's FidelityFX DLL
                }
            }
            if (auto it = decisionOf.find(p.sourceFrameId); it != decisionOf.end()) {
                // GPU work of the frame = its measured stages (colour, VSR, the FG group). The graph's execution span
                // also contains the queue's waits (presentation release fence, VFG's CUDA hand-off) and overstated
                // the cost under load by ~15 ms, which pushed 1.0x playback into reduced groups needlessly.
                const double span = (p.colorMs > 0 ? p.colorMs : 0) + (p.srMs > 0 ? p.srMs : 0) + (p.fgBatchMs > 0 ? p.fgBatchMs : 0)
                                  + (p.nrMs > 0 ? p.nrMs : 0) + (p.videoHdrMs > 0 ? p.videoHdrMs : 0);
                // a re-timed pair spans `gap` source frames: its cost per source frame is what admission compares
                double g = 1;
                if (auto gi = gapOf.find(p.sourceFrameId); gi != gapOf.end()) { g = double(gi->second); gapOf.erase(gi); }
                if (it->second == 0 && p.fgBatchMs > 0 && routeGraph != pmu::DlssgRoute::None && multiplier >= 2 && routeSamples.size() < 8192) {
                    const double px = double(graph->workWidth()) * double(graph->workHeight());
                    if (px > 0) routeSamples.push_back(p.fgBatchMs / g / double(multiplier - 1) * (3840.0 * 2160.0 / px));
                }
                if (it->second == 0 && p.fgBatchMs > 0) { costFull.push(span / g); costFirst.push(p.fg1Ms); costFirstBatch.push(p.fgBatchMs / g); }
                else if (it->second == 1 && p.fgBatchMs > 0) costReduced.push(span / g);
                else if (it->second == 5 && p.fgBatchMs > 0) costFast.push(span / g);   // P477: never in costFull
                decisionOf.erase(it);
            }
            while (decisionOf.size() > 256) decisionOf.erase(decisionOf.begin());
            while (gapOf.size() > 256) gapOf.erase(gapOf.begin());
            if (timings.size() >= 16384) timings.pop_front();
            timings.push_back(p);
        }
        if (stageLogOn) {   // PUSHMPC_STAGE_TIMING=1 (the cost study): the stage block as a log line every 5 s
            const auto now = Clock::now();
            if (now >= stageLogNext) { if (stageLogNext != Clock::time_point{}) stageLog("every 5 s"); stageLogNext = now + std::chrono::seconds(5); }
        }
    }

    // P671g TEST ONLY (knob on): every BUSY answer of submit with its site (1 canSubmit no, 2 direct-path slot guard, 3 hold-off waits
    // for the graph slot, 4 hold-off at the route switch, 5 other hold-off); knob off: ++st.busy and BUSY, as before
    int busyAt(int site, int64_t pts) {
        ++st.busy;
        if (grainMergeTest()) {
            ++gmBusySite[site];
            const auto now = Clock::now(); if (pts != gmBusyPts) { gmBusyPts = pts; gmBusyT0 = now; }
            veyra::log::info("pushcore", std::format("TEST ONLY busy: site {} pts {} (submitted {}), queueOn {}, held {} (pts {}), slot free {}, queued {}, {:.3f} ms since the first BUSY of this pts",
                site, pts, st.submitted, queueOn(), gmHeld.on, gmHeld.pts, graph && graph->nextFrameSlotAvailable(), queuedFrames(), std::chrono::duration<double, std::milli>(now - gmBusyT0).count()));
        }
        return PUSHCORE_BUSY;
    }
    int submit(ID3D11Texture2D* src, uint32_t slice, int64_t pts, uint32_t submitFlags, const PushCoreSubmitTiming* timing = nullptr) {
        if (!gmTsWatch) return submitImpl(src, slice, pts, submitFlags, timing);   // P537 TEST ONLY wrapper: only armed by a GPU meter feed record
        const auto e0 = Clock::now(); gmTsCap0 = gmTsCap1 = gmTsPf0 = Clock::time_point{}; const uint64_t s0 = gmSubmits;
        const int rc = submitImpl(src, slice, pts, submitFlags, timing);
        const auto e1 = Clock::now(); ++gmTsCall;
        auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        const bool cap = gmTsCap0 != Clock::time_point{} && gmTsCap1 != Clock::time_point{}, pf = gmTsPf0 != Clock::time_point{};
        veyra::log::info("pushcore", std::format("TEST ONLY submit split: call {} gm submit {} ({} after the feed record at {}): rc {}, in-call {:.3f} ms = before capture {:.3f} + capture {:.3f} + capture->processFrame {:.3f} + processFrame..return {:.3f}; outside pushcore since the previous return {:.3f} ms",
            gmTsCall, gmSubmits, gmSubmits - gmTsRec, gmTsRec, rc, ms(e0, e1), cap ? ms(e0, gmTsCap0) : -1.0, cap ? ms(gmTsCap0, gmTsCap1) : -1.0, (cap && pf) ? ms(gmTsCap1, gmTsPf0) : -1.0, pf ? ms(gmTsPf0, e1) : -1.0,
            gmTsRet != Clock::time_point{} ? ms(gmTsRet, e0) : -1.0));
        gmTsRet = e1;
        if (gmSubmits != s0 && --gmTsWatch <= 0) { gmTsWatch = 0; gmTsRet = Clock::time_point{}; }
        return rc;
    }
    int submitImpl(ID3D11Texture2D* src, uint32_t slice, int64_t pts, uint32_t submitFlags, const PushCoreSubmitTiming* timing) {
        using namespace veyra;
        if (!graph) return fail("not open");
        if (!src) return fail("no texture");
        const auto t0 = Clock::now();
        if (!canSubmit()) return busyAt(1, pts);
        if (pumpError != PUSHCORE_OK) { const int e = pumpError; pumpError = PUSHCORE_OK; return e; }
        // P151 guard: the direct path (route not armed) never sends a frame into a busy graph slot or past queued frames.
        // Checked here, before the ingest (nothing from here to the queueOn() test below changes the route), so BUSY is a
        // clean retry; it must not trigger after the canSubmit fix (counted, logged the first times)
        if (!queueOn() && (queuedFrames() || !graph->nextFrameSlotAvailable())) {
            if (++directSlotBusy <= 3) veyra::log::warn("pushcore", std::format("direct path with the graph slot busy or {} frame(s) queued: BUSY, the host retries (count {})", queuedFrames(), directSlotBusy));
            return busyAt(2, pts);
        }
        if (!ensureIngress(src)) return PUSHCORE_ERROR;
        D3D11_TEXTURE2D_DESC sd{};
        src->GetDesc(&sd);
        if (slice >= sd.ArraySize) return fail("array slice out of range");

        // P418 (TEST ONLY): hold-one-frame on the direct path (knob on, P010, no quick VSR, no held-frame test, not the warm-up)
        // P566 (N11): NV12 too. P567 (N12): with the deband wanted, merge first, then the deband: the frame goes into its slot raw, and the deband
        // runs once on the held frame (the merged centre, or the raw frame when it was not merged) with its pts before it goes out (gmDebandHeld)
        const bool gmNv12Ok = sd.Format == DXGI_FORMAT_NV12;
        const bool gmHold = grainMergeTest() && !gpuOnlyInput && !warming && (sd.Format == DXGI_FORMAT_P010 || gmNv12Ok) && !qvsr.active()   // P686g (route Q): the queue path holds too
            && !(grainMergeTest() && !warming && grainMergeNoHold() > 0 && gmNoHoldSeen++ < grainMergeNoHold());   // P637g TEST ONLY driver
        if (gmHeld.on && (!gmHold || gmHeld.q != queueOn())) {   // the conditions went off or the route switched: the held frame goes out now
            if (gmHeld.q) {   // P686g (route Q): the queue-entered held frame goes into the queue, never straight to the graph
                const bool disarm = !queueOn(), disc = (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0;
                const bool canMerge = !gpuOnlyInput && !warming && !qvsr.active() && (sd.Format == DXGI_FORMAT_P010 || gmNv12Ok);
                bool merged = false; uint64_t cv = gmHeld.copyValue;
                if (disarm && !disc && canMerge) {   // the route switch to direct: merged with this frame as its neighbour (mirror of the arm)
                    const int64_t centre = gmm.prevPts;
                    grainMergeRun(src, D3D11CalcSubresource(0, slice, sd.MipLevels), sd, pts, submitFlags, true);
                    gmSkipPts = pts;
                    if (gmm.merged && centre == gmHeld.pts) {
                        D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
                        const D3D11_BOX box{0, 0, 0, std::min(hd.Width, gmm.w) & ~1u, std::min(hd.Height, gmm.h) & ~1u, 1};
                        imm->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, gmm.shown.Get(), 0, &box);
                        gmDebandHeld();
                        if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held merge)")) return PUSHCORE_ERROR;
                        cv = value11; merged = true;
                    }
                }
                const bool sw = disarm && (canMerge || disc);
                if (sw) {
                    veyra::log::info("pushcore", std::format("TEST ONLY grain merge: hold off (route switch to direct), the held frame (pts {}) goes into the queue {}; this frame (pts {}) waits: BUSY", gmHeld.pts, merged ? "merged" : disc ? "unmerged (cut: discontinuity)" : "unmerged (cut)", pts));
                    ++(merged ? gmSwitchMerged : gmSwitchCut);
                } else
                    veyra::log::info("pushcore", std::format("TEST ONLY grain merge: hold off, the held frame (pts {}) goes into the queue unmerged; this frame (pts {}) waits: BUSY", gmHeld.pts, pts));
                if (const int r = gmQOut(merged, cv); r != PUSHCORE_OK) return r;
                if (disarm) { if (const int r = pumpHeld(true); r != PUSHCORE_OK) return r; }   // the queue is off: it drains (the held frame last)
                return busyAt(sw ? 4 : 5, pts);
            }
            // P423: one frame into the graph per submit (P151): only the held frame goes on now (slot free), this frame is
            // not ingested and the submit answers BUSY, so the host hands it again with the next submit
            if (!graph->nextFrameSlotAvailable()) return busyAt(3, pts);
            // P664g (decision 3): the route switch (the queue turned on) sends the held frame out MERGED, with this frame as its
            // neighbour; a cut (discontinuity, or the merge's own verdict) sends it as it is. Other reasons: as before (unmerged)
            if (queueOn() && !(submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) && !gpuOnlyInput && !warming && !qvsr.active() && (sd.Format == DXGI_FORMAT_P010 || gmNv12Ok)) {
                const int64_t centre = gmm.prevPts;
                grainMergeRun(src, D3D11CalcSubresource(0, slice, sd.MipLevels), sd, pts, submitFlags, true);
                gmSkipPts = pts;
                bool merged = false; uint64_t cv = gmHeld.copyValue;
                if (gmm.merged && centre == gmHeld.pts) {
                    D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
                    const D3D11_BOX box{0, 0, 0, std::min(hd.Width, gmm.w) & ~1u, std::min(hd.Height, gmm.h) & ~1u, 1};
                    imm->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, gmm.shown.Get(), 0, &box);
                    gmDebandHeld();
                    if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(held merge)")) return PUSHCORE_ERROR;
                    cv = value11; merged = true;
                }
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge: hold off (route switch), the held frame (pts {}) goes out {}; this frame (pts {}) waits: BUSY", gmHeld.pts, merged ? "merged" : "unmerged (cut)", pts));
                ++(merged ? gmSwitchMerged : gmSwitchCut);
                if (const int r = gmHeldOut(merged, cv, t0); r != PUSHCORE_OK) return r;
                return busyAt(4, pts);
            }
            // P675g: the route switch on a cut (this frame is a discontinuity): unmerged, counted as the route switch's cut (log/counters only)
            const bool gmSwitchDisc = queueOn() && (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY);
            if (gmSwitchDisc) {
                veyra::log::info("pushcore", std::format("TEST ONLY grain merge: hold off (route switch), the held frame (pts {}) goes out unmerged (cut: discontinuity); this frame (pts {}) waits: BUSY", gmHeld.pts, pts));
                ++gmSwitchCut;
            } else
            veyra::log::info("pushcore", std::format("TEST ONLY grain merge: hold off, the held frame (pts {}) goes out unmerged; this frame (pts {}) waits: BUSY", gmHeld.pts, pts));
            if (const int r = gmHeldOut(false, gmHeld.copyValue, t0); r != PUSHCORE_OK) return r;
            return busyAt(gmSwitchDisc ? 4 : 5, pts);
        }
        bool gmSlotMerged = false, gmDebandAfterHeld = false;   // P567 (N12)
        const uint32_t slotIndex = uint32_t(inIndex % kIngressSlots);
        auto& slot = inSlots[slotIndex];
        ++inIndex;
        if (!gpuOnlyInput) {
        // Deband (PushMPC): the source slice goes through the pass into a scratch texture, which then takes the place
        // of the source in the ingress copy. Same immediate context, so the order is kept with no wait.
        ID3D11Texture2D* copySrc = src;
        const UINT srcSub = D3D11CalcSubresource(0, slice, sd.MipLevels);
        UINT copySub = srcSub;
        if (gmSkipPts != INT64_MIN && gmSkipPts == pts && !(submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY)) { gmSkipPts = INT64_MIN; gmm.merged = false; }   // P664g: merged in the hold-off branch already
        else if (grainMergeTest() && !warming) { gmSkipPts = INT64_MIN; grainMergeRun(src, srcSub, sd, pts, submitFlags, gmHold); }   // TEST ONLY (P410), before the deband; off: this test only
        const bool debandNow = debandWanted() && deband.ready();
        const bool gmDebandAfter = gmHold && debandNow && sd.Format == DXGI_FORMAT_NV12;   // P567 (N12): this frame's deband runs when it is the held frame
        gmDebandAfterHeld = gmDebandAfter;
        if (gmDebandAfter && !gmNv12DebandLogged) { gmNv12DebandLogged = true; veyra::log::info("pushcore", "TEST ONLY grain merge: NV12 with the deband on: merge first, then the deband on the held frame"); }
        bool debanded = false;
        if (debandNow && !gmDebandAfter && deband.run(imm.Get(), src, copySub, sd.Width, sd.Height, settings.debandStrength, pts)) { copySrc = deband.out(); copySub = 0; debanded = true; }
        // round 19 (HeldFrames.h SourceRing): the tests read the source, not the deband's output (with the driver's quick VSR
        // in the slot, a test-only A/B path, the slot's own picture as before)
        if ((debanded || (gmHold && heldDetecting())) && !qvsr.active() && heldEligible) keepSource(src, srcSub, ingestSeq);   // P664g: route E's hold merges the slot, the test reads the raw frame
        {
            const int state = debandNow && (copySrc != src || gmDebandAfter) ? 1 + int(std::min<uint32_t>(settings.debandStrength, 2)) : 0;
            if (state != debandLogged) {
                debandLogged = state;
                veyra::log::info("pushcore", state ? std::format("deband on ({}): {} iteration(s) on the {}x{} NV12 source before the graph",
                                                                 pushmpc::kDebandPresets[state - 1].name, pushmpc::kDebandPresets[state - 1].iterations, sd.Width, sd.Height)
                                                   : std::string(debandNow ? "deband off: " + deband.why() : "deband off"));
                deband.resetTimings();
            }
        }
        if (slot.freeValue) imm4->Wait(fence12in11.Get(), slot.freeValue);   // GPU-side: graph consumed it
        if (qvsr.active()) {   // Route B: driver RTX VSR scales the source into the slot
            std::string vpErr;
            if (!qvsr.blit(copySrc, copySub, slot.tex.Get(), vpErr)) return fail("quick VSR: " + vpErr);
        } else {
            imm->CopySubresourceRegion(slot.tex.Get(), 0, 0, 0, 0, copySrc, copySub, nullptr);
        }
        if (gmHold && gmHeld.on && gmm.merged) {   // P418: the merged centre (= the held frame t) into t's slot, not handed out yet
            D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
            const D3D11_BOX box{0, 0, 0, std::min(hd.Width, gmm.w) & ~1u, std::min(hd.Height, gmm.h) & ~1u, 1};
            imm->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, gmm.shown.Get(), 0, &box);
            gmSlotMerged = true;
            gmDebandHeld();   // P567 (N12): the deband on the merged centre (no-op unless the held frame's deband is pending)
            if (gmm.slotState == 0 && !gmm.dump.empty() && gmm.stageState >= 1 && gmm.centrePts == gmHeld.pts && box.right >= gmm.dx + 512 && box.bottom >= gmm.dy + 512) {   // P423: the shown slot's tile (P556: at gmm.dx/dy)
                const D3D11_BOX tb{gmm.dx, gmm.dy, 0, gmm.dx + 512, gmm.dy + 512, 1};
                imm->CopySubresourceRegion(gmm.slotStage.Get(), 0, 0, 0, 0, inSlots[gmHeld.slot].tex.Get(), 0, &tb);
                imm->CopySubresourceRegion(gmm.origStage.Get(), 0, 0, 0, 0, gmm.ring[(gmm.frames - 2) % 3].Get(), 0, &tb);
                gmm.slotState = 1; gmm.slotPts = gmHeld.pts;
            }
        } else if (gmHold && gmHeld.on) gmDebandHeld();   // P567 (N12): not merged: the deband on the raw held frame
        if (grainMeterTest() && !gmBroken && !warming) { if (gmTsWatch) gmTsCap0 = Clock::now(); grainMeterCapture(src, srcSub, sd, submitFlags); if (gmTsWatch) gmTsCap1 = Clock::now(); }   // TEST ONLY (P384); off: this branch only. P412: never the warm-up's synthetic frames (they started shot 1)
        if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(ingress)")) return PUSHCORE_ERROR;
        }   // gpuOnlyInput (PUSHCORE_FLAG_WARMUP_GPU_ONLY warm-up): the slot as it is, no D3D11 work, no new fence value
        const uint64_t copyValue = value11;
        const uint64_t seq = ingestSeq++;
        lastIngest = Clock::now();
        ingestWallOf[pts] = lastIngest;   // P343 (diagnostic): bounded, erased at the hand-off to the graph
        while (ingestWallOf.size() > 64) ingestWallOf.erase(ingestWallOf.begin());
        if (intervalMeter.Push(double(pts) / 1e7, (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0)) {
            const double was = measuredIntervalMs.exchange(intervalMeter.seconds() * 1000.0);
            veyra::log::info("pushcore", std::format("source frame interval {:.3f} ms measured from the timestamps (nominal {:.3f} ms{})", intervalMeter.seconds() * 1000.0,
                stream.fpsNum > 0 && stream.fpsDen > 0 ? 1000.0 * double(stream.fpsDen) / double(stream.fpsNum) : 0.0, was > 0 ? std::format(", was {:.3f} ms", was) : std::string()));
        }
        // the caller's stream clock at this submit (the deadline rule; callers without one pass INT64_MIN)
        if (timing && timing->structSize >= PUSHCORE_SUBMIT_TIMING_SIZE_V2 && timing->streamNow100ns != INT64_MIN) {
            haveClock = true; clockStreamMs = double(timing->streamNow100ns) / 1e4; clockWall = Clock::now();
        }
        const bool discIn = (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0;
        if (queueOn()) {
            if (grainMergeTest() && !detPending.empty()) detectorRead();   // P664g: no result of a frame that left through the grain-merge hold stays behind
            // the held-frame test against the source frame before (same size, no discontinuity); the frame waits in
            // the queue until its result is read. With the live transient test also against the frame two before.
            Pending p;
            p.slot = slotIndex; p.seq = seq; p.pts = pts; p.flags = submitFlags; p.copyValue = copyValue;
            if (timing) { p.haveTiming = true; std::memcpy(&p.timing, timing, std::min<size_t>(sizeof(p.timing), timing->structSize)); }
            const int tt = !discIn && prevIngestSlot >= 0 ? routeTimer.begin(imm.Get()) : -1;   // the test's GPU time (both compares)
            if (prevIngestSlot >= 0 && !discIn)
                p.compared = held.run(imm.Get(), testTex(seq, int(slotIndex)), testTex(seq - 1, prevIngestSlot), stream.width, stream.height, seq);
            if (held2Ok && transientsWanted() && prevIngestSlot2 >= 0 && !discIn) {
                routeTimer.mid(imm.Get(), tt);   // the stage block: the held-frame test ends here, the flash test follows
                p.compared2 = held2.run(imm.Get(), testTex(seq, int(slotIndex)), testTex(seq - 2, prevIngestSlot2), stream.width, stream.height, seq);
            }
            if (tt >= 0) { routeTimerKind[tt] = 2; routeTimer.end(imm.Get(), tt); }
            if ((p.compared || p.compared2) && SUCCEEDED(imm4->Signal(fence11.Get(), value11 + 1))) p.test11 = ++value11;   // round 7: testRead waits on the CPU for this
            imm4->Flush();
            prevIngestSlot2 = discIn ? -1 : prevIngestSlot;
            prevIngestSlot = int(slotIndex);
            if (!heldLogged && retimingOn()) {
                heldLogged = true;
                veyra::log::info("pushcore", std::format("held-frame re-timing on: {}x per source frame, graph {}x, lookahead {}, queue {}", multiplier, graphMultiplier, pushmpc::held::kLookahead, kMaxQueued));
            }
            if (!routeWaitLogged && transientOnly() && flashOnly()) {
                routeWaitLogged = true;
                veyra::log::info("pushcore", std::format("flash / impact test on (Animation Off): frames go to the graph as they are, except that a whole-picture flash or inserted frame "
                    "on a near-still shot is held, not blended ({} frames of look-ahead); no held-frame route, re-timing or animation processing", pushmpc::held::kTransientLookahead));
            }
            if (!routeWaitLogged && transientOnly()) {
                routeWaitLogged = true;
                veyra::log::info("pushcore", std::format("held-frame route waiting for held drawings (Animation Auto): frames go to the graph as with Animation Off, "
                    "except that a whole-picture flash or inserted frame on a near-still shot is held, not blended ({} frames of look-ahead, no re-timing); only the held-frame and flash tests run; "
                    "it arms at {:.0f} % held drawings over the last frames (at least 48, up to 240) and disarms below {:.0f} %", pushmpc::held::kTransientLookahead,
                    100.0 * pushmpc::held::CadenceEvidence::kOpen, 100.0 * pushmpc::held::CadenceEvidence::kClose) + quickWaitNote());
            }
            if (gmHold) {   // P686g (route Q): the held frame t goes into the queue (merged when this submit merged it); this frame waits as the held frame
                if (gmHeld.on) { if (const int r = gmQOut(gmSlotMerged, copyValue); r != PUSHCORE_OK) return r; }
                gmHeld.on = true; gmHeld.q = true; ++gmHeldEntered; gmHeld.debandPending = gmDebandAfterHeld; gmHeld.slot = slotIndex; gmHeld.copyValue = copyValue; gmHeld.seq = seq; gmHeld.pts = pts; gmHeld.flags = submitFlags;
                gmHeld.haveTiming = timing != nullptr; gmHeld.timing = {};
                if (timing) std::memcpy(&gmHeld.timing, timing, std::min<size_t>(sizeof(gmHeld.timing), timing->structSize));
                gmQPending = p;
            } else
            pendingIn.push_back(p);
            ++st.submitted;
            st.submitCpuMs += msSince(t0);
            PumpSiteScope site(pumpSite, kSiteSubmitTail);
            return pumpHeld(false, armedReadDefer());
        }
        // Animation Auto, the route not armed: the held-frame test only; the frame goes to the graph now, its result is
        // read after it (never waited for here) and goes to the route's gate
        const bool detect = heldDetecting();
        if (detect) {
            bool compared = false;
            if (prevIngestSlot >= 0 && !(submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY)) {
                const int tt = routeTimer.begin(imm.Get());
                compared = held.run(imm.Get(), testTex(seq, int(slotIndex)), testTex(seq - 1, prevIngestSlot), stream.width, stream.height, seq);
                if (tt >= 0) { routeTimerKind[tt] = 2; routeTimer.end(imm.Get(), tt); }
            }
            uint64_t test11 = 0;
            if (compared && SUCCEEDED(imm4->Signal(fence11.Get(), value11 + 1))) test11 = ++value11;   // round 7: testRead waits on the CPU for this
            detPending.push_back({seq, compared, pts, test11});
            holdAnimNow = false;   // no sign hold / line art while the route waits
            if (!routeWaitLogged) {
                routeWaitLogged = true;
                veyra::log::info("pushcore", std::format("held-frame route waiting for held drawings (Animation Auto): frames go to the graph as with Animation Off, "
                    "only the held-frame test runs; it arms at {:.0f} % held drawings over the last frames (at least 48, up to 240) and disarms below {:.0f} %",
                    100.0 * pushmpc::held::CadenceEvidence::kOpen, 100.0 * pushmpc::held::CadenceEvidence::kClose) + quickWaitNote());
            }
        }
        imm4->Flush();
        prevIngestSlot2 = discIn ? -1 : prevIngestSlot;
        prevIngestSlot = int(slotIndex);
        ++st.submitted;
        if (gmHold) {   // P418: the held frame t goes out (merged when this submit's merge ran), this frame waits for the next submit
            int rc = PUSHCORE_OK;
            if (gmHeld.on) rc = gmHeldOut(gmSlotMerged, copyValue, t0);
            gmHeld.on = true; ++gmHeldEntered; gmHeld.debandPending = gmDebandAfterHeld; gmHeld.slot = slotIndex; gmHeld.copyValue = copyValue; gmHeld.seq = seq; gmHeld.pts = pts; gmHeld.flags = submitFlags;
            gmHeld.haveTiming = timing != nullptr; gmHeld.timing = {};
            if (timing) std::memcpy(&gmHeld.timing, timing, std::min<size_t>(sizeof(gmHeld.timing), timing->structSize));
            return rc;
        }
        if (gmTsWatch) gmTsPf0 = Clock::now();
        const int rc = processFrame(slotIndex, copyValue, pts, submitFlags, timing, multiplier, 1, seq, t0);
        if (detect && rc == PUSHCORE_OK) detectorRead();
        return rc;
    }

    // Round 7: a test result read that has to wait (HeldFrames.h TransientReadMustWait, the armed queue's second frame, the
    // detector's half-full ring). The device is the host's, multithread-protected (the filter sets SetMultithreadProtected):
    // a Map that waits for the GPU holds the device's lock for the whole wait, so every D3D11 call of the host's other
    // threads (the renderer's Deliver on the host's samples among them) waits too. Measured on the a38e0ce window (run
    // 20261130-002837, -Step mpcqt), start + quick graph window: with the flash test's queue on the quick graph (QT1 /
    // QT3) it reached its presentation deadline 15 / 16 times (each one a pump whose reads wait) and 37 / 45 Deliver calls
    // took over two output intervals (up to 16.8 / 24.8 ms); QT2, the same quick graph whose detector never waits, 3; the
    // healthy older builds 3 (AT1, Animation Off) and 0 (AT4). The lock is the inferred link. (The share of generated
    // frames dropped late does not follow the stalls alone: QT2 lost 56 of its 64 in one burst with the filter's ready
    // queue empty while the full graph's VFG was being made.) So the wait is a CPU wait on fence11 (signalled after the
    // frame's compares) outside every D3D11 call, then the Map, which no longer waits: the same numbers in the same order.
    // The submit thread still waits that long (under the host's own lock round pushcore, so its output polls wait too):
    // only the device lock is taken out of it. Round 12: the armed queue's reads wait only when they must (HeldFrames.h
    // ArmedReadMustWait), as the flash test's do since round 6 (c). Test-only switch
    // for the A/B (harness -Step mpcread): PUSHMPC_READ_FENCE=0 or HKCU\Software\PushMPC\Test ReadFence 0 (the Map
    // waits, as before); ships on.
    // Round 9: the flash test's reads that wait one source interval AHEAD of the presentation deadline (HeldFrames.h
    // TransientReadMustWait's nearDeadline) are the suspect of the quick graph's start-up drops: same-build A-B-A of
    // -Step mpcqt (run 20261130-002837): with the flash test on the quick graph (QT1 / QT3) the quick graph reached its
    // deadline 15 times, its Deliver p50 was 3.7 ms and 9-10 % of its generated frames dropped late all through; without it
    // (QT2) 0 deadlines, Deliver p50 0.08 ms and 0-2 of 105 per 0.5 s until one burst at 2.5 s; window 2 (c108bec): 24-50
    // deadlines and 168-194 waiting reads (0.6-1.1 s in all) per quick graph against 4-8 on the full graph. The earlier
    // reading "not the flash hold" came from whole-window shares that mixed QT2's burst in. Test-only switch for the A-B
    // (harness -Step mpcstart): PUSHMPC_TRANSIENT_READ_AHEAD=0 or HKCU\Software\PushMPC\Test ReadAhead 0: a read waits only
    // at the deadline itself (final), at the end, or for the result ring; the numbers and their order are those of a read
    // that always waits (held_test TestTransientReads, which models no deadline release). The hold decisions under the
    // deadline releases of this regime (the switch moves when they come) are NOT measured: no clip has a flash inside the
    // quick phase, so the A-B alone cannot justify shipping it off. Ships on (1, as before).
    int readAheadCached = -1;
    uint64_t readAheadWaits = 0;   // frames whose reads waited only for the rule one interval ahead of the deadline
    bool readAheadOn() {
        if (readAheadCached < 0) {
            int v = 1;
            if (const char* e = std::getenv("PUSHMPC_TRANSIENT_READ_AHEAD")) v = std::atoi(e) != 0 ? 1 : 0;
            else {
                DWORD dw = 1, sz = sizeof(dw);
                if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"ReadAhead", RRF_RT_REG_DWORD, nullptr, &dw, &sz) == ERROR_SUCCESS) v = dw != 0 ? 1 : 0;
            }
            readAheadCached = v;
            veyra::log::info("pushcore", v ? std::string("test reads: the flash test's reads wait from one source interval before the presentation deadline")
                                           : std::string("test reads: TEST ONLY (PUSHMPC_TRANSIENT_READ_AHEAD 0 / Test ReadAhead 0): the flash test's reads wait only at the presentation deadline itself"));
        }
        return readAheadCached != 0;
    }
    int readFenceCached = -1;
    bool readFenceOn() {
        if (readFenceCached < 0) {
            int v = 1;
            if (const char* e = std::getenv("PUSHMPC_READ_FENCE")) v = std::atoi(e) != 0 ? 1 : 0;
            else {
                DWORD dw = 1, sz = sizeof(dw);
                if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"ReadFence", RRF_RT_REG_DWORD, nullptr, &dw, &sz) == ERROR_SUCCESS) v = dw != 0 ? 1 : 0;
            }
            readFenceCached = v;
            veyra::log::info("pushcore", v ? std::string("test reads: a read that waits for the GPU waits on the CPU (fence), outside the D3D11 device's lock")
                                           : std::string("test reads: TEST ONLY (PUSHMPC_READ_FENCE 0 / Test ReadFence 0): a read that waits for the GPU waits inside Map, under the D3D11 device's lock"));
        }
        return readFenceCached != 0;
    }
    uint64_t readCalls = 0, readWaited = 0; double readWaitMs = 0, readWaitMax = 0;   // waiting reads; those that took > 0.5 ms
    // round 12, per graph (the teardown line): the armed queue's frames whose read came later without a CPU wait, and the
    // armed reads that waited (> 0.5 ms) by why (the release, the result ring), and the results that were not there
    uint64_t armedReadsLater = 0, armedWaitFinal = 0, armedWaitRing = 0, armedAbsent = 0, armedLaterSeq = UINT64_MAX;
    // P351, per graph: armed reads in the deadline state that were not waited for: frames released without their result
    // (not comparable; released) and frames kept at the head with older frames queued ahead (deferred); one log line for
    // both, the first 6 per graph, then at most one per 250 ms
    uint64_t armedDeadlineSkips = 0, armedDeadlineDeferred = 0, deadlineSkipLines = 0, deadlineSkipLinesBase = 0; Clock::time_point deadlineSkipLast{};
    void deadlineReadSkipped(uint64_t seq, int64_t pts, bool released) {
        ++(released ? armedDeadlineSkips : armedDeadlineDeferred);
        const auto t = Clock::now();
        if (deadlineSkipLines - deadlineSkipLinesBase >= 6 && std::chrono::duration<double, std::milli>(t - deadlineSkipLast).count() < 250.0) return;
        ++deadlineSkipLines; deadlineSkipLast = t;
        veyra::log::info("pushcore", std::format("armed test read skipped in the deadline state: source frame {} (pts {:.3f} s) {}; no wait on the GPU under the host lock ({} released without the result, {} deferred this graph)",
            seq, double(pts) / 1e7, released ? "goes without its result (not comparable): it is the oldest queued frame" : "result not in, not waited for: the frame stays at the head while older frames feed the graph",
            armedDeadlineSkips, armedDeadlineDeferred));
    }
    uint64_t directSlotBusy = 0;   // P151: submits refused BUSY by the direct-path slot guard (must stay 0 after the canSubmit fix)
    // P181 evidence counters (this instance; counting only, no behaviour change): which pump the route's disarms landed in,
    // and how often canSubmit's own pump switched the queue off (the P147 window) and the slot rule then refused
    enum : uint8_t { kSiteOther = 0, kSiteCanSubmit, kSitePoll, kSiteSubmitTail, kSiteDrain, kSiteCount };
    struct PumpSiteScope {
        uint8_t& s; uint8_t prev;
        PumpSiteScope(uint8_t& site, uint8_t v) : s(site), prev(site) { s = v; }
        ~PumpSiteScope() { s = prev; }
    };
    uint8_t pumpSite = kSiteOther;
    uint64_t disarmsBy[kSiteCount] = {};
    uint64_t canSubmitQueueOff = 0, canSubmitQueueOffRefused = 0, canSubmitQueueOffOldYes = 0;
    bool testRead(pushmpc::HeldDetector& det, uint64_t seq, uint64_t test11, pushmpc::held::DiffStats& out, bool wait, pushmpc::held::CellGrid* grid = nullptr) {
        if (!wait) return det.read(imm.Get(), seq, out, false, grid);
        const auto t0 = Clock::now();
        if (readFenceOn() && test11 && readEvent && fence11->GetCompletedValue() < test11)
            (void)pushmpc::fence::WaitFor(fence11.Get(), readEvent, test11, 2000, pushmpc::fence::AliveOf(d11.Get()));   // Map waits for the rest
        const bool r = det.read(imm.Get(), seq, out, true, grid);
        const double ms = msSince(t0);
        ++readCalls;
        if (ms > 0.5) { ++readWaited; readWaitMs += ms; readWaitMax = std::max(readWaitMax, ms); }
        return r;
    }
    // The disarmed route's test results, in source order: a result is read once the GPU has it (no wait), or with a wait
    // when it is half the detector's ring old (it would be overwritten), or every one once the route armed (the queue's
    // own reads take over from the next frame on)
    void detectorRead(uint64_t upTo = UINT64_MAX) {
        while (!detPending.empty()) {
            const DetPending d = detPending.front();
            if (d.seq > upTo) break;   // P664g: the grain-merge hold's frame still waits; its result is read when it leaves
            if (d.compared) {
                pushmpc::held::DiffStats s;
                const bool wait = routeArmed() || detPending.size() > pushmpc::HeldDetector::kResults / 2;
                if (!testRead(held, d.seq, d.test11, s, wait)) { if (!wait) break; s = {}; }
                const bool isHeld = pushmpc::held::IsHeld(s, heldTolerant());
                const bool repeat = repeatOf(s.valid, s);
                heldRatio.Push(isHeld);
                if (isHeld || repeat) ++st.heldFrames;
                seqFeedSite = 1; routeFeed(s.valid, pushmpc::held::IsHeld(s) || repeat, d.seq, d.pts);
            } else { repeatCad.Reset(); seqFeedSite = 1; routeFeed(false, false, d.seq, d.pts); }
            detPending.pop_front();
        }
    }
    // the queue starts with the next source frame: a fresh planner history, no re-timer state from before (when it arms
    // again while a disarm still drains the queue, the frames in it simply take the route again)
    void routeStartArmed() {
        if (!queuedFrames()) { retimer.Reset(); readyGraph.clear(); clearRegions(); }
        routeProofLogged = false;
    }
    void routeLogArmed(uint64_t seq, int64_t pts, const char* how) {
        const int look = spanVfgOk && cascadeOn() ? pushmpc::held::kCascadeLookahead : pushmpc::held::kLookahead;
        veyra::log::info("pushcore", std::format("held-frame route armed at source frame {} (pts {:.3f} s): held drawings in {:.1f} % of the last {} frames; re-timing queue{}{} on, "
            "the source runs up to {} frames further ahead from here (latency only, timestamps unchanged)", seq, double(pts) / 1e7, 100.0 * routeGate.Ratio(), routeGate.Size(),
            spanVfgOk ? ", source repair" : "", holdOn ? ", hold compose" : "", look + 1) + how
            + (routeGate.Locked() ? std::string(" (round 16: a locked cadence, the held / distinct pattern repeats exactly)") : std::string()));
    }
    std::string quickWaitNote() const {
        return quickGraph ? std::string("; on this quick-start graph the gate only measures: the route arms on the full graph (from its first frame when the evidence is in by the handover)") : std::string();
    }
    // round 8, pushcore_routeHandover: this (the full graph) takes the quick graph's gate before its first frame
    bool carriedArmed = false;
    void routeCarryFrom(const PushCore& q) {
        routeGate.CarryFrom(q.routeGate); gateMirror();
        carryPending = true;
        carriedArmed = routeGate.Armed();
        if (routeArmed()) routeStartArmed();
        veyra::log::info("pushcore", std::format("held-frame route: the quick graph's gate handed to this graph: held drawings in {:.1f} % of the last {} frames, {}",
            100.0 * routeGate.Ratio(), routeGate.Size(), carriedArmed ? "the evidence says armed: re-timing from this graph's first frame" : "not armed (the gate goes on measuring from there)"));
    }
    // round 8b, pushcore_routeAdopt: the gate of the instance before (closed already, the same file) from the host's blob
    bool adoptPending = false;
    bool routeAdopt(const uint8_t* p, size_t n) {
        if (!routeGate.Adopt(p, n)) { veyra::log::info("pushcore", "held-frame route: the gate state handed in was not understood (version, window or size): this graph measures afresh"); return false; }
        adoptPending = true;
        gateMirror();
        carriedArmed = routeGate.Armed();
        if (routeArmed()) routeStartArmed();
        veyra::log::info("pushcore", std::format("held-frame route: the gate of the graph before (closed, the same file) handed in: held drawings in {:.1f} % of the last {} frames, {}",
            100.0 * routeGate.Ratio(), routeGate.Size(), carriedArmed ? (quickGraph ? "evidence open (this quick graph still does not arm)" : "the evidence says armed") : "not armed"));
        return true;
    }
    // round 8b, pushcore_routeReset: a new file on this (warm, flushed) instance: its route measurements start from zero
    void routeResetForNewFile() {
        const bool was = routeGate.Armed();
        routeGate.Reset(); evidence.Reset(); partialEvidence.Reset(); heldRatio.Reset(); repeatCad.Reset(); gateMirror();
        carryPending = armLogPending = adoptPending = false; carriedArmed = false;
        veyra::log::info("pushcore", std::format("held-frame route: a new file: the gate starts from zero (it was {}; a seek keeps it)", was ? "armed" : "not armed"));
    }
    // round 8, pushcore_routeHandover(quick, NULL): no full graph comes; this quick graph is the graph from here
    void quickStays() {
        if (!quickGraph) return;
        quickGraph = false;
        armLogPending = routeArmed() && settings.heldFrames < 2;
        if (routeArmed()) routeStartArmed();
        veyra::log::info("pushcore", std::format("held-frame route: no full graph follows: this quick graph is the graph from here, its route arms by its own evidence ({}; held drawings in {:.1f} % of the last {} frames; the source repair stays off until a rebuild)",
            routeArmed() ? "armed from the next frame" : "not armed", 100.0 * routeGate.Ratio(), routeGate.Size()));
    }
    // one frame's strict whole-frame result to the route's gate (both paths, source order); logs and starts / ends the route
    // round 17: held frames whose held / distinct pattern is locked (HeldFrames.h CadenceLock: a regular cadence, e.g. a 24p
    // pan pulled to 29.97 whose repeat the strict test already holds): repaired whole without the drawn evidence, as a
    // phase-locked repeat is (submit thread)
    std::set<uint64_t> cadenceLockedSeq;
    int seqFeedSite = 0;   // P675g TEST ONLY: which routeFeed call site (for the per-seq record)
    uint64_t gateWhy[4] = {};   // round 17: repair gate decisions by reason (RepairGate), for the close line
    void routeFeed(bool compared, bool isHeld, uint64_t seq, int64_t pts) {
        if (flashOnly()) return;   // P40: Animation Off measures no held drawings (the gate stays empty, nothing to hand over)
        const bool changed = routeGate.Push(compared, isHeld);
        if (seqLogTest())   // P675g TEST ONLY (PUSHMPC_TEST_SEQ_LOG=1): the per-seq detection record (G3); site 1 pump/direct, 2 queue
            veyra::log::info("pushcore", std::format("TEST ONLY seq: seq {} pts {} compared {} held {} gate-armed {} site {}", seq, pts, compared ? 1 : 0, isHeld ? 1 : 0, routeGate.Armed() ? 1 : 0, seqFeedSite));
        if (compared && isHeld && routeGate.Locked()) { cadenceLockedSeq.insert(seq); while (cadenceLockedSeq.size() > 64) cadenceLockedSeq.erase(cadenceLockedSeq.begin()); }
        gateMirror();
        if (carryPending) {
            // the full graph's first frame (the handover frame): where it starts, and the arm the handover made
            carryPending = false;
            veyra::log::info("pushcore", std::format("held-frame route: the full graph starts with the quick graph's evidence at source frame {} (pts {:.3f} s): {}",
                seq, double(pts) / 1e7, carriedArmed ? "armed" : "not armed"));
            if (carriedArmed && haveSettings && settings.heldFrames < 2) routeLogArmed(seq, pts, " (from the handover: the quick graph's evidence)");
        }
        if (armLogPending) { armLogPending = false; routeLogArmed(seq, pts, " (the quick graph stays: no full graph)"); }
        if (adoptPending) {
            // round 8b: the first frame after the gate came in from the graph before (the same file)
            adoptPending = false;
            veyra::log::info("pushcore", std::format("held-frame route: this graph goes on with the evidence of the graph before it at source frame {} (pts {:.3f} s): {}",
                seq, double(pts) / 1e7, carriedArmed ? "armed" : "not armed"));
            if (carriedArmed && !quickGraph && haveSettings && settings.heldFrames < 2) routeLogArmed(seq, pts, " (the gate of the graph before it)");
        }
        if (!changed || !haveSettings || settings.heldFrames >= 2) return;
        if (quickGraph) {
            // the quick graph never arms (HeldFrames.h RouteArmed): what its gate found, for the log and the handover
            veyra::log::info("pushcore", std::format("held-frame route (quick graph): held drawings {} at source frame {} (pts {:.3f} s): {:.1f} % of the last {} frames; {}",
                routeGate.Armed() ? "found" : "gone", seq, double(pts) / 1e7, 100.0 * routeGate.Ratio(), routeGate.Size(),
                routeGate.Armed() ? "not armed on the quick graph (the full graph arms from the handover)" : "the full graph starts not armed"));
            return;
        }
        if (routeGate.Armed()) {
            routeStartArmed();
            routeLogArmed(seq, pts, "");
        } else {
            ++disarmsBy[pumpSite < kSiteCount ? pumpSite : kSiteOther];
            veyra::log::info("pushcore", std::format("held-frame route disarmed at source frame {} (pts {:.3f} s): held drawings in {:.1f} % of the last {} frames; the queued frames go to the graph as they are, "
                "then every frame as with Animation Off", seq, double(pts) / 1e7, 100.0 * routeGate.Ratio(), routeGate.Size()));
        }
    }
    // P40: the still gate's part of the summaries
    std::string stillNote() const {
        return std::format("; still gate: {} marked frame(s), {} released (the shot before was not near-still){}", tMarked, tReleased,
                           tArmedReleased ? std::format(", {} armed-route pair(s) released (content not drawn)", tArmedReleased) : std::string());
    }
    void routeLogClose() {
        if (!haveSettings || settings.heldFrames == 0 || !heldEligible) return;
        if (flashOnly()) {
            veyra::log::info("pushcore", std::format("flash / impact test (Animation Off: no held-frame route): {} pairs through it, {} held whole ({} flash, {} inserted frame); presentation deadline reached {} time(s)",
                tPairs, tHeldPairs, tFlashPairs, tInsertPairs, deadlineFlushes) + stillNote());
            return;
        }
        if (quickGraph) {
            // round 8: the quick graph's own summary (never armed here; what its gate found), apart from the graphs' lines
            veyra::log::info("pushcore", std::format("held-frame route ({}, quick graph): never armed here; held drawings found {} time(s), gone {} time(s), found for {} of {} tested frames; held drawings now {:.1f} % of the last {} frames, at most {:.1f} %",
                settings.heldFrames >= 2 ? "Animation On" : "Animation Auto", routeGate.Arms(), routeGate.Disarms(), routeGate.ArmedFrames(), routeGate.Frames(),
                100.0 * routeGate.Ratio(), routeGate.Size(), 100.0 * routeGate.MaxRatio())
                + (transientsWanted() ? std::format("; {} pairs through the flash test, {} held whole ({} flash, {} inserted frame); presentation deadline reached {} time(s)",
                                                    tPairs, tHeldPairs, tFlashPairs, tInsertPairs, deadlineFlushes) + stillNote()
                                      : std::format("; presentation deadline reached {} time(s)", deadlineFlushes)));
            return;
        }
        veyra::log::info("pushcore", std::format("held-frame route ({}): {}; armed {} time(s), disarmed {} time(s), armed for {} of {} tested frames; held drawings now {:.1f} % of the last {} frames, at most {:.1f} %",
            settings.heldFrames >= 2 ? "Animation On: always armed" : "Animation Auto", routeArmed() ? "armed" : "not armed",
            routeGate.Arms(), routeGate.Disarms(), routeGate.ArmedFrames(), routeGate.Frames(), 100.0 * routeGate.Ratio(), routeGate.Size(), 100.0 * routeGate.MaxRatio())
            + (transientsWanted() ? std::format("; while not armed: {} pairs through the flash test, {} held whole ({} flash, {} inserted frame); presentation deadline reached {} time(s)",
                                                tPairs, tHeldPairs, tFlashPairs, tInsertPairs, deadlineFlushes) + stillNote()
                                  : std::format("; presentation deadline reached {} time(s)", deadlineFlushes)));
    }

    // One source frame from its ingress slot into the graph. perCall: the graph's multiplier for the pair that ends at
    // this frame (the plain multiplier, or a re-timed span's); gap: source frames the pair spans.
    int processFrame(uint32_t slotIndex, uint64_t copyValue, int64_t pts, uint32_t submitFlags, const PushCoreSubmitTiming* timing,
                     uint32_t perCall, uint32_t gap, uint64_t sourceIndex, Clock::time_point t0) {
        using namespace veyra;
        auto& slot = inSlots[slotIndex];
        pipeline::HardwareSurfaceInput hw;
        hw.texture = slot.res.Get(); hw.subresourceIndex = 0;
        hw.waitFence = fence11in12.Get(); hw.waitValue = copyValue;
        hw.textureWidth = inW; hw.textureHeight = inH;
        if (ivsrOn) {
            // Intel VSR on the bridge: the ingress slot (after the copy above) into the stage's slot at the output size;
            // the graph waits for the bridge's fence instead of the ingress one
            const uint32_t k = slotIndex;
            std::string why;
            if (!slot.br && !bridge.open11(slot.tex.Get(), slot.br, why)) return fail("Intel VSR: " + why);
            const uint64_t w = ivsr.run(slot.br.Get(), k, fence11inBridge.Get(), copyValue, fence12inBridge.Get(), slot.freeValue, why);
            if (!why.empty()) veyra::log::warn("pushcore", why);
            if (!w) return fail("Intel VSR: " + why);
            hw.texture = ivsr.slot(k).res.Get(); hw.waitFence = ivsr.fence().in12.Get(); hw.waitValue = w;
            hw.textureWidth = ivsrW; hw.textureHeight = ivsrH;
        }

        const bool reset = needReset || (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) || !haveReal;
        // P71: every reset (a flush: a seek, also while playing; a reload; the graph's first frame; a host whose seek is
        // only the discontinuity flag, as mpvnative's; a catch-up skip too): the next groups may run cold (cold_groups.h)
        if (reset) coldGroups.Start();
        Batch b;
        b.sourceIndex = sourceIndex;
        b.realPts = pts;
        b.vplReset = reset; b.prevPts = lastRealPts; lastRealPts = pts;
        // the VPL egress level (0..2; VPL has no fast model): P494: a level 3 is the full group here too, never 2 (= every
        // VPL generated frame dropped); every other level exactly the old clamp(0, 2)
        b.fgLevel = timing && timing->structSize >= PUSHCORE_SUBMIT_TIMING_SIZE_V2 && timing->streamNow100ns != INT64_MIN ? pmvfgfast::SubmitLevel(timing->fgLevel, false) : 0;
        // admission context: the GPU work still queued ahead of this frame (predicted finish of earlier frames)
        const double nowMs = std::chrono::duration<double, std::milli>(t0.time_since_epoch()).count();
        {
            const uint64_t done = fence12->GetCompletedValue();
            while (!inflight.empty() && inflight.front().fenceValue <= done) inflight.pop_front();
        }
        admitCtx = {};
        admitCtx.clock = timing && timing->structSize >= PUSHCORE_SUBMIT_TIMING_SIZE_V2 && timing->streamNow100ns != INT64_MIN;
        if (admitCtx.clock) {
            admitCtx.level = pmvfgfast::SubmitLevel(timing->fgLevel, fastLive());   // P477/P492/P494: level 3 only with the fast model; without it 3 = the full group
            admitCtx.queuedMs = inflight.empty() ? 0.0 : std::max(0.0, inflight.back().finishMs - nowMs);
        }
        int decision = 2;
        const uint64_t frameId = ++sequence;
        const auto admitFn = [&](const veyra::pipeline::FrameBatch& fb, bool warming) {
            veyra::pipeline::EnhanceGraph::FgDecision d = veyra::pipeline::EnhanceGraph::FgDecision::Evaluate;
            try { d = admit(fb, warming); } catch (...) {}
            using D = veyra::pipeline::EnhanceGraph::FgDecision;
            decision = d == D::Evaluate ? 0 : d == D::Reduced ? 1 : d == D::FastForBudget ? 5 : 2;   // P477: 5 = fast model (DecisionCode)
            return d;
        };
        // Dolby Vision profile 5 (filter route): this frame's conversion, as MediaFileSource sets
        // ColorDescription::dolbyVisionP5 per frame in PushFPS's own player; inactive for every other frame
        color.dolbyVisionP5 = veyra::pipeline::DolbyVisionP5{};
        static_assert(offsetof(PushCoreSubmitTiming, dvP5Exact) == 140, "PushCoreSubmitTiming V3 layout");
        if (timing && timing->structSize >= offsetof(PushCoreSubmitTiming, dvP5Curve) + sizeof(timing->dvP5Curve) && timing->dvP5Active) {
            auto& dv = color.dolbyVisionP5;
            dv.active = true;
            for (int i = 0; i < 9; ++i) { dv.yccToRgb[i] = timing->dvP5YccToRgb[i]; dv.lmsToRgb[i] = timing->dvP5LmsToRgb[i]; }
            for (int c = 0; c < 3; ++c) for (int k = 0; k < 3; ++k) dv.curve[c][k] = timing->dvP5Curve[c * 3 + k];
            // the exact reshaping (piece-wise polynomial + MMR) when the caller sends it
            if (timing->structSize >= offsetof(PushCoreSubmitTiming, dvP5ExactCurve) + sizeof(timing->dvP5ExactCurve) && timing->dvP5Exact) {
                dv.exact = true;
                std::memcpy(dv.exactCurve, timing->dvP5ExactCurve, sizeof(dv.exactCurve));
            }
            if (!dvP5Logged) { dvP5Logged = true; veyra::log::info("pushcore", "Dolby Vision profile 5: per-frame RPU conversion (PushFPS DolbyVisionP5) active"); }
        }
        const bool useAdmission = fg && (admitCtx.clock || (warming && warmReduced));   // P290 (a2): the swap's reduced warm-up
        if (!graph->process(frame, double(pts) / 10000.0, reset, b.out, frameId, &color, &hw,
                            /*retainReferences*/ false,
                            useAdmission ? veyra::pipeline::EnhanceGraph::FgAdmission(admitFn) : veyra::pipeline::EnhanceGraph::FgAdmission{},
                            /*previewMultiplier*/ fg ? perCall : 1u))
        {
            if (portGraph && portValidGenerated < kPortSelfTestFrames)
                recordPortSelfTest(false, std::format("DLSS-G failed after {} generated frames (failed backend {})", portValidGenerated, int(graph->failedBackend())));
            if (routeGraph != pmu::DlssgRoute::None) routeFailed(std::format("DLSS-G failed while running (failed backend {})", int(graph->failedBackend())));
            if (helixFgGraph && helixFgTest.count < kPortSelfTestFrames)
                testRecord(helixFgTest, false, std::format("HelixSR frame generation failed after {} generated frames (failed backend {})", helixFgTest.count, int(graph->failedBackend())));
            if (dmlVfgGraph && dmlVfgTest.count < kPortSelfTestFrames)
                testRecord(dmlVfgTest, false, std::format("DirectML VFG failed after {} generated frames (failed backend {})", dmlVfgTest.count, int(graph->failedBackend())));
            return fail(std::format("graph process failed (failed backend {})", int(graph->failedBackend())));
        }
        if (!useAdmission) decision = fg ? 0 : 2;
        if (fg && !reset) {
            // reset pairs evaluate one seed group whatever the decision; count real pairs only
            // a fast-model pair (5) generates every frame: counted full, never skipped; P492: also counted in fgFast (admitted fast pairs)
            if (decision == 0 || decision == 5) ++st.fgFull; else if (decision == 1) ++st.fgReduced; else ++st.fgSkipped;
            if (decision == 5) ++st.fgFast;
        }
        decisionOf[frameId] = reset ? 3 : coldGroups.Take(fg && decision != 2) ? 4 : decision;
        if (gap > 1) gapOf[frameId] = gap;
        {
            // predicted GPU finish of this frame: after the queued work, at its decision's measured cost
            // P477: a fast pair is predicted from its own measured window (it measures what really ran, so a declined fast
            // model shows up as full-price spans there); before any sample, the full cost (conservative)
            double cost = decision == 0 ? costFull.p50() : decision == 1 ? costReduced.p50() : decision == 5 ? (costFast.size() ? costFast.p50() : costFull.p50()) : -1;
            if (cost <= 0) cost = decision == 2 ? 3.0 : (costFull.p50() > 0 ? costFull.p50() : 25.0);
            cost += pendingRepairMs; pendingRepairMs = 0;   // the source repair queued ahead of this frame's graph work
            const double startMs = inflight.empty() ? nowMs : std::max(nowMs, inflight.back().finishMs);
            inflight.push_back({startMs + cost, value12 + 1});   // the Signal below
            if (inflight.size() > 16) inflight.pop_front();
        }
        lastComposed = false;
        if (composeOn()) { const int hr = composeHolds(b, gap, sourceIndex); if (hr != PUSHCORE_OK) return hr; }
        else holdPrevReal = nullptr;   // no queue: the next queued pair starts without a stale previous real frame
        markGraphFrame(sourceIndex, lastComposed);   // the route block's shares
        routeTimes();
        anySent = true; lastSentPtsMs = double(pts) / 1e4;
        b.handoff = Clock::now();   // P343 (diagnostic)
        if (auto iw = ingestWallOf.find(pts); iw != ingestWallOf.end()) b.toGraphMs = std::chrono::duration<double, std::milli>(b.handoff - iw->second).count();
        ingestWallOf.erase(ingestWallOf.begin(), ingestWallOf.upper_bound(pts));
        // One shared fence value after everything this source frame queued (VFG's CUDA work is a
        // queue Wait inside process, so queue order covers generated frames too).
        if (hrFail(ring.queue()->Signal(fence12.Get(), ++value12), "D3D12 Signal(batch)")) return PUSHCORE_ERROR;
        slot.freeValue = value12;
        b.readyValue = value12;
        if (xefg) { if (const int xr = submitXefg(b, reset); xr != PUSHCORE_OK) return xr; }
        else batches.push_back(std::move(b));
        needReset = false; haveReal = true;
        ++submittedCount;
        st.submitCpuMs += msSince(t0);
        collectTimings();
        if (graph && graph->pushMpcSrPlain() && !srPlain.load(std::memory_order_relaxed)) {   // route C: a fallback that failed mid-stream
            srPlain.store(true, std::memory_order_relaxed);
            veyra::log::warn("pushcore", "upscaler: plain resize from here on (the RTX VSR fallback stopped)");
        }
        // PushFPS Subtitle Hold: its state and the pixels it held, about twice a second at 24 fps (the pixel count reads
        // the pass's own mapped sample; PushOverlayPass::harvest runs on this thread in update(), so it is read here too)
        if (graph && signsOn) {
            // the sign hold composes on animation only, and it is the first thing the budget drops (holdShed, with line art)
            const bool want = holdAnimNow.load(std::memory_order_relaxed) && !holdShed.load(std::memory_order_relaxed);
            if (want != signsCompose || !subAutoInit) { graph->setSubtitleCompose(want); signsCompose = want; subAutoInit = true; }
        }
        else if (graph && haveSettings && settings.subtitleHold == 2 && !subAutoInit) { graph->setSubtitleCompose(false); subAutoInit = true; }
#ifdef PUSHMPC_NVOF_LINE_PASS
        if (graph && lineNvofOn && graph->lineActive()) {
            const bool want = holdAnimNow.load(std::memory_order_relaxed) && !holdShed.load(std::memory_order_relaxed);
            if (want != lineNvofCompose) { graph->setLineCompose(want); lineNvofCompose = want; }
        }
#endif
        if (graph && (++subtitlePoll % 12) == 0) {
            const uint32_t state = uint32_t(graph->subtitleHoldState()), px = graph->subtitleHoldPixels();
            // Auto gate: burned-in subtitles (two lines over a 1080p picture upscaled to 4K) hold 78-91 k pixels of the
            // band; natural video without text held at most 6.4 k (study on four shows, eight segments, RTX 5090,
            // 2026-11-25). On at >= 0.4 % of the frame for 3 polls (~1.5 s at 24 fps), off below 0.05 % for 10 polls (~5 s).
            if (state == 1 && haveSettings && settings.subtitleHold == 2 && !signsOn) {
                const double area = double(graph->workWidth()) * graph->workHeight();
                subOnRun = px >= area * 0.004 ? subOnRun + 1 : 0;
                subOffRun = px < area * 0.0005 ? subOffRun + 1 : 0;
                if (!subCompose && subOnRun >= 3) { subCompose = true; graph->setSubtitleCompose(true); veyra::log::info("pushcore", std::format("subtitle hold Auto: burned-in text found ({} pixels): holding", px)); }
                else if (subCompose && subOffRun >= 10) { subCompose = false; graph->setSubtitleCompose(false); veyra::log::info("pushcore", "subtitle hold Auto: no burned-in text for ~5 s: not holding"); }
            }
            subtitleState.store(state == 1 && haveSettings && settings.subtitleHold == 2 && !subCompose ? 4u : state, std::memory_order_relaxed);
            subtitlePixels.store(px, std::memory_order_relaxed);
        }
#ifdef PUSHMPC_HUD_LOCK_GATE
        // Live HUD Lock: its state and what it finds (PushHudLock samples every 4 real frames; its harvest runs on this
        // thread in update(), so it is read here too), about twice a second at 24 fps
        if (graph && haveSettings && settings.hudLock == 2 && !hudAutoInit) { graph->setPushHudLockCompose(false); hudAutoInit = true; }
        if (graph && haveSettings && settings.hudLock != 0 && (++hudPoll % 12) == 0) {
            const uint32_t state = uint32_t(graph->pushHudLockState()), px = graph->pushHudLockPixels(), moving = graph->pushHudLockMovingPixels();
            // Auto gate, measured on the content: a static overlay over a moving picture = locked pixels (still for about
            // a second, with an edge) while a quarter or more of the frame changed in that pair. Polls where the picture
            // hardly moves decide nothing (a locked pixel there looks the same in every frame anyway). On at >= 0.05 % of
            // the frame for 3 polls (~1.5 s at 24 fps), off below 0.02 % for 10 polls (~5 s).
            if (state == 1 && settings.hudLock == 2 && graph->pushHudLockCounting()) {
                const double area = double(graph->workWidth()) * graph->workHeight();
                if (moving >= area * 0.25) {
                    hudOnRun = px >= area * 0.0005 ? hudOnRun + 1 : 0;
                    hudOffRun = px < area * 0.0002 ? hudOffRun + 1 : 0;
                    if (!hudCompose && hudOnRun >= 3) { hudCompose = true; graph->setPushHudLockCompose(true); veyra::log::info("pushcore", std::format("HUD lock Auto: static overlay found ({} pixels locked, {} moving): locking", px, moving)); }
                    else if (hudCompose && hudOffRun >= 10) { hudCompose = false; graph->setPushHudLockCompose(false); veyra::log::info("pushcore", "HUD lock Auto: no static overlay for ~5 s: not locking"); }
                }
            }
            hudState.store(state == 1 && settings.hudLock == 2 && !hudCompose ? 4u : state, std::memory_order_relaxed);
            hudPixels.store(px, std::memory_order_relaxed); hudMoving.store(moving, std::memory_order_relaxed);
        }
#endif
        return PUSHCORE_OK;
    }

    // Held-frame re-timing: reads the test results of the queued frames in order (waiting only when a second frame is
    // queued behind the first, or at the end), hands each to the Retimer, and gives the graph what it decided while the
    // graph has a slot. final: the stream paused or ended (no frame for 250 ms) or re-timing went off: frames waiting for
    // the next distinct one go as they are.
    // P351: deadlineOnly = final only because the presentation deadline is reached (pumpFinal), not the idle rule, the
    // queue switching off or a drain: the armed reads then never wait (HeldFrames.h ArmedReadModeOf)
    int pumpHeld(bool final, bool noRead = false, bool deadlineOnly = false) {
        using namespace pushmpc::held;
        std::vector<Action> acts;
        while (!pendingIn.empty()) {
            if (noRead) break;   // TEST ONLY (PUSHMPC_TEST_ARMED_READ_DEFER, submit's tail pump): no result read here; the graph feed below runs

            Pending& p = pendingIn.front();
            DiffStats d, d2;
            bool isHeld = false, have2 = false, repeat = false;
            // the route not armed (the flash test only): both reads without a CPU wait unless one is due (HeldFrames.h
            // TransientReadMustWait); the same numbers in the same order, so the hold decision is unchanged
            const bool lazy = transientOnly();
            if (lazy) {
                // round 9: the rule one source interval ahead of the deadline, unless the test-only switch takes it out
                // (readAheadOn: the reads then wait at the deadline itself, final)
                const bool ahead = !final && readAheadOn() && pastDeadline(sourceIntervalMs());
                const bool wait = TransientReadMustWait(final, ahead, pendingIn.size() + gmQHeldN(), pushmpc::HeldDetector::kResults);
                readAheadWaits += ahead && !TransientReadMustWait(final, false, pendingIn.size() + gmQHeldN(), pushmpc::HeldDetector::kResults);
                auto r1 = [&](DiffStats& x, bool w) { return testRead(held, p.seq, p.test11, x, w); };
                auto r2 = [&](DiffStats& x, bool w) { return testRead(held2, p.seq, p.test11, x, w); };
                if (!ReadTransientPair(p.tread, p.compared, p.compared2, wait, r1, r2, d, d2, have2)) break;
                repeat = repeatOf(p.compared && d.valid, d);
                if (p.compared) {
                    isHeld = IsHeld(d, heldTolerant());
                    heldRatio.Push(isHeld);
                    isHeld = isHeld || repeat;
                    if (isHeld) ++st.heldFrames;
                }
            } else if (p.compared) {
                // round 12: no CPU wait while the GPU has not answered, unless it has to (HeldFrames.h ArmedReadMustWait):
                // the frame stays at the head and the next poll or submit reads it. A result that is not there at all
                // (never recorded, overwritten) is answered at once as "not comparable", with no read and no wait (a wait
                // would not bring it; the read that waited answered the same)
                // P351 (HeldFrames.h ArmedReadModeOf): in the deadline state (deadlineOnly) no read waits: a result not in
                // yet keeps the frame at the head while older frames are queued, else the frame goes as not comparable
                const bool oldestQueued = waiting.empty() && !repJob.active;
                const ArmedReadMode mode = ArmedReadModeOf(final, deadlineOnly, oldestQueued, pendingIn.size() + gmQHeldN(), pushmpc::HeldDetector::kResults);
                const bool wait = mode == ArmedReadMode::Wait;
                CellGrid grid;
                const bool wantGrid = (spanVfgOk || holdOn) && retimingOn();
                if (p.tread.have1) d = p.tread.d1;   // read while the route was not armed (it armed since): kept, no grid (as a discontinuity)
                else if (!held.pending(p.seq)) { d = {}; ++armedAbsent; }
                else {
                    const uint64_t waitedBefore = readWaited;
                    if (!testRead(held, p.seq, p.test11, d, wait, wantGrid ? &grid : nullptr)) {
                        if (mode == ArmedReadMode::Later) {
                            if (armedLaterSeq != p.seq) { armedLaterSeq = p.seq; ++armedReadsLater; if (final && deadlineOnly) deadlineReadSkipped(p.seq, p.pts, false); }
                            break;
                        }
                        d = {};
                        if (mode == ArmedReadMode::NotKnown) deadlineReadSkipped(p.seq, p.pts, true);
                    }
                    if (readWaited != waitedBefore) ++(final ? armedWaitFinal : armedWaitRing);
                }
                // a partly changed frame stays with the graph (where the source repair runs its held parts are repaired)
                isHeld = IsHeld(d, heldTolerant());
                repeat = repeatOf(d.valid, d);
                if (wantGrid) queueClassify(p.seq, std::move(grid), IsHeld(d) || repeat, p.pts, repeat);
                heldRatio.Push(isHeld);   // a repeat is no drawing hold (round 16: no anime-only processing from it)
                isHeld = isHeld || repeat;
                if (isHeld) ++st.heldFrames;
            } else repeatCad.Reset();   // no result: the repeat's phase lock starts over
            if (transientsWanted()) {
                // the whole-frame numbers of the live transient test (kept in both modes: a switch keeps its history)
                FrameStat f;
                if (p.compared && d.valid) { f.valid = true; f.mean = float(d.meanLuma()); f.diff = float(d.meanCodes()); f.share = d.share8(); f.moved = d.movedShare(); }
                if (lazy) { if (f.valid && have2 && d2.valid) f.skip = float(d2.meanCodes()); }
                else if (f.valid && p.compared2 && testRead(held2, p.seq, p.test11, d2, !(final && deadlineOnly)) && d2.valid) f.skip = float(d2.meanCodes());   // P351: no wait in the deadline state
                transientPush(p.seq, f);
            }
            seqFeedSite = 2; routeFeed(p.compared && d.valid, p.compared && (IsHeld(d) || repeat), p.seq, p.pts);   // may disarm: the rest goes as it is
            const uint64_t seq = p.seq;
            const bool disc = (p.flags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0 || !p.compared;
            slotOf[seq] = p.slot;
            waiting.emplace(seq, p);
            pendingIn.pop_front();
            acts.clear();
            // repair mode: a held frame is repaired, not dropped (its parts get their in-betweens at the source rate)
            // round 17: without a span stream the re-timer drops a held frame (its slot then shows the span's generated
            // frame) only where the repair gate would let a whole-frame lay-in through: the drawn evidence, a phase-locked
            // repeat or a held frame inside a locked cadence. MEASURED: on a game capture with irregular dropped frames this
            // path dropped 264 frames and changed 9 real slots (frames whose small real change the strict test calls held).
            // Round 18: Animation On no longer opens it (ContentGate), as for the lay-ins
            const bool dropOk = RepairGate(haveSettings && animationGate(), true, repeat, cadenceLockedSeq.count(seq) != 0) != RepairGateWhy::Closed;
            retimer.Push(seq, isHeld && retimingOn() && !repairMode() && holdRetimeWanted() && dropOk, disc, acts);
            for (const auto& a : acts) {
                if (a.kind == Action::Drop) {
                    if (auto wd = waiting.find(a.frame); wd != waiting.end()) {
                        routeProof(a.frame, wd->second.pts, "a wholly held frame, its span re-timed whole");
                        if (planStats.trace) veyra::log::info("pushcore", std::format("repair trace: re-timer drop of source frame {} (pts {:.3f} s)", a.frame, double(wd->second.pts) / 1e7));
                    }
                    waiting.erase(a.frame); ++st.heldDropped;
                }
                else readyGraph.push_back({a.frame, a.multiplier, a.gap});
            }
        }
        if (final && retimer.Waiting()) {
            acts.clear();
            retimer.Flush(acts);
            for (const auto& a : acts) readyGraph.push_back({a.frame, a.multiplier, a.gap});
        }
        st.heldSpans = retimer.Spans();
        int heldBy = 0;   // round 14 (log only): what kept the queue's head from the graph at the end of this pump
        for (;;) {
            if (!(graph && graph->nextFrameSlotAvailable())) { heldBy = 1; break; }
            if (repJob.active) {
                // round 7 (RepairSequence.h): the frame taken for the graph while its repair runs; its steps all run here
                // (each lay-in right after the D3D11 context's GPU wait for its span work), then it goes to the graph
                bool done = false;
                if (const int rr = repairAdvance(done); rr != PUSHCORE_OK) return rr;
                if (!done) { heldBy = 2; break; }
                Pending p = std::move(repJob.p); const ReadyGraph r = repJob.r;
                repJob = {};
                holdAnimNow = retimingOn() && animationGate();   // round 17: no whole-frame share alone (DrawnEvidence)
                const int rc = processFrame(p.slot, p.copyValue, p.pts, p.flags, p.haveTiming ? &p.timing : nullptr, r.multiplier, r.gap, p.seq, Clock::now());
                if (rc != PUSHCORE_OK) return rc;
                continue;
            }
            if (readyGraph.empty()) { heldBy = pendingIn.empty() ? 3 : 4; break; }
            const ReadyGraph r = readyGraph.front();
            // source repair: a frame goes to the graph once the frames its parts' next drawings could be in are classified
            // P437 (HeldFrames.h PlanGateDeadline): in a drain the plan gate takes the presentation deadline too (the armed
            // reads keep their drain mode); pastDeadline() is asked only while draining
            if (repairMode() || holdActive()) {
                const bool draining = drainGate.On();
                const bool planDeadline = PlanGateDeadline(final, deadlineOnly, draining, draining && pastDeadline());
                const uint64_t goneBefore = planDeadlineGone;
                if (!planReady(r.seq, final, planDeadline)) {
                    heldBy = 5;
                    if (draining && p437Seq != r.seq) { p437Seq = r.seq; p437Since = Clock::now(); }
                    break;
                }
                if (draining && p437Seq == r.seq && msSince(p437Since) > 20.0)
                    veyra::log::info("pushcore", std::format("P437 drain: source frame {} waited {:.1f} ms for its plan ({}; {} frame(s) still queued)",
                        r.seq, msSince(p437Since), planDeadlineGone != goneBefore ? "released at its deadline without it" : "its plan came", queuedFrames()));
                p437Seq = UINT64_MAX;
            }
            else if (transientOnly() && !TransientReady(r.seq, final, tAnyStat, tLastStat)) break;   // the live flash test's look-ahead
            readyGraph.pop_front();
            auto it = waiting.find(r.seq);
            if (it == waiting.end()) continue;
            Pending p = it->second;
            waiting.erase(it);
            // every frame in repair mode (a01e74f repaired only frames whose pair spanned one source frame and only after
            // a 96-frame gate on wholly held frames: 3 of 300 frames on TV anime, where an offline replay finds 400 of 900).
            // Round 7: the repair runs as a sequence (repairStart, then repairAdvance at the top of this loop); the frame
            // goes to the graph once every step's lay-in was issued (on the old path in the same pass)
            if (repairMode() && r.gap == 1) { repJob.active = true; repJob.p = std::move(p); repJob.r = r; repairStart(); continue; }
            else if (holdActive()) {   // the hold plans only (no repair)
                PlanResult hp;
                // P44: Camera only runs no source repair, so the drawn evidence (the only input of the content gate, holdAnimNow
                // below) is pushed here, once per frame with a plan as repairWith does. Scoped to Camera only: a Full graph
                // without the repair (no span stream) keeps its behaviour
                if (takePlan(p.seq, hp) && !repairMode() && cameraOnlyEvidence()) pushDrawnEvidence(hp, p.seq, p.pts);
            }
            else if (transientOnly()) {
                const HoldPlan tp = transientPlan(p.seq);
                ++tPairs;
                if (tp.whole) {
                    ++tHeldPairs; tFlashPairs += (tp.kinds & HoldPlan::Flash) != 0; tInsertPairs += (tp.kinds & HoldPlan::Insert) != 0;
                    if (tHeldPairs <= 20)
                        veyra::log::info("pushcore", std::format("transient hold (route not armed): the pair ending at source frame {} (pts {:.3f} s) is held whole, not blended (a near-still shot): {}",
                            p.seq, double(p.pts) / 1e7, (tp.kinds & HoldPlan::Flash) && (tp.kinds & HoldPlan::Insert) ? "a flash and an inserted frame" : (tp.kinds & HoldPlan::Flash) ? "a flash" : "an inserted frame"));
                }
                holdReady[p.seq] = { tp, tp };
                while (holdReady.size() > 32) holdReady.erase(holdReady.begin());
            }
            holdAnimNow = retimingOn() && animationGate();
            const int rc = processFrame(p.slot, p.copyValue, p.pts, p.flags, p.haveTiming ? &p.timing : nullptr, r.multiplier, r.gap, p.seq, Clock::now());
            if (rc != PUSHCORE_OK) return rc;
        }
        headHeldAccount(queuedFrames() ? heldBy : 0);
        // P437 (log only): in a drain, the head held > 20 ms for any reason, once per frame (plan vs graph slot told apart)
        if (drainGate.On() && heldBy > 0 && queuedFrames()) {
            const uint64_t hs = !readyGraph.empty() ? readyGraph.front().seq : repJob.active ? repJob.p.seq : !pendingIn.empty() ? pendingIn.front().seq : UINT64_MAX;
            if (hs != p437HeadSeq || heldBy != p437HeadWhy) { p437HeadSeq = hs; p437HeadWhy = heldBy; p437HeadSince = Clock::now(); p437HeadLogged = false; }
            else if (!p437HeadLogged && msSince(p437HeadSince) > 20.0) {
                p437HeadLogged = true;
                static constexpr const char* kWhy[6] = { "", "graph slot", "repair", "look-ahead", "test read", "plan" };
                veyra::log::info("pushcore", std::format("P437 drain head: source frame {} held {:.1f} ms by {} ({} frame(s) queued)", hs, msSince(p437HeadSince), kWhy[heldBy], queuedFrames()));
            }
        } else p437HeadSeq = UINT64_MAX;
        return PUSHCORE_OK;
    }
    // P437 (log only): the drained head waiting for its plan (p437*) and for any reason (p437Head*)
    uint64_t p437Seq = UINT64_MAX; Clock::time_point p437Since{};
    uint64_t p437HeadSeq = UINT64_MAX; int p437HeadWhy = 0; bool p437HeadLogged = false; Clock::time_point p437HeadSince{};
    // round 14 (log only): the time the armed queue's head spent held, by what held it at each pump's end (a graph slot,
    // its repair under way, the re-timer's look-ahead, its test read, its plan), this graph; the per-graph close logs it
    double headMs[6] = {}; uint64_t headN[6] = {}; int headWhy = -1; Clock::time_point headSince{};
    void headHeldAccount(int why) {
        if (!retimingOn()) { headWhy = -1; return; }
        const auto now = Clock::now();
        if (headWhy >= 0) headMs[headWhy] += std::chrono::duration<double, std::milli>(now - headSince).count();
        headWhy = why; headSince = now; ++headN[why];
    }

    // ---- anime round 5: the hold compose ----
    // The verdict split (test only, not in the UI): PUSHMPC_SPLIT=<A>|<B> (or HKCU\Software\PushMPC\Test\Split, a string),
    // each side "full", "camera" or "off", optionally followed by +t / -t (transient hold), +u / -u (P55: unexplained-object
    // hold, Pop-in protection), +l / -l (line art), +s / -s
    // (sign hold: one graph runs it or not, so +s / -s only make sense on both sides alike or as an A/B of whole runs):
    // e.g. "full|camera", "full-t|full+t", "full|full+l". Left half = A, right half = B, a 2-pixel divider on generated
    // frames. PUSHMPC_AB_SWAP=<source frame>: the sides swap from that frame on (a side bias shows up).
    static bool parseSide(std::string v, pushmpc::held::AnimMode& m, uint32_t& f) {
        using pushmpc::held::AnimMode;
        for (auto& c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
        size_t k = v.find_first_of("+-");
        const std::string name = v.substr(0, k);
        if (name == "full") m = AnimMode::Full; else if (name == "camera") m = AnimMode::CameraOnly; else if (name == "off") m = AnimMode::Off; else return false;
        while (k != std::string::npos && k + 1 < v.size()) {
            const bool on = v[k] == '+'; const char w = v[k + 1];
            const uint32_t bit = w == 't' ? pushmpc::held::kHoldTransients : w == 'l' ? pushmpc::held::kHoldLineArt : w == 's' ? pushmpc::held::kHoldSigns
                               : w == 'f' ? pushmpc::held::kHoldFilmTime : w == 'u' ? pushmpc::held::kHoldUnexplained : 0u;
            if (on) f |= bit; else f &= ~bit;
            k = v.find_first_of("+-", k + 1);
        }
        return true;
    }
    void initHoldModes() {
        using namespace pushmpc::held;
        holdSplit = false; holdSwapAt = UINT64_MAX;
        const AnimMode mode = !haveSettings ? AnimMode::Full : settings.animationMode == PUSHCORE_ANIM_CAMERA_ONLY ? AnimMode::CameraOnly : settings.animationMode == PUSHCORE_ANIM_OFF ? AnimMode::Off : AnimMode::Full;
        const uint32_t flags = haveSettings ? settings.holdFlags : 0u;
        holdMode[0] = holdMode[1] = mode; holdFlg[0] = holdFlg[1] = flags;
        if (flashOnly()) {
            // P40: Animation Off: the flash / impact hold only (whatever else the caller set: no mode, no other hold, no split)
            holdMode[0] = holdMode[1] = AnimMode::Full;
            holdFlg[0] = holdFlg[1] = flags & (kHoldTransients | kHoldLiveTransients);
            return;
        }
        std::string split;
        if (const char* e = std::getenv("PUSHMPC_SPLIT")) split = e;
        else {
            wchar_t buf[128]{}; DWORD sz = sizeof(buf);
            if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"Split", RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS)
                for (const wchar_t* c = buf; *c; ++c) split.push_back(char(*c & 0x7f));
        }
        const size_t bar = split.find('|');
        if (bar != std::string::npos) {
            AnimMode m[2] = { mode, mode }; uint32_t f[2] = { flags, flags };
            if (parseSide(split.substr(0, bar), m[0], f[0]) && parseSide(split.substr(bar + 1), m[1], f[1])) {
                holdSplit = true;
                for (int i = 0; i < 2; ++i) { holdMode[i] = m[i]; holdFlg[i] = f[i]; }
                if (const char* sw = std::getenv("PUSHMPC_AB_SWAP")) holdSwapAt = std::strtoull(sw, nullptr, 10);
                veyra::log::info("pushcore", std::format("verdict split: left \"{}\", right \"{}\"{}", split.substr(0, bar), split.substr(bar + 1),
                    holdSwapAt != UINT64_MAX ? std::format(", sides swap at source frame {}", holdSwapAt) : std::string()));
            } else veyra::log::warn("pushcore", "PUSHMPC_SPLIT not understood (sides: full | camera | off, with +t -t +u -u +l -l): " + split);
        }
    }
    void initHold() {
        using namespace pushmpc::held;
        holdOn = false;
        const bool wanted = holdSplit || holdMode[0] != AnimMode::Full || holdFlg[0] != 0;
        if (!wanted || !heldEligible || !haveSettings || settings.heldFrames == 0 || !fg || multiplier < 2) return;
        if (!holdPass.ready() && !holdPass.init(d11.Get())) { veyra::log::warn("pushcore", "hold compose unavailable: " + holdPass.why()); return; }
        holdOn = true;
        holdPrevReal = nullptr; holdReady.clear();
        (void)holdDeferOn();   // logs which path the compose takes (the A/B switch proof)
        showClass.Reset(); animClassNow = 0;
        holdPairs = holdFrames = holdFlashes = holdLineFrames = holdFail = holdGated = 0; holdUnexplPairs = 0; holdAfterLayIn = 0; wholeLaidOf.clear(); holdScrollPairs = 0; holdShedPairs = 0; holdCutPairs = 0; holdNoPlanPairs = 0; holdShed = false; holdOverLogged = false;
        startPlanner();
        auto modeName = [](AnimMode m) { return m == AnimMode::CameraOnly ? "Camera only" : m == AnimMode::Off ? "Off" : "Full"; };
        veyra::log::info("pushcore", std::format("hold compose on: animation mode {}, transients {}{}, unexplained objects (pop-in) {}, line art {}{}", modeName(holdMode[0]),
            (holdFlg[0] & kHoldTransients) ? "on" : "off", (holdFlg[0] & kHoldLiveTransients) ? " (flash / impact on every video)" : "",
            (holdFlg[0] & kHoldUnexplained) ? "on" : "off",
            (holdFlg[0] & kHoldLineArt) ? "on" : "off", holdSplit ? " (verdict split: see above)" : ""));
    }
    // planner thread: block match + objects of the pair (seq - 1, seq); transient marks of seq - 2; the hold plans of
    // the pair ending at seq - 2 (its marks need two frames after it)
    void holdClassify(uint64_t seq, bool drawn) {
        using namespace pushmpc::held;
        const CellGrid& cur = gridOf[seq];
        meanOf[seq] = GridMean(cur);
        if (cur.cell) { holdCellPx = float(cur.cell); if (stream.width && stream.height) { holdCoverW = float(cur.w * cur.cell) / float(stream.width); holdCoverH = float(cur.h * cur.cell) / float(stream.height); } }
        const auto rit = regionOf.find(seq);
        const auto pit = gridOf.find(seq - 1);
        std::vector<ObjectClass> objs;
        if (rit != regionOf.end() && rit->second.valid && !rit->second.cut && pit != gridOf.end()) {
            const auto t0 = Clock::now();
            const BlockMotion bm = MatchBlocks(pit->second, cur, rit->second, noiseFloor.Threshold());
            std::vector<int16_t> nx, ny;
            objs = ClassifyObjects(rit->second, bm, slidX, slidY, &nx, &ny);
            slidX.swap(nx); slidY.swap(ny);
            if (ScrollPair(rit->second, bm, objs)) holdScrollPairs.fetch_add(1, std::memory_order_relaxed);
            camFixOf[seq] = { bm.camFixX, bm.camFixY };
            // P9 film time: the drawn layer (redrawn / unexplained objects; slid camera and effects excluded) of this pair
            bool drawn = false;
            for (const auto& o : objs) drawn = drawn || (o.kind != ObjectClass::Slid && o.cells >= kMinObjectCells);
            filmTime.Push(seq, drawn, false, pairIntervalMs(seq));
            filmSwitchOf[seq] = drawn && filmTime.Engaged() ? filmTime.SwitchT(seq) : -1.f;
            holdMatchMs = holdMatchMs.load() * 0.98 + msSince(t0) * 0.02;
        } else { slidX.clear(); slidY.clear(); filmTime.Reset(); }
        objOf[seq] = std::move(objs);
        if (rit != regionOf.end() && rit->second.valid) {
            const RegionFrame& r = rit->second;
            const float cad = r.changedShare() > 0.002 ? cadenceHist.Median(seq, r.changed.size(), [&](size_t i) { return r.changed[i] != 0; }, 7) : 0.f;
            showClass.Push(cad, drawn);
            animClassNow = uint32_t(showClass.Provisional()) | (showClass.Class() != ShowClass::Unknown ? 16u : 0u);   // 16: final
        }
        if (seq >= 3) {
            const uint64_t s = seq - 2;
            static const RegionFrame none{};
            auto rf = [&](uint64_t q) -> RegionFrame* { auto it = regionOf.find(q); return it == regionOf.end() ? nullptr : &it->second; };
            auto gr = [&](uint64_t q) -> const CellGrid* { auto it = gridOf.find(q); return it == gridOf.end() ? nullptr : &it->second; };
            float m[4];
            for (int k = 0; k < 4; ++k) { auto it = meanOf.find(s - 1 + uint64_t(k)); m[k] = it == meanOf.end() ? std::nanf("") : it->second; }
            const RegionFrame* r0 = rf(s); const RegionFrame* r1 = rf(s + 1); const RegionFrame* r2 = rf(s + 2);
            const TransientMarks tm = DetectTransient(m, r0 ? *r0 : none, r1 ? *r1 : none, r2 ? *r2 : none, gr(s - 1), gr(s), gr(s + 1));
            marksOf[s] = tm;
            // the source repair spans no flash / impact frame (PlanRepairs' gate)
            if (tm.flash || tm.insert || tm.flash2) { if (RegionFrame* x = rf(s)) x->transient = true; }
            if (tm.flash2) { if (RegionFrame* x = rf(s + 1)) x->transient = true; }
            auto mk = [&](uint64_t q) { auto it = marksOf.find(q); return it == marksOf.end() ? TransientMarks{} : it->second; };
            const auto oit = objOf.find(s);
            static const std::vector<ObjectClass> noObjs;
            const CellGrid* gs = gr(s);
            std::pair<float, float> cf{ 0.f, 0.f };
            if (auto c = camFixOf.find(s); c != camFixOf.end()) cf = c->second;
            float fs = -1.f;
            if (auto c = filmSwitchOf.find(s); c != filmSwitchOf.end()) fs = c->second;
            std::array<HoldPlan, 2> plans;
            // round 16: the drawn-animation evidence (holdAnimNow: the live-action gate or the share of held drawings), not
            // "the route is armed": a pulldown repeat arms the route on pulled-down live action too, and there no object
            // may be held as drawn (the flash / impact hold does not depend on it: kHoldLiveTransients)
            const bool drawnNow = drawn;
            if (r0 && gs)
                for (int side = 0; side < (holdSplit ? 2 : 1); ++side)
                    plans[size_t(side)] = PlanHolds(holdMode[side], holdFlg[side], drawnNow, *r0, oit == objOf.end() ? noObjs : oit->second, mk(s - 2), mk(s - 1), tm, gs->w, gs->h,
                                                    cf.first, cf.second, fs);
            if (planStats.trace && (plans[0].kinds & HoldPlan::Unexplained))   // PUSHMPC_REPAIR_TRACE=1 (test only)
                veyra::log::info("pushcore", std::format("hold trace: pair ending at source frame {}: {} unexplained object(s) held, {} cells{}", s,
                    plans[0].unexplained, plans[0].cells, plans[0].whole ? " (whole)" : ""));
            holdOf[s] = std::move(plans);
        }
        while (meanOf.size() > 16) meanOf.erase(meanOf.begin());
        while (objOf.size() > 8) objOf.erase(objOf.begin());
        while (camFixOf.size() > 8) camFixOf.erase(camFixOf.begin());
        while (filmSwitchOf.size() > 8) filmSwitchOf.erase(filmSwitchOf.begin());
        while (marksOf.size() > 16) marksOf.erase(marksOf.begin());
        while (holdOf.size() > 32) holdOf.erase(holdOf.begin());
    }
    // the split: a side that runs Off gets no source repair (its half of every part's mask is given back); P51: a Camera only
    // side keeps the whole-frame plans (the only ones laid in on any side since round 18: LayInPartFor)
    void clipRepairToSplit(PlanResult& r, uint64_t seq) {
        using pushmpc::held::AnimMode;
        const bool swap = seq >= holdSwapAt;
        const AnimMode mL = holdMode[swap ? 1 : 0], mR = holdMode[swap ? 0 : 1];
        const bool fullL = mL != AnimMode::Off, fullR = mR != AnimMode::Off;
        if (fullL && fullR) return;
        for (auto& g : r.groups) {
            if (!g.w || g.mask.size() != size_t(g.w) * g.h) continue;
            for (uint32_t y = 0; y < g.h; ++y)
                for (uint32_t x = 0; x < g.w; ++x) {
                    const bool left = x < g.w / 2;
                    if ((left && !fullL) || (!left && !fullR)) g.mask[size_t(y) * g.w + x] = 0;
                }
        }
    }
    // submit thread, right after graph->process(s): the generated frames of the pair (s - 1, s) composed in place on the
    // caller's D3D11 device. The D3D11 work waits for the graph's queue (fence12) and the batch fence waits for it
    // (fence11), so egress (direct or copy) hands out composed frames only.
    int composeHolds(Batch& b, uint32_t gap, uint64_t seq) {
        using namespace pushmpc::held;
        using veyra::pipeline::FrameKind;
        ID3D12Resource* realNow = nullptr;
        for (uint32_t i = 0; i < b.out.batch.count; ++i) { auto& f = b.out.batch.frames[i]; if (f.kind == FrameKind::Real && f.lease) realNow = f.lease->texture.Get(); }
        ID3D12Resource* realPrev = holdPrevReal;
        holdPrevReal = realNow;
        std::array<HoldPlan, 2> hp;
        bool havePlan = false;
        if (auto it = holdReady.find(seq); it != holdReady.end()) { hp = std::move(it->second); holdReady.erase(it); havePlan = true; }
        if (!realNow || !realPrev || gap != 1 || !(b.out.batch.b100ns > b.out.batch.a100ns)) return PUSHCORE_OK;
        // round 17: a scene cut: the cut guard's frames stay as they are. A pair with no plan (none in time) may be a cut
        // nobody looked at, so nothing is composed into it either (line art ran on every generated frame with or without one)
        if (hp[0].cut || hp[1].cut) { ++holdCutPairs; return PUSHCORE_OK; }
        if (!havePlan) { ++holdNoPlanPairs; return PUSHCORE_OK; }
        // P51: the pair right after a whole-frame lay-in that ends here moves only the rest of the step (HoldPlan.h
        // CameraAfterLayIn); Camera only's held drawings follow that (Full's plans as before)
        if (auto w = wholeLaidOf.find(seq - 1); w != wholeLaidOf.end()) {
            if (w->second.second == seq) for (int i = 0; i < 2; ++i) if (holdMode[i] == AnimMode::CameraOnly) { CameraAfterLayIn(hp[size_t(i)], w->second.first); ++holdAfterLayIn; }
            wholeLaidOf.erase(w);
        }
        const bool anim = holdAnimNow.load();
        const bool swap = seq >= holdSwapAt;
        holdBudget();
        const bool shed = holdShed.load(std::memory_order_relaxed);
        if (shed) ++holdShedPairs;
        struct SidePass { const HoldPlan* plan = nullptr; bool hold = false, line = false; uint32_t side = 0; };
        SidePass sp[2];
        const int sides = holdSplit ? 2 : 1;
        bool any = holdSplit;   // the split draws its divider on every generated frame
        for (int i = 0; i < sides; ++i) {
            const HoldPlan& p = hp[size_t(i)];
            sp[i].plan = &p;
            sp[i].side = uint32_t(swap ? 1 - i : i);
            // a held object needs the animation gate; a flash / impact frame was planned with it already (live action too
            // only with PUSHCORE_HOLD_LIVE_TRANSIENTS)
            const bool liveOk = (holdFlg[i] & kHoldLiveTransients) != 0;
            sp[i].hold = p.whole ? (anim || liveOk) : (p.cells > 0 && anim);
            if (!p.whole && p.cells > 0 && !anim) ++holdGated;
            sp[i].line = (holdFlg[i] & kHoldLineArt) != 0 && anim && !p.whole && !shed;
            any = any || sp[i].hold || sp[i].line;
        }
        if (!any) return PUSHCORE_OK;
        if (!openDirect(realNow) || !openDirect(realPrev)) { ++holdFail; return PUSHCORE_OK; }
        HoldJob job;
        job.hp = std::move(hp); job.realNow = realNow;
        for (int i = 0; i < 2; ++i) { job.hold[i] = sp[i].hold; job.line[i] = sp[i].line; job.side[i] = sp[i].side; }
        lastComposed = true;
        if (holdDeferOn() && !xefg && !vplOn) {
            // round 6b (HoldDefer.h): only D3D12 work now (the previous real frame into a snapshot); the compose is issued
            // when the batch is polled and the CPU sees the GPU has it (composeDeferred), with no wait on the D3D11 context
            if (const int slot = snapshotPrev(realPrev); slot >= 0) {
                job.snap = slot; job.pending = true; ++holdDeferred;
                b.hold = std::move(job);
                return PUSHCORE_OK;
            }
            ++holdDeferFallback;   // no snapshot slot free (or it failed): this pair the old way, never skipped
        }
        // the old path (the test-only switch, XeFG / VPL, no free snapshot): the D3D11 context waits for the pair's group.
        // Inferred from the 9bf476f retest: every D3D11 command queued after this wait (the host's copies of outputs
        // already handed out) waits for the whole group too (F5: a 10-20 ms renderer Deliver 8-16 ms after each pair held whole)
        if (hrFail(ring.queue()->Signal(fence12.Get(), ++value12), "D3D12 Signal(hold)")) return PUSHCORE_ERROR;
        imm4->Wait(fence12in11.Get(), value12);
        runCompose(b, job, opened[realPrev].Get(), opened[realNow].Get());
        if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(hold)")) return PUSHCORE_ERROR;
        imm4->Flush();
        ring.queue()->Wait(fence11in12.Get(), value11);
        return PUSHCORE_OK;
    }
    // the compose passes of one held pair on the D3D11 context (G of the batch, A the previous real frame, B its own); the
    // timestamps start after any wait queued before them: the compose's own GPU time
    void runCompose(Batch& b, const HoldJob& j, ID3D11Texture2D* A, ID3D11Texture2D* B) {
        using namespace pushmpc::held;
        using veyra::pipeline::FrameKind;
        const int sides = holdSplit ? 2 : 1;
        const int ct = routeTimer.begin(imm.Get());
        const float out2src = stream.width ? float(graph->workWidth()) / float(stream.width) : 1.f;
        const float px = holdCellPx.load() * out2src;
        const double a100 = double(b.out.batch.a100ns), span = double(b.out.batch.b100ns) - a100;
        bool pairHeld = false, pairFlash = false, pairUnexpl = false;
        uint8_t cls = 0;   // the stage block: what this pair's compose carried
        for (uint32_t i = 0; i < b.out.batch.count; ++i) {
            auto& f = b.out.batch.frames[i];
            if (f.kind != FrameKind::Generated || !f.lease) continue;
            const float t = float((double(f.pts100ns) - a100) / span);
            if (!(t > 0.f && t < 1.f)) continue;   // a forecast (extrapolated) frame: not between the pair
            if (!openDirect(f.lease->texture.Get())) { ++holdFail; continue; }
            ID3D11Texture2D* G = opened[f.lease->texture.Get()].Get();
            bool composed = false;
            for (int k = 0; k < sides; ++k) {
                const HoldPlan& p = j.hp[size_t(k)];
                pushmpc::HoldCompose::Pass pass;
                pass.t = t; pass.camX = p.camDx * px; pass.camY = p.camDy * px; pass.camScale = p.camScale;
                if (holdSplit) { pass.split = 0.5f * float(graph->workWidth()); pass.side = j.side[k]; if (k == 0) pass.flags |= pushmpc::HoldCompose::kDivider; }
                if (j.hold[k]) {
                    pass.flags |= p.whole ? pushmpc::HoldCompose::kWhole : pushmpc::HoldCompose::kMask;
                    if (p.nearest) pass.flags |= pushmpc::HoldCompose::kNearest;
                    pass.tSwitch = p.tSwitch;
                    if (!p.whole && !holdPass.setMask(imm.Get(), p.mask, p.w, p.h, holdCoverW.load(), holdCoverH.load(), 2.0f)) { ++holdFail; continue; }
                    pairHeld = true; pairFlash = pairFlash || p.whole; pairUnexpl = pairUnexpl || (!p.whole && (p.kinds & HoldPlan::Unexplained));
                }
                if (j.line[k]) pass.flags |= pushmpc::HoldCompose::kLineArt;
                if (!pass.flags) continue;
                if (!holdPass.compose(imm.Get(), G, A, B, pass)) { ++holdFail; continue; }
                composed = true;
                if (j.line[k]) ++holdLineFrames;
                if (pass.flags & pushmpc::HoldCompose::kLineArt) cls |= pushmpc::stagecost::kLine;
                if (pass.flags & pushmpc::HoldCompose::kWhole) cls |= pushmpc::stagecost::kWhole;
                if (pass.flags & pushmpc::HoldCompose::kMask) cls |= pushmpc::stagecost::kMask;
            }
            if (composed) ++holdFrames;
        }
        holdPairs += pairHeld; holdFlashes += pairFlash; holdUnexplPairs += pairUnexpl;
        if (ct >= 0) { routeTimerKind[ct] = 1; routeTimerClass[ct] = cls; routeTimer.end(imm.Get(), ct); }
    }
    // round 6b: the previous real frame (A) into a snapshot slot, on the D3D12 queue right after the pair's group (nothing
    // later on the queue has overwritten it yet; the graph may reuse its texture once the host presented it). -1: no slot
    // free or the copy could not be made (the caller composes the old way)
    int snapshotPrev(ID3D12Resource* src) {
        auto it = opened.find(src);
        if (it == opened.end()) return -1;
        D3D11_TEXTURE2D_DESC sd{}; it->second->GetDesc(&sd);
        const int slot = holdSnapRing.Acquire(++holdJobSeq);
        if (slot < 0) return -1;
        auto giveBack = [&] { holdSnapRing.Composed(slot, holdSnapRing.ReadDone(slot)); return -1; };
        auto& s = holdSnaps[size_t(slot)];
        if (!s.tex || s.w != sd.Width || s.h != sd.Height || s.fmt != sd.Format) {
            s = {};
            D3D11_TEXTURE2D_DESC d{};
            d.Width = sd.Width; d.Height = sd.Height; d.MipLevels = 1; d.ArraySize = 1; d.Format = sd.Format; d.SampleDesc = {1, 0};
            d.Usage = D3D11_USAGE_DEFAULT;
            d.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
            // the bind flags of the repair's shared RGB textures (makeShared: the D3D11 -> D3D12 pattern this code already
            // runs), fewer only when the format refuses them
            HRESULT ch = E_FAIL;
            for (const UINT bf : { UINT(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET),
                                   UINT(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET), UINT(D3D11_BIND_SHADER_RESOURCE) }) {
                d.BindFlags = bf;
                if (SUCCEEDED(ch = d11->CreateTexture2D(&d, nullptr, &s.tex))) break;
            }
            ComPtr<IDXGIResource1> dr; HANDLE hd = nullptr;
            if (FAILED(ch) || FAILED(s.tex.As(&dr)) ||
                FAILED(dr->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &hd))) {
                if (holdDeferFallback == 0) veyra::log::warn("pushcore", "hold compose: no snapshot texture (composed the old way)");
                s = {}; return giveBack();
            }
            const HRESULT hr = ctx.device()->OpenSharedHandle(hd, IID_PPV_ARGS(&s.res));
            CloseHandle(hd);
            if (FAILED(hr)) { s = {}; return giveBack(); }
            s.w = sd.Width; s.h = sd.Height; s.fmt = sd.Format;
        }
        const uint32_t a = holdCopyNext++ % 4;
        if (!holdCopyAlloc[a] && FAILED(ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&holdCopyAlloc[a])))) return giveBack();
        if (!holdCopyList) {
            // made recording, on this allocator
            if (FAILED(ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, holdCopyAlloc[a].Get(), nullptr, IID_PPV_ARGS(&holdCopyList)))) return giveBack();
        } else {
            // the allocator's last list must be done (four in flight: a CPU wait on the submit thread, never on the D3D11 context)
            if (!allocatorFree(holdCopyAllocValue[a], "hold copy list")) return giveBack();
            if (FAILED(holdCopyAlloc[a]->Reset()) || FAILED(holdCopyList->Reset(holdCopyAlloc[a].Get(), nullptr))) { holdCopyList.Reset(); return giveBack(); }
        }
        barrier(holdCopyList.Get(), src, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        barrier(holdCopyList.Get(), s.res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        holdCopyList->CopyResource(s.res.Get(), src);
        barrier(holdCopyList.Get(), src, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        barrier(holdCopyList.Get(), s.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        if (FAILED(holdCopyList->Close())) { holdCopyList.Reset(); return giveBack(); }
        // the compose that read this slot last was issued on the D3D11 context already (Acquire gives only such slots)
        if (const uint64_t r = holdSnapRing.ReadDone(slot)) ring.queue()->Wait(fence11in12.Get(), r);
        ID3D12CommandList* lists[] = {holdCopyList.Get()};
        ring.queue()->ExecuteCommandLists(1, lists);
        if (hrFail(ring.queue()->Signal(fence12.Get(), ++value12), "D3D12 Signal(hold snapshot)")) return giveBack();
        holdCopyAllocValue[a] = value12;
        return slot;
    }
    // round 6b: a batch's deferred compose, from the poll: issued once the D3D12 fence has passed the batch (a check, no
    // wait), on the D3D11 context, then the batch's outputs may go. ready = false: not yet (ask again at the next poll)
    int composeDeferred(Batch& b, bool& ready) {
        ready = true;
        if (!b.hold.pending) return PUSHCORE_OK;
        if (!pushmpc::held::HoldBatchReady(true, fence12->GetCompletedValue(), b.readyValue)) { ready = false; return PUSHCORE_OK; }
        auto& s = holdSnaps[size_t(b.hold.snap)];
        if (s.tex && openDirect(b.hold.realNow)) runCompose(b, b.hold, s.tex.Get(), opened[b.hold.realNow].Get());
        else ++holdFail;
        if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(hold, deferred)")) return PUSHCORE_ERROR;
        imm4->Flush();
        b.hold.done11 = value11; b.hold.pending = false;
        composeAfter11 = value11;
        holdSnapRing.Composed(b.hold.snap, value11);
        return PUSHCORE_OK;
    }
    void holdLogClose() {
        veyra::log::info("pushcore", std::format("hold compose: {} pairs held ({} flash / impact pairs whole, {} with an unexplained object held), {} generated frames composed, {} with line art; "
            "{} pairs gated (not animation), {} failures; block match {:.2f} ms a pair (planner thread); class {} (0 unknown, 1 feature, 2 TV limited, 3 mixed CG); "
            "scroll layer: {} pairs (smooth, never held); {} pairs without line art / sign hold (budget); sign hold {}; {} pairs across a scene cut, {} with no plan (nothing composed); {} Camera only plans after a whole-frame lay-in (camera scaled)",
            holdPairs, holdFlashes, holdUnexplPairs, holdFrames, holdLineFrames, holdGated, holdFail, holdMatchMs.load(), animClassNow.load(), holdScrollPairs.load(), holdShedPairs,
            signsOn ? "on (the subtitle pass over the whole picture; see sign-hold lines)" : "off", holdCutPairs, holdNoPlanPairs, holdAfterLayIn));
        // the path the composes took (the -Step mpchold proof: pairs actually deferred, not only the path asked for) and the
        // route's D3D11 GPU times (timestamps after any queued wait: a compose p50 far below the FG group = the compose only)
        veyra::log::info("pushcore", std::format("hold compose path: {} pairs deferred (no GPU wait on the host's D3D11 context), {} the old way ({}); "
            "GPU per composed pair p50 {:.2f} p95 {:.2f} ms ({} timed), held-frame / flash test per frame p50 {:.2f} p95 {:.2f} ms ({} timed)",
            holdDeferred, holdDeferFallback + (holdDeferCached == 0 ? holdPairs : 0), holdDeferCached == 0 ? "TEST ONLY switch PUSHMPC_HOLD_DEFER 0" : "no snapshot slot free",
            costCompose.p50(), costCompose.pct(0.95), costCompose.v.size(), costTest.p50(), costTest.pct(0.95), costTest.v.size()));
        holdPass.forgetViews();
    }
    // ---- source repair: setup ----
    void initRepair() {
        spanVfgOk = false;
        if (!heldRoute() || !fg || multiplier < 2 || !heldEligible) return;
        // round 8: the quick-start graph never arms the route (HeldFrames.h RouteArmed), so it never repairs: no span stream
        // (a second VFG effect at the source size, at 4K behind the driver's VSR) in its open, its build or its memory
        if (quickGraph) { veyra::log::info("pushcore", "source repair off on the quick-start graph (the held-frame route never arms here; the full graph has it)"); return; }
        bool useVfg = vfgSpanStream();   // else PushFlow's stream, or a midpoint stream (RTX 20 / GTX as on AMD)
        // PUSHMPC_SPAN_STREAM=fsr | frc (tests: a midpoint stream on any GPU) or flow (PushFlow where VFG would run)
        const char* force = std::getenv("PUSHMPC_SPAN_STREAM");
        const std::string forced = force ? force : "";
        if (forced == "fsr" || forced == "frc" || forced == "flow") useVfg = false;
        const bool useFlow = !useVfg && forced != "fsr" && forced != "frc" && veyra::pushflow::runtimeInstalled(runtimeDir);
        if (!useVfg && !useFlow && !midStreamPossible()) { veyra::log::info("pushcore", "source repair off: the graph is not on VFG, PushFlow's runtime is not installed and no midpoint stream (AMD FRC, FSR 3.1) is available (held frames re-timed whole)"); return; }
        if (repairEnvOff()) { veyra::log::info("pushcore", "source repair off (PUSHMPC_REGION_REPAIR=0)"); return; }
        if (!holdRepairWanted()) { veyra::log::info("pushcore", "source repair off: Animation mode Off (drawings keep their own timing)"); return; }
        if (holdOn && pushmpc::held::RepairModeOf(holdMode[0], holdMode[1]) == pushmpc::held::AnimMode::CameraOnly)
            veyra::log::info("pushcore", "source repair for Camera only: whole-frame lay-ins only (pulldown repeats and held frames inside camera moves); drawings keep their own timing");
        if (!repairPass.ready() && !repairPass.init(d11.Get())) { veyra::log::warn("pushcore", "source repair unavailable (held frames re-timed whole, graph at k): " + repairPass.why()); return; }
        const uint32_t w = (stream.width + 1) & ~1u, h = (stream.height + 1) & ~1u;
        const bool p010 = stream.format == PUSHCORE_INPUT_P010;
        const DXGI_FORMAT rgbFmt = p010 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
        const auto t = Clock::now();
        spanIsFlow = useFlow;
        spanMid = 0;
        if (!useVfg && !useFlow) {
            if ((ctx.adapter().vendorId == 0x1002 || forced == "frc") && forced != "fsr" && veyra::gfx::AmfFrcBackend::runtimeInstalled() && spanFrc.initialize(ctx.device(), ring.queue(), w, h, rgbFmt, false)) spanMid = 1;
#ifdef VEYRA_FSR_PAIR_API
            if (!spanMid && spanFsr.initializeIndependent(ctx.device(), w, h, rgbFmt, false)) {
                auto zeroTex = [&](DXGI_FORMAT f, ComPtr<ID3D12Resource>& r) {   // committed resources start zeroed
                    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
                    D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
                    d.Format = f; d.SampleDesc.Count = 1;
                    return SUCCEEDED(ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)));
                };
                if (zeroTex(DXGI_FORMAT_R16G16_FLOAT, fsrMotion) && zeroTex(DXGI_FORMAT_R32_FLOAT, fsrDepth)) spanMid = 2; else spanFsr.shutdown();
#ifdef PUSHMPC_SPAN_LINE
                spanLineOk = spanMid == 2 && lineNvofOn && spanLineStager.initialize(ctx.device(), 64) && spanLine.initialize(ctx.device(), w, h, rgbFmt, 0u, false);
                spanLineCalls = 0;
#endif
            }
#endif
            if (!spanMid) { veyra::log::warn("pushcore", "source repair off: no midpoint span stream (AMD FRC, FSR 3.1) started"); return; }
        } else if (useVfg) {
            spanQuality = std::min<uint32_t>(gd.vfgQuality, 2u);
            if (!spanVfg.initialize(ctx, runtimeDir, w, h, rgbFmt, veyra::pipeline::FrameBatch::Capacity, spanQuality, false, false)) {
                veyra::log::warn("pushcore", "source repair off: the span stream (a second VFG effect) did not start");
                return;
            }
            spanW = w; spanH = h; spanFmt = rgbFmt;   // the lazy Low stream (lowSpanPoll) is made at the same size
            lowPolicy.Reset(); lowMemLogged = false; lowPairA = lowPairB = UINT64_MAX; lowParity = 0;
        } else if (!spanFlow.initialize(ctx.device(), ring.queue(), runtimeDir, w, h, rgbFmt, veyra::pushflow::Encoding::Encoded, 1)) {
            // tier 1 (the fast one): one frame per repaired part, at the source size
            veyra::log::warn("pushcore", "source repair off: the span stream (PushFlow) did not start");
            return;
        }
        auto spanShutdown = [&] { spanFlow.shutdown(); spanVfg.shutdown(); shutdownMid(); };
        // made in D3D11 (UAV for the conversion, shared NT handle) and opened in D3D12, as the ingress ring is
        auto makeShared = [&](RgbSlot& slot) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = rgbFmt; d.SampleDesc = {1, 0};
            d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
            d.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
            if (FAILED(d11->CreateTexture2D(&d, nullptr, &slot.tex))) return false;
            ComPtr<IDXGIResource1> dr; HANDLE hd = nullptr;
            if (FAILED(slot.tex.As(&dr)) || FAILED(dr->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &hd))) return false;
            const HRESULT hr = ctx.device()->OpenSharedHandle(hd, IID_PPV_ARGS(&slot.res));
            CloseHandle(hd);
            return SUCCEEDED(hr);
        };
        rgbSlots.assign(6, {});
        for (auto& sl : rgbSlots) if (!makeShared(sl)) { veyra::log::warn("pushcore", "source repair off: RGB textures"); spanShutdown(); return; }
        for (auto& rs : repSlots) if (!makeShared(rs)) { veyra::log::warn("pushcore", "source repair off: span texture"); spanShutdown(); return; }
        if (spanMid && !makeShared(midSlot)) { veyra::log::warn("pushcore", "source repair off: midpoint texture"); spanShutdown(); return; }
        midA = midB = midLast = UINT64_MAX;
        {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = p010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12; d.SampleDesc = {1, 0};
            d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(d11->CreateTexture2D(&d, nullptr, &repairOut))) { veyra::log::warn("pushcore", "source repair off: no NV12 / P010 UAV texture on this device"); spanShutdown(); return; }
        }
        if (!regionList) {
            for (auto& a : regionAlloc) if (FAILED(ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) { spanShutdown(); return; }
            if (FAILED(ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, regionAlloc[0].Get(), nullptr, IID_PPV_ARGS(&regionList)))) { spanShutdown(); return; }
            regionList->Close();
        }
        if (!repairQueries) {
            D3D12_QUERY_HEAP_DESC qh{}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 32;
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 32 * 8; bd.Height = 1; bd.DepthOrArraySize = 1;
            bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            uint64_t freq = 0;
            void* map = nullptr;
            if (SUCCEEDED(ctx.device()->CreateQueryHeap(&qh, IID_PPV_ARGS(&repairQueries))) &&
                SUCCEEDED(ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&repairQueryBuf))) &&
                SUCCEEDED(ring.queue()->GetTimestampFrequency(&freq)) && freq > 0 && SUCCEEDED(repairQueryBuf->Map(0, nullptr, &map))) {
                repairQueryMap = static_cast<const uint64_t*>(map); tsPerMs = double(freq) / 1000.0;
            } else { repairQueries.Reset(); repairQueryBuf.Reset(); veyra::log::warn("pushcore", "source repair: no GPU timestamps (its cost is not measured)"); }
        }
        for (auto& v : repairQueryValue) v = 0;
        repairQueryCur = -1;
        spanVfgOk = true;
        pairA = pairB = UINT64_MAX;
        startPlanner();
        veyra::log::info("pushcore", std::format("source repair ready in {:.0f} ms: span stream {} at {}x{}, lookahead {}, graph {}x", msSince(t),
            spanMid == 1 ? "AMD FRC (midpoints: twos exact, threes at 0.25 / 0.75)" : spanMid == 2 ? "FSR 3.1 (midpoints: twos exact, threes at 0.25 / 0.75)" : spanIsFlow ? "PushFlow (tier 1)" : "VFG (timestep mode)",
            w, h, cascadeOn() ? pushmpc::held::kCascadeLookahead : pushmpc::held::kLookahead, graphMultiplier));
        layInPathLog();   // logs which path the lay-in takes (the harness reads it)
    }
    ID3D12GraphicsCommandList* regionBegin() {
        const uint32_t a = regionListNext++ % 8;
        if (!allocatorFree(regionAllocValue[a], "region list")) return nullptr;
        if (FAILED(regionAlloc[a]->Reset()) || FAILED(regionList->Reset(regionAlloc[a].Get(), nullptr))) return nullptr;
        regionCurAlloc = a;
        if (repairQueries && repairQueryCur < 0) {   // the first list of a repaired frame: its start time
            repairQueryCur = int(repairQueryNext++ % 16);
            repairQueryValue[repairQueryCur] = 0;
            regionList->EndQuery(repairQueries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, UINT(2 * repairQueryCur));
        }
        return regionList.Get();
    }
    // the end time of the repaired frame's span-stream work, resolved for collectRepairTimes
    void regionEndTiming() {
        if (repairQueryCur < 0) return;
        const int q = repairQueryCur;
        if (auto* l = regionBegin()) {
            l->EndQuery(repairQueries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, UINT(2 * q + 1));
            l->ResolveQueryData(repairQueries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, UINT(2 * q), 2, repairQueryBuf.Get(), uint64_t(16 * q));
            if (regionSubmit()) repairQueryValue[q] = value12;
        }
        repairQueryCur = -1;
    }
    void collectRepairTimes() {
        if (!repairQueryMap) return;
        const uint64_t done = fence12->GetCompletedValue();
        for (int q = 0; q < 16; ++q) {
            if (!repairQueryValue[q] || repairQueryValue[q] > done) continue;
            const uint64_t a = repairQueryMap[2 * q], b = repairQueryMap[2 * q + 1];
            if (b > a) { costRepair.push(double(b - a) / tsPerMs); stage.push(pushmpc::stagecost::Repair, double(b - a) / tsPerMs); }
            repairQueryValue[q] = 0;
        }
    }
    // one midpoint call: out = mid(x, y) on the midpoint stream (keys say what x and y are, so a pair that starts where
    // the last one ended feeds only its new end)
    bool midpoint(ID3D12Resource* x, uint64_t xKey, ID3D12Resource* y, uint64_t yKey, RgbSlot& out, uint64_t ready11) {
        ++midCalls;
        const int64_t step = int64_t(sourceIntervalMs() * 10000.0);
        if (spanMid == 1) {
            auto feed = [&](ID3D12Resource* r, bool reset) {
                auto* l = regionBegin(); if (!l) return false;
                ring.queue()->Wait(fence11in12.Get(), ready11);
                barrier(l, r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
                const bool ok = spanFrc.capture(l, r);
                barrier(l, r, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
                if (!regionSubmit() || !ok) return false;
                return spanFrc.generate(midPts += step, reset);
            };
            // after a reset AMF needs its warm-up repeat (PushFPS feeds its first frame twice): x twice, then y
            if (midLast != xKey && !(feed(x, true) && feed(x, false))) { midLast = UINT64_MAX; return false; }
            if (!feed(y, false)) { midLast = UINT64_MAX; return false; }
            midLast = yKey;
            auto* l = regionBegin(); if (!l) return false;
            if (out.readyValue11) ring.queue()->Wait(fence11in12.Get(), out.readyValue11);
            barrier(l, out.res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            const bool copied = spanFrc.copyOutput(l, out.res.Get());
            barrier(l, out.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            if (!regionSubmit()) return false;
            spanFrc.submitted();
            return copied;
        }
#ifdef VEYRA_FSR_PAIR_API
        if (spanMid == 2) {
            auto* l = regionBegin(); if (!l) return false;
            ring.queue()->Wait(fence11in12.Get(), ready11);
            if (out.readyValue11) ring.queue()->Wait(fence11in12.Get(), out.readyValue11);
            const bool ok = spanFsr.generatePair(l, x, y, fsrMotion.Get(), fsrDepth.Get(), out.res.Get(), midLast == xKey, float(sourceIntervalMs()));
#ifdef PUSHMPC_SPAN_LINE
            if (ok && spanLineOk && holdAnimNow.load(std::memory_order_relaxed) && !holdShed.load(std::memory_order_relaxed) &&
                spanLine.composePair(ctx.device(), spanLineStager, l, x, y, nullptr, out.res.Get(), 0.5f)) ++spanLineCalls;
#endif
            if (!regionSubmit()) return false;
            midLast = ok ? yKey : UINT64_MAX;
            return ok;
        }
#endif
        (void)x; (void)y; (void)xKey; (void)yKey; (void)out; (void)ready11; (void)step;
        return false;
    }
    void shutdownMid() {
        spanFrc.shutdown();
#ifdef VEYRA_FSR_PAIR_API
        spanFsr.shutdown();
#endif
#ifdef PUSHMPC_SPAN_LINE
        if (spanLineCalls) veyra::log::info("pushcore", std::format("source repair: doubled-line fallback on {} FSR midpoints", spanLineCalls));
        spanLine = veyra::pipeline::PushMpcLinePass{}; spanLineStager = veyra::pipeline::DescriptorStager{}; spanLineOk = false; spanLineCalls = 0;
#endif
        fsrMotion.Reset(); fsrDepth.Reset(); midSlot = {}; spanMid = 0; midA = midB = midLast = UINT64_MAX;
    }
    bool regionSubmit() {
        if (FAILED(regionList->Close())) return false;
        ID3D12CommandList* lists[] = {regionList.Get()};
        ring.queue()->ExecuteCommandLists(1, lists);
        if (hrFail(ring.queue()->Signal(fence12.Get(), ++value12), "D3D12 Signal(repair)")) return false;
        regionAllocValue[regionCurAlloc] = value12;
        return true;
    }
    static void barrier(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER x{}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
        l->ResourceBarrier(1, &x);
    }

    // ---- source repair: classification (submit thread, as each frame's test result is read) ----
    // submit thread: a frame's cell grid to the planner, and the plan of the frame kLookahead before it (its parts' next
    // drawings are classified by then)
    void queueClassify(uint64_t seq, pushmpc::held::CellGrid grid, bool wholly, int64_t pts, bool repeat = false) {
        if (!planner.joinable()) return;
        {
            std::lock_guard<std::mutex> lk(planMx);
            PlanJob j; j.seq = seq; j.epoch = planEpoch; j.wholly = wholly; j.repeat = repeat; j.drawn = holdAnimNow.load(std::memory_order_relaxed); j.pts = pts; j.grid = std::move(grid);
            planJobs.push_back(std::move(j));
            if (!anyQueued) firstQueued = seq;
            lastQueued = seq; anyQueued = true;
            if (seq >= uint64_t(pushmpc::held::kLookahead)) {
                const uint64_t q = seq - uint64_t(pushmpc::held::kLookahead);
                // every frame up to q gets its plan, also frames that had no grid of their own (a discontinuity)
                for (uint64_t f = anyPlanQueued ? lastPlanQueued + 1 : q; f <= q; ++f) { PlanJob pj; pj.seq = f; pj.epoch = planEpoch; pj.plan = true; planJobs.push_back(std::move(pj)); }
                if (!anyPlanQueued || q > lastPlanQueued) { lastPlanQueued = q; anyPlanQueued = true; }
            }
        }
        planCv.notify_all();
        while (slotOf.size() > kIngressSlots) slotOf.erase(slotOf.begin());
    }
    // submit thread: may seq go to the graph (HeldFrames.h PlanReady)? Never waits: a frame stays in the queue while a
    // plan it needs is being made, and the next pump (a submit, the caller's poll) asks again. final (end of stream, pause,
    // the route going off): the plans not asked for yet are asked for now (their frames + kLookahead will not come).
    // The cascade's rule (s's parts' future ends, <= s + kLookahead, repaired first from their own plans) applies in
    // repair mode only: without the source repair there is no cascade to wait for.
    bool planReady(uint64_t seq, bool final, bool deadline = false) {
        std::lock_guard<std::mutex> lk(planMx);
        if (final && anyQueued && seq <= lastQueued && (!anyPlanQueued || lastPlanQueued < lastQueued)) {
            for (uint64_t q = anyPlanQueued ? lastPlanQueued + 1 : firstQueued; q <= lastQueued; ++q) { PlanJob pj; pj.seq = q; pj.epoch = planEpoch; pj.plan = true; planJobs.push_back(std::move(pj)); }
            lastPlanQueued = lastQueued; anyPlanQueued = true;
            planCv.notify_all();
        }
        pushmpc::held::PlanView v;
        v.havePlan = plans.count(seq) != 0;
        v.repairedAhead = repairedAhead.count(seq) != 0;
        v.anyQueued = anyQueued; v.lastQueued = lastQueued;
        v.anyDone = anyPlanDone; v.lastDone = lastPlanDone;
        const bool ok = pushmpc::held::PlanReady(seq, final, repairMode() && cascadeOn(), v, deadline);
        if (ok && deadline && !v.havePlan && !v.repairedAhead && v.anyQueued && seq <= v.lastQueued && !(v.anyDone && v.lastDone >= seq)) {
            ++planDeadlineGone;   // P361 (per graph)
            if (planDeadlineGone <= 6 || std::chrono::duration<double, std::milli>(Clock::now() - planDeadlineLast).count() >= 250.0) {
                planDeadlineLast = Clock::now();
                veyra::log::info("pushcore", std::format("queue: source frame {} went at the presentation deadline without its plan (planned up to {}){}: no repair or hold compose for it ({} such frame(s) this graph)",
                    seq, v.anyDone ? std::to_string(v.lastDone) : std::string("none"), drainGate.On() ? " (drain)" : "", planDeadlineGone));
            }
        }
        return ok;
    }
    void startPlanner() {
        if (planner.joinable()) return;
        { std::lock_guard<std::mutex> lk(planMx); planStop = false; planJobs.clear(); plans.clear(); anyPlanDone = false; lastPlanDone = 0; }
        planner = std::thread([this] { plannerLoop(); });
    }
    void stopPlanner() {
        if (!planner.joinable()) return;
        { std::lock_guard<std::mutex> lk(planMx); planStop = true; }
        planCv.notify_all();
        planner.join();
    }
    void plannerLoop() {
        using namespace pushmpc::held;
        uint64_t epoch = UINT64_MAX;
        noiseFloor.Reset();   // the thread runs per graph: a new clip or a rebuilt graph learns its noise again
        for (;;) {
            PlanJob j;
            {
                std::unique_lock<std::mutex> lk(planMx);
                planCv.wait(lk, [&] { return planStop || !planJobs.empty(); });
                if (planStop) return;
                plBacklogMax = std::max(plBacklogMax, planJobs.size());
                j = std::move(planJobs.front()); planJobs.pop_front();
            }
            const auto jobT = Clock::now();
            if (j.epoch != epoch) { epoch = j.epoch; gridOf.clear(); regionOf.clear(); whollyHeld.clear(); repeatSeq.clear(); cadenceHist.Reset(); meanOf.clear(); objOf.clear(); marksOf.clear(); holdOf.clear(); camFixOf.clear(); filmSwitchOf.clear(); ptsOf.clear(); filmTime.Reset(); slidX.clear(); slidY.clear(); }
            if (!j.plan) {
                ptsOf[j.seq] = j.pts; while (ptsOf.size() > 8) ptsOf.erase(ptsOf.begin()); classifyRegion(j.seq, std::move(j.grid), j.wholly, j.repeat, j.drawn);
                const double ms = msSince(jobT); ++plClassN; plClassMs += ms; plClassMax = std::max(plClassMax, ms);
                continue;
            }
            PlanResult r;
            try {
                auto frameAt = [&](uint64_t q) -> const RegionFrame* { auto it = regionOf.find(q); return it == regionOf.end() ? nullptr : &it->second; };
                auto gridAt = [&](uint64_t q) -> const CellGrid* { auto it = gridOf.find(q); return it == gridOf.end() ? nullptr : &it->second; };
                // P44: also for Camera only's hold compose (no span stream): the drawn evidence needs the exact partial holds (CPU only)
                if (spanVfgOk || holdOn) r.groups = PlanRepairs(j.seq, frameAt, gridAt, kLookahead, PhaseShape::Linear, noiseFloor.Threshold(), &cadenceHist, &planStats);
                { static const bool noLayIn = testOff("layin"); if (noLayIn) r.groups.clear(); }   // TEST ONLY (round 17): planned, nothing laid in
                if (auto h = holdOf.find(j.seq); h != holdOf.end()) { r.hold[0] = std::move(h->second[0]); r.hold[1] = std::move(h->second[1]); holdOf.erase(h); }
                const auto wh = whollyHeld.find(j.seq);
                r.wholly = wh != whollyHeld.end() && wh->second;
                r.repeat = repeatSeq.count(j.seq) != 0;
                if (const auto g = gridOf.find(j.seq); g != gridOf.end() && g->second.cell) r.cellPx = float(g->second.cell);
            } catch (...) { r.groups.clear(); }
            planThr = noiseFloor.Threshold(); planNoise = noiseFloor.Value();
            if (planStats.trace) {   // PUSHMPC_REPAIR_TRACE=1 (test only): every judged part of the plan (round 16)
                for (const auto& q : planStats.parts)
                    veyra::log::info("pushcore", std::format("repair trace: source frame {} part {} -> {}: {} cells, {} interior, {} redrawn at d1: {}", q[0], q[1], q[2], q[3], q[4], q[5], q[6] ? "held as drawn" : "laid in"));
                planStats.parts.clear();
            }
            { const double ms = msSince(jobT); ++plPlanN; plPlanMs += ms; plPlanMax = std::max(plPlanMax, ms); }
            {
                std::lock_guard<std::mutex> lk(planMx);
                if (j.epoch == planEpoch) {
                    plans[j.seq] = std::move(r);
                    lastPlanDone = anyPlanDone ? std::max(lastPlanDone, j.seq) : j.seq; anyPlanDone = true;
                }
                while (plans.size() > 32) plans.erase(plans.begin());
            }
            planCv.notify_all();
        }
    }
    // planner thread
    void classifyRegion(uint64_t seq, pushmpc::held::CellGrid grid, bool wholly, bool repeat = false, bool drawn = false) {
        if (!grid.ok()) return;
        auto prev = gridOf.find(seq - 1);
        whollyHeld[seq] = wholly;
        while (whollyHeld.size() > 16) whollyHeld.erase(whollyHeld.begin());
        if (repeat) repeatSeq.insert(seq); else repeatSeq.erase(seq);
        while (repeatSeq.size() > 16) repeatSeq.erase(repeatSeq.begin());
        if (prev != gridOf.end() && seq > 0) {
            // a repeat's coding noise is not the clip's noise floor (it is louder than a drawing's hold)
            if (wholly && !repeat) noiseFloor.Push(pushmpc::held::CellChangeP99(prev->second, grid));
            regionOf[seq] = pushmpc::held::CompareRegions(prev->second, grid, noiseFloor.Threshold());
            // round 16: a phase-locked repeat shows the frame before it: nothing changed (its coding noise is no part); one
            // with a mover of its own is not a pure repeat (planned as it is, not wholly held)
            if (repeat && pushmpc::held::RepeatHasMover(regionOf[seq], uint32_t(pushmpc::held::kMinGroupShare * double(regionOf[seq].cells)) + 1)) {
                repeat = false; whollyHeld[seq] = false; repeatSeq.erase(seq); ++repeatMovers;
            }
            if (repeat) pushmpc::held::MarkRepeat(regionOf[seq]);
            cadenceHist.Push(seq, regionOf[seq]);
        }
        gridOf[seq] = std::move(grid);
        if (holdOn) holdClassify(seq, drawn);
        while (gridOf.size() > 16) gridOf.erase(gridOf.begin());     // d0 - 1 (the step signature) .. s + kCascadeLookahead
        while (regionOf.size() > 16) regionOf.erase(regionOf.begin());
    }
    // the RGB copy of a source frame (converted once, cached in a small ring)
    RgbSlot* rgbOf(uint64_t seq) {
        for (auto& r : rgbSlots) if (r.seq == seq) return &r;
        auto it = slotOf.find(seq);
        if (it == slotOf.end()) return nullptr;
        auto& r = rgbSlots[rgbNext++ % rgbSlots.size()];
        if (!repairPass.toRgb(imm.Get(), inSlots[it->second].tex.Get(), r.tex.Get(), (stream.width + 1) & ~1u, (stream.height + 1) & ~1u)) return nullptr;
        if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(rgb)")) return nullptr;
        r.seq = seq; r.readyValue11 = value11;
        return &r;
    }
    // the plan of seq off the planner, if it is there (never waits: planReady let the frame go only once its plan and its
    // future ends' plans were made; at the end of a stream a missing one is skipped)
    bool takePlan(uint64_t seq, PlanResult& out) {
        std::lock_guard<std::mutex> lk(planMx);
        auto it = plans.find(seq);
        if (it == plans.end()) return false;
        out = std::move(it->second); plans.erase(it);
        if (holdOn) {
            // P40: where the content is not drawn (the live-action gate closed), a flash / impact hold needs the still gate
            if (transientsWanted() && !animationGate()) { stillFilter(seq, out.hold[0]); stillFilter(seq, out.hold[1]); }
            holdReady[seq] = { std::move(out.hold[0]), std::move(out.hold[1]) }; while (holdReady.size() > 32) holdReady.erase(holdReady.begin());
        }
        if (holdSplit) clipRepairToSplit(out, seq);
        return true;
    }
    // repairs the held parts of p's frame in place (its ingress slot), before the graph takes it. The full cascade
    // (research P8, HeldFrames.h CascadeEnds): the frames its parts' pairs end at are repaired first, from their own
    // plans, so a part's pair has repaired frames at both ends (d0 is behind p and was repaired when it went to the graph)
    // Round 7 (RepairSequence.h): the repair of repJob.p as a sequence of steps, the same steps in the same order as before
    // (the cascade's future ends, then the frame itself); each step's lay-in follows its span work at once (the GPU wait).
    void repairStart() {
        using namespace pushmpc::held;
        lowSpanPoll();
        Pending& p = repJob.p;
        repJob.own = false;
        if (repairedAhead.erase(p.seq)) { repSeq.Start({}, false); return; }   // repaired already, as a future end of a frame before it
        collectRepairTimes();
        if (!takePlan(p.seq, repJob.plan)) { ++repairWhy[2]; repSeq.Start({}, false); return; }
        repJob.own = true;
        repSeq.Start(cascadeOn() ? CascadeEnds(repJob.plan.groups, p.seq) : std::vector<uint64_t>{}, true);
    }
    // runs the steps; done = every step's lay-in issued (the frame may go to the graph; always within this call)
    int repairAdvance(bool& done) {
        using Act = pushmpc::held::RepairSequence::Act;
        done = false;
        for (;;) {
            uint64_t e = 0;
            switch (repSeq.Next(e)) {
            case Act::RepairEnd: {
                if (repairedAhead.count(e)) break;
                auto w = waiting.find(e);
                if (w == waiting.end()) break;
                PlanResult pe;
                if (!takePlan(e, pe)) { ++cascadeMissed; break; }
                const int rc = repairWith(w->second, pe, false);
                if (rc != PUSHCORE_OK) return rc;
                repairedAhead.insert(e); ++cascadeEnds;
                break;
            }
            case Act::RepairOwn: {
                while (repairedAhead.size() > 16) repairedAhead.erase(repairedAhead.begin());
                const int rc = repairWith(repJob.p, repJob.plan, true);
                if (rc != PUSHCORE_OK) return rc;
                break;
            }
            case Act::Done:
                done = true;
                return PUSHCORE_OK;
            }
        }
    }
    // the lay-in of layIn on the D3D11 context: one pass lays every part into the frame's ingress slot (via the scratch: it
    // reads the slot and writes the scratch), the masks disjoint (AssignOwners), with detail matching (research P6). The
    // caller queued the D3D11 context's GPU wait for the span work before it
    int issueLayIn() {
        const LayIn& j = layIn;
        Pending* target = nullptr;
        if (j.own) target = &repJob.p;
        else if (auto w = waiting.find(j.seq); w != waiting.end()) target = &w->second;
        ++layIns;
        if (!target) return PUSHCORE_OK;   // the cascade end left the queue (not expected: it is behind the frame)
        const uint32_t w = (stream.width + 1) & ~1u, h = (stream.height + 1) & ~1u;
        std::vector<const std::vector<uint8_t>*> partMasks;
        ID3D11Texture2D* partTex[pushmpc::RegionRepair::kMaxParts] = {};
        for (uint32_t i = 0; i < j.produced; ++i) { partMasks.push_back(&j.masks[i]); partTex[i] = repSlots[i].tex.Get(); }
        bool any = false;
        if (!repairPass.setMasks(imm.Get(), partMasks, j.mw, j.mh, std::max(0.5f, 8.0f * float(stream.width) / 3840.0f / j.cellPx)) ||
            !repairPass.repair(imm.Get(), inSlots[j.slot].tex.Get(), partTex, j.produced, repairOut.Get(), w, h, j.shifts, !repairDetailOff())) ++repairWhy[7];
        else {
            imm->CopySubresourceRegion(inSlots[j.slot].tex.Get(), 0, 0, 0, 0, repairOut.Get(), 0, nullptr);
            if (hrFail(imm4->Signal(fence11.Get(), ++value11), "D3D11 Signal(repair)")) return PUSHCORE_ERROR;
            for (uint32_t i = 0; i < j.produced; ++i) repSlots[i].readyValue11 = value11;
            // the RGB copy of this frame (if any) is stale now
            for (auto& r : rgbSlots) if (r.seq == j.seq) r.seq = UINT64_MAX;
            any = true; repairedParts += j.produced;
        }
        if (any) {
            imm4->Flush();
            target->copyValue = value11;   // the graph waits for the repaired slot
            ++repairedFrames; repairedWholly += j.wholly;
            repairedSeq.insert(j.seq);   // the route block's repaired share, counted when it goes to the graph
            while (repairedSeq.size() > 64) repairedSeq.erase(repairedSeq.begin());
            routeProof(j.seq, j.pts, j.wholly ? "a wholly held frame, by the source repair" : "a partly held frame, by the source repair");
            pendingRepairMs = costRepair.p50() > 0 ? costRepair.p50() : 3.0;
            if (!repairLogged) { repairLogged = true; veyra::log::info("pushcore", std::format("source repair: first repaired frame {} ({} part(s), first pair {} -> {} at t {:.2f}, threshold {:.1f} codes)", j.seq, j.groups, j.firstFrom, j.firstTo, j.firstT, planThr.load())); }
            if (repairLines < 40 || planStats.trace) { ++repairLines; veyra::log::info("pushcore", std::format("source repair: lay-in for source frame {} (pts {:.3f} s), {} part(s), {}", j.seq, double(j.pts) / 1e7, j.produced, j.wholly ? "wholly held" : "partly held")); }
        }
        return PUSHCORE_OK;
    }
    // the drawn evidence of one planned frame (the content gate, animationGate): wholly held frames and exact partial holds
    void pushDrawnEvidence(const PlanResult& plan, uint64_t seq, int64_t pts) {
        using namespace pushmpc::held;
        bool exact = false;
        for (const auto& g : plan.groups) exact |= IsExactRepeat(g);
        // round 16: a phase-locked repeat (a pulldown) is repaired as a wholly held frame, but it says nothing about drawings
        const DrawnPush d = DrawnEvidencePush(plan.repeat, plan.wholly, exact);
        evidence.Push(d.evidence);
        partialEvidence.Push(d.partial);
        if (planStats.trace) veyra::log::info("pushcore", std::format("repair trace: evidence at source frame {} (pts {:.3f} s): {}", seq, double(pts) / 1e7,
            plan.repeat ? "a repeat (none)" : plan.wholly ? "wholly held" : exact ? "an exact partial hold" : "none"));
    }
    int repairWith(Pending& p, PlanResult& plan, bool own) {
        using namespace pushmpc::held;
        auto& groups = plan.groups;
        const bool wholly = plan.wholly;
        pushDrawnEvidence(plan, p.seq, p.pts);
        if (groups.empty()) { ++repairWhy[2]; return PUSHCORE_OK; }
        // round 18 (HeldFrames.h LayInAllowed): a partly held frame steps aside (its held parts keep their source drawing)
        if (!LayInAllowed(wholly, plan.repeat)) { ++partlyKept; return PUSHCORE_OK; }
        // round 18 (HeldFrames.h LayInPart): of a wholly held frame only the whole-frame plan (repeat, pan) is laid in; P51
        // (HoldPlan.h LayInPartFor): Camera only by its own rule, the whole-frame plan only (no hold compose: Full's rule)
        { const AnimMode rm = holdOn ? RepairModeOf(holdMode[0], holdMode[1]) : AnimMode::Full;
          const size_t before = groups.size(); groups.erase(std::remove_if(groups.begin(), groups.end(), [rm](const RepairGroup& g) { return !LayInPartFor(rm, g); }), groups.end());
          partsKept += before - groups.size(); if (groups.empty()) { ++repairWhy[2]; return PUSHCORE_OK; } }
        // Decisions per (part, span), made at the span's first frame and kept for the whole span (a part repaired at s and
        // not at s + 1 would step forward and back): the live-action gate (a wholly held frame always passes) and the
        // budget, 85 % of a source frame at p95 for the graph and the repair together. Over it, at most one new span per
        // frame, the largest part first; when the graph alone is over it, no new partial span.
        {
            for (auto it = spanDecision.begin(); it != spanDecision.end();) { if (std::get<1>(it->first) <= p.seq) it = spanDecision.erase(it); else ++it; }
            const double budget = 0.85 * sourceIntervalMs(), graphP95 = costFull.pct(0.95), repP95 = costRepair.pct(0.95);
            static const bool noBudget = testOff("budget");   // TEST ONLY (round 17): every span admitted (deterministic arms)
            const bool graphOver = !noBudget && graphP95 > 0 && graphP95 >= budget;
            const bool over = !noBudget && (graphOver || (graphP95 > 0 && repP95 > 0 && graphP95 + repP95 > budget));
            std::sort(groups.begin(), groups.end(), [](const RepairGroup& x, const RepairGroup& y) { return x.cells > y.cells; });
            // round 17: a wholly held frame needs the drawn evidence too (a dropped frame of a game or a camera recording is
            // wholly held); a phase-locked repeat (a pulldown: a copy of the frame before by measurement) does not, nor a
            // wholly held frame inside a locked cadence (irregular dropped frames never lock)
            const RepairGateWhy gw = RepairGate(animationGate(), wholly, plan.repeat, cadenceLockedSeq.count(p.seq) != 0);
            const bool gate = gw != RepairGateWhy::Closed;
            ++gateWhy[size_t(gw)];
            if (planStats.trace && !groups.empty()) veyra::log::info("pushcore", std::format("repair trace: gate at source frame {} (pts {:.3f} s): {}", p.seq, double(p.pts) / 1e7,
                gw == RepairGateWhy::Drawn ? "drawn evidence" : gw == RepairGateWhy::Repeat ? "a phase-locked repeat" : gw == RepairGateWhy::LockedCadence ? "a wholly held frame in a locked cadence" : "closed"));
            // over the budget, a span that would be dropped goes to the lazy VFG Low stream when it runs and fits
            const bool lowRoute = !spanIsFlow && !spanMid && spanQuality > 0;
            const bool lowOk = lowRoute && lowReady();
            bool admittedNew = false, lowNew = false;
            std::vector<RepairGroup> keep;
            routes.clear();
            for (auto& g : groups) {
                const auto key = std::make_tuple(g.d0, g.d1, g.pairFrom);
                auto it = spanDecision.find(key);
                if (it == spanDecision.end()) {
                    int why = -1;
                    SpanRoute route = SpanRoute::Main;
                    if (!gate) why = 0;
                    else if (g.redrawn) why = 9;   // round 16: redrawn at the span's first frame: held as drawn for the whole span
                    else if (!wholly && graphOver) why = 1;
                    else if (over && admittedNew) {
                        route = lowRoute ? lowPolicy.RouteOverBudget(lowOk, graphP95, repP95, 0.0, budget, lowNew) : SpanRoute::Drop;
                        if (route == SpanRoute::Low) lowNew = true; else why = 8;
                    }
                    if (why >= 0) route = SpanRoute::Drop;
                    it = spanDecision.emplace(key, uint8_t(route)).first;
                    if (why >= 0) ++repairWhy[why]; else if (route == SpanRoute::Main) admittedNew = true;
                }
                if (it->second != uint8_t(SpanRoute::Drop)) { keep.push_back(std::move(g)); routes.push_back(it->second); }
            }
            groups.swap(keep);
            if (groups.empty()) return PUSHCORE_OK;
        }
        const float cellPx = plan.cellPx;
        uint32_t produced = 0;
        // round 7: what the lay-in needs, kept until it is issued (the parts' masks copied; their span frames in repSlots)
        LayIn job;
        job.seq = p.seq; job.own = own; job.slot = p.slot; job.wholly = wholly; job.pts = p.pts; job.cellPx = cellPx;
        job.groups = uint32_t(groups.size()); job.firstFrom = groups[0].pairFrom; job.firstTo = groups[0].d1; job.firstT = groups[0].t;
        for (size_t gi = 0; gi < groups.size(); ++gi) {
            const auto& g = groups[gi];
            if (produced >= pushmpc::RegionRepair::kMaxParts) break;
            RgbSlot& rs = repSlots[produced];
            const bool low = gi < routes.size() && routes[gi] == uint8_t(SpanRoute::Low);
            if (low && !lowReady()) { ++repairWhy[5]; continue; }   // released under a running span (not expected: 600 idle frames)
            // the pair: from d0, or from the substitution frame (a part redrawn inside the span and kept: HeldFrames.h)
            RgbSlot* a = rgbOf(g.pairFrom); RgbSlot* b = rgbOf(g.d1);
            if (!a || !b || a == b) { ++repairWhy[3]; continue; }
            if (spanMid) {
                // a midpoint stream: phase t by halving (twos exact; threes 0.25 / 0.75 from the cached midpoint M)
                const MidpointPlan mp = PlanMidpoints(g.t, 2);
                const uint64_t ready = std::max(a->readyValue11, b->readyValue11);
                bool ok = true;
                if (mp.calls == 1) ok = midpoint(a->res.Get(), g.pairFrom, b->res.Get(), g.d1, rs, ready);
                else {
                    if (midA != g.pairFrom || midB != g.d1) {
                        midA = midB = UINT64_MAX;
                        ok = midpoint(a->res.Get(), g.pairFrom, b->res.Get(), g.d1, midSlot, ready);
                        if (ok) { midA = g.pairFrom; midB = g.d1; }
                    }
                    const uint64_t mKey = (1ull << 63) | (g.pairFrom << 20) | g.d1;   // M's key as an input of the stream
                    if (ok) ok = mp.side[1] == 0 ? midpoint(a->res.Get(), g.pairFrom, midSlot.res.Get(), mKey, rs, ready)
                                                 : midpoint(midSlot.res.Get(), mKey, b->res.Get(), g.d1, rs, ready);
                }
                if (!ok) { midA = midB = midLast = UINT64_MAX; ++repairWhy[5]; continue; }
                if (std::fabs(mp.t - g.t) > 1e-3f) { ++midApprox; midErrSum += std::fabs(mp.t - g.t); }
            } else if (spanIsFlow) {
                // PushFlow: pack the pair at t (only the time plane when the pair is the one it holds), run, resolve
                auto* l = regionBegin(); if (!l) return PUSHCORE_ERROR;
                ring.queue()->Wait(fence11in12.Get(), std::max(a->readyValue11, b->readyValue11));
                if (rs.readyValue11) ring.queue()->Wait(fence11in12.Get(), rs.readyValue11);
                const bool same = pairA == g.pairFrom && pairB == g.d1;
                barrier(l, a->res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                barrier(l, b->res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                const bool packed = spanFlow.pack(l, a->res.Get(), b->res.Get(), g.t, same, g.pairFrom + 1, g.d1 + 1);
                if (!regionSubmit()) return PUSHCORE_ERROR;
                const bool ran = packed && spanFlow.infer();
                l = regionBegin(); if (!l) return PUSHCORE_ERROR;
                barrier(l, rs.res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
                const bool copied = ran && spanFlow.resolve(l, a->res.Get(), b->res.Get(), rs.res.Get());
                barrier(l, rs.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
                barrier(l, a->res.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
                barrier(l, b->res.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
                if (!regionSubmit()) return PUSHCORE_ERROR;
                if (!packed) { pairA = pairB = UINT64_MAX; ++repairWhy[4]; continue; }
                if (!ran) { pairA = pairB = UINT64_MAX; ++repairWhy[5]; continue; }
                if (!copied) { ++repairWhy[6]; continue; }
                pairA = g.pairFrom; pairB = g.d1;
            } else {
            // the VFG span stream of this span: the main one, or the lazy Low one (each holds its own pair and parity)
            auto& sv = low ? spanLow : spanVfg;
            uint64_t& hA = low ? lowPairA : pairA; uint64_t& hB = low ? lowPairB : pairB; int& par = low ? lowParity : pairParity;
            // the pair into the span stream (parity: A then B), unless it holds it already
            if (hA != g.pairFrom || hB != g.d1) {
                auto* l = regionBegin(); if (!l) return PUSHCORE_ERROR;
                ring.queue()->Wait(fence11in12.Get(), std::max(a->readyValue11, b->readyValue11));
                const unsigned pa = unsigned(par), pb = unsigned(par ^ 1);
                barrier(l, a->res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
                barrier(l, b->res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
                using CaptureMode = veyra::pipeline::VfgBackend::CaptureMode;   // A: no pair test (reset); B: the A/B pair test
                const bool ok = sv.capture(l, a->res.Get(), pa, CaptureMode::ResetPair) && sv.capture(l, b->res.Get(), pb, CaptureMode::ComparePair);
                barrier(l, a->res.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
                barrier(l, b->res.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
                if (!regionSubmit() || !ok) { hA = hB = UINT64_MAX; ++repairWhy[4]; continue; }
                hA = g.pairFrom; hB = g.d1; par ^= 1;   // B's parity is the generate parity
            }
            const unsigned gp = unsigned(par);   // after the flip: the parity B went into
            if (!sv.generateAt(gp, g.t, 1)) { hA = hB = UINT64_MAX; ++repairWhy[5]; continue; }
            auto* l = regionBegin(); if (!l) return PUSHCORE_ERROR;
            if (rs.readyValue11) ring.queue()->Wait(fence11in12.Get(), rs.readyValue11);   // the last repair read it
            barrier(l, rs.res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            const bool copied = sv.copyOutput(l, rs.res.Get(), gp, g.t > 0.5f);
            lowParts += low && copied;
            barrier(l, rs.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            if (!regionSubmit()) return PUSHCORE_ERROR;
            if (!copied) { ++repairWhy[6]; continue; }
            }
            // this part's span frame is in rs: laid in below, all parts in one pass (camera residual: cells -> pixels)
            job.masks.push_back(g.mask);
            job.shifts[2 * produced] = g.shiftX * cellPx; job.shifts[2 * produced + 1] = g.shiftY * cellPx;
            job.mw = g.w; job.mh = g.h; ++produced;
            repairSubstitutions += g.pairFrom != g.d0; repairShifted += g.shiftX != 0.f || g.shiftY != 0.f; repairCarved += g.carved;
        }
        job.produced = produced;
        if (!produced) { regionEndTiming(); return PUSHCORE_OK; }
        // P51: the phase of a whole-frame lay-in, for the hold plan of the pair after it (composeHolds: CameraAfterLayIn)
        if (groups[0].whole) { wholeLaidOf[p.seq] = { groups[0].t, groups[0].d1 }; while (wholeLaidOf.size() > 16) wholeLaidOf.erase(wholeLaidOf.begin()); }
        // the D3D11 context waits on the GPU for the span work, and with it for every frame generation group queued before
        // it on the graph's queue (and so does every D3D11 command the host queues after it), but the CPU goes on and the
        // graph's queue stays fed (the only path since round 10: see repJob)
        imm4->Wait(fence12in11.Get(), value12);
        layIn = std::move(job);
        const int rc = issueLayIn();
        regionEndTiming();
        return rc;
    }
    // Copies (copy-mode egress) for the frames handed out in this poll.
    struct CopyJob { ID3D12Resource* src; uint32_t slot; };
    int flushCopies(std::vector<CopyJob>& jobs, uint64_t& signalled) {
        if (jobs.empty()) return PUSHCORE_OK;
        const uint32_t a = copyNext++ % kCopyLists;
        if (!allocatorFree(copyAllocValue[a], "copy egress list")) return fail("copy egress: the copy list's last copies did not finish");
        if (hrFail(copyAlloc[a]->Reset(), "copy allocator reset")) return PUSHCORE_ERROR;
        if (hrFail(copyList->Reset(copyAlloc[a].Get(), nullptr), "copy list reset")) return PUSHCORE_ERROR;
        for (const auto& j : jobs) {
            auto* dst = outSlots[j.slot].res.Get();
            D3D12_RESOURCE_BARRIER b[2]{};
            b[0].Type = b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[0].Transition = {j.src, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
            b[1].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
            copyList->ResourceBarrier(2, b);
            copyList->CopyResource(dst, j.src);
            std::swap(b[0].Transition.StateBefore, b[0].Transition.StateAfter);
            std::swap(b[1].Transition.StateBefore, b[1].Transition.StateAfter);
            copyList->ResourceBarrier(2, b);
        }
        if (hrFail(copyList->Close(), "copy list close")) return PUSHCORE_ERROR;
        // The D3D11 side must be done with every destination before the copy overwrites it.
        uint64_t release = 0;
        for (const auto& j : jobs) release = std::max(release, outSlots[j.slot].releaseValue);
        release = std::max(release, composeAfter11);   // round 6b: outputs composed on the D3D11 context (a deferred hold compose)
        if (release) ring.queue()->Wait(fence11in12.Get(), release);
        ID3D12CommandList* lists[] = {copyList.Get()};
        ring.queue()->ExecuteCommandLists(1, lists);
        if (hrFail(ring.queue()->Signal(fence12.Get(), ++value12), "D3D12 Signal(copy)")) return PUSHCORE_ERROR;
        copyAllocValue[a] = value12;
        signalled = value12;
        jobs.clear();
        return PUSHCORE_OK;
    }

    int pollOnce(PushCoreFrame* frames, uint32_t capacity, uint32_t& count) {
        using namespace veyra::pipeline;
        std::vector<CopyJob> jobs;
        std::vector<uint32_t> copyFrames;  // indices into frames[] awaiting the copy fence value
        while (count < capacity && !batches.empty()) {
            auto& b = batches.front();
            if (b.next >= b.out.batch.count) { batches.pop_front(); continue; }
            const uint32_t i = b.next;
            if (b.hold.pending) {   // round 6b: the deferred hold compose first (issued only once the GPU has the batch; no wait)
                bool ok = true;
                const auto tc = Clock::now(); const int rc = composeDeferred(b, ok); p419Compose += p419Ms(tc);
                if (rc != PUSHCORE_OK) return PUSHCORE_ERROR;
                if (!ok) break;
            }
            const auto tr = Clock::now(); const bool rf = graph->resolveFrame(b.out, i); p419Resolve += p419Ms(tr);
            if (!rf) break;
            auto& f = b.out.batch.frames[i];
            if (vplOn && f.kind == FrameKind::Real && f.lease) {
                // Intel VPL: the frames between the previous real frame and this one first (VplEgress job on the bridge)
                if (!b.vplDone) {
                    std::string why;
                    if (!b.vplStarted) {
                        if (vpl.start(f.lease->texture.Get(), b.readyValue, b.vplReset, why)) b.vplStarted = true;
                        else if (why.empty()) break;   // busy: the caller holds the generated textures; return frames first
                        else vplFailed(why);
                    }
                    if (vplOn && b.vplStarted) {
                        if (vpl.busy()) break;         // poll() waits for the job
                        if (vpl.finish(value12, b.vplGen, why)) {
                            b.vplReady = value12;
                            if (vpl.lastMs() > 0 && vplMs.size() < 64) vplMs.push_back(vpl.lastMs());
                            // the renderer's level: 1 = the 2X midpoint only, 2 = none (VPL's history is kept either way)
                            const uint32_t m = vpl.multiplier();
                            for (uint32_t k = 0; k < b.vplGen.size(); ++k) b.vplGen[k].slot |= int((k + 1) << 16);   // + the subframe
                            if (b.fgLevel >= 1 && !b.vplGen.empty()) {
                                std::vector<pushmpc::VplEgress::Gen> keep;
                                for (uint32_t k = 0; k < b.vplGen.size(); ++k) {
                                    const bool mid = b.fgLevel == 1 && k == (m % 2 == 0 ? m / 2 - 1 : 0);
                                    if (mid) keep.push_back(b.vplGen[k]); else { vpl.released(b.vplGen[k].slot & 0xFFFF, 0); ++st.skippedGenerated; }
                                }
                                b.vplGen.swap(keep);
                            }
                        } else vplFailed(why);
                    }
                    b.vplDone = true;
                }
                while (count < capacity && b.vplNext < b.vplGen.size()) {
                    const auto& g = b.vplGen[b.vplNext++];
                    const uint32_t sub = uint32_t(g.slot >> 16), m = std::max(2u, vpl.multiplier());
                    PushCoreFrame& o = frames[count];
                    o = {};
                    o.texture = g.texture;
                    o.readyFence = fence12in11.Get();
                    o.readyValue = b.vplReady;
                    o.kind = PUSHCORE_FRAME_GENERATED;
                    o.pts100ns = b.prevPts + (b.realPts - b.prevPts) * int64_t(sub) / int64_t(m);
                    o.sourceIndex = b.sourceIndex;
                    o.subframe = sub;
                    o.width = graph->workWidth(); o.height = graph->workHeight();
                    Lease l; l.kind = PUSHCORE_FRAME_GENERATED; l.vplSlot = g.slot & 0xFFFF;
                    o.lease = nextLease++;
                    leases.emplace(o.lease, std::move(l));
                    ++count; ++st.outputs; ++st.generated;
                }
                if (b.vplNext < b.vplGen.size() || count >= capacity) break;   // the caller's array is full: the real frame next time
            }
            if (f.kind == FrameKind::Generated && f.validity != GenerationValidity::Valid) {
                ++st.skippedGenerated; f.lease.reset(); ++b.next; continue;
            }
            if (helixFgGraph && f.kind == FrameKind::Generated && !helixFgTest.recorded && ++helixFgTest.count == kPortSelfTestFrames)
                testRecord(helixFgTest, true, std::format("HelixSR frame generation ran: {} valid generated frames", kPortSelfTestFrames));
            if (dmlVfgGraph && f.kind == FrameKind::Generated && !dmlVfgTest.recorded && ++dmlVfgTest.count == kPortSelfTestFrames)
                testRecord(dmlVfgTest, true, std::format("DirectML VFG ran: {} valid generated frames", kPortSelfTestFrames));
            if (portGraph && f.kind == FrameKind::Generated && !portRecorded && ++portValidGenerated == kPortSelfTestFrames)
                recordPortSelfTest(true, std::format("DLSS-G ran on the community port: {} valid generated frames", kPortSelfTestFrames));
            int outSlot = -1;
            ID3D11Texture2D* tex = nullptr;
            if (egressMode == PUSHCORE_EGRESS_COPY) {
                auto& slot = outSlots[outNext % outSlots.size()];
                if (slot.held) break;   // caller holds the whole ring: return frames first
                outSlot = int(outNext % outSlots.size());
                ++outNext;
                slot.held = true;
                tex = slot.tex.Get();
                jobs.push_back({f.lease->texture.Get(), uint32_t(outSlot)});
            } else {
                auto it = opened.find(f.lease->texture.Get());
                if (it == opened.end()) {
                    const auto to = Clock::now(); const bool od = openDirect(f.lease->texture.Get()); p419Open += p419Ms(to);
                    if (!od) return PUSHCORE_ERROR;   // e.g. an exclusion texture
                    it = opened.find(f.lease->texture.Get());
                }
                tex = it->second.Get();
            }
            PushCoreFrame& o = frames[count];
            o = {};
            o.texture = tex;
            // a deferred hold compose: its own D3D11 fence value (the GPU had the batch before it was issued)
            const bool composed = egressMode == PUSHCORE_EGRESS_DIRECT && b.hold.done11;
            o.readyFence = composed ? fence11.Get() : fence12in11.Get();
            o.readyValue = composed ? b.hold.done11 : b.readyValue;
            o.kind = f.kind == FrameKind::Real ? PUSHCORE_FRAME_REAL : PUSHCORE_FRAME_GENERATED;
            o.pts100ns = f.kind == FrameKind::Real ? b.realPts : f.pts100ns;
            o.sourceIndex = b.sourceIndex;
            o.subframe = f.subframe;
            o.width = graph->workWidth(); o.height = graph->workHeight();
            Lease l;
            l.kind = o.kind; l.parity = f.lease->slot; l.outSlot = outSlot;
            if (egressMode == PUSHCORE_EGRESS_DIRECT) l.graphLease = std::move(f.lease);
            else { copyFrames.push_back(count); }
            o.lease = nextLease++;
            leases.emplace(o.lease, std::move(l));
            if (egressMode == PUSHCORE_EGRESS_COPY) {
                // the graph lease may go once the copy is queued (same queue, in order)
                pendingCopyLeases.push_back(std::move(f.lease));
            }
            ++count; ++b.next; ++st.outputs;
            if (o.kind == PUSHCORE_FRAME_REAL) ++st.real; else { ++st.generated; if (!b.handoutSampled) { b.handoutSampled = true; noteHandout(b.handoff); } lateDiag(b.sourceIndex, b.toGraphMs, b.handoff, o.subframe, o.pts100ns); }
        }
        if (!jobs.empty()) {
            uint64_t v = 0;
            if (flushCopies(jobs, v) != PUSHCORE_OK) return PUSHCORE_ERROR;
            for (auto k : copyFrames) frames[k].readyValue = v;
            pendingCopyLeases.clear();
        }
        while (!batches.empty() && batches.front().next >= batches.front().out.batch.count) batches.pop_front();
        return PUSHCORE_OK;
    }
    std::vector<std::shared_ptr<veyra::pipeline::FrameLease>> pendingCopyLeases;
    // Intel VPL failing mid-stream: the real frames go on alone (never a black frame); the next reload tries the chain again
    void vplFailed(const std::string& why) {
        veyra::log::error("pushcore", "Intel VPL frame interpolation failed: " + why + "; real frames only from now on");
        vplOn = false; runFg = PUSHCORE_FG_NONE; multiplier = 1; fgFellBack = true; cutGuardOn = false;
        fgNote = "Intel VPL failed mid-stream (" + why.substr(0, 100) + "): none";
        vpl.dropJobs();
    }

    int poll(PushCoreFrame* frames, uint32_t capacity, uint32_t* countOut, uint32_t timeoutMs) {
        if (!graph) return fail("not open");
        uint32_t count = 0;
        const auto p0 = Clock::now(); double tPump = 0, tOnce = 0, tTim = 0; p419Compose = p419Resolve = p419Open = 0;   // P419
        // the queue: every poll moves it on as far as the test results and plans allow (a caller that polls until the
        // outputs of what it submitted are out, the VapourSynth route, needs no further submit for that); final = the
        // frames waiting for look-ahead go as they are: the queue switched off, the presentation deadline reached
        // (HeldFrames.h PastDeadline, with the caller's clock), or no source frame for 250 ms (end of stream, pause)
        if (gmHeld.on && msSince(lastIngest) > 250.0 && graph && (gmHeld.q || graph->nextFrameSlotAvailable())) {   // P686g: the q held frame goes into the queue (no slot needed)   // P418 (TEST ONLY): end of stream / pause: the held frame goes out as it is (P423: slot free only)
            veyra::log::info("pushcore", std::format("TEST ONLY grain merge: no submit for 250 ms, the held frame (pts {}) goes out unmerged (end/pause flush); merged {} unmerged {} so far", gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            if (gmHeldOut(false, gmHeld.copyValue, Clock::now()) != PUSHCORE_OK) return PUSHCORE_ERROR;
        }
        bool fin = false;
        if (queuedFrames()) {
            // P351: the deadline alone (not off, draining or idle) is told apart: its armed reads never wait
            const bool off = !queueOn() || drainGate.On();   // draining: nothing new will come
            const bool dl = !off && pumpFinal();
            const bool idle = msSince(lastIngest) > 250.0;
            fin = off || dl || idle;
            PumpSiteScope site(pumpSite, kSitePoll);
            const auto tp = Clock::now(); const int rp = pumpHeld(fin, false, dl && !idle); tPump = p419Ms(tp);
            if (rp != PUSHCORE_OK) return PUSHCORE_ERROR;
        }
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
        if (xefg) {
            // XeFG's outputs arrive from its own threads (the shim's captures): poll until one is there or the time is up
            for (;;) {
                if (pollXefg(frames, capacity, count) != PUSHCORE_OK) return PUSHCORE_ERROR;
                collectTimings();
                if (count || !timeoutMs || Clock::now() >= deadline) break;
                Sleep(1);
            }
            *countOut = count;
            return PUSHCORE_OK;
        }
        for (;;) {
            const auto t1 = Clock::now(); const int ro = pollOnce(frames, capacity, count); tOnce += p419Ms(t1);
            if (ro != PUSHCORE_OK) return PUSHCORE_ERROR;
            const auto t2 = Clock::now(); collectTimings(); tTim += p419Ms(t2);
            if (count || !timeoutMs || Clock::now() >= deadline) break;
            if (batches.empty()) break;
            // Wait for the GPU (fence event), or yield while the async VFG verdict lands.
            auto& b = batches.front();
            const auto& f = b.out.batch.frames[b.next];
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            // the poll's own waits (CPU) end at the deadline (a timeout is normal here); a lost device fails the poll
            if (b.hold.pending && fence12->GetCompletedValue() < b.readyValue) {
                // the batch's deferred hold compose comes next
                if (waitFence(fence12.Get(), b.readyValue, DWORD(std::max<long long>(1, left))) == pushmpc::fence::Wait::Lost) return fail("poll: the device was removed");
            } else if (vplOn && vpl.busy()) {
                vpl.waitDone(uint32_t(std::max<long long>(1, left)));
            } else if (f.lease && !f.lease->ready() && f.lease->readyFenceObject) {
                if (waitFence(f.lease->readyFenceObject.Get(), f.lease->readyFence, DWORD(std::max<long long>(1, left))) == pushmpc::fence::Wait::Lost) return fail("poll: the device was removed");
            } else if (egressMode == PUSHCORE_EGRESS_COPY && outSlots[outNext % outSlots.size()].held) {
                break;   // nothing will change until the caller returns frames
            } else {
                Sleep(0);
            }
        }
        if (const double ms = p419Ms(p0), thr = p419Threshold(); ms > (thr <= 0.0 ? thr : thr + timeoutMs) && (thr <= 0.0 || p419Ms(p419Last) >= 250.0)) {
            p419Last = Clock::now();
            veyra::log::info("pushcore", std::format("P419 slow poll {:.1f} ms (timeout {} ms): pumpHeld {:.1f} (final {}), pollOnce {:.1f} (compose {:.1f}, resolveFrame {:.1f}, openDirect {:.1f}), collectTimings {:.1f}; handed out {}",
                ms, timeoutMs, tPump, fin, tOnce, p419Compose, p419Resolve, p419Open, tTim, count));
        }
        *countOut = count;
        return PUSHCORE_OK;
    }

    int presented(uint64_t token, ID3D11DeviceContext* c) {
        auto it = leases.find(token);
        if (it == leases.end()) return fail("unknown lease");
        if (c) {
            if (c != lastPresentCtx) {
                lastPresentCtx4.Reset();
                if (FAILED(c->QueryInterface(IID_PPV_ARGS(&lastPresentCtx4)))) return fail("context lacks ID3D11DeviceContext4");
                lastPresentCtx = c;
            }
            if (hrFail(lastPresentCtx4->Signal(fence11.Get(), ++value11), "D3D11 Signal(presented)")) return PUSHCORE_ERROR;
        }
        if (const int xs = it->second.xefgSlot; xs >= 0) {
            // XeFG route: the slot may take another capture once the caller's draw (signalled above) is done
            if (xefg) xefg->release(uint32_t(xs), c ? fence11in12.Get() : nullptr, c ? value11 : 0);
            leases.erase(it);
            return PUSHCORE_OK;
        }
        auto& l = it->second;
        if (l.vplSlot >= 0) { vpl.released(l.vplSlot, c ? value11 : 0); leases.erase(it); return PUSHCORE_OK; }
        if (egressMode == PUSHCORE_EGRESS_DIRECT) {
            // The real frame comes last in its batch, so its value also covers the batch's generated reads.
            if (l.kind == PUSHCORE_FRAME_REAL && value11) graph->presentationSubmitted(l.parity, fence11in12.Get(), value11);
        } else if (l.outSlot >= 0) {
            outSlots[size_t(l.outSlot)].releaseValue = value11;
            outSlots[size_t(l.outSlot)].held = false;
        }
        leases.erase(it);
        return PUSHCORE_OK;
    }

    void dropQueued() {
        vpl.dropJobs();
        batches.clear();
        holdSnapRing.Release();   // their deferred composes never come (the read values stay for the next copies)
        pendingCopyLeases.clear();
        if (xefg) { xefg->flush(); xlastPts = INT64_MIN; }
        clearHeldQueues();
        needReset = true;
    }

    int flush() {
        drainGate.End();     // a seek ends a drain: the reload it was for drops nothing of the new position
        gmHeldDrop("seek (flush)");   // P418 TEST ONLY
        clearHeldQueues();   // source frames from before the seek
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
        if (animeSr) animeSr->reset();   // AnimeSR's carry starts again after a seek
#endif
        if (!leases.empty()) return PUSHCORE_BUSY;
        dropQueued();
        return PUSHCORE_OK;
    }

    void teardownGraph() {
        // a self-test graph that closes cleanly before its result is not a failure: the next open tests again
        if (portGuardSet && !portRecorded) { setPortRunning(portUnlock(), {}); portGuardSet = false; }
        routeGraphEnded();
        testEnd(helixFgTest); helixFgGraph = false;
        testEnd(dmlVfgTest); dmlVfgGraph = false;
        testEnd(hlxFsrTest); hlxGraph = false;
        setPhase("teardown: draining the graph queue (GPU work of the old graph)");
        if (ring.initialized()) ring.drainQueue();
        dropQueued();
        if (xefg) {   // XeFG presents on the graph's queue: stop it before the graph goes
            setPhase("teardown: XeFG shutdown");
            const auto c = xefg->counters();
            veyra::log::info("pushcore", std::format("XeFG: {} presents, {} captured ({} real, {} generated, {} dropped), {} status errors, holds {} (skipped {}), "
                "XeLL sleep {:.1f} ms and Present {:.1f} ms per frame", c.presents, c.captures, c.real, c.generated, c.dropped, c.statusErrors, xholds, xholdsSkipped,
                c.presents ? c.sleepMsTotal / c.presents : 0.0, c.presents ? c.presentMsTotal / c.presents : 0.0));
            xefg->shutdown(); xefg.reset();
            if (xguard) { cutBase += xguard->cuts(); xguard.reset(); }
            for (auto& r : xreal) r.Reset();
            xlastPts = INT64_MIN; xlastGraphSource = 0;
            if (ring.initialized()) ring.drainQueue();
        }
        setPhase("teardown: source repair planner");
        stopPlanner();
        if (headN[1] + headN[2] + headN[3] + headN[4] + headN[5])   // round 14 (log only)
            veyra::log::info("pushcore", std::format("queue head held (this graph, armed): by a graph slot {:.0f} ms, by its repair under way {:.0f} ms, by the re-timer's look-ahead {:.0f} ms, by its test read {:.0f} ms, by its plan {:.0f} ms; free {:.0f} ms ({} pumps)",
                headMs[1], headMs[2], headMs[3], headMs[4], headMs[5], headMs[0], headN[0] + headN[1] + headN[2] + headN[3] + headN[4] + headN[5]));
        for (auto& v : headMs) v = 0; for (auto& v : headN) v = 0; headWhy = -1; p437Seq = p437HeadSeq = UINT64_MAX;   // P437
        if (plClassN || plPlanN)   // round 14 (log only): the planner thread's own time (the CPU it spends per source frame)
            veyra::log::info("pushcore", std::format("planner (this graph): {} frame(s) classified, mean {:.2f} ms, longest {:.2f} ms; {} plan(s), mean {:.2f} ms, longest {:.2f} ms; longest backlog {} job(s)",
                plClassN, plClassN ? plClassMs / double(plClassN) : 0.0, plClassMax, plPlanN, plPlanN ? plPlanMs / double(plPlanN) : 0.0, plPlanMax, plBacklogMax));
        plClassN = plPlanN = 0; plClassMs = plClassMax = plPlanMs = plPlanMax = 0; plBacklogMax = 0;
        if (spanVfgOk) {
            collectRepairTimes();
            veyra::log::info("pushcore", std::format("source repair: {} frames ({} wholly held), {} parts ({} substitution pairs, {} camera-residual shifts, {} cells carved); "
                "not repaired: spans gated {}, spans over budget {}, frames with no part {}, no RGB copy {}, capture {}, generate {}, copy {}, composite {}; spans held back (one new span per frame over budget) {}; "
                "GPU per repaired frame p50 {:.2f} p95 {:.2f} ms; cell threshold {:.1f} codes (noise p99 {:.2f}); animation evidence {:.1f} %; cascade: {} future ends repaired first, {} without a plan in time; midpoint stream: {} calls, {} parts at an approximate phase (mean error {:.3f} of a span)",
                repairedFrames, repairedWholly, repairedParts, repairSubstitutions, repairShifted, repairCarved,
                repairWhy[0], repairWhy[1], repairWhy[2], repairWhy[3], repairWhy[4], repairWhy[5], repairWhy[6], repairWhy[7], repairWhy[8],
                costRepair.p50(), costRepair.pct(0.95), planThr.load(), planNoise.load(), 100.0 * evidence.Ratio(), cascadeEnds, cascadeMissed, midCalls, midApprox, midApprox ? midErrSum / double(midApprox) : 0.0)
                + std::format("; round 16: {} spans held as drawn (redrawn at their first frame: not laid in), {} part judgements redrawn, {} phase-locked repeats found ({} of them with a mover of their own: planned per cell)", repairWhy[9], planStats.redrawn, repeatCad.Repeats(), repeatMovers)
                + std::format("; round 17 gate: {} frames closed, {} by the drawn evidence, {} phase-locked repeats, {} wholly held in a locked cadence", gateWhy[0], gateWhy[1], gateWhy[2], gateWhy[3])
                + std::format("; round 18: {} partly held frames left as they are, {} per-cell parts of wholly held frames held as drawn", partlyKept, partsKept));
            // the lay-ins issued (one path since round 10: the deferred lay-in was removed)
            veyra::log::info("pushcore", std::format("source repair lay-ins: {}, each after the D3D11 context's GPU wait for its span work (the GPU wait: shipped)", layIns));
        }
        if (holdOn) holdLogClose();
        routeLogClose();
        if (haveSettings && settings.heldFrames != 0)   // P181 evidence (this instance so far)
            veyra::log::info("pushcore", std::format("route disarms by pump (this instance so far): canSubmit {}, poll {}, submit tail {}, drain {}, other {}; canSubmit's own pump switched the queue off {} time(s), the slot rule refused {} of them ({} the answer before the fix let in); direct-path slot guard BUSY {}",
                disarmsBy[kSiteCanSubmit], disarmsBy[kSitePoll], disarmsBy[kSiteSubmitTail], disarmsBy[kSiteDrain], disarmsBy[kSiteOther], canSubmitQueueOff, canSubmitQueueOffRefused, canSubmitQueueOffOldYes, directSlotBusy));
        if (grainMergeTest())   // P671g TEST ONLY: the hold's closed totals at the end of the stream (entered = merged + unmerged + dropped + held now)
            veyra::log::info("pushcore", std::format("TEST ONLY grain merge totals (this instance): entered {} = merged {} + unmerged {} + dropped {} + held now {} ({}); route-switch merged {} cut {}; BUSY by site 1..5: {} {} {} {} {} (sum {}, st.busy {}); canSubmit refusals by the queue-held frame {}",
                gmHeldEntered, gmHeldMerged, gmHeldPlain, gmHeldDropped, gmHeld.on ? 1 : 0, gmHeldEntered == gmHeldMerged + gmHeldPlain + gmHeldDropped + (gmHeld.on ? 1u : 0u) ? "closed" : "OPEN: count mismatch",
                gmSwitchMerged, gmSwitchCut, gmBusySite[1], gmBusySite[2], gmBusySite[3], gmBusySite[4], gmBusySite[5], gmBusySite[1] + gmBusySite[2] + gmBusySite[3] + gmBusySite[4] + gmBusySite[5], uint64_t(st.busy), gmQHeldRefused));
        if (submittedCount) stageLog("graph closed");   // the stage block of this graph (measured only); the next graph starts empty
        stage.clear(); stageLogNext = {};
        if (armedReadsLater || armedWaitFinal || armedWaitRing || armedAbsent || armedDeadlineSkips || armedDeadlineDeferred || deadlineFlushes != deadlineGraphBase || planDeadlineGone)   // round 12: this graph's armed reads
            veyra::log::info("pushcore", std::format("armed test reads (this graph): {} frame(s) read later without a CPU wait; waits over 0.5 ms: {} at the release, {} for the result ring; {} result(s) not there (answered at once, not comparable); deadline state, not waited for: {} deferred at the head, {} released without their result; presentation deadline reached {} time(s); {} frame(s) went at the deadline without their plan",
                armedReadsLater, armedWaitFinal, armedWaitRing, armedAbsent, armedDeadlineDeferred, armedDeadlineSkips, deadlineFlushes - deadlineGraphBase, planDeadlineGone));
        armedReadsLater = armedWaitFinal = armedWaitRing = armedAbsent = armedDeadlineSkips = armedDeadlineDeferred = 0; deadlineSkipLinesBase = deadlineSkipLines; armedLaterSeq = UINT64_MAX; deadlineGraphBase = deadlineFlushes;
        lateDiagGraphBase = lateDiagLines; lateDiagSeen = 0; leadHist.clear(); ingestWallOf.clear();   // P343: per graph
        clearHandout(); planDeadlineGone = 0;   // P361: per graph
        if (readCalls)   // round 7: the test reads that had to wait (the -Step mpcread proof and its cost; this instance so far)
            veyra::log::info("pushcore", std::format("test reads that wait: {} calls, {} took over 0.5 ms, {:.1f} ms in all, longest {:.1f} ms ({})", readCalls, readWaited, readWaitMs, readWaitMax,
                readFenceCached == 0 ? "TEST ONLY switch PUSHMPC_READ_FENCE 0: inside Map, under the D3D11 device's lock" : "a CPU wait on the fence, outside the D3D11 device's lock"));
        if (readAheadCached >= 0 && (tPairs || readCalls))   // round 9: the -Step mpcstart proof (frames held by the rule ahead of the deadline)
            veyra::log::info("pushcore", std::format("test reads ahead of the deadline: {} frame(s) waited only for the rule one source interval before it ({})", readAheadWaits,
                readAheadCached == 0 ? "TEST ONLY switch PUSHMPC_TRANSIENT_READ_AHEAD 0: the rule is off" : "shipped"));
        setPhase("teardown: span streams (VFG Low / flow / midpoint)");
        if (spanLowInit.joinable()) spanLowInit.join();
        if (lowMade || lowPolicy.Dropped())
            veyra::log::info("pushcore", std::format("source repair: VFG Low span stream made {} time(s) ({} with the open), released {} time(s) while playing; {} parts repaired on it, {} spans still dropped over the budget",
                lowMade, lowEager, lowReleased, lowParts, lowPolicy.Dropped()));
        spanLow.shutdown(); spanLowState = 0; lowMade = lowReleased = lowParts = lowEager = 0; lowPolicy = {};
        spanVfg.shutdown(); spanFlow.shutdown(); shutdownMid(); spanVfgOk = false; spanIsFlow = false; rgbSlots.clear(); for (auto& rs : repSlots) rs = {}; repairOut.Reset(); repairPass.forgetViews();
        opened.clear(); outSlots.clear();
        setPhase("teardown: Intel VPL / VSR");
        vpl.shutdown(); vplOn = false; ivsr.reset(); ivsrOn = false;
        if (graph) setPhase("teardown: graph shutdown (NGX features, VFG, RTX VSR, CUDA frees)");
        if (graph) { graph->shutdown(); cutBase += graph->cutGuardCuts(); cutsSeen.store(cutBase, std::memory_order_relaxed); graph.reset(); }
    }

    // M2c: PushFPS's live path (EngineController: requiresGraphRebuild() false and the same node order ->
    // EnhanceGraph::applySettings, no drain, no history reset). Anything else needs reload().
    veyra::engine::EnhancementSettings loadedSettings;
    std::optional<veyra::engine::ChainRuntimeOrder> loadedOrder;
    int applySettingsLive() {
        using namespace veyra;
        if (!graph) return fail("not open");
        const auto t = Clock::now();
        if (haveSettings && (settings.fgBackend != builtFg || settings.srMethod != builtSr || settings.fgTier != builtTier || (settings.cutGuard != 0) != builtGuard || (settings.subtitleHold != 0) != builtSubtitles || (settings.heldFrames != 0) != builtHeld || settings.animationMode != builtAnimMode || settings.holdFlags != builtHoldFlags || settings.animeSrModel != builtAnimeSr || (settings.hudLock != 0) != builtHud)) {
            // round 15a: the log names what changed (the user's log said only the list; the holds were it)
            std::string what;
            auto add = [&](bool changed, std::string n) { if (changed) what += (what.empty() ? "" : ", ") + n; };
            add(settings.fgBackend != builtFg, "frame generation method"); add(settings.srMethod != builtSr, "upscaler");
            add(settings.fgTier != builtTier, "frame generation tier"); add((settings.cutGuard != 0) != builtGuard, "cut guard");
            add((settings.subtitleHold != 0) != builtSubtitles, "Subtitle Hold"); add((settings.heldFrames != 0) != builtHeld, "held-frame re-timing");
            add(settings.animationMode != builtAnimMode, "animation mode"); add(settings.animeSrModel != builtAnimeSr, "anime upscaler");
            add((settings.hudLock != 0) != builtHud, "HUD Lock");
            add(settings.holdFlags != builtHoldFlags, std::format("holds 0x{:X} -> 0x{:X} (1 flash / impact, 2 line art, 4 sign hold, 8 on every video, 32 strict sign gate, 64 pop-in)", builtHoldFlags, settings.holdFlags));
            veyra::log::info("pushcore", "frame generation method, upscaler, cut guard, Subtitle Hold, HUD Lock or held-frame re-timing changed: graph rebuild (changed: " + what + ")");
            return PUSHCORE_NEEDS_REBUILD;
        }
        // the stages outside the graph (Intel VSR, Intel VPL) are sized at build time: a change of what they do rebuilds
        if ((ivsrOn || vplOn) && haveSettings && ((settings.sr != 0) != builtIntelSr || settings.srTarget != builtIntelTarget || settings.multiplier != builtIntelMult)) {
            veyra::log::info("pushcore", "Intel VSR / VPL settings changed: graph rebuild");
            return PUSHCORE_NEEDS_REBUILD;
        }
        if (zludaSr && zludaFailed) { veyra::log::info("pushcore", "RTX VSR through ZLUDA stopped: graph rebuild (FSR)"); return PUSHCORE_NEEDS_REBUILD; }
        engine::EnhancementSettings s;
        std::optional<engine::ChainRuntimeOrder> order;
        const uint32_t retimeWas = retimeK;   // the probe's loadSettings recomputes it (only a build uses it)
        settingsProbe = true;
        const bool loaded = loadSettings(s, order);
        settingsProbe = false;
        // round 15a: the multiplier per source frame the new settings ask for (loadSettings builds it up for re-timed spans
        // when the graph would be built larger for them; retimeK then holds the asked one)
        const uint32_t askK = s.multiplier >= 2 ? (retimeK >= 2 ? retimeK : s.multiplier) : 1u;
        retimeK = retimeWas;
        if (!loaded) return PUSHCORE_NEEDS_REBUILD;
        // a new multiplier no higher than the graph's own runs on this graph (liveMultiplierOk): for the rest of the checks
        // the settings keep the graph's built multiplier. So does the multiplier running now when it is below the built one
        // (a live change before it): another live change (deband, sharpening) must not read as a multiplier change
        const bool liveK = askK != multiplier && liveMultiplierOk(askK);
        if (liveK || (fg && askK >= 2 && askK == multiplier)) s.multiplier = loadedSettings.multiplier;
        if (engine::requiresGraphRebuild(loadedSettings, s) || !(order == loadedOrder)) {
            veyra::log::info("pushcore", "settings change needs a graph rebuild");
            return PUSHCORE_NEEDS_REBUILD;
        }
        auto next = engine::PlayerOptions::from(s, order);
        if (cfgSr >= 0) next.sr = cfgSr != 0;
        if (cfgFg >= 0) next.fg = cfgFg != 0;
        if (cfgMultiplier >= 2) next.fgMultiplier = uint32_t(std::clamp(cfgMultiplier, 2, int(PUSHCORE_MAX_MULTIPLIER)));
        if (next.sr != options.sr || next.fg != options.fg || next.nr != options.nr || (next.fg && next.fgMultiplier != options.fgMultiplier) ||
            next.settings.useHdrPreview(gd.hdrInput, stream.displayHdr != 0) != gd.hdrOutput) {
            veyra::log::info("pushcore", "settings change needs a graph rebuild (stages or HDR output)");
            return PUSHCORE_NEEDS_REBUILD;
        }
        if (cfgVfgQuality >= 0) s.vfgQuality = pushmpc::dmlvfg::ClampQuality(dmlVfgGraph, uint32_t(cfgVfgQuality));   // P639: the running graph's route
        const bool videoChanged = !s.sameActiveVideoParameters(loadedSettings);
        if (videoChanged && !graph->applySettings(s)) {
            veyra::log::info("pushcore", "EnhanceGraph::applySettings refused the change: graph rebuild");
            return PUSHCORE_NEEDS_REBUILD;
        }
        loadedSettings = s;
        options = next;
        resolveHdrHint();
        const uint32_t kWas = multiplier;
        if (liveK) setLiveMultiplier(askK);
        veyra::log::info("pushcore", std::format("settings {} in {:.1f} ms (no rebuild){}", videoChanged || liveK ? "applied live" : "stored, nothing on the GPU changed", msSince(t),
            liveK ? std::format(": frame generation {}x per source frame (was {}x) on the graph built for {}x; the upscaler, the NGX core, the sign hold and HUD Lock stay as they are", multiplier, kWas, graphMultiplier) : std::string()));
        // round 15a: a host that drained for this change (mpv's re-decide: pushcore_drain before it) gets no reload now,
        // and the reload was what ended the drain: it ends here, so source frames are taken again
        if (drainGate.On()) { veyra::log::info("pushcore", std::format("drain: ended by the live apply after {:.0f} ms (no reload; source frames are taken again)", msSince(drainStart))); drainGate.End(); }
        return PUSHCORE_OK;
    }
    // Round 15a (the user's 29.97 anime: six rebuilds in 80 s, each ~2.5 s of source frames at 1x between stretches of
    // 180-240 fps; 1.4 s of each was the RTX VSR model load): a new frame generation multiplier no higher than the one the
    // graph was built for runs on the graph as it is. EnhanceGraph::process takes the multiplier per pair (previewMultiplier:
    // PushFPS's own adaptive frame generation switches it per pair; the held-frame re-timing's span calls use it), so a
    // step down, and back up to the built one, needs no rebuild: no drain, no source frames shown meanwhile. The graph's
    // own multiplier stays its ceiling (a higher one rebuilds). Only for the graph's own multi-frame methods that take any
    // multiplier per pair here (VFG, PushFlow); the stages outside the graph (Intel VPL, XeFG, Intel VSR) and DLSS-G
    // (its multi-frame counts) rebuild as before, as does a multiplier a host forces (cfgMultiplier).
    bool liveMultiplierOk(uint32_t k) const {
        if (!graph || !fg || vplOn || xefg || ivsrOn || cfgMultiplier >= 2 || k < 2 || k > graphMultiplier) return false;
        // VFG: every multiplier per pair (the held-frame re-timing's span calls ran VFG at per-pair multipliers up to 16);
        // PushFlow: within the range PushFPS's own adaptive frame generation switches it per pair on real hardware
        // (veyra/engine/DisplayFgBudget.h displayFgMultiplierSelectable: 2..4); above it, a rebuild as before
        if (runFg == PUSHCORE_FG_VFG && ctx.adapter().vendorId != 0x10DE) return false;   // P633: DirectML VFG rebuilds
        return runFg == PUSHCORE_FG_VFG || (runFg == PUSHCORE_FG_PUSHFLOW && graphMultiplier <= 4);
    }
    void setLiveMultiplier(uint32_t k) {
        const uint32_t was = multiplier;
        // the stage block and the graph cost windows were measured at the old multiplier: logged and started again, as a
        // new graph's (Auto's learned costs and the budget rules read them per multiplier)
        if (submittedCount) stageLog("frame generation multiplier changed live");
        stage.clear(); stageLogNext = {};
        costFull.clear(); costReduced.clear(); costFirst.clear(); costFirstBatch.clear(); costFast.clear(); clearHandout();
        liveTimingsUpTo = sequence;   // the pairs given to the graph so far: their timings are dropped (collectTimings)
        multiplier = k;
        retimer.SetK(k);
        // the calls the re-timer queued already (their frames not given to the graph yet) are asked at the new multiplier
        for (auto& r : readyGraph) r.multiplier = pushmpc::held::CallMultiplier(r.gap, k, graphMultiplier);
        // the description the hosts show (status, logs): the multiplier per source frame first, the graph's own after it
        const std::string from = std::format(" {} (quality/tier", descMult), to = multText();
        if (const size_t at = description.find(from); at != std::string::npos) description.replace(at + 1, descMult.size(), to);
        descMult = to;
        veyra::log::info("pushcore", std::format("frame generation: {}x per source frame from the next frame given to the graph (was {}x; the graph's own {}x)", k, was, graphMultiplier));
    }
    uint64_t liveTimingsUpTo = 0;   // graph source frame ids up to here ran before the last live multiplier change
    std::string descMult;   // the multiplier part of the description (multText at the build, then at each live change)
    std::string multText() const { return multiplier == graphMultiplier ? std::format("{}X", multiplier) : std::format("{}X (graph {}X)", multiplier, graphMultiplier); }

    int reload() {
        if (!leases.empty()) return PUSHCORE_BUSY;
        gmHeldDrop("reload without a drain first (pushcore_drain hands it on; the graph is torn down here)");   // P423 TEST ONLY
        // a host that drained first (pushcore_drain) has nothing inside any more; without it the rest is dropped, as before
        if (const uint64_t left = pendingOut(); left)
            veyra::log::info("pushcore", std::format("reload: {} frame(s) still inside are dropped ({} source frame(s) queued){}", left, queuedFrames(), drainGate.On() ? " (the drain was cut short)" : ""));
        drainGate.End();     // warm-up submits, then the caller's
        const auto t = Clock::now();
        int r = PUSHCORE_ERROR;
        {
            GraphHold lk(this, "reload: waiting for the graph lock (another instance builds or closes)", "reload: graph lock taken");
            teardownGraph();
            haveReal = false; needReset = true;
            setPhase("reload: build (NGX core, VFG, RTX VSR init)");
            r = buildGraph();
        }
        if (r == PUSHCORE_OK && !(flags & PUSHCORE_FLAG_NO_WARMUP)) { setPhase("reload: warm-up (first frames through the new graph)"); warmUp(); }
        veyra::log::info("pushcore", std::format("reload {} in {:.0f} ms", r == PUSHCORE_OK ? "done" : "failed", msSince(t)));
        setPhase("idle");
        return r;
    }

    // Runs a few synthetic frames through the new graph so its first-use stalls (RTX VSR's first evaluate,
    // ~65 ms, and VFG's first pair) happen here, on the opening thread, and not on the first real frames.
    bool gpuOnlyInput = false;   // set during a PUSHCORE_FLAG_WARMUP_GPU_ONLY warm-up
    void warmUp() {
        const auto t = Clock::now();
        const bool gpuOnly = (flags & PUSHCORE_FLAG_WARMUP_GPU_ONLY) != 0;
        gpuOnlyInput = gpuOnly;
        struct Reset { bool& b; ~Reset() { b = false; } } resetGpuOnly{gpuOnlyInput};
        warming = true;   // the synthetic frames are all the same picture: straight to the graph
        ComPtr<ID3D11Texture2D> tex;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = (stream.width + 1) & ~1u; d.Height = (stream.height + 1) & ~1u; d.MipLevels = 1; d.ArraySize = 1;
        const bool p010 = stream.format == PUSHCORE_INPUT_P010;
        d.Format = p010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        // limited-range black: Y 16, UV 128 (P010 keeps the value in the top 10 bits)
        const size_t bpp = p010 ? 2 : 1;
        std::vector<uint8_t> init(size_t(d.Width) * d.Height * 3 / 2 * bpp);
        const size_t ySize = size_t(d.Width) * d.Height * bpp;
        if (p010) {
            auto* p = reinterpret_cast<uint16_t*>(init.data());
            for (size_t i = 0; i < ySize / 2; ++i) p[i] = uint16_t(16 << 8);
            for (size_t i = ySize / 2; i < init.size() / 2; ++i) p[i] = uint16_t(128 << 8);
        } else {
            std::memset(init.data(), 16, ySize);
            std::memset(init.data() + ySize, 128, init.size() - ySize);
        }
        D3D11_SUBRESOURCE_DATA sd{init.data(), UINT(d.Width * bpp), 0};
        if (FAILED(d11->CreateTexture2D(&d, &sd, &tex))) { warming = false; veyra::log::info("pushcore", "warm-up skipped: no texture"); return; }
        // P290: a seamless swap's graph warms up next to the playing graph; its frame-generation groups (24-39 ms) and
        // the playing graph's (~30 ms) cannot both fit a source interval, so the playing graph's frames went late before
        // the handover. The handover re-seeds "after a reset" anyway. PUSHMPC_SWAP_WARMUP: light (default, a1) = the seed
        // group only; reduced (a2) = the 3 frames, frame-generation groups midpoint only; full = as a cold start.
        int warmFrames = 3;
        warmReduced = false;
        if (swapOpen) {
            const char* e = std::getenv("PUSHMPC_SWAP_WARMUP");
            const std::string mode = e && *e ? std::string(e) : std::string("light");
            if (mode == "full") veyra::log::info("pushcore", "warm-up: full (swap, PUSHMPC_SWAP_WARMUP=full): seed + frame-generation groups before the handover");
            else if (mode == "reduced") {
                warmReduced = true;
                veyra::log::info("pushcore", std::format("warm-up: reduced (swap, PUSHMPC_SWAP_WARMUP=reduced): seed + frame-generation groups {} before the handover",
                                                         multiplier > 2 ? "midpoint only" : "(2X: the midpoint is the whole group)"));
            } else {
                warmFrames = 1;
                veyra::log::info("pushcore", "warm-up: light (swap): seed group only, the frame-generation groups run after the handover");
            }
        }
        const int64_t step = stream.fpsNum > 0 && stream.fpsDen > 0 ? int64_t(10000000.0 * stream.fpsDen / stream.fpsNum) : 417083;
        uint32_t frames = 0, outputs = 0;
        bool ok = true;
        auto drainSome = [&](uint32_t timeoutMs) {
            PushCoreFrame f[16]; uint32_t n = 0;
            if (poll(f, 16, &n, timeoutMs) != PUSHCORE_OK) return false;
            for (uint32_t k = 0; k < n; ++k) { presented(f[k].lease, gpuOnly ? nullptr : imm.Get()); ++outputs; }
            return true;
        };
        for (int i = 0; i < warmFrames && ok; ++i) {
            // return what the graph produced so its two real-frame slots free up
            for (int spin = 0; !canSubmit() && spin < 400 && ok; ++spin) ok = drainSome(5);
            if (!ok || submit(tex.Get(), 0, i * step, i == 0 ? PUSHCORE_SUBMIT_DISCONTINUITY : 0) != PUSHCORE_OK) { ok = false; break; }
            ++frames;
        }
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        while (ok && !batches.empty() && Clock::now() < deadline) ok = drainSome(10);
        if (!leases.empty()) {
            std::vector<uint64_t> left;
            for (auto& kv : leases) left.push_back(kv.first);
            for (auto l : left) presented(l, nullptr);
        }
        if (!gpuOnly) imm4->Flush();
        if (ring.initialized()) ring.drainQueue();
        dropQueued();
        haveReal = false; needReset = true;
        st = {}; timings.clear(); submittedCount = 0; ingestSeq = 0; warming = false; warmReduced = false; clearHeldQueues(); heldRatio.Reset(); heldLogged = false; evidence.Reset(); partialEvidence.Reset(); costRepair.clear(); pendingRepairMs = 0;
        stage.clear(); stageLogNext = {};
        costCompose.clear(); costTest.clear(); graphMarks.clear(); repairedSeq.clear(); routeTimer.reset();   // the warm-up's frames are not the stream's route cost
        costFull.clear(); costReduced.clear(); costFirst.clear(); costFirstBatch.clear(); costFast.clear(); clearHandout(); decisionOf.clear(); inflight.clear(); coldGroups = {}; coldGroupsKept = 0;
        initCostWindows();
        if (graph) (void)graph->takeGpuTimings();
        veyra::log::info("pushcore", std::format("warm-up {}: {} frames in, {} out, {:.0f} ms", ok ? "done" : "incomplete", frames, outputs, msSince(t)));
        error.clear();
    }

    void close() {
        leases.clear();
        gmHeldDrop("close without a drain first (pushcore_drain hands it on; nothing is polled after close)");   // P423 TEST ONLY
        {
            GraphHold lk(this, "close: waiting for the graph lock (another instance builds or closes)", "close: graph lock taken");
            teardownGraph();
            setPhase("close: NGX core cache (keep warm or shut down)");
            checkDeviceLost();
            // P25: teardownGraph gave its VideoSuperRes back; a lost device's kept models go now
            if (deviceLost && ctx.initialized()) vfxpool::purge(ctx.device(), "device removed");
            if (sharedCache) {
                // keep the NGX core warm for the next file, unless the device is gone
                if (deviceLost) { (void)gSharedCache->close("device-removed"); gSharedDevice.Reset(); }
                gSharedCacheUser = nullptr;
                sharedCache = false;
            } else {
                ownCache.close("pushcore-close");
            }
            cache = nullptr;
        }
        setPhase("close: driver RTX VSR (D3D11 video processor)");
        qvsr.reset();
        setPhase("close: buffers, command ring, D3D11-on-12 bridge, D3D12 context");
        for (auto& s : inSlots) s = {};
        deband = pushmpc::Deband{}; debandEligible = false;
        if (grainMeterCTest() && mc.ok && !deviceLost) {   // P728g TEST ONLY: meter (c) close drain: blocking maps of the ring (at most 4 slots, close only), then its worker
            const auto t0 = Clock::now(); const int n = mcPoll(mc, true);
            const bool done = !mc.wk || mc.wk->DrainFor(std::chrono::milliseconds(3000));
            veyra::log::info("pushcore", std::format("TEST ONLY meter (c) close drain (P728g): {} table(s) read back at close, worker drain {} after {} ms; delivered {} fed {} dropped {} refused {} misses {}",
                n, done ? "done" : "timed out (the open shot is dropped)", std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count(), mc.got, mc.fed, mc.dropped, mc.refused, mc.miss));
        }
        if (mcTiles() && mcT.ok && !deviceLost) {   // P790g TEST ONLY: the same close drain for the tile-local (c) instance
            const auto t0 = Clock::now(); const int n = mcPoll(mcT, true);
            const bool done = !mcT.wk || mcT.wk->DrainFor(std::chrono::milliseconds(3000));
            veyra::log::info("pushcore", std::format("TEST ONLY meter (c) tile-local close drain (P790g): {} table(s) read back at close, worker drain {} after {} ms; delivered {} fed {} dropped {} refused {} misses {}",
                n, done ? "done" : "timed out (the open shot is dropped)", std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count(), mcT.got, mcT.fed, mcT.dropped, mcT.refused, mcT.miss));
        }
        if (grainMeterCTest()) mc = McState{};   // P728g: the (c) worker goes with the stream (the shot clock restarts at shot 1)
        if (mcTiles()) mcT = McState{};   // P790g
        if (grainMeterTest() && gmWorker) {   // TEST ONLY (P412): close waits up to 3 s for the worker to finish the shot in hand and log its table
            const auto t0 = Clock::now();
            const bool done = gmWorker->DrainFor(std::chrono::milliseconds(3000));
            veyra::log::info("pushcore", std::format("TEST ONLY grain meter: close drain {} after {} ms", done ? "done" : "timed out (the open shot is dropped)",
                                                     std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()));
        }
        gmResetStages();   // knob unset: no worker exists; set: an open shot the drain did not finish is dropped (logged by the worker)
        gmFormat = DXGI_FORMAT_UNKNOWN; gmW = gmH = 0; gmClock.Reset(); gmDedupe.Reset();
        if (grainMergeTest()) { gmHeldDrop("close"); gmm = GmmState{}; gm2 = Gm2State{}; }   // TEST ONLY (P410, P418, P452)
        if (gpuMeterAlignTest()) { gmA = Gm2State{}; gmF = Gm2State{}; gmADone = 0; gmFK0 = 0; }   // TEST ONLY (P515): the meter align set is rebuilt on the next capture
        clearHeldQueues(); held = pushmpc::HeldDetector{}; held2 = pushmpc::HeldDetector{}; heldEligible = held2Ok = false;
        copyList.Reset();
        for (auto& a : copyAlloc) a.Reset();
        if (ring.initialized()) ring.shutdown();
        vpl.shutdown(); ivsr.reset();
        fence11inBridge.Reset(); fence12inBridge.Reset();
        bridge.reset();
        fence11in12.Reset(); fence12.Reset();
        if (ctx.initialized()) ctx.shutdown();
        if (frame) { frame->data[0] = nullptr; av_frame_free(&frame); }
        if (waitEvent) { CloseHandle(waitEvent); waitEvent = nullptr; }
        if (readEvent) { CloseHandle(readEvent); readEvent = nullptr; }
        fence12in11.Reset(); fence11.Reset();
        lastPresentCtx4.Reset(); lastPresentCtx = nullptr;
        imm4.Reset(); imm.Reset(); d11_5.Reset(); d11_1.Reset(); d11.Reset();
        setPhase("closed");
    }
};

// ---------------------------------------------------------------------------------------------
// Fast start (PushMPC 1.0): pushcore_prewarm. The first open in a process creates the adapter's D3D12 device (~100 ms
// with its context) and initialises CUDA with the device's primary context for VFG (~80 ms). A background thread does
// both while the player is still connecting its filters and keeps them alive until the next open succeeded (the open
// then holds its own references, so the device and the context are found ready) or 30 s passed.
namespace prewarm {
std::mutex lock;
HANDLE release = nullptr;     // set by a successful open (or the timeout)
bool running = false;
std::string note;             // what the prewarm did, for the next open's log
// pushcore_prewarm2: the NGX core as well. NGX Init (~2 s on an RTX 5090: it loads and checks every feature the driver
// knows) needs only the D3D12 device, so it runs here, outside the graph lock, while the quick graph builds; the core is
// published into the process-wide cache under the key the full graph will build, and the full graph borrows it.
struct NgxJob { bool want = false; std::wstring runtimeDir; PushCoreSettings settings{}; };
int ngxState = 0;             // 1 = an NGX Init for gSharedCache runs now (graphs wait for it in waitNgx)
std::condition_variable ngxCv;
void waitNgx(veyra::ngx::NgxCoreCache* cache) {
    if (cache != gSharedCache) return;
    std::unique_lock<std::mutex> lk(lock);
    const auto t = Clock::now();
    const bool waited = ngxState == 1;
    ngxCv.wait_for(lk, std::chrono::seconds(15), [] { return ngxState != 1; });
    if (waited) veyra::log::info("prewarm", std::format("the graph waited {:.0f} ms for the NGX core of the prewarm", msSince(t)));
}
std::string ngxPrewarm(veyra::gfx::D3D12DeviceContext& ctx, const NgxJob& job) {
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
    if (ctx.adapter().vendorId == 0x10DE && !GetEnvironmentVariableW(L"VEYRA_TEST_VFX_SR_LEGACY", nullptr, 0)) {
        const auto dir = pipeline::VfgBackend::runtimeDirectory(job.runtimeDir);
        std::error_code ec;
        if (!dir.empty() && std::filesystem::is_regular_file(std::filesystem::path(dir) / L"nvngx_vsr.dll", ec)) key.vsrDirectory = std::filesystem::absolute(dir, ec).lexically_normal().wstring();
    }
    const bool enabled = !ngx::FgCompatibilitySession::requested(ctx.adapter().vendorId, ctx.adapter().deviceId) &&
                         !GetEnvironmentVariableW(L"VEYRA_TEST_DISABLE_NGX_CORE_REUSE", nullptr, 0);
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
        std::lock_guard<std::mutex> g(gGraphLock);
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
void run(uint64_t luid, NgxJob job) {
    const auto t0 = Clock::now();
    veyra::gfx::D3D12DeviceContext ctx;
    veyra::Status status = veyra::Status::Ok;
    veyra::gfx::DeviceContextDesc dd;
    dd.commandSlotCount = 1;
    dd.requiredLuid = luid;
    std::thread deband([] { pushmpc::Deband::precompile(); });   // the deband pass's shaders, in parallel
    const bool d3d = ctx.initialize(dd, status);
    const double d3dMs = msSince(t0);
    int cuDevice = -1; CuRelease cuRelease = nullptr; double cudaMs = -1;
    if (d3d && ctx.adapter().vendorId == 0x10DE) {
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
            d3d ? "ready" : "failed", d3dMs, cuDevice >= 0 ? "retained" : "not used", cudaMs, d3d ? narrow(ctx.adapter().description) : std::string("-"));
    }
    deband.join();
    if (d3d && job.want && ctx.adapter().vendorId == 0x10DE) {
        const std::string n = ngxPrewarm(ctx, job);
        std::lock_guard<std::mutex> lk(lock);
        note += "; " + n;
    }
    WaitForSingleObject(release, 30000);
    if (cuDevice >= 0 && cuRelease) cuRelease(cuDevice);
    if (ctx.initialized()) ctx.shutdown();
    std::lock_guard<std::mutex> lk(lock);
    running = false;
}
void done() {   // a successful open: it holds its own references now
    std::lock_guard<std::mutex> lk(lock);
    if (running && release) SetEvent(release);
}
}  // namespace prewarm

// ---------------------------------------------------------------------------------------------
// C ABI
extern "C" {

// F-T1 diagnostics (optional export, found with GetProcAddress, not in the ABI table): the step a reload / close /
// open of `core` is in now and for how long; core NULL: the instance that holds the process-wide graph lock and its
// step ("free" when none). Safe while another thread runs that instance; the caller keeps `core` alive (a filter
// asks before it abandons a reload whose thread then closes it). Writes a NUL-terminated line; PUSHCORE_OK.
__declspec(dllexport) int pushcore_debugPhase(PushCore* core, char* buffer, uint32_t size) {
    if (!buffer || !size) return PUSHCORE_ERROR;
    std::string line;
    try {
        if (core) {
            line = std::format("{} (for {:.0f} ms)", core->phase.load(), core->phaseMs());
        } else {
            std::lock_guard<std::mutex> h(gGraphHolderLock);
            line = gGraphHolder ? std::format("held by instance {} in: {} (for {:.0f} ms)", static_cast<const void*>(gGraphHolder), gGraphHolder->phase.load(), gGraphHolder->phaseMs())
                                : std::string("free");
        }
    } catch (...) { line = "unknown"; }
    const size_t n = std::min<size_t>(line.size(), size - 1);
    std::memcpy(buffer, line.data(), n); buffer[n] = 0;
    return PUSHCORE_OK;
}

// the player's filter is going away: nothing of the prewarm may stay (thread, device, CUDA context)
int pushcore_prewarmRelease(void) { try { prewarm::done(); } catch (...) {} return PUSHCORE_OK; }
static int startPrewarm(uint64_t adapterLuid, prewarm::NgxJob job) {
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
int pushcore_prewarm(uint64_t adapterLuid) { return startPrewarm(adapterLuid, {}); }
int pushcore_prewarm2(const PushCoreConfig* config, const PushCoreSettings* settings, uint64_t adapterLuid) {
    prewarm::NgxJob job;
    try {
        if (config && config->structSize >= sizeof(PushCoreConfig) && settings && copySettings(settings, job.settings)) {
            const PushCoreSettings& ps = job.settings;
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
    return startPrewarm(adapterLuid, job);
}

static std::atomic<int> gOpenInstances{0};   // host process GPU priority goes back to Normal with the last one

// Round 12b: the live quick-start graphs (opened with PUSHCORE_FLAG_QUICK_GRAPH, until their handover or close), so a full
// graph's open can see the gate the handover will carry (PushCore::lowSpanEager; HeldFrames.h QuickGateArmedFor)
static std::mutex gQuickLock;
static std::vector<PushCore*> gQuickLive;
static void quickRegister(PushCore* c) { std::lock_guard<std::mutex> lk(gQuickLock); gQuickLive.push_back(c); }
static void quickUnregister(PushCore* c) { std::lock_guard<std::mutex> lk(gQuickLock); gQuickLive.erase(std::remove(gQuickLive.begin(), gQuickLive.end(), c), gQuickLive.end()); }
static bool quickGateArmedFor(const PushCore& full) {
    std::lock_guard<std::mutex> lk(gQuickLock);
    std::vector<pushmpc::held::QuickGateSeen> live;
    for (const PushCore* q : gQuickLive)
        live.push_back({ q->hostDevice, q->stream.width, q->stream.height, q->stream.format, q->gateArmedNow.load(std::memory_order_relaxed) });
    return pushmpc::held::QuickGateArmedFor(live, full.hostDevice, full.stream.width, full.stream.height, full.stream.format);
}

uint32_t pushcore_abiVersion(void) { return PUSHCORE_ABI_VERSION; }
#ifdef PUSHMPC_HUD_LOCK_GATE
constexpr uint32_t kHudLockFeature = PUSHCORE_FEATURE_HUD_LOCK;   // the patch's gate and count (EnhanceGraph::setHudLockCompose)
#else
constexpr uint32_t kHudLockFeature = 0;
#endif
uint32_t pushcore_features2(void) { return PUSHCORE_FEATURE2_GRAIN | PUSHCORE_FEATURE2_EABI | PUSHCORE_FEATURE2_NR_DIALS; }
uint32_t pushcore_settingsExtent(void) { return uint32_t(sizeof(PushCoreSettings)); }
uint32_t pushcore_features(void) { return kHudLockFeature | PUSHCORE_FEATURE_DV_P5 | PUSHCORE_FEATURE_SR_FAMILY | PUSHCORE_FEATURE_DEBAND | PUSHCORE_FEATURE_CUT_HOLD | PUSHCORE_FEATURE_FG_METHODS | PUSHCORE_FEATURE_CUT_COUNT | PUSHCORE_FEATURE_HDR_PEAK | PUSHCORE_FEATURE_DV_P5_EXACT | PUSHCORE_FEATURE_SUBTITLE_HOLD | PUSHCORE_FEATURE_SUBTITLE_HOLD_AUTO | PUSHCORE_FEATURE_NVOF_FG | PUSHCORE_FEATURE_QUICK_VSR | PUSHCORE_FEATURE_FAST_START | PUSHCORE_FEATURE_VFG16 | PUSHCORE_FEATURE_PUSHFLOW16 | PUSHCORE_FEATURE_ZLUDA_VSR | PUSHCORE_FEATURE_AMDGPU_EP | PUSHCORE_FEATURE_TURING_DLSSG | PUSHCORE_FEATURE_HELIXSR | PUSHCORE_FEATURE_HELD_FRAMES | PUSHCORE_FEATURE_ANIME_SR | PUSHCORE_FEATURE_ANIME_HOLD | PUSHCORE_FEATURE_DRAIN | PUSHCORE_FEATURE_QUICK_GRAPH | PUSHCORE_FEATURE_ROUTE_STATE | PUSHCORE_FEATURE_FLASH_ONLY | pushmpc::selftest::features(); }

PushCore* pushcore_open(const PushCoreConfig* config, const PushCoreStreamInfo* stream, ID3D11Device* device,
                        char* errorBuffer, uint32_t errorBufferSize) {
    auto report = [&](const std::string& message) {
        if (errorBuffer && errorBufferSize) {
            const size_t n = std::min<size_t>(message.size(), errorBufferSize - 1);
            std::memcpy(errorBuffer, message.data(), n);
            errorBuffer[n] = 0;
        }
    };
    if (!config || config->structSize < sizeof(PushCoreConfig) || config->abiVersion != PUSHCORE_ABI_VERSION) { report("config version mismatch"); return nullptr; }
    if (!stream || stream->structSize < PUSHCORE_STREAM_INFO_SIZE_BASE || !stream->width || !stream->height) { report("bad stream info"); return nullptr; }
    PushCoreStreamInfo streamIn{};   // a caller built before chromaLocation passes the base size: the field stays 0
    std::memcpy(&streamIn, stream, std::min<size_t>(stream->structSize, sizeof(PushCoreStreamInfo)));
    streamIn.structSize = sizeof(PushCoreStreamInfo);
    stream = &streamIn;
    if (!device) { report("no D3D11 device"); return nullptr; }
    PushCore* core = nullptr;
    try {
        // RuntimePaths override first: shaders, runtimes and data then resolve from the PushFPS folder.
        const std::filesystem::path root = config->pushfpsDir && *config->pushfpsDir ? std::filesystem::path(config->pushfpsDir) : moduleDirectory();
        veyra::runtime::setApplicationRootOverride(root);
        if (config->shaderDir && *config->shaderDir) veyra::runtime::setShaderDirectoryOverride(config->shaderDir);
        if (config->logFile && *config->logFile) {
            // a second instance in the same process (the filter's quick-start graph, then the full one) keeps writing the
            // same file instead of truncating it
            static std::mutex logLock; static std::wstring logPath;
            std::lock_guard<std::mutex> lk(logLock);
            if (logPath != config->logFile && veyra::Logger::instance().openFile(config->logFile)) logPath = config->logFile;
            veyra::Logger::instance().setConsoleEnabled(false);
        }
        core = new PushCore();
        core->stream = *stream; core->intervalMeter.Reset(); core->measuredIntervalMs = 0.0;
        core->dataDir = config->dataDir ? std::wstring(config->dataDir) : (veyra::runtime::userDataDirectory() / L"user-data-2.0.0").wstring();
        core->runtimeDir = config->runtimeDir && *config->runtimeDir ? std::wstring(config->runtimeDir) : veyra::runtime::localRuntimeDirectory().wstring();
        core->cfgSr = config->sr; core->cfgFg = config->fg; core->cfgMultiplier = config->multiplier; core->cfgVfgQuality = config->vfgQuality;
        core->flags = config->flags;
        core->quickGraph = (config->flags & PUSHCORE_FLAG_QUICK_GRAPH) != 0;   // round 8: the route waits for the full graph
        core->swapOpen = tSwapNextOpen;   // P290: the lighter warm-up next to the playing graph
        core->hostDevice = device;   // round 12b: matches a full graph to the live quick graph whose gate it will take
        if (config->settings) {
            if (!copySettings(config->settings, core->settings)) { report("settings version mismatch"); delete core; return nullptr; }
            core->haveSettings = true;
        }
        if (core->quickGraph) veyra::log::info("pushcore", "quick-start graph (PUSHCORE_FLAG_QUICK_GRAPH): the held-frame route measures here and never arms; the live flash / impact hold runs as on every graph");
        if (const char* e = std::getenv("PUSHMPC_TEST_OFF"); e && *e) veyra::log::info("pushcore", std::string("TEST ONLY PUSHMPC_TEST_OFF: ") + e);
        if (grainMeterTest()) veyra::log::info("pushcore", "TEST ONLY PUSHMPC_TEST_GRAIN_METER=1: the grain meter's tile capture and read-back, its maths on a worker thread (per-band table once per shot)");
        core->gmClock.Reset(); core->gmDedupe.Reset();
        if (grainMergeTest()) veyra::log::info("pushcore", "TEST ONLY PUSHMPC_TEST_GRAIN_MERGE=1: the grain merge on the raw P010 source (test texture, not in the slot)");
        if (armedReadDefer()) veyra::log::info("pushcore", "TEST ONLY PUSHMPC_TEST_ARMED_READ_DEFER: submit's tail pump reads no held-frame test results");
        {
            // AMD NR on RX 9000 (lmxxf) runs PushFPS's HIP self-test in a child process first (issue 88); PushFPS uses its
            // own exe for it, pushcore the small pushcore_hip_preflight.exe beside this DLL
            const auto preflight = moduleDirectory() / L"pushcore_hip_preflight.exe";
            if (std::filesystem::exists(preflight)) veyra::pipeline::amdhip::setPreflightExecutable(preflight.wstring());
        }
        { std::lock_guard<std::mutex> lk(prewarm::lock); if (!prewarm::note.empty()) { veyra::log::info("prewarm", prewarm::note); prewarm::note.clear(); } }
        veyra::log::info("pushcore", std::format("open root={} shaders={} runtime={} data={}", narrow(root.wstring()),
                                                 narrow(veyra::runtime::shaderDirectory().wstring()), narrow(core->runtimeDir), narrow(core->dataDir)));
        int built = core->openDevices(device);
        if (built == PUSHCORE_OK) core->setupQuickVsr();
        if (built == PUSHCORE_OK) {
            PushCore::GraphHold lk(core, "open: waiting for the graph lock (another instance builds or closes)", "open: build (NGX core, VFG, RTX VSR init)");
            built = core->buildGraph();
        }
        core->setPhase(built == PUSHCORE_OK ? "open: warm-up" : "open: failed");
        if (built != PUSHCORE_OK) {
            report(core->error);
            core->close();
            delete core;
            return nullptr;
        }
        // round 12b: the VFG Low span stream with this full graph's open when the live quick graph's gate (what the
        // handover will carry) found held drawings (PushCore::lowSpanEager; never for live action, never on a quick graph)
        if (!core->quickGraph && core->spanVfgOk) {
            const bool quickArmed = quickGateArmedFor(*core);
            if (quickArmed) { core->setPhase("open: VFG Low span stream (the quick graph's gate found held drawings)"); core->lowSpanEager(true); core->setPhase("open: warm-up"); }
        }
        if (!(core->flags & PUSHCORE_FLAG_NO_WARMUP)) core->warmUp();
        core->setPhase("idle");
        prewarm::done();
        veyra::pipeline::pushMpcBeforeNgxCore = &prewarm::waitNgx;
        veyra::Logger::instance().flush();   // the open's timeline on disk now (a player's fast exit skips the buffered rest)
        ++gOpenInstances;
        core->description += std::format("; GPU priority class {}", veyra::gfx::gpuPriorityStatus().actual);
        if (core->qvsr.active()) core->description += std::format("; quick start: driver RTX VSR (D3D11) from {}x{}", core->qvsrSrcW, core->qvsrSrcH);
        if (core->quickGraph) quickRegister(core);   // round 12b: a full graph's open may look at its gate (until the handover or close)
        return core;
    } catch (const std::exception& e) {
        report(std::string("exception: ") + e.what());
    } catch (...) {
        report("unknown exception");
    }
    if (core) { core->close(); delete core; }
    return nullptr;
}

#define PUSHCORE_GUARD(core, expr)                                                         \
    if (!(core)) return PUSHCORE_ERROR;                                                   \
    if ((core)->deviceLost) return PUSHCORE_DEVICE_LOST;                                  \
    try { const int r_ = (expr); return (r_ == PUSHCORE_ERROR && (core)->checkDeviceLost()) ? PUSHCORE_DEVICE_LOST : r_; } \
    catch (const std::exception& e) { return (core)->fail(std::string("exception: ") + e.what()); } \
    catch (...) { return (core)->fail("unknown exception"); }

int pushcore_canSubmit(PushCore* core) { if (!core) return 0; try { return core->canSubmit() ? 1 : 0; } catch (...) { return 0; } }
int pushcore_submit(PushCore* core, ID3D11Texture2D* t, uint32_t slice, int64_t pts, uint32_t flags) { PUSHCORE_GUARD(core, core->submit(t, slice, pts, flags)); }
int pushcore_submit2(PushCore* core, ID3D11Texture2D* t, uint32_t slice, int64_t pts, uint32_t flags, const PushCoreSubmitTiming* timing) {
    PUSHCORE_GUARD(core, core->submit(t, slice, pts, flags, timing));
}
int pushcore_poll(PushCore* core, PushCoreFrame* frames, uint32_t capacity, uint32_t* count, uint32_t timeoutMs) {
    if (!count || !frames) return PUSHCORE_ERROR;
    *count = 0;
    PUSHCORE_GUARD(core, core->poll(frames, capacity, count, timeoutMs));
}
int pushcore_presented(PushCore* core, uint64_t lease, ID3D11DeviceContext* c) { PUSHCORE_GUARD(core, core->presented(lease, c)); }
int pushcore_reload(PushCore* core) { PUSHCORE_GUARD(core, core->reload()); }
int pushcore_applySettings(PushCore* core) { PUSHCORE_GUARD(core, core->applySettingsLive()); }
int pushcore_flush(PushCore* core) { PUSHCORE_GUARD(core, core->flush()); }
int pushcore_drain(PushCore* core, uint32_t on) { PUSHCORE_GUARD(core, core->drain(on != 0)); }
// round 8 (PUSHCORE_FEATURE_QUICK_GRAPH): the full graph takes the quick graph's route gate, or the quick graph stays
int pushcore_routeHandover(PushCore* quick, PushCore* full) {
    if (!quick || quick == full) return PUSHCORE_ERROR;
    try { quickUnregister(quick); } catch (...) {}   // round 12b: its gate is handed over (or it is the graph from here): no longer a quick graph to look at
    try {
        if (full) full->routeCarryFrom(*quick);
        else quick->quickStays();
        return PUSHCORE_OK;
    } catch (const std::exception& e) { return (full ? full : quick)->fail(std::string("exception: ") + e.what()); }
    catch (...) { return (full ? full : quick)->fail("unknown exception"); }
}
// round 8b (PUSHCORE_FEATURE_ROUTE_STATE): the gate across a reopen with one instance alive at a time; a new file
int pushcore_routeState(PushCore* core, void* buffer, uint32_t capacity, uint32_t* size) {
    if (!core || !size) return PUSHCORE_ERROR;
    try {
        const std::vector<uint8_t> b = core->routeGate.Export();
        *size = uint32_t(b.size());
        if (!buffer || capacity < b.size()) return PUSHCORE_ERROR;
        std::memcpy(buffer, b.data(), b.size());
        return PUSHCORE_OK;
    } catch (...) { return PUSHCORE_ERROR; }
}
int pushcore_routeAdopt(PushCore* core, const void* buffer, uint32_t size) {
    if (!core || !buffer) return PUSHCORE_ERROR;
    try { return core->routeAdopt(static_cast<const uint8_t*>(buffer), size) ? PUSHCORE_OK : PUSHCORE_ERROR; } catch (...) { return PUSHCORE_ERROR; }
}
int pushcore_routeReset(PushCore* core) {
    if (!core) return PUSHCORE_ERROR;
    try { core->routeResetForNewFile(); return PUSHCORE_OK; } catch (...) { return PUSHCORE_ERROR; }
}
// Seamless swap: the native NGX video upscaler hand-over (see pushcore_abi.h). 1 / 0 / < 0 pass through unchanged.
int pushcore_release_video_sr(PushCore* core) {
    if (!core) return PUSHCORE_ERROR;
    try { return core->graph ? core->graph->pushMpcReleaseVideoSr() : 0; } catch (...) { return PUSHCORE_ERROR; }
}
int pushcore_upgrade_video_sr(PushCore* core) {
    if (!core) return PUSHCORE_ERROR;
    try { return core->graph ? core->graph->pushMpcUpgradeVideoSr() : 0; } catch (...) { return PUSHCORE_ERROR; }
}
// P290: the next pushcore_open on the calling thread is a seamless swap's (its warm-up runs light, PUSHMPC_SWAP_WARMUP)
int pushcore_swap_next_open(int on) { tSwapNextOpen = on != 0; return PUSHCORE_OK; }
// P273: the next pushcore_open on the calling thread may take over a running graph's native upscaler (no second create)
int pushcore_video_sr_share_next_open(int on) {
    try { veyra::pipeline::EnhanceGraph::pushMpcVsrShareNextOpen(on != 0); return PUSHCORE_OK; } catch (...) { return PUSHCORE_ERROR; }
}
int pushcore_setSettings(PushCore* core, const PushCoreSettings* settings) {
    if (!core) return PUSHCORE_ERROR;
    if (settings && !copySettings(settings, core->settings)) return core->fail("settings version mismatch");
    core->haveSettings = settings != nullptr;
    return PUSHCORE_OK;   // the deband choice applies from the next submit; the rest with applySettings / reload
}
int pushcore_outputInfo(PushCore* core, PushCoreOutputInfo* info) {
    if (!core || !info || !core->graph) return PUSHCORE_ERROR;
    *info = {};
    info->width = core->graph->workWidth(); info->height = core->graph->workHeight();
    info->dxgiFormat = uint32_t(core->graph->outputFormat());
    info->multiplier = core->multiplier;
    info->egressMode = core->egressMode;
    info->adapterLuid = core->ctx.adapter().luid;
    info->hdrInput = core->hdrIn ? 1 : 0;
    info->hdrOutput = core->graph->hdr10Output() ? 1 : 0;
    info->hdrMetadataHint = core->hdrHint ? 1 : 0;
    info->hdrCurveNotApplied = core->hdrCurveOn ? 1 : 0;
    static_assert(sizeof(info->hdr10Metadata) == sizeof(DXGI_HDR_METADATA_HDR10), "HDR10 metadata layout");
    std::memcpy(&info->hdr10Metadata, &core->hdrMeta, sizeof(core->hdrMeta));
    const size_t n = std::min(core->description.size(), sizeof(info->description) - 1);
    std::memcpy(info->description, core->description.data(), n);
    return PUSHCORE_OK;
}
int pushcore_stats(PushCore* core, PushCoreStats* s) {
    if (!core || !s || s->structSize < PUSHCORE_STATS_SIZE_M2C) return PUSHCORE_ERROR;
    const uint32_t size = std::min<uint32_t>(s->structSize, uint32_t(sizeof(PushCoreStats)));
    core->st.structSize = size;
    core->st.debandActive = core->debandWanted() && core->deband.ready() && core->debandLogged > 0 ? 1u : 0u;
    core->st.debandMs = core->st.debandActive ? core->deband.medianMs() : -1.0;
    core->st.leasesOut = core->leases.size();
    core->st.pendingFrames = core->pendingOut();   // batches not handed out, XeFG's, the source frames pushcore holds for re-timing
    core->st.heldActive = core->heldDetecting() && !core->flashOnly() ? 1u : 0u;   // the test runs (the route itself may wait for held drawings; P40: not Animation Off's flash test)
    core->st.heldTested = core->flashOnly() ? 0u : uint32_t(core->heldRatio.Size());
    core->st.heldRatioPermille = core->flashOnly() ? 0u : uint32_t(core->heldRatio.Ratio() * 1000.0 + 0.5);
    core->st.heldGraphMultiplier = core->graphMultiplier;
    core->st.repairActive = core->repairOn() ? 1u : 0u;
    core->st.repairedFrames = core->repairedFrames;
    core->st.repairedParts = core->repairedParts;
    core->st.holdActive = core->holdOn ? 1u : 0u;
    core->st.animClass = core->animClassNow.load(std::memory_order_relaxed);
    core->st.holdPairs = core->holdPairs; core->st.holdFrames = core->holdFrames; core->st.holdFlashes = core->holdFlashes;
    core->st.animeSrModel = ~0u; core->st.animeSrMs = -1.f;
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
    if (core->animeSr && !core->animeSrFailed && core->runSr == PUSHCORE_SR_METHOD_PMML) { core->st.animeSrModel = core->animeSr->model(); core->st.animeSrMs = core->animeSr->lastMs(); }
#endif
    {
        const auto f = core->costFull.recentP50(std::chrono::milliseconds(3000));
        const auto r = core->costReduced.recentP50(std::chrono::milliseconds(3000));
        core->st.fullCostRecentMs = f.first; core->st.fullCostRecentN = f.second;
        core->st.reducedCostRecentMs = r.first; core->st.reducedCostRecentN = r.second;
        core->st.fullCostWindowMs = core->costFull.p50();
        core->st.reducedCostWindowMs = core->costReduced.p50();
        // the route block (round 6): measured only; the timings themselves are collected on the submit thread
        core->st.fullCostRecentP95Ms = core->costFull.recentPct(std::chrono::milliseconds(3000), 0.95);
        core->st.repairMsP50 = core->costRepair.p50(); core->st.repairMsP95 = core->costRepair.pct(0.95);
        core->st.composeMsP50 = core->costCompose.p50(); core->st.composeMsP95 = core->costCompose.pct(0.95);
        core->st.testMsP50 = core->costTest.p50(); core->st.testMsP95 = core->costTest.pct(0.95);
        const auto sh = core->routeShares();
        core->st.repairShare = sh.first; core->st.composeShare = sh.second;
        core->st.routeArmed = core->retimingOn() ? 1u : 0u;
    }
    if (s->structSize >= PUSHCORE_STATS_SIZE_STAGE_COST) {   // the stage block (measured only; collected on the submit thread, like the route block); only for a caller that reads it
        namespace sc = pushmpc::stagecost;
        auto& S = core->stage;
        const auto now = sc::Clock::now();
        auto q = [&](int k, double& p50, double& p95) { const auto x = S.w[size_t(k)].values(now); p50 = sc::Quantile(x, 0.5); p95 = sc::Quantile(x, 0.95); };
        auto& t = core->st;
        q(sc::Color, t.colorMsP50, t.colorMsP95); q(sc::Sr, t.srMsP50, t.srMsP95); q(sc::Flow, t.flowMsP50, t.flowMsP95);
        q(sc::FgBatch, t.fgBatchMsP50, t.fgBatchMsP95); q(sc::Fg1, t.fg1MsP50, t.fg1MsP95); q(sc::VideoHdr, t.videoHdrMsP50, t.videoHdrMsP95);
        q(sc::Unstaged, t.unstagedMsP50, t.unstagedMsP95);
        q(sc::HeldTest, t.heldTestMsP50, t.heldTestMsP95); q(sc::FlashTest, t.flashTestMsP50, t.flashTestMsP95);
        q(sc::ComposeLine, t.composeLineMsP50, t.composeLineMsP95); q(sc::ComposeFlash, t.composeFlashMsP50, t.composeFlashMsP95);
        q(sc::ComposeMask, t.composeMaskMsP50, t.composeMaskMsP95);
        t.stageSamples = S.graphFrames(now);
    }
    core->st.fgBackend = core->runFg;
    core->st.fgFallback = core->fgFellBack ? 1u : 0u;
    // route C: the plain-resize tier is reported as such, not as the RTX VSR that was asked for
    core->st.srMethod = core->runSr == PUSHCORE_SR_METHOD_RTX && core->srPlain.load(std::memory_order_relaxed) ? PUSHCORE_SR_METHOD_PLAIN : core->runSr;
    core->st.cutGuardActive = core->cutGuardOn ? 1u : 0u;
    // P492: the VFG fast model block (ladder rung 2): loaded = the engine really loaded it on this VFG graph (fastAsked after
    // vfgFastReady; false when the graph did not start, on every other route, and with the test switch off); fgFast is counted on submit
    core->st.vfgFastLoaded = core->fastLive() ? 1u : 0u;
    // P663: the live multiplier block: the one rule (liveMultiplierOk) is monotone in k (true for every 2..graphMultiplier once its
    // route test passes), so its value at 2 says whether every k up to the built multiplier can be set live
    core->st.liveMultiplierMax = core->liveMultiplierOk(2) ? core->graphMultiplier : 0u;
    core->st.cutGuardCuts = core->cutsSeen.load(std::memory_order_relaxed) + (core->xguard ? core->xguard->cuts() : 0);   // + the XeFG route's own guard
    core->st.subtitleHoldState = core->subtitleState.load(std::memory_order_relaxed);
    core->st.subtitleHoldPixels = core->subtitlePixels.load(std::memory_order_relaxed);
    core->st.hudLockState = core->hudState.load(std::memory_order_relaxed);
    core->st.hudLockPixels = core->hudPixels.load(std::memory_order_relaxed);
    core->st.hudLockMovingPixels = core->hudMoving.load(std::memory_order_relaxed);
    core->st.quickVsr = core->qvsr.active() ? 1u : 0u;
    std::snprintf(core->st.fgNote, sizeof(core->st.fgNote), "%s", core->fgNote.c_str());
    (void)size;
    pushmpc::CopyStatsPrefix(s, core->st, uint32_t(sizeof(PushCoreStats)));   // never past the caller's structSize (stats_copy.h)
    return PUSHCORE_OK;
}
int pushcore_takeGpuTimings(PushCore* core, PushCoreGpuTiming* samples, uint32_t capacity, uint32_t* count) {
    if (!core || !count) return PUSHCORE_ERROR;
    *count = 0;
    try { core->collectTimings(); } catch (...) {}
    while (*count < capacity && !core->timings.empty()) { samples[(*count)++] = core->timings.front(); core->timings.pop_front(); }
    return PUSHCORE_OK;
}
const char* pushcore_lastError(PushCore* core) { return core ? core->error.c_str() : "no instance"; }
void pushcore_close(PushCore* core) {
    if (!core) return;
    try { quickUnregister(core); } catch (...) {}   // round 12b: no full graph's open looks at it any more
    try { core->close(); } catch (...) {}
    delete core;
    if (--gOpenInstances == 0) {
        try { veyra::gfx::requestGpuPriority(veyra::gfx::GpuPriority::Normal); } catch (...) {}
    }
}

int pushcore_importChainSession(const wchar_t* dataDir, PushCoreSettings* out, char* errorBuffer, uint32_t errorBufferSize) {
    auto report = [&](const std::string& m) {
        if (errorBuffer && errorBufferSize) { const size_t n = std::min<size_t>(m.size(), errorBufferSize - 1); std::memcpy(errorBuffer, m.data(), n); errorBuffer[n] = 0; }
        return PUSHCORE_ERROR;
    };
    if (!dataDir || !*dataDir || !out) return report("no data folder");
    try {
        using namespace veyra::engine;
        const std::filesystem::path file = std::filesystem::path(dataDir) / L"chain-session.v1";
        if (!std::filesystem::exists(file)) return report("no chain-session.v1 in the PushFPS data folder");
        EnhancementSettings s;
        auto session = ChainSession::initial(s);
        ChainSessionStore store(file);
        if (!store.load(session)) return report("chain session not loaded: " + narrow(store.error()));
        session.configurations[size_t(session.active)].apply(s);
        PushCoreSettings r{};
        r.structSize = sizeof(r);
        r.source = PUSHCORE_SETTINGS_PUSHMPC;
        r.sr = s.sr ? 1 : 0;
        r.srQuality = rtxVideoSr(s.videoSrQuality) ? std::clamp(videoSrTier(s.videoSrQuality), 1u, 4u) : 0u; // 0 = not an RTX VSR choice
        r.srFamily = !rtxVideoSr(s.videoSrQuality) ? PUSHCORE_SR_FAMILY_STANDARD
                   : videoSrFamily(s.videoSrQuality) == VideoSrFamily::HighBitrate ? PUSHCORE_SR_FAMILY_HIGH_BITRATE
                   : videoSrFamily(s.videoSrQuality) == VideoSrFamily::Streaming ? PUSHCORE_SR_FAMILY_STREAMING : PUSHCORE_SR_FAMILY_STANDARD;
        r.deband = 0; r.debandStrength = PUSHCORE_DEBAND_MEDIUM;   // PushFPS has no deband
        r.srTarget = s.srTarget == veyra::pipeline::SrTarget::Qhd ? PUSHCORE_SR_TARGET_1440P
                   : s.srTarget == veyra::pipeline::SrTarget::Uhd5K ? PUSHCORE_SR_TARGET_5K : PUSHCORE_SR_TARGET_4K;
        r.multiplier = s.multiplier > 1 ? s.multiplier : 0;
        r.vfgQuality = vfgPrimaryMode(s.vfgQuality);
        r.nr = s.nr ? 1 : 0;
        const auto layer = s.nrLayer(0);
        r.nrTone = layer.model.tone; r.nrStructure = layer.model.structure;
        // the NR dials (import keeps PushFPS's exact values)
        r.extMask = PUSHCORE_EXT_NR_DIALS;
        r.nrIntensity = layer.model.intensity; r.nrSkin = layer.model.skin; r.nrResidualTotal = layer.residual.total;
        r.nrStyle = uint32_t(std::max(0, layer.model.style)); r.nrAutoMask = uint32_t(std::max(0, layer.model.autoMask));
        r.nrTemporal = layer.temporal ? 1u : 0u; r.nrSize = uint32_t(layer.sizePolicy); r.nrModel = layer.model.performance ? 0u : 1u;
        r.videoHdr = s.videoHdr.enabled ? 1 : 0;
        *out = r;
        return PUSHCORE_OK;
    } catch (const std::exception& e) { return report(std::string("exception: ") + e.what()); }
    catch (...) { return report("unknown exception"); }
}

int pushcore_capabilities(uint64_t adapterLuid, const wchar_t* rootDir, PushCoreCaps* out) {
    if (!out || out->structSize < sizeof(PushCoreCaps)) return PUSHCORE_ERROR;
    try {
        PushCoreCaps c{};
        c.structSize = sizeof(c);
        const std::filesystem::path root = rootDir && *rootDir ? std::filesystem::path(rootDir) : moduleDirectory();
        veyra::runtime::setApplicationRootOverride(root);
        DXGI_ADAPTER_DESC1 d{};
        if (!findAdapter(adapterLuid, d)) {
            for (auto& r : c.reason) std::snprintf(r, sizeof(r), "no DirectX 12 hardware adapter found");
            *out = c;
            return PUSHCORE_ERROR;
        }
        fillCaps(d, veyra::runtime::localRuntimeDirectory(), c);
        *out = c;
        return PUSHCORE_OK;
    } catch (...) { return PUSHCORE_ERROR; }
}

// PushFPS's PushFlowBench (tools/pushflow_bench/main.cpp), ported: the product's settings (static shapes, queued
// inference), synthetic textured frames shifted by 8 px, warm-up, then per pair the first generated frame (full pack)
// and one further frame (time-only pack), each bracketed by D3D12 timestamps around pack, network and rebuild.
int pushcore_pushFlowBench(uint64_t adapterLuid, const wchar_t* rootDir, PushCoreFlowBench* io) {
    if (!io || io->structSize < offsetof(PushCoreFlowBench, rebuildMsP50)) return PUSHCORE_ERROR;
    // the appended rebuild timings (PUSHCORE_FEATURE_PUSHFLOW16) only for a caller whose struct has them
    const bool wantRebuild = io->structSize >= sizeof(PushCoreFlowBench);
    for (int t = 0; t < 3; ++t) io->firstMsP50[t] = io->firstMsP95[t] = io->nextMsP50[t] = io->nextMsP95[t] = io->initMs[t] = -1;
    if (wantRebuild) for (int t = 0; t < 3; ++t) io->rebuildMsP50[t] = io->rebuildMsP95[t] = -1;
    io->adapter[0] = 0; io->note[0] = 0;
    std::string note;
    auto finish = [&](int r) { std::snprintf(io->note, sizeof(io->note), "%s", note.c_str()); return r; };
    try {
        const std::filesystem::path root = rootDir && *rootDir ? std::filesystem::path(rootDir) : moduleDirectory();
        veyra::runtime::setApplicationRootOverride(root);
        const std::wstring runtimeDir = veyra::runtime::localRuntimeDirectory().wstring();
        std::wstring why;
        if (!veyra::pushflow::runtimeInstalled(runtimeDir, &why)) { note = "PushFlow is not installed: " + narrow(why); return finish(PUSHCORE_ERROR); }
        DXGI_ADAPTER_DESC1 d{};
        if (!findAdapter(adapterLuid, d)) { note = "no adapter"; return finish(PUSHCORE_ERROR); }
        std::snprintf(io->adapter, sizeof(io->adapter), "%s", narrow(d.Description).c_str());
        ComPtr<IDXGIFactory6> factory; ComPtr<IDXGIAdapter1> adapter; ComPtr<ID3D12Device> device;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) || FAILED(factory->EnumAdapterByLuid(d.AdapterLuid, IID_PPV_ARGS(&adapter))) ||
            FAILED(veyra::gfx::createDeviceWithDred(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device), "pushcore PushFlow bench"))) { note = "no D3D12 device"; return finish(PUSHCORE_ERROR); }
        ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> alloc[2]; ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Fence> fence; ComPtr<ID3D12QueryHeap> queries; ComPtr<ID3D12Resource> readback;
        D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return finish(PUSHCORE_ERROR);
        for (auto& a : alloc) if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) return finish(PUSHCORE_ERROR);
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[0].Get(), nullptr, IID_PPV_ARGS(&list))) || FAILED(list->Close())) return finish(PUSHCORE_ERROR);
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return finish(PUSHCORE_ERROR);
        D3D12_QUERY_HEAP_DESC qh{}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 8;
        if (FAILED(device->CreateQueryHeap(&qh, IID_PPV_ARGS(&queries)))) return finish(PUSHCORE_ERROR);
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 64; bd.Height = 1; bd.DepthOrArraySize = 1;
        bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return finish(PUSHCORE_ERROR);
        uint64_t frequency = 1; queue->GetTimestampFrequency(&frequency);
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        uint64_t value = 0; int current = 0;
        auto begin = [&] { current ^= 1; return SUCCEEDED(alloc[current]->Reset()) && SUCCEEDED(list->Reset(alloc[current].Get(), nullptr)); };
        auto submit = [&] { if (FAILED(list->Close())) return false; ID3D12CommandList* l[] = {list.Get()}; queue->ExecuteCommandLists(1, l); return SUCCEEDED(queue->Signal(fence.Get(), ++value)); };
        auto wait = [&] { if (fence->GetCompletedValue() < value) { fence->SetEventOnCompletion(value, event); WaitForSingleObject(event, 60000); } return fence->GetCompletedValue() >= value; };
        const uint32_t w = std::clamp<uint32_t>(io->width ? io->width : 3840, 64, 7680), h = std::clamp<uint32_t>(io->height ? io->height : 2160, 64, 4320);
        auto frameTexture = [&](double shift) -> ComPtr<ID3D12Resource> {
            auto tex = veyra::pipeline::makeTexture(device.Get(), w, h, DXGI_FORMAT_R8G8B8A8_UNORM, false);
            const UINT pitch = (w * 4 + 255) & ~255u;
            auto upload = veyra::pipeline::makeUploadBuffer(device.Get(), uint64_t(pitch) * h);
            if (!tex || !upload) return nullptr;
            uint8_t* mapped = nullptr;
            upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    uint8_t* p = mapped + size_t(y) * pitch + size_t(x) * 4;
                    const double u = x - shift;
                    const uint32_t hsh = uint32_t(int64_t(u) * 73856093) ^ (y * 19349663u);
                    const int v = 60 + int((hsh ^ (hsh >> 13)) * 1274126177u >> 25);
                    p[0] = uint8_t(v); p[1] = uint8_t(v * 9 / 10 + 12); p[2] = uint8_t(v * 8 / 10 + 25); p[3] = 255;
                }
            upload->Unmap(0, nullptr);
            if (!begin()) return nullptr;
            D3D12_TEXTURE_COPY_LOCATION from{}, to{};
            from.pResource = upload.Get(); from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, pitch};
            to.pResource = tex.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = tex.Get();
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON; b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            list->ResourceBarrier(1, &b);
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST; b.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            list->ResourceBarrier(1, &b);
            if (!submit() || !wait()) return nullptr;
            return tex;
        };
        auto a = frameTexture(0), b = frameTexture(8);
        auto output = veyra::pipeline::makeTexture(device.Get(), w, h, DXGI_FORMAT_R8G8B8A8_UNORM, false);
        if (!a || !b || !output) { CloseHandle(event); note = "textures failed"; return finish(PUSHCORE_ERROR); }
        const int pairs = int(std::clamp<uint32_t>(io->pairs ? io->pairs : 12, 2, 200));
        const uint32_t mask = io->tierMask ? io->tierMask : 7u;
        const char* tierName[] = {"Fast", "Balanced", "Quality"};
        bool any = false;
        for (uint32_t tier = 0; tier < 3; ++tier) {
            if (!(mask & (1u << tier))) continue;
            if (device->GetDeviceRemovedReason() != S_OK) { note += "device removed; "; break; }
            veyra::pushflow::PushFlowBackend flow;
            const auto t0 = Clock::now();
            if (!flow.initialize(device.Get(), queue.Get(), runtimeDir, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, veyra::pushflow::Encoding::Encoded, tier)) {
                note += std::format("{}: did not start; ", tierName[tier]);
                continue;
            }
            io->initMs[tier] = msSince(t0);
            std::vector<double> first, next;
            bool outputState = false, good = true;
            auto one = [&](float t, bool timeOnly, std::vector<double>* into) {
                if (!begin()) return false;
                list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
                if (!flow.pack(list.Get(), a.Get(), b.Get(), t, timeOnly)) return false;
                if (!submit() || !flow.infer() || !begin()) return false;
                D3D12_RESOURCE_BARRIER bar{}; bar.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bar.Transition.pResource = output.Get();
                bar.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                if (!outputState) { bar.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON; bar.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST; list->ResourceBarrier(1, &bar); outputState = true; }
                if (!flow.resolve(list.Get(), a.Get(), b.Get(), output.Get())) return false;
                list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
                list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback.Get(), 0);
                if (!submit() || !wait()) return false;
                if (into) {
                    uint64_t* ts = nullptr;
                    readback->Map(0, nullptr, reinterpret_cast<void**>(&ts));
                    into->push_back(double(ts[1] - ts[0]) * 1000.0 / double(frequency));
                    const D3D12_RANGE none{0, 0}; readback->Unmap(0, &none);
                }
                return true;
            };
            for (int i = 0; i < 4 && good; ++i) good = one(0.5f, false, nullptr);   // warm-up
            for (int i = 0; i < pairs && good; ++i) { good = one(1.0f / 3.0f, false, &first) && one(2.0f / 3.0f, true, &next); }
            if (!good || first.empty()) { note += std::format("{}: a run failed; ", tierName[tier]); continue; }
            auto pct = [](std::vector<double> v, double p) { std::sort(v.begin(), v.end()); return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1) + 0.5))]; };
            io->firstMsP50[tier] = pct(first, 0.5); io->firstMsP95[tier] = pct(first, 0.95);
            io->nextMsP50[tier] = pct(next, 0.5); io->nextMsP95[tier] = pct(next, 0.95);
            // flow once (PUSHCORE_FEATURE_PUSHFLOW16): a frame rebuilt from the last run's grids, no network
            if (wantRebuild && flow.status().grids) {
                std::vector<double> rebuild;
                for (int i = 0; i < pairs && good; ++i) {
                    good = begin();
                    if (!good) break;
                    list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
                    good = flow.resolveAt(list.Get(), a.Get(), b.Get(), output.Get(), float(i % 7 + 1) / 8.0f, 0.5f);
                    list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
                    list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback.Get(), 0);
                    good = submit() && wait() && good;
                    if (!good) break;
                    uint64_t* ts = nullptr;
                    readback->Map(0, nullptr, reinterpret_cast<void**>(&ts));
                    rebuild.push_back(double(ts[1] - ts[0]) * 1000.0 / double(frequency));
                    const D3D12_RANGE none{0, 0}; readback->Unmap(0, &none);
                }
                if (!rebuild.empty()) { io->rebuildMsP50[tier] = pct(rebuild, 0.5); io->rebuildMsP95[tier] = pct(rebuild, 0.95); }
                good = true;   // a failed rebuild run leaves the first/next results of this tier standing
            }
            note += std::format("{}: {} {}; ", tierName[tier], flow.status().model, flow.status().precision);
            any = true;
        }
        CloseHandle(event);
        return finish(any ? PUSHCORE_OK : PUSHCORE_ERROR);
    } catch (const std::exception& e) { note = std::string("exception: ") + e.what(); return finish(PUSHCORE_ERROR); }
    catch (...) { note = "exception"; return finish(PUSHCORE_ERROR); }
}

const PushCoreApi* pushcore_getApi(uint32_t abiVersion) {
    static const PushCoreApi api{sizeof(PushCoreApi), PUSHCORE_ABI_VERSION, pushcore_abiVersion, pushcore_open, pushcore_canSubmit,
                                 pushcore_submit, pushcore_poll, pushcore_presented, pushcore_reload, pushcore_flush,
                                 pushcore_outputInfo, pushcore_stats, pushcore_takeGpuTimings, pushcore_lastError, pushcore_close,
                                 pushcore_submit2, pushcore_applySettings, pushcore_setSettings,
                                 pushcore_importChainSession};
    return abiVersion == PUSHCORE_ABI_VERSION ? &api : nullptr;
}

}  // extern "C"
