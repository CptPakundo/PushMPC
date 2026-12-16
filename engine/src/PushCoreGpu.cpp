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
// for every method (PushMpcCutGuard in the patched PushFPS tree), non-NVIDIA GPUs (pushcore_capabilities and the PushFlow
// bench are units of their own: engine/src/gpu_caps.cpp, pushflow_bench.cpp; so is the process warm state, warm_state.cpp), and held-frame re-timing (PushCoreSettings.heldFrames:
// a held source frame is not given to the graph, the next distinct one comes with a per-call multiplier that spreads
// the generated frames over the whole held span; HeldFrames.h).
#include "engine/src/core.h"
#include "../../base/env.h"   // the one environment reader
using namespace pushmpc::core;

std::filesystem::path pushmpc::core::moduleDirectory() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&pushcore_abiVersion), &self);
    wchar_t path[32768]{};
    const DWORD n = GetModuleFileNameW(self, path, DWORD(std::size(path)));
    if (!n || n >= std::size(path)) return {};
    return std::filesystem::path(path).parent_path();
}
bool pushmpc::core::findAdapter(uint64_t luid, DXGI_ADAPTER_DESC1& out) {
    ComPtr<IDXGIFactory6> f;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f)))) return false;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> a;
        if (f->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a)) == DXGI_ERROR_NOT_FOUND || !a) break;
        DXGI_ADAPTER_DESC1 d{};
        if (FAILED(a->GetDesc1(&d))) continue;
        const uint64_t l = (uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart;
        // WARP only by LUID with PUSHMPC_TEST_WARP=1 (CI), as the patched D3D12DeviceContext
        if ((d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && !(luid && l == luid && pmu::EnvOn(pm_env_wstr(L"PUSHMPC_TEST_WARP")))) continue;
        if (luid && l != luid) continue;
        out = d;
        return true;
    }
    return false;
}

namespace pushmpc::core {   // the helpers and latches core_util.h declares: their one definition
thread_local bool tSwapNextOpen = false;   // P290: pushcore_swap_next_open (the filter's swap thread, around its open)
veyra::pipeline::SrTarget srTargetOf(unsigned t) { return t == PUSHCORE_SR_TARGET_1440P ? veyra::pipeline::SrTarget::Qhd : t == PUSHCORE_SR_TARGET_5K ? veyra::pipeline::SrTarget::Uhd5K : veyra::pipeline::SrTarget::Uhd4K; }   // PushCoreSettings.srTarget -> the engine's SR target
void noFree(void*, uint8_t*) {}
uint8_t gDummy = 0;

// F-T1 diagnostics: the instance that holds the graph lock (warm_state.h) now (reload, close, open), read by pushcore_debugPhase.
// gGraphHolderLock guards the pointer: it is cleared before the graph lock is released, and an instance is deleted only
// after it released the graph lock, so a reader holding gGraphHolderLock always sees a live instance or none.
std::mutex gGraphHolderLock;
PushCore* gGraphHolder = nullptr;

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
    // takes Unknown as Left).
    cd.reconstructChroma = true;
    // AVChromaLocation 1..6 = ChromaLocation Left, Center, TopLeft, Top, BottomLeft, Bottom (same order)
    cd.chromaLocation = s.chromaLocation >= 1 && s.chromaLocation <= 6 ? ChromaLocation(s.chromaLocation) : ChromaLocation::Unknown;
    veyra::log::info("pushcore", std::format("4:2:0 chroma: {} (stream chroma location {})", std::format("bilinear at siting {}",
        cd.chromaLocation == ChromaLocation::Unknown ? "left (unspecified)" : std::to_string(int(cd.chromaLocation))), s.chromaLocation));
    return cd;
}

// PushCoreSettings of any size since the first ABI 3 layout: fields beyond structSize get their defaults.
static_assert(offsetof(PushCoreStreamInfo, chromaLocation) == PUSHCORE_STREAM_INFO_SIZE_BASE, "PushCoreStreamInfo base layout");
static_assert(offsetof(PushCoreSettings, srFamily) == PUSHCORE_SETTINGS_SIZE_BASE, "PushCoreSettings base layout");
static_assert(offsetof(PushCoreSettings, fgBackend) == PUSHCORE_SETTINGS_SIZE_V2, "PushCoreSettings V2 layout");
static_assert(offsetof(PushCoreSettings, grainRemoval) == PUSHCORE_SETTINGS_SIZE_HUD_LOCK, "PushCoreSettings grain offset");
static_assert(offsetof(PushCoreSettings, extMask) == PUSHCORE_SETTINGS_SIZE_GRAIN, "PushCoreSettings E-ABI offset (after the grain fields)");
static_assert(offsetof(PushCoreSettings, nrIntensity) == PUSHCORE_SETTINGS_SIZE_EABI, "PushCoreSettings NR dials offset (after extReserved)");
static_assert(offsetof(PushCoreSettings, hdrCurve) == PUSHCORE_SETTINGS_SIZE_NR_HDR && offsetof(PushCoreSettings, flowQuality) == PUSHCORE_SETTINGS_SIZE_HDR_CURVE
              && offsetof(PushCoreSettings, sdrCurveWhite) == PUSHCORE_SETTINGS_SIZE_FLOW
              && sizeof(PushCoreSettings) == PUSHCORE_SETTINGS_SIZE_SDR_CURVE, "PushCoreSettings HDR curve + flow + SDR curve layout");
// the NR dials carry the engine's NrSizePolicy number as is (every engine tree pushcore builds with)
static_assert(PUSHCORE_NR_SIZE_REALTIME == unsigned(veyra::pipeline::NrSizePolicy::Realtime) && PUSHCORE_NR_SIZE_NATIVE == unsigned(veyra::pipeline::NrSizePolicy::Native)
              && PUSHCORE_NR_SIZE_AUTO == unsigned(veyra::pipeline::NrSizePolicy::Auto), "PUSHCORE_NR_SIZE_* = pipeline::NrSizePolicy");
static_assert(offsetof(PushCoreStats, debandMs) == PUSHCORE_STATS_SIZE_M2C, "PushCoreStats M2c layout");
static_assert(offsetof(PushCoreStats, fullCostRecentP95Ms) == PUSHCORE_STATS_SIZE_HUD_LOCK, "PushCoreStats route block offset");
static_assert(offsetof(PushCoreStats, colorMsP50) == PUSHCORE_STATS_SIZE_ROUTE_COST, "PushCoreStats stage block offset");
static_assert(offsetof(PushCoreStats, vfgFastLoaded) == PUSHCORE_STATS_SIZE_STAGE_COST, "PushCoreStats stage block layout");
static_assert(offsetof(PushCoreStats, liveMultiplierMax) == PUSHCORE_STATS_SIZE_VFG_FAST, "PushCoreStats live multiplier block offset (P663)");
static_assert(offsetof(PushCoreStats, spanFrame) == PUSHCORE_STATS_SIZE_LIVE_MULT && offsetof(PushCoreStats, accountFrames) == PUSHCORE_STATS_SIZE_SPANS
              && sizeof(PushCoreStats) == PUSHCORE_STATS_SIZE_ACCOUNT, "PushCoreStats span and account block layout");
PushCoreTestOptions gTestOptions{};
// a graph's settings: the core's intake (eabi::Intake)
bool copySettings(const PushCoreSettings* in, PushCoreSettings& out) { return pushmpc::eabi::Intake(in, out); }

// the cut guard's flow extent when only the guard takes the flow (PUSHMPC_CUT_FLOW_WIDTH overrides; calibration)
uint32_t guardFlowWidth() {
    if (const char* e = pm_env("PUSHMPC_CUT_FLOW_WIDTH")) { const int w = std::atoi(e); if (w >= 160 && w <= 8192) return uint32_t(w); }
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

// RTX 30: the DLSS-G backend this process is latched to (both patch DLSS-G in-process: never both in one process)
std::atomic<int> gDlssgLatch{int(pmu::DlssgRoute::None)};
// HLX FSR 4 is loaded once per process (the FidelityFX loader finds its provider by name): the folder this process uses
std::atomic<int> gHlxFsr4Process{0};   // 0 = not decided, 1 = HLX FSR 4, 2 = AMD's (after a failed HLX self-test)
}  // namespace pushmpc::core

// RTX 30 VFG (VfgAmpereCompat) compiles its retargeted kernels from PTX; CUDA's default compute cache cannot hold them,
// so every session would recompile and stall (PushFPS sets the same in its main()). pushcore runs inside MPC-HC, so it
// sets it for the process when it is loaded, before anything here initialises CUDA, and never replaces a value the
// user set. UNTESTED on an RTX 30 (no card here).
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        wchar_t value[64]{};
        if (pm_env_w(L"CUDA_CACHE_MAXSIZE", value, 64) == 0) {
            SetEnvironmentVariableW(L"CUDA_CACHE_MAXSIZE", L"4294967296");
            _wputenv_s(L"CUDA_CACHE_MAXSIZE", L"4294967296");   // this CRT's copy too
        }
    }
    return TRUE;
}

    void PushCore::setPhase(const char* p) {
        phase.store(p);
        phaseAt.store(Clock::now().time_since_epoch().count());
        veyra::log::info("pushcore", std::format("phase: {}", p));
    }
    auto PushCore::phaseMs() const -> double { return std::chrono::duration<double, std::milli>(Clock::now() - Clock::time_point(Clock::duration(phaseAt.load()))).count(); }
    auto PushCore::hdrSource() const -> bool { return stream.transfer == AVCOL_TRC_SMPTE2084 || stream.transfer == AVCOL_TRC_ARIB_STD_B67; }   // PQ / HLG
    auto PushCore::ensureBridge(std::string& why) -> bool {
        if (bridge.ready()) return true;
        if (!bridge.init(ctx.device(), ctx.adapter().luid, why)) return false;
        if (!bridge.importFence11(fence11.Get(), fence11inBridge, why) || !bridge.importFence12(fence12.Get(), fence12inBridge, why)) { bridge.reset(); return false; }
        veyra::log::info("pushcore", "D3D11 bridge device ready on " + pm::stored::Bytes(bridge.adapterName()));
        return true;
    }
    // keeps `src` (the decoder's slice, before the deband) as frame seq's test input
    void PushCore::keepSource(ID3D11Texture2D* src, UINT sub, uint64_t seq) {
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
    auto PushCore::testTex(uint64_t seq, int slot) -> ID3D11Texture2D* {
        const int i = srcRing.Find(seq);
        return i >= 0 && srcTex[i] ? srcTex[i].Get() : inSlots[slot].tex.Get();
    }
    // The quick graph asked for Route B: when upscaling is wanted, the source gets larger, this is an NVIDIA adapter and
    // the driver's VSR answers the check, the video processor scales into the ingress ring and the graph runs on the SR
    // target size with its own SR stage off. Otherwise nothing changes (the caller's settings, e.g. NVIDIA Image Scaling).
    void PushCore::setupQuickVsr() {
        if (!(flags & PUSHCORE_FLAG_QUICK_VSR)) return;
        auto skip = [](const std::string& why) { veyra::log::info("quick-vsr", "not used: " + why); };
        if (!haveSettings || !settings.sr) return skip("no upscaling asked for");
        if (!ctx.adapter().isNvidia) return skip("not an NVIDIA GPU");
        const auto e = veyra::pipeline::srStageExtents({stream.width, stream.height}, srTargetOf(settings.srTarget)).evaluated;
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
    // P494: the one "fast model live" state for admission AND the stats (vfgFastLoaded): loaded (fastAsked after vfgFastReady)
    // on a graph whose running route is VFG, so the admitted level 3 and the reported rung-2 state can never disagree
    auto PushCore::fastLive() const -> bool { return fastAsked && runFg == PUSHCORE_FG_VFG; }
    auto PushCore::repeatOf(bool compared, const pushmpc::held::DiffStats& d) -> bool {
        const bool r = repeatCad.Push(compared, d, compared && pushmpc::held::IsHeld(d));
        if (r && repeatCad.Repeats() == 1 && !flashOnly()) veyra::log::info("pushcore", std::format("held-frame test: a phase-locked repeat found (mean change {:.2f} codes, under half of the frames before it): repeated frames are re-timed as held from here", d.meanCodes()));
        return r;
    }
    auto PushCore::routeReads() const -> Reads { return pump.routeReads(); }   // the held pump owns what the route's gates read
    auto PushCore::heldRoute() const -> bool { return haveSettings && settings.heldFrames != 0 && !flashOnly(); }
    void PushCore::lateDiag(uint64_t sourceIndex, double toGraphMs, Clock::time_point handoff, uint32_t subframe, int64_t pts100ns) {
        if (!haveClock) return;
        const double now = clockStreamMs + std::chrono::duration<double, std::milli>(Clock::now() - clockWall).count();
        const double lead = double(pts100ns) / 1e4 - now;
        leadHist.push_back(lead);
        while (leadHist.size() > 64) leadHist.pop_front();
        if (leadHist.size() < 16) return;
        const double med = pushmpc::stagecost::UpperMedian({leadHist.begin(), leadHist.end()});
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
    auto PushCore::releaseMarginMs() const -> double { return pushmpc::held::ReleaseMarginMs(sourceIntervalMs(), multiplier); }
    void PushCore::noteHandout(Clock::time_point handoff) {
        if (handoff == Clock::time_point{}) return;
        handoutHist.push_back(std::chrono::duration<double, std::milli>(Clock::now() - handoff).count());
        while (handoutHist.size() > 32) handoutHist.pop_front();
        handoutP95 = handoutPct95();
    }
    auto PushCore::handoutPct95() const -> double {
        if (handoutHist.empty()) return 0;
        std::vector<double> v(handoutHist.begin(), handoutHist.end());
        const size_t k = std::min(v.size() - 1, size_t(0.95 * double(v.size())));
        std::nth_element(v.begin(), v.begin() + k, v.end());
        return v[k];
    }
    void PushCore::clearHandout() { handoutHist.clear(); handoutP95 = 0; leadLogged = leadCapLogged = false; }
    auto PushCore::deadlineLeadMs() -> double {
        const double g = costFull.pct(kP95), si = sourceIntervalMs();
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
    auto PushCore::pastDeadline(double aheadMs) -> bool {
        if (!haveClock || !queuedFrames()) return false;
        return deadlineLeftMs(double(pump.oldest(repair.busy() ? &repair.frame() : nullptr)->pts) / 1e4, aheadMs) <= 0;   // round 7: the frame under repair counts
    }
    auto PushCore::deadlineLeftMs(double headPtsMs, double aheadMs) -> double {
        const double now = clockStreamMs + std::chrono::duration<double, std::milli>(Clock::now() - clockWall).count();
        const double cost = deadlineLeadMs();   // P361: graph p95 or the measured hand-off p95, the larger
        return pushmpc::held::DeadlineLeftMs(now, (cost > 0 ? cost : 0.0) + std::max(0.0, aheadMs), anySent, lastSentPtsMs, headPtsMs, releaseMarginMs());
    }
    // a pump's final: the frames waiting for look-ahead go as they are once their deadline is reached
    auto PushCore::pumpFinal() -> bool {
        const bool d = pastDeadline();
        if (d && !inDeadline) {
            if (deadlineFlushes++ < 3)
                veyra::log::info("pushcore", std::format("queue: the presentation deadline reached with {} source frames waiting (stream clock + deadline lead {:.1f} ms (graph p95 {:.1f}) + release margin {:.2f} ms at the last frame given to the graph): they go as they are",
                    queuedFrames(), deadlineLeadMs(), costFull.pct(kP95), releaseMarginMs()));
            if (retimingOn(routeReads()) && deadlineFlushes - deadlineGraphBase <= 6) deadlineSnapshot();
        }
        inDeadline = d;
        return d;
    }
    // Round 14 (log only; F2L-anime60 W11: the armed full graph reached the deadline with 11-12 frames waiting, F2 never):
    // what the queue's head (its oldest frame) waited for when the presentation deadline came, on the armed route; the
    // first 6 per graph. The order is the pump's (held_pump.cpp): its test read, then the re-timer's look-ahead, then its plan (and the
    // cascade's future ends), then the frame's source repair under way, then a graph slot.
    void PushCore::deadlineSnapshot() {
        const char* why = "nothing (it goes at this pump)";
        const Pending* h = pump.oldest(repair.busy() ? &repair.frame() : nullptr);
        const bool have = h != nullptr; const uint64_t headSeq = have ? h->seq : 0; const double headPts = have ? double(h->pts) / 1e4 : 0;
        const HeldPump::Snapshot q = pump.snapshot(headSeq);
        if (!have) why = "no frame";
        else if (repair.busy() && repair.frame().seq == headSeq) why = "its source repair (span work under way)";
        else if (q.inPending) why = held.pending(headSeq) ? "its test read (the GPU result not in yet)" : "its test read (no result)";
        else if (!q.readyHead) why = "the re-timer (its look-ahead frames)";
        else if ((repairMode() || holdActive(routeReads())) && !planReady(headSeq, false)) why = "its plan (or a plan of a future end)";
        else if (graph && !graph->nextFrameSlotAvailable()) why = "a graph slot";
        const auto backlog = planner.backlog();
        const double now = clockStreamMs + std::chrono::duration<double, std::milli>(Clock::now() - clockWall).count();
        veyra::log::info("pushcore", std::format("queue at the presentation deadline (this graph's {}): head source frame {} (pts {:.3f} s, stream clock {:.3f} s) waits for {}; "
            "{} not read yet, {} waiting, {} to the graph, repair under way {}; planner: {} job(s) queued, classified up to {}, planned up to {}; graph p95 {:.1f} ms, deadline lead {:.1f} ms",
            deadlineFlushes - deadlineGraphBase, headSeq, headPts / 1e3, now / 1e3, why, q.pending, q.waiting, q.ready, repair.busy() ? "yes" : "no",
            backlog.jobs, backlog.anyQueued ? std::to_string(backlog.lastQueued) : std::string("none"), backlog.anyPlanned ? std::to_string(backlog.lastPlanned) : std::string("none"), costFull.pct(kP95), deadlineLeadMs()));
    }
    // the frame whose repair is under way (round 7, repJob) counts: it is queued until it went to the graph
    auto PushCore::queuedFrames() const -> size_t { return pump.queued(repair.busy()); }
    auto PushCore::slotQueued(uint32_t slot) const -> bool { return pump.slotQueued(slot, repair.busy(), repair.frame().slot); }
    void PushCore::clearHeldQueues() { if (gmHeld.on && gmHeld.q) gmHeldDrop("queues cleared");   // P686g: the q held frame's slot/seq context dies with the queue
        srcRing.Reset(); detPending.clear(); gmSkipPts = INT64_MIN; prevIngestSlot = prevIngestSlot2 = -1; tStat.clear(); tMarks.clear(); tGated.clear(); tStill.clear(); tAnyStat = false; tLastStat = 0; anySent = false; repair.drop(); pump.startOver(planner.seekBook(), repair.seekKeys()); }
    void PushCore::stageLog(const char* why) {
        veyra::log::info("pushcore", stage.line(why, deband.pass().pctMs(0.5), deband.pass().pctMs(0.95), deband.pass().samples()));
    }
    auto PushCore::repairMode() const -> bool { return pump.repairMode(); }
    auto PushCore::repairOn() const -> bool { return repairMode(); }
    // this graph will run the source repair (decided before the build: the graph is then built at k)
    auto PushCore::repairPlanned() const -> bool {
        if (!heldRoute() || !heldEligible || repair.repairEnvOff()) return false;
        return vfgSpanStream() || veyra::pushflow::runtimeInstalled(runtimeDir) || repair.midStreamPossible(family);
    }
    // the span stream is NVIDIA VFG's when this graph runs native VFG (tryFg = the running method of the fallback chain; the
    // repair needs FG on: at FG off tryFg is none and neither the repair nor its stream runs); P832: RTX 20 / GTX run
    // DirectML VFG, no NvVFX span stream there
    auto PushCore::vfgSpanStream() const -> bool { return tryFg == PUSHCORE_FG_VFG && pm::NativeVfg(family); }
    auto PushCore::sourceIntervalMs() const -> double { return SourceIntervalMs(*this, *this); }
    // the held pump's asks (HeldPump::Calls, held_pump.h); repeatOf and planReady below are two of them
    auto PushCore::toGraph(const Pending& p, const ReadyGraph& r) -> int { return processFrame(p.slot, p.copyValue, p.pts, p.flags, p.haveTiming ? &p.timing : nullptr, r.multiplier, r.gap, r.k, p.seq, Clock::now()); }
    auto PushCore::deadlineDue(bool ahead) -> bool { return pastDeadline(ahead ? sourceIntervalMs() : 0.0); }
    auto PushCore::graphSlotFree() const -> bool { return graph && graph->nextFrameSlotAvailable(); }
    auto PushCore::drainOn() const -> bool { return drainGate.On(); }
    auto PushCore::grainHeld() const -> size_t { return gmQHeldN(); }
    // the XeFG route's asks (XefgRoute::Calls, xefg_route.h): the one handout, its copy pass, its room, a dropped output
    auto PushCore::xefgHandOut(PushCoreFrame* frames, uint32_t& count, const PushCoreFrame& f, uint32_t slot, const pushmpc::hdrcurve::Constants* curve,
                    ID3D12Resource* src) -> int { return egress.handOut(frames, count, f, Lease{.xefgSlot = int(slot)}, nullptr, curve, src); }
    auto PushCore::xefgFlush(PushCoreFrame* frames) -> int { return egress.flushCopies(frames); }
    auto PushCore::xefgRoom() const -> uint32_t { return egress.room(); }
    void PushCore::xefgDropped() { ++st.skippedGenerated; }
    // the egress's asks (Egress::Calls, egress.h): a producer's slot back on presented, the HDR info after a failed curve ring
    void PushCore::egressReleased(const Lease& l, bool drawn) {
        if (l.xefgSlot >= 0) xroute.release(uint32_t(l.xefgSlot), drawn ? fence11in12.Get() : nullptr, drawn ? value11 : 0);
        if (l.vplSlot >= 0) vpl.released(l.vplSlot, drawn ? value11 : 0);
    }
    void PushCore::egressCurveOff() { resolveHdrHint(); }
    auto PushCore::egressCuts() const -> uint64_t { return cutsSeen.load(std::memory_order_relaxed) + xroute.cuts(); }
    // the outflow's asks (Outflow::Calls, outflow.h): the deferred hold compose on the core's graph, VPL failed (core_egress.inl:
    // the FG state is the core's), a self-test passed, a generated frame out
    auto PushCore::outflowCompose(Batch& b, bool& ready) -> int { return hold.composeDeferred(*this, *graph, b, ready); }
    void PushCore::outflowSelfTest(CommunityTest& t, const std::string& why) { testRecord(t, true, why); }
    void PushCore::outflowGenerated(const Batch& b, const PushCoreFrame& o, bool first) {
        if (first) noteHandout(b.handoff);
        lateDiag(b.sourceIndex, b.toGraphMs, b.handoff, o.subframe, o.pts100ns);
    }


    // PushFPS's simple video page (qml/Veyra/WatchPage.qml) on a fresh install, switch by switch (see
    // measured): the bridge starts from EnhancementSettings{} with nrRuntime Ampere, in
    // List chain mode (runtimeOrder = nullopt); "smoother" sets multiplier (the FG node on) and content Auto; "sharper"
    // sr on with the current videoSrQuality (standard RTX VSR family); Neural Rendering ("AI picture enhancement") turns the list's NR
    // node on with its default parameters (one layer: flat fields, nrLayerCount 0) and PushQuickSetup's look writes
    // model.tone/structure; "SDR to HDR" videoHdr.enabled with VideoHdrSettings' defaults. One deliberate difference:
    // the frame generation backend is NVIDIA VFG (PushFPS's fresh default on NVIDIA is DLSS-G, which PushMPC does not
    // ship; VFG is the video interpolation and goes up to 16X here: 8X in the SDK multiplier mode, above in its timestep mode).
    auto PushCore::buildFromPushMpc(veyra::engine::EnhancementSettings& s, std::optional<veyra::engine::ChainRuntimeOrder>& order) -> bool {
        using namespace veyra::engine;
        s = EnhancementSettings{};
        s.nrRuntime = NrRuntime::Ampere;
        const bool nvidia = pm::NvidiaRuntimes(family), amd = pm::AmdRuntimes(family);
        // P591 (P573/P582): the engine's DirectML VFG route (2.2.4 vfgPerfOptimized, default true) stays off on NVIDIA until its
        // DML gates pass, so routing cannot flip silently; engines without the field (g6eng) compile this away
        PinVfgPerfOptimized(s, nvidia);
        if (!nvidia && settings.videoHdr) {   // HDR output, decided once before the FG method (RifeDml: SDR only; the graph's hdrOutput is the same call)
            veyra::log::info("pushcore", std::format("RTX Video HDR needs NVIDIA: off ({}'s own SDR to HDR shader runs in the filter)", pm::names::kProductNameA)); settings.videoHdr = 0; }
        s.videoHdr.enabled = settings.videoHdr != 0; const bool hdrOutWanted = s.useHdrPreview(hdrSource(), stream.displayHdr != 0);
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
            cap = PUSHCORE_MAX_MULTIPLIER;   // flow once above 4x (the PushFlow 16x hunks of the engine patch named in scripts/engine-pin.json)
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
        {   // the asked FG (the graph's own facts resolve below)
            const bool fgAsked = settings.multiplier >= 2 && tryFg != PUSHCORE_FG_NONE;
            eabi = pushmpc::eabi::Resolve(settings, pushmpc::eabi::OfRun(settings, fgAsked, tryFg, settings.sr != 0, settings.srMethod, settings.nr != 0), false, true);
        }
        if (tryFg == PUSHCORE_FG_PUSHFLOW && eabi.pick(pushmpc::eabi::Impl::Rife) == 1) {   // fg.method veyra.rife (E-ABI EXT_IMPL_PICK; Auto = PushFlow): installed, 2x-3x, SDR output only
            const char* why = !veyra::gfx::RifeDmlBackend::compiledIn() || !veyra::gfx::RifeDmlBackend::runtimeInstalled() ? "not installed" : hdrOutWanted ? "HDR output (RIFE is SDR only)" : nullptr;
            if (!why) { s.frameGenerationBackend = FrameGenerationBackend::Rife; cap = std::min(cap, 3u); } else if (!settingsProbe) veyra::log::info("pushcore", std::format("fg.method veyra.rife asked: PushFlow runs ({})", why)); }
        s.vfgQuality = tryFg == PUSHCORE_FG_PUSHFLOW ? std::min<uint32_t>(settings.fgTier, 2u) : std::min<uint32_t>(settings.vfgQuality, eabi.vfgQualityCap);
        s.vfgQuality = pushmpc::dmlvfg::ClampQuality(s.frameGenerationBackend == FrameGenerationBackend::AmdVfg, s.vfgQuality);   // P633/P639: 1..2, no mixed tiers
        s.multiplier = settings.multiplier >= 2 && tryFg != PUSHCORE_FG_NONE ? std::min<uint32_t>(settings.multiplier, cap) : 1u;
        fgHeld = s.multiplier >= 2 && settings.multiplier > s.multiplier ? pm::stored::Bytes(pm::MostOf(pm::stored::Wide(fgName(tryFg)), int(s.multiplier), int(settings.multiplier))) : std::string();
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
            const std::string miss = losses.Has(PUSHCORE_CAP_ANIME_SR) ? std::string("it stopped earlier in this stream") : pushmpc::animeSrMissing(settings.animeSrModel, nvidia && pm::Rtx(family));
            if (!miss.empty()) {
                veyra::log::warn("pushcore", std::format("anime upscaler {} not used: {}", pushmpc::animeSrModelId(settings.animeSrModel), miss));
                runSr = PUSHCORE_SR_METHOD_RTX;
            }
        }
        if (const char* miss = runSr == PUSHCORE_SR_METHOD_DLSS ? dlssSrMissing(nvidia && pm::Rtx(family), runtimeDir) : ""; *miss) {
            veyra::log::warn("pushcore", std::format("DLSS SR not used: {}; RTX VSR instead", miss));   // which the next rules map further
            runSr = PUSHCORE_SR_METHOD_RTX;
        }
        // G11: on an RX 7000 / 9000 "RTX VSR" (or ZLUDA VSR asked for by name) runs through ZLUDA when the unlock is on
        // (its self-test passed, or forced on) and it has not failed in this instance; else FSR, as on any non-NVIDIA GPU
        if (!nvidia && (runSr == PUSHCORE_SR_METHOD_RTX || runSr == PUSHCORE_SR_METHOD_ZLUDA_VSR))
            runSr = zvsr && zvsr->elig.files && zvsr->decision.on && !losses.Has(PUSHCORE_CAP_ZLUDA_VSR) ? PUSHCORE_SR_METHOD_ZLUDA_VSR : PUSHCORE_SR_METHOD_FSR;
        if (nvidia && runSr == PUSHCORE_SR_METHOD_ZLUDA_VSR) runSr = PUSHCORE_SR_METHOD_RTX;   // NVIDIA runs RTX VSR natively
        // Intel VSR: the driver's video processor before the graph, to PushFPS's SR size (srStageExtents); the graph runs
        // without its own upscaler. Not an Intel GPU, or the stage does not start: FSR (NIS without the FidelityFX files).
        if (settingsProbe) { if (ivsrOn) s.sr = false; else if (runSr == PUSHCORE_SR_METHOD_IVSR) runSr = ivsrFallback; }
        else { ivsrOn = false; ivsrNote.clear(); }
        if (!settingsProbe && runSr == PUSHCORE_SR_METHOD_IVSR) {
            std::string why;
            const auto ext = veyra::pipeline::srStageExtents({stream.width, stream.height}, srTargetOf(settings.srTarget));
            if (!s.sr || !ext.enlarges()) {
                why = "nothing to upscale"; s.sr = false;   // Intel VSR only enlarges (no artifact reduction at the source size)
            } else if (!pm::IntelRuntimes(family)) {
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
            s.videoSrQuality = eabi.pick(pushmpc::eabi::Impl::Nis) == 1 ? kVideoSrNis : kVideoSrPushNis;   // E-ABI EXT_IMPL_PICK: Auto = PushFPS NisPass (id 100)
        } else if (runSr == PUSHCORE_SR_METHOD_DLSS) {   // the engine's DLSS SR (videoSrQuality 0); srQuality = PUSHCORE_DLSS_SR_MODEL_* (pinned)
            constexpr double kModelLFrom = 2.5;   // unset: DLSS SDK 310.9 preset defaults (Performance 2x -> M, Ultra Performance 3x -> L), split at the midpoint
            const auto out = veyra::pipeline::srStageExtents({stream.width, stream.height}, srTargetOf(settings.srTarget)).evaluated;
            const bool pinned = settings.srQuality >= PUSHCORE_DLSS_SR_MODEL_K && settings.srQuality <= PUSHCORE_DLSS_SR_MODEL_L;
            s.videoSrQuality = 0;
            s.dlssSrModel = (pinned ? settings.srQuality : out.width >= kModelLFrom * stream.width ? PUSHCORE_DLSS_SR_MODEL_L : PUSHCORE_DLSS_SR_MODEL_M) - PUSHCORE_DLSS_SR_MODEL_K;
        }
        if (runSr == PUSHCORE_SR_METHOD_XESS) {
            // G10: Intel XeSS SR in the graph's temporal upscaler slot (FSR's: the same flow motion, depth, reset rule and
            // frame time), through FsrSrBackend's provider override, set around the graph's initialize. It did not start in
            // this instance, or this build has no slot for it: FSR (the same graph settings)
            if (losses.Has(PUSHCORE_CAP_XESS_SR) || !pushmpc::xess::srProviderBuilt()) runSr = PUSHCORE_SR_METHOD_FSR;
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
        s.srTarget = srTargetOf(settings.srTarget);
        // E-ABI (PushCoreSettings.extMask, PushCoreEabi.h). rtxReal: runSr RTX (not ZLUDA, not the anime route, whose graphs fake nvidiaAdapter later)
        {
            const bool rtxReal = nvidia && runSr == PUSHCORE_SR_METHOD_RTX && s.sr;
            const bool enlarges = veyra::pipeline::srStageExtents({stream.width, stream.height}, s.srTarget).enlarges();
            const bool fg = s.multiplier > 1;   // the graph makes frames (not VPL / XeFG on the present path, not an FG fallback)
            eabi = pushmpc::eabi::Resolve(settings, pushmpc::eabi::OfRun(settings, fg, tryFg, bool(s.sr), runSr, settings.nr != 0), rtxReal, enlarges);
            pushmpc::eabi::Apply(s, eabi, settings.extMask, rtxReal, enlarges);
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
            if (s.nr && !amd) { s.nr = false; veyra::log::info("pushcore", "Neural Rendering needs NVIDIA RTX or AMD RX 7000 / 9000: off"); }
            if (s.frameGenerationBackend == FrameGenerationBackend::Vfg || s.frameGenerationBackend == FrameGenerationBackend::Dlss) s.multiplier = 1;
        }
        const auto nrd = pushmpc::eabi::ResolveNr(settings);   // tone / structure 0..1 (else 1); the dials only with EXT_NR_DIALS
        if (s.nr) {
            s.model.tone = nrd.tone;
            s.model.structure = nrd.structure;
            if (nrd.hdrProtect >= 0) s.model.hdrHighlightProtection = nrd.hdrProtect == 1;   // NVIDIA NR HDR only (the engine's AMD / residual paths ignore it)
            veyra::log::info("pushcore", std::format("NR HDR highlight protection {}", s.model.hdrHighlightProtection));
            if (nrd.dials) {
                s.model.intensity = nrd.intensity; s.model.skin = nrd.skin; s.model.style = nrd.style; s.model.autoMask = nrd.autoMask;
                s.model.performance = nrd.performance;
                s.residual.total = nrd.residual;
                s.nrTemporal = nrd.temporal;
                s.nrPolicy = veyra::pipeline::NrSizePolicy(nrd.size);
            }
            if (nrd.bad)
                veyra::log::warn("pushcore", std::format("NR dials out of range (engine default used): mask {:#x} (intensity 1, skin 2, residual 4, style 8, auto mask 16, temporal 32, size 64, model 128, HDR protection 256)", nrd.bad));
        }
        // the optical flow provider: ONE rule over this graph's motion consumers (logic/auto/motion.h; traits + cost as data)
        {
            namespace mo = pm::motion;
            mo::Facts f;
            f.fg = mo::activeFg(tryFg, s.multiplier);
            f.temporalSr = s.sr && (runSr == PUSHCORE_SR_METHOD_FSR || runSr == PUSHCORE_SR_METHOD_XESS || (runSr == PUSHCORE_SR_METHOD_DLSS && s.dlssSrHistory));   // DLSS SR: temporal only with its history field (engine default off)
            f.nrTemporal = s.nr && s.nrTemporal;   // NR at the engine's own extent (0)
            f.nr = s.nr;
            f.guardFlow = guardFlowMode() == 1;   // wanted; the rule's per-method table says if it is read. Mode 2 (calibration): after the rule
            const uint32_t srcW = ivsrOn ? ivsrW : stream.width, srcH = ivsrOn ? ivsrH : stream.height, fw = guardFlowWidth();
            if (srcW > fw) { f.guardW = fw; f.guardH = std::max(64u, ((srcH * fw / srcW) + 1u) & ~1u); }
            const mo::Plan plan = mo::decide(mo::needs(f), mo::Caps{ nvidiaFlow }, mo::m2bPrior());
            s.opticalFlowBackend = plan.provider == mo::Provider::Nvidia ? OpticalFlowBackend::Nvidia : OpticalFlowBackend::AmdFidelityFx;
            if (!settingsProbe) motionPlan = plan;   // a live settings check leaves the built graph's plan as built
        }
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
            + std::format(", grain removal {} (strength {:.2f} x the measured level)", settings.grainRemoval == 2 ? "Auto" : settings.grainRemoval ? "on" : "off", settings.grainStrength)
            + (fgHeld.empty() ? std::string() : ", frame generation " + fgHeld));
        return true;
    }

    auto PushCore::loadSettings(veyra::engine::EnhancementSettings& s, std::optional<veyra::engine::ChainRuntimeOrder>& order) -> bool {
        if (haveSettings) return buildFromPushMpc(s, order);
        if (dataDir.empty()) return true;
        auto session = veyra::engine::ChainSession::initial(s);
        veyra::engine::ChainSessionStore store(std::filesystem::path(dataDir) / L"chain-session.v1");
        if (!store.load(session)) { fail("chain session not loaded: " + pm::stored::Bytes(store.error())); return false; }
        const auto& configuration = session.configurations[size_t(session.active)];
        configuration.apply(s);
        PinVfgPerfOptimized(s, pm::NvidiaRuntimes(family));   // P591: the chain-session path too
        order = veyra::engine::runtimeOrder(configuration.chain);
        return true;
    }


    // ------------------------------------------------------------------------------------------
    // Re-timing: a source frame is taken while pushcore's own queue (frames waiting for their test result, for the next
    // distinct frame, or for the graph) has room and the ingress slot is not one of them; the graph is fed from the
    // queue (held_pump.h). Without it: the graph's own slot rule, as before.
    auto PushCore::canSubmit() -> bool {
        if (!graph) return false;
        if (drainGate.HoldsSubmits()) return false;   // draining before a reload: nothing new goes in
        if (pumpError != PUSHCORE_OK) return true;   // submit reports it
        if (!queueOn(routeReads())) {
            if (queuedFrames() && (pumpError = pump.pump(true)) != PUSHCORE_OK) return true;   // the queue switched off: the queue first
            return queuedFrames() == 0 && graph->nextFrameSlotAvailable() && xroute.canSubmit();
        }
        { PumpSiteScope site(pumpSite, kSiteCanSubmit); const bool dl = pumpFinal(); if ((pumpError = pump.pump(dl, dl)) != PUSHCORE_OK) return true; }   // P351: the deadline alone
        // the pump may have disarmed the route (routeFeed): this frame then takes submit's direct path, so the graph's
        // slot rule applies, as in the !queueOn(routeReads()) branch above (P147: Q1X "slot=0 still leased" crash)
        if (!queueOn(routeReads())) {
            const bool ok = queuedFrames() == 0 && graph->nextFrameSlotAvailable() && xroute.canSubmit();
            // P181 evidence (no behaviour change; queuedFrames, nextFrameSlotAvailable and slotQueued are const reads): the
            // window the fix closes was reached; refused = the slot rule (queue or graph slot) said no, oldYes = the armed
            // answer before the fix would have let the frame in (the xefg term is common to both answers)
            ++canSubmitQueueOff;
            if (queuedFrames() != 0 || !graph->nextFrameSlotAvailable()) {
                ++canSubmitQueueOffRefused;
                if (queuedFrames() < HeldPump::kMaxQueued && !slotQueued(uint32_t(inIndex % kIngressSlots))) ++canSubmitQueueOffOldYes;
                if (canSubmitQueueOffRefused <= 3)
                    veyra::log::info("pushcore", std::format("canSubmit: its own pump switched the queue off and the slot rule refused ({} frame(s) queued, graph slot {}): not ready, the host retries (count {}, {} the answer before the fix let in)",
                        queuedFrames(), graph->nextFrameSlotAvailable() ? "free" : "busy", canSubmitQueueOffRefused, canSubmitQueueOffOldYes));
            }
            return ok;
        }
        // the flash test alone (route not armed) holds at most its look-ahead + the frame being tested + the new one
        const size_t cap = transientOnly(routeReads()) ? size_t(pushmpc::held::kTransientLookahead) + 3 : HeldPump::kMaxQueued;
        if (gmQHeldN()) {   // P686g (decision 2): the q held frame counts toward the cap (11 + 1 held) and its slot is not the next one
            const uint32_t next = uint32_t(inIndex % kIngressSlots);
            const bool base = !slotQueued(next) && xroute.canSubmit();
            const bool ok = base && queuedFrames() + 1 < cap && next != gmHeld.slot;
            if (!ok && base && queuedFrames() < cap) ++gmQHeldRefused;   // the answer without the held frame would have let it in
            return ok;
        }
        return queuedFrames() < cap && !slotQueued(uint32_t(inIndex % kIngressSlots)) && xroute.canSubmit();   // the ring (17) keeps d0 alive behind the queue
    }

    auto PushCore::ensureIngress(ID3D11Texture2D* src) -> bool {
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
    auto PushCore::admit(const veyra::pipeline::FrameBatch& batch, bool warmingHistory) -> veyra::pipeline::EnhanceGraph::FgDecision {
        using D = veyra::pipeline::EnhanceGraph::FgDecision;
        if (Clock::now() - lastAdmitLog > std::chrono::seconds(10)) {
            lastAdmitLog = Clock::now();
            veyra::log::info("fg-admission", std::format("source={} level={} queuedMs={:.1f} measured GPU per pair (p75, last 20 s): full {:.1f} ms (n={}), midpoint-only {:.1f} ms (n={}); pairs full {} reduced {} none {}",
                batch.identity.sourceFrameId, admitCtx.level, admitCtx.queuedMs, costFull.pct(kAdmitPct), costFull.count(), costReduced.pct(kAdmitPct), costReduced.count(),
                st.fgFull, st.fgReduced, st.fgSkipped));
        }
        // levels 0..2 as before (VfgFastModel.h AdmitLevel, checked by logic_test's module vfg_fast); level 3 (only with fastAsked) runs
        // the pair on the fast model, never a step-down
        switch (pmvfgfast::AdmitLevel(warming && warmReduced, admitCtx.clock, warmingHistory, int(multiplier), admitCtx.level, fastLive())) {
        case pmvfgfast::Admit::Evaluate: return D::Evaluate;
        case pmvfgfast::Admit::Reduced: return D::Reduced;
        case pmvfgfast::Admit::FastForBudget: return D::FastForBudget;
        case pmvfgfast::Admit::Skip: break;
        }
        return D::Skip;
    }

    void PushCore::collectTimings() {
        if (!graph) return;
        cutsSeen.store(cutBase + graph->cutGuardCuts() + (vplOn ? vpl.cuts() : 0), std::memory_order_relaxed);
        if (ivsrOn) for (double v : ivsr.takeTimings()) { if (ivsrMs.size() < 64) ivsrMs.push_back(v); }
        // an upscaler that stopped mid-stream: the graph resizes plainly from that frame on (never a black frame) until the host's next plan (srLost)
        if (zludaSr && !losses.Has(PUSHCORE_CAP_ZLUDA_VSR) && zludaSr->failed()) {
            losses.bits |= pmz::kWorkerCaps;
            veyra::log::warn("pushcore", "RTX VSR through ZLUDA stopped (" + zludaSr->error() + "): plain resize until the next choice takes its place");
        }
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
        if (animeSr && !losses.Has(PUSHCORE_CAP_ANIME_SR) && graph->externalSrLost()) {
            losses.bits |= 1u << PUSHCORE_CAP_ANIME_SR;
            veyra::log::warn("pushcore", std::format("anime upscaler {} stopped ({}): plain resize until the next choice takes its place", animeSr->name(), animeSr->error()));
        }
#endif
        cutsSeen.store(cutBase + graph->cutGuardCuts() + (vplOn ? vpl.cuts() : 0), std::memory_order_relaxed);   // P525: keeps the VPL route's cuts (the store above)
        for (const auto& t : graph->takeGpuTimings()) {
            using veyra::diagnostics::GpuStage;
            GuardSpan guard;   // the cut guard's test: its own row in the span block and in the cost account (graph_spans.h)
            if (graph->cutGuardActive()) guard.have = graph->cutGuardSpan(t.identity.sourceFrameId, guard.b, guard.e, guard.hz);
            auto ms = [&](GpuStage s) { const auto& g = t.gpu[size_t(s)]; return g.state == veyra::diagnostics::SampleState::Measured && g.milliseconds ? *g.milliseconds : -1.0; };
            // the stages outside the graph: Intel VSR (bridge timestamps) as the upscaler, Intel VPL as the frame generation
            const auto outside = [&](bool on, GpuStage s, std::deque<double>& from) { double x = ms(s); if (on && x < 0 && !from.empty()) { x = from.front(); from.pop_front(); spans.beside(t.identity.sourceFrameId, x); } return x; };
            const double srMs = outside(ivsrOn, GpuStage::Sr, ivsrMs), fgMs = outside(vplOn, GpuStage::FgBatch, vplMs);
            AddGraphSpans(spans, t, guard);
            // round 15a: a pair given to the graph before a live multiplier change was made at the old multiplier: its
            // timing is not this multiplier's (the cost windows, the stage block and the hosts' learned costs)
            if (auto o = decisionOf.find(t.identity.sourceFrameId); t.identity.sourceFrameId <= liveTimingsUpTo || (o != decisionOf.end() && o->second == 6)) { decisionOf.erase(t.identity.sourceFrameId); gapOf.erase(t.identity.sourceFrameId); continue; }
            PushCoreGpuTiming p{.busyMs = -1, .graphBusyMs = -1};
            p.sourceFrameId = t.identity.sourceFrameId;
            p.colorMs = ms(GpuStage::Color); p.srMs = srMs; p.fgBatchMs = fgMs; p.fg1Ms = ms(GpuStage::FgBatch) < 0 && fgMs > 0 ? fgMs : ms(GpuStage::Fg1);
            p.graphMs = veyra::diagnostics::graphExecutionSpanMs(t).value_or(-1.0);
            // A18-F3: the cut guard's test is not FG's cost (TakeGuard, only where FG was measured); its own row: pushGraph
            const bool fgTimed = p.fgBatchMs > 0;
            const double inside = TakeGuard(t, GpuStage::FgBatch, p.fgBatchMs, guard);
            TakeGuard(t, GpuStage::Fg1, p.fg1Ms, guard);
            if (fgTimed && graph->cutGuardActive() && guardSpansLogged++ < 4)
                veyra::log::info("pushcore", guard.have ? std::format("cut guard: source frame {}: its test {:.3f} ms, {:.3f} ms of it inside frame generation's span (taken off its cost)", p.sourceFrameId, guard.ms(), inside)
                                                        : std::format("cut guard: source frame {}: no span yet (frame generation's cost kept whole)", p.sourceFrameId));
            p.nrMs = ms(GpuStage::Nr);
            if (p.nrMs < 0) {
                double sum = -1;
                for (GpuStage l : {GpuStage::NrLayer0, GpuStage::NrLayer1, GpuStage::NrLayer2, GpuStage::NrLayer3})
                    if (const double v = ms(l); v >= 0) sum = (sum < 0 ? 0 : sum) + v;
                p.nrMs = sum;
            }
            p.videoHdrMs = ms(GpuStage::VideoHdr);
            p.pairMultiplier = multiplier;   // CAD-4b2: the pair's k (15a above + decision 6 drop every pair given before the last live change or under another k; outflowVplFailed's 1 marks its queued VPL samples as not this k)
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
            stage.pushGraph(p.colorMs, p.srMs, ms(GpuStage::Flow), p.fgBatchMs, p.fg1Ms, p.videoHdrMs, p.nrMs, guard, p.graphMs);
            stage.pushNext({ ms(GpuStage::Fg2), ms(GpuStage::Fg3), ms(GpuStage::Fg4), ms(GpuStage::Fg5), ms(GpuStage::Fg6), ms(GpuStage::Fg7) });
            if (hlxGraph && !hlxFsrTest.recorded) {   // HLX FSR 4's self-test: the FSR upscaler measured on 240 frames
                ++hlxFsrTest.seen;
                if (p.srMs > 0 && ++hlxFsrTest.count == kPortSelfTestFrames) testRecord(hlxFsrTest, true, std::format("HLX FSR 4 upscaled {} frames", kPortSelfTestFrames));
                else if (hlxFsrTest.seen >= 2 * kPortSelfTestFrames && hlxFsrTest.count == 0) {
                    testRecord(hlxFsrTest, false, "HLX FSR 4 did not run (the FSR upscaler did not start with it)");
                    gHlxFsr4Process.store(2);   // later graphs in this process: AMD's FidelityFX DLL
                }
            }
            while (decisionOf.size() > 256) decisionOf.erase(decisionOf.begin());
            while (gapOf.size() > 256) gapOf.erase(gapOf.begin());
            openTimings.add(p, [&](const PushCoreGpuTiming& t) { handOut(t); });
        }
        collectSpans();
        if (stageLogOn) {   // PUSHMPC_STAGE_TIMING=1 (the cost study): the stage block as a log line every 5 s
            const auto now = Clock::now();
            if (now >= stageLogNext) { if (stageLogNext != Clock::time_point{}) stageLog("every 5 s"); stageLogNext = now + std::chrono::seconds(5); }
        }
    }

    // P671g: every BUSY answer of submit, counted by site with grain removal on (1 canSubmit no, 2 direct-path slot guard, 3 hold-off waits
    // for the graph slot, 4 hold-off at the route switch, 5 other hold-off)
    auto PushCore::busyAt(int site, int64_t pts) -> int {
        ++st.busy;
        if (grain.grainOn()) ++gmBusySite[site];
        return PUSHCORE_BUSY;
    }
    auto PushCore::submit(ID3D11Texture2D* src, uint32_t slice, int64_t pts, uint32_t submitFlags, const PushCoreSubmitTiming* timing) -> int {
        using namespace veyra;
        if (!graph) return fail("not open");
        if (!src) return fail("no texture");
        const auto t0 = Clock::now();
        if (!canSubmit()) return busyAt(1, pts);
        if (pumpError != PUSHCORE_OK) { const int e = pumpError; pumpError = PUSHCORE_OK; return e; }
        // P151 guard: the direct path (route not armed) never sends a frame into a busy graph slot or past queued frames.
        // Checked here, before the ingest (nothing from here to the queueOn(routeReads()) test below changes the route), so BUSY is a
        // clean retry; it must not trigger after the canSubmit fix (counted, logged the first times)
        if (!queueOn(routeReads()) && (queuedFrames() || !graph->nextFrameSlotAvailable())) {
            if (++directSlotBusy <= 3) veyra::log::warn("pushcore", std::format("direct path with the graph slot busy or {} frame(s) queued: BUSY, the host retries (count {})", queuedFrames(), directSlotBusy));
            return busyAt(2, pts);
        }
        if (!ensureIngress(src)) return PUSHCORE_ERROR;
        D3D11_TEXTURE2D_DESC sd{};
        src->GetDesc(&sd);
        if (slice >= sd.ArraySize) return fail("array slice out of range");

        // P418: hold-one-frame on the direct path (grain removal on, P010, no quick VSR, no held-frame test, not the warm-up)
        // P566 (N11): NV12 too. P567 (N12): with the deband wanted, merge first, then the deband: the frame goes into its slot raw, and the deband
        // runs once on the held frame (the merged centre, or the raw frame when it was not merged) with its pts before it goes out (gmDebandHeld)
        const bool gmNv12Ok = sd.Format == DXGI_FORMAT_NV12;
        const bool gmHold = grain.grainOn() && !grain.gmm.broken && !gpuOnlyInput && !warming && (sd.Format == DXGI_FORMAT_P010 || gmNv12Ok) && !qvsr.active();   // P686g (route Q): the queue path holds too
        if (gmHeld.on && (!gmHold || gmHeld.q != queueOn(routeReads()))) {   // the conditions went off or the route switched: the held frame goes out now
            if (gmHeld.q) {   // P686g (route Q): the queue-entered held frame goes into the queue, never straight to the graph
                const bool disarm = !queueOn(routeReads()), disc = (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0;
                const bool canMerge = !gpuOnlyInput && !warming && !qvsr.active() && (sd.Format == DXGI_FORMAT_P010 || gmNv12Ok);
                bool merged = false; uint64_t cv = gmHeld.copyValue;
                if (disarm && !disc && canMerge) {   // the route switch to direct: merged with this frame as its neighbour (mirror of the arm)
                    if (!gmMergeHeldNow(src, D3D11CalcSubresource(0, slice, sd.MipLevels), sd, pts, submitFlags, merged, cv)) return PUSHCORE_ERROR;
                }
                const bool sw = disarm && (canMerge || disc);
                if (sw) {
                    veyra::log::info("pushcore", std::format("grain merge: hold off (route switch to direct), the held frame (pts {}) goes into the queue {}; this frame (pts {}) waits: BUSY", gmHeld.pts, merged ? "merged" : disc ? "unmerged (cut: discontinuity)" : "unmerged (cut)", pts));
                    ++(merged ? gmSwitchMerged : gmSwitchCut);
                } else
                    veyra::log::info("pushcore", std::format("grain merge: hold off, the held frame (pts {}) goes into the queue unmerged; this frame (pts {}) waits: BUSY", gmHeld.pts, pts));
                if (const int r = gmQOut(merged, cv); r != PUSHCORE_OK) return r;
                if (disarm) { if (const int r = pump.pump(true); r != PUSHCORE_OK) return r; }   // the queue is off: it drains (the held frame last)
                return busyAt(sw ? 4 : 5, pts);
            }
            // P423: one frame into the graph per submit (P151): only the held frame goes on now (slot free), this frame is
            // not ingested and the submit answers BUSY, so the host hands it again with the next submit
            if (!graph->nextFrameSlotAvailable()) return busyAt(3, pts);
            // P664g (decision 3): the route switch (the queue turned on) sends the held frame out MERGED, with this frame as its
            // neighbour; a cut (discontinuity, or the merge's own verdict) sends it as it is. Other reasons: as before (unmerged)
            if (queueOn(routeReads()) && !(submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) && !gpuOnlyInput && !warming && !qvsr.active() && (sd.Format == DXGI_FORMAT_P010 || gmNv12Ok)) {
                bool merged = false; uint64_t cv = gmHeld.copyValue;
                if (!gmMergeHeldNow(src, D3D11CalcSubresource(0, slice, sd.MipLevels), sd, pts, submitFlags, merged, cv)) return PUSHCORE_ERROR;
                veyra::log::info("pushcore", std::format("grain merge: hold off (route switch), the held frame (pts {}) goes out {}; this frame (pts {}) waits: BUSY", gmHeld.pts, merged ? "merged" : "unmerged (cut)", pts));
                ++(merged ? gmSwitchMerged : gmSwitchCut);
                if (const int r = gmHeldOut(merged, cv, t0); r != PUSHCORE_OK) return r;
                return busyAt(4, pts);
            }
            // P675g: the route switch on a cut (this frame is a discontinuity): unmerged, counted as the route switch's cut (log/counters only)
            const bool gmSwitchDisc = queueOn(routeReads()) && (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY);
            if (gmSwitchDisc) {
                veyra::log::info("pushcore", std::format("grain merge: hold off (route switch), the held frame (pts {}) goes out unmerged (cut: discontinuity); this frame (pts {}) waits: BUSY", gmHeld.pts, pts));
                ++gmSwitchCut;
            } else
            veyra::log::info("pushcore", std::format("grain merge: hold off, the held frame (pts {}) goes out unmerged; this frame (pts {}) waits: BUSY", gmHeld.pts, pts));
            if (const int r = gmHeldOut(false, gmHeld.copyValue, t0); r != PUSHCORE_OK) return r;
            return busyAt(gmSwitchDisc ? 4 : 5, pts);
        }
        if (!grain.grainOn() && (grain.gmm.csEp || grain.gmm.broken)) grain.grainReset();   // switched off live (the held frame left above): no stale ring, clock or memory stays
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
        if (gmSkipPts != INT64_MIN && gmSkipPts == pts && !(submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY)) { gmSkipPts = INT64_MIN; grain.gmm.merged = false; }   // P664g: merged in the hold-off branch already
        else if (grain.grainOn() && !warming) { gmSkipPts = INT64_MIN; grain.grainMergeRun(src, srcSub, sd, pts, submitFlags, gmHold); }   // before the deband; off: this test only
        spans.arrived(ingestSeq, At100(t0));
        deband.collect(*this, [&](const TickSpan& s) { spans.add(DebandStage::kStage, s); });
        ingressTimer.collect(imm.Get(), [&](const TickSpan& s) { spans.add(pushmpc::stagecost::Ingress, s); });
        const bool debandNow = deband.runs(*this);
        const bool gmDebandAfter = gmHold && debandNow && sd.Format == DXGI_FORMAT_NV12;   // P567 (N12): this frame's deband runs when it is the held frame
        gmDebandAfterHeld = gmDebandAfter;
        if (gmDebandAfter && !gmNv12DebandLogged) { gmNv12DebandLogged = true; veyra::log::info("pushcore", "grain merge: NV12 with the deband on: merge first, then the deband on the held frame"); }
        bool debanded = false;
        if (debandNow && !gmDebandAfter && deband.run(*this, *this, src, copySub, sd.Width, sd.Height, ingestSeq, pts)) { copySrc = deband.out(); copySub = 0; debanded = true; }
        // round 19 (HeldFrames.h SourceRing): the tests read the source, not the deband's output (with the driver's quick VSR
        // in the slot, a test-only A/B path, the slot's own picture as before)
        if ((debanded || (gmHold && heldDetecting(routeReads()))) && !qvsr.active() && heldEligible) keepSource(src, srcSub, ingestSeq);   // P664g: route E's hold merges the slot, the test reads the raw frame
        deband.note(*this, debandNow, copySrc != src || gmDebandAfter, sd.Width, sd.Height);
        if (slot.freeValue) imm4->Wait(fence12in11.Get(), slot.freeValue);   // GPU-side: graph consumed it
        const int ingressSpan = ingressTimer.begin(imm.Get(), ingestSeq);   // after the wait: the copy's own time
        if (qvsr.active()) {   // Route B: driver RTX VSR scales the source into the slot
            std::string vpErr;
            if (!qvsr.blit(copySrc, copySub, slot.tex.Get(), vpErr)) { ingressTimer.end(imm.Get(), ingressSpan); return fail("quick VSR: " + vpErr); }   // an open span would hold every later account
        } else {
            imm->CopySubresourceRegion(slot.tex.Get(), 0, 0, 0, 0, copySrc, copySub, nullptr);
        }
        ingressTimer.end(imm.Get(), ingressSpan);
        if (gmHold && gmHeld.on && grain.gmm.merged) {   // P418: the merged centre (= the held frame t) into t's slot, not handed out yet
            gmShownToSlot();
            gmSlotMerged = true;
        } else if (gmHold && gmHeld.on) gmDebandHeld();   // P567 (N12): not merged: the deband on the raw held frame
        if (grain.grainOn() && !grain.gmBroken && !grain.gmm.broken && !warming) grain.grainMeterCapture(src, srcSub, sd, submitFlags);   // off: this branch only. P412: never the warm-up's synthetic frames (they started shot 1).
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
        if (queueOn(routeReads())) {
            if (grain.grainOn() && !detPending.empty()) pump.detectorRead();   // P664g: no result of a frame that left through the grain-merge hold stays behind
            // the held-frame test against the source frame before (same size, no discontinuity); the frame waits in
            // the queue until its result is read. With the live transient test also against the frame two before.
            Pending p;
            p.slot = slotIndex; p.seq = seq; p.pts = pts; p.flags = submitFlags; p.copyValue = copyValue;
            if (timing) { p.haveTiming = true; std::memcpy(&p.timing, timing, std::min<size_t>(sizeof(p.timing), timing->structSize)); }
            const int tt = !discIn && prevIngestSlot >= 0 ? routeTimer.begin(imm.Get(), seq) : -1;   // the test's GPU time (both compares)
            if (prevIngestSlot >= 0 && !discIn)
                p.compared = held.run(imm.Get(), testTex(seq, int(slotIndex)), testTex(seq - 1, prevIngestSlot), stream.width, stream.height, seq);
            if (held2Ok && hold.transientsWanted() && prevIngestSlot2 >= 0 && !discIn) {
                routeTimer.mid(imm.Get(), tt);   // the stage block: the held-frame test ends here, the flash test follows
                p.compared2 = held2.run(imm.Get(), testTex(seq, int(slotIndex)), testTex(seq - 2, prevIngestSlot2), stream.width, stream.height, seq);
            }
            routeTimer.end(imm.Get(), tt);
            if ((p.compared || p.compared2) && SUCCEEDED(imm4->Signal(fence11.Get(), value11 + 1))) p.test11 = ++value11;   // round 7: the test read (held_reads.h) waits on the CPU for this
            imm4->Flush();
            prevIngestSlot2 = discIn ? -1 : prevIngestSlot;
            prevIngestSlot = int(slotIndex);
            if (!heldLogged && retimingOn(routeReads())) {
                heldLogged = true;
                veyra::log::info("pushcore", std::format("held-frame re-timing on: {}x per source frame, graph {}x, lookahead {}, queue {}", multiplier, graphMultiplier, pushmpc::held::kLookahead, HeldPump::kMaxQueued));
            }
            if (!routeWaitLogged && transientOnly(routeReads()) && flashOnly()) {
                routeWaitLogged = true;
                veyra::log::info("pushcore", std::format("flash / impact test on (Animation Off): frames go to the graph as they are, except that a whole-picture flash or inserted frame "
                    "on a near-still shot is held, not blended ({} frames of look-ahead); no held-frame route, re-timing or animation processing", pushmpc::held::kTransientLookahead));
            }
            if (!routeWaitLogged && transientOnly(routeReads())) {
                routeWaitLogged = true;
                veyra::log::info("pushcore", std::format("held-frame route waiting for held drawings (Animation Auto): frames go to the graph as with Animation Off, "
                    "except that a whole-picture flash or inserted frame on a near-still shot is held, not blended ({} frames of look-ahead, no re-timing); only the held-frame and flash tests run; "
                    "it arms at {:.0f} % held drawings over the last frames (at least 48, up to 240) and disarms below {:.0f} %", pushmpc::held::kTransientLookahead,
                    100.0 * pushmpc::held::CadenceEvidence::kOpen, 100.0 * pushmpc::held::CadenceEvidence::kClose) + gateFeed.quickWaitNote());
            }
            if (gmHold) {   // P686g (route Q): the held frame t goes into the queue (merged when this submit merged it); this frame waits as the held frame
                if (gmHeld.on) { if (const int r = gmQOut(gmSlotMerged, copyValue); r != PUSHCORE_OK) return r; }
                gmHeld.on = true; gmHeld.q = true; ++gmHeldEntered; gmHeld.debandPending = gmDebandAfterHeld; gmHeld.slot = slotIndex; gmHeld.copyValue = copyValue; gmHeld.seq = seq; gmHeld.pts = pts; gmHeld.flags = submitFlags;
                gmHeld.haveTiming = timing != nullptr; gmHeld.timing = {};
                if (timing) std::memcpy(&gmHeld.timing, timing, std::min<size_t>(sizeof(gmHeld.timing), timing->structSize));
                gmQPending = p;
            } else
            pump.admit(p);
            ++st.submitted;
            st.submitCpuMs += msSince(t0);
            PumpSiteScope site(pumpSite, kSiteSubmitTail);
            return pump.pump(false);
        }
        // Animation Auto, the route not armed: the held-frame test only; the frame goes to the graph now, its result is
        // read after it (never waited for here) and goes to the route's gate
        const bool detect = heldDetecting(routeReads());
        if (detect) {
            bool compared = false;
            if (prevIngestSlot >= 0 && !(submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY)) {
                const int tt = routeTimer.begin(imm.Get(), seq);
                compared = held.run(imm.Get(), testTex(seq, int(slotIndex)), testTex(seq - 1, prevIngestSlot), stream.width, stream.height, seq);
                routeTimer.end(imm.Get(), tt);
            }
            uint64_t test11 = 0;
            if (compared && SUCCEEDED(imm4->Signal(fence11.Get(), value11 + 1))) test11 = ++value11;   // round 7: the test read (held_reads.h) waits on the CPU for this
            detPending.push_back({seq, compared, pts, test11});
            holdAnimNow = false;   // no sign hold / line art while the route waits
            if (!routeWaitLogged) {
                routeWaitLogged = true;
                veyra::log::info("pushcore", std::format("held-frame route waiting for held drawings (Animation Auto): frames go to the graph as with Animation Off, "
                    "only the held-frame test runs; it arms at {:.0f} % held drawings over the last frames (at least 48, up to 240) and disarms below {:.0f} %",
                    100.0 * pushmpc::held::CadenceEvidence::kOpen, 100.0 * pushmpc::held::CadenceEvidence::kClose) + gateFeed.quickWaitNote());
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
        const int rc = processFrame(slotIndex, copyValue, pts, submitFlags, timing, multiplier, 1, multiplier, seq, t0);
        if (detect && rc == PUSHCORE_OK) pump.detectorRead();
        return rc;
    }

    // One source frame from its ingress slot into the graph. perCall: the graph's multiplier for the pair that ends at
    // this frame (the plain multiplier, or a re-timed span's); gap: source frames the pair spans.
    auto PushCore::processFrame(uint32_t slotIndex, uint64_t copyValue, int64_t pts, uint32_t submitFlags, const PushCoreSubmitTiming* timing,
                     uint32_t perCall, uint32_t gap, uint32_t askedK, uint64_t sourceIndex, Clock::time_point t0) -> int {
        using namespace veyra;
        // CAD-4a: the pair's own multiplier (PushCoreSubmitTiming.pairMultiplier; the pair ENDING at this frame, i.e. the frames
        // between the previous source frame and this one) runs this pair when the graph can change
        // it live (liveMultiplierOk), else the running one; a pair queued under another k keeps it (no relabel) and its cost
        // is not this k's (decision 6 below: kept out of the windows, the stage block and the hosts' timings). askedK = the
        // running multiplier perCall was asked at (ReadyGraph.k); compared as k, never inferred from perCall. A change here
        // marks the pairs given so far (liveTimingsUpTo = sequence); this pair's id is ++sequence below, so it keeps its timing
        const uint32_t pairK = timing && timing->structSize >= PUSHCORE_SUBMIT_TIMING_SIZE_PAIR_K && timing->pairMultiplier >= 2 ? timing->pairMultiplier : 0u;
        const bool pairLive = pairK && liveMultiplierOk(pairK);   // else the running one, perCall untouched (routes without live k)
        if (pairLive && pairK != multiplier) setLiveMultiplier(pairK);
        if (pairLive) { perCall = pushmpc::held::CallMultiplier(gap, pairK, graphMultiplier); askedK = pairK; }
        const bool otherK = fg && askedK != multiplier;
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
        b.curve = hdrInfo.k();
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
        spans.given(frameId, sourceIndex);
        const auto admitFn = [&](const veyra::pipeline::FrameBatch& fb, bool warming) {
            veyra::pipeline::EnhanceGraph::FgDecision d = veyra::pipeline::EnhanceGraph::FgDecision::Evaluate;
            try { d = admit(fb, warming); } catch (...) { d = veyra::pipeline::EnhanceGraph::FgDecision::Evaluate; pushmpc::WarnCaughtOnce("FG admission", "this pair runs full FG (Evaluate), the value it had before admission"); }
            using D = veyra::pipeline::EnhanceGraph::FgDecision;
            decision = d == D::Evaluate ? 0 : d == D::Reduced ? 1 : d == D::FastForBudget ? pmvfgfast::kDecisionFast : 2;   // P477: the fast model's code (DecisionCode)
            return d;
        };
        // Dolby Vision profile 5 (filter route): this frame's conversion, as MediaFileSource sets
        // ColorDescription::dolbyVisionP5 per frame in PushFPS's own player; inactive for every other frame
        color.dolbyVisionP5 = veyra::pipeline::DolbyVisionP5{};
        static_assert(offsetof(PushCoreSubmitTiming, dvP5Exact) == 140, "PushCoreSubmitTiming V3 layout");
        static_assert(offsetof(PushCoreSubmitTiming, pairMultiplier) == 2976 && PUSHCORE_SUBMIT_TIMING_SIZE_PAIR_K == 2980, "PushCoreSubmitTiming pair multiplier (CAD-4a)");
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
        if (zludaSr) zludaSr->offer(reset, graph->cutGuardActive(), graph->cutGuardCuts(), haveClock ? deadlineLeftMs(double(pts) / 1e4) : 0.0, sourceIntervalMs());
        srLost.store(losses.Step(reset, graph->cutGuardActive(), graph->cutGuardCuts()), std::memory_order_relaxed);
        const uint64_t listsBefore = ring.lastSignaledValue();
        if (!graph->process(frame, double(pts) / 10000.0, reset, b.out, frameId, &color, &hw,
                            /*retainReferences*/ false,
                            useAdmission ? veyra::pipeline::EnhanceGraph::FgAdmission(admitFn) : veyra::pipeline::EnhanceGraph::FgAdmission{},
                            /*previewMultiplier*/ fg ? perCall : 1u))
        {
            if (portGraph && portTest.count < kPortSelfTestFrames)
                testRecord(portTest, false, std::format("DLSS-G failed after {} generated frames (failed backend {})", portTest.count, int(graph->failedBackend())));
            if (routeGraph != pmu::DlssgRoute::None) routeFailed(std::format("DLSS-G failed while running (failed backend {})", int(graph->failedBackend())));
            if (helixFgGraph && helixFgTest.count < kPortSelfTestFrames)
                testRecord(helixFgTest, false, std::format("HelixSR frame generation failed after {} generated frames (failed backend {})", helixFgTest.count, int(graph->failedBackend())));
            if (dmlVfgGraph && dmlVfgTest.count < kPortSelfTestFrames)
                testRecord(dmlVfgTest, false, std::format("DirectML VFG failed after {} generated frames (failed backend {})", dmlVfgTest.count, int(graph->failedBackend())));
            return fail(std::format("graph process failed (failed backend {})", int(graph->failedBackend())));
        }
        spans.submitted(sourceIndex, listsBefore, ring.lastSignaledValue());
        if (!useAdmission) decision = fg ? 0 : 2;
        if (fg && !reset) {
            // reset pairs evaluate one seed group whatever the decision; count real pairs only
            // a fast-model pair (5) generates every frame: counted full, never skipped; P492: also counted in fgFast (admitted fast pairs)
            if (decision == 0 || decision == 5) ++st.fgFull; else if (decision == 1) ++st.fgReduced; else ++st.fgSkipped;
            if (decision == 5) ++st.fgFast;
        }
        decisionOf[frameId] = reset ? 3 : coldGroups.Take(fg && decision != 2) ? 4 : otherK ? 6 : decision;
        if (gap > 1) gapOf[frameId] = gap;
        {
            // predicted GPU finish of this frame: after the queued work, at its decision's measured cost
            // P477: a fast pair is predicted from its own measured window (it measures what really ran, so a declined fast
            // model shows up as full-price spans there); before any sample, the full cost (conservative)
            double cost = decision == 0 ? costFull.pct(0.5) : decision == 1 ? costReduced.pct(0.5) : decision == 5 ? (costFast.count() ? costFast.pct(0.5) : costFull.pct(0.5)) : -1;
            if (cost <= 0) cost = decision == 2 ? 3.0 : (costFull.pct(0.5) > 0 ? costFull.pct(0.5) : 25.0);
            cost += repair.takePendingMs();   // the source repair queued ahead of this frame's graph work
            const double startMs = inflight.empty() ? nowMs : std::max(nowMs, inflight.back().finishMs);
            inflight.push_back({startMs + cost, value12 + 1});   // the Signal below
            if (inflight.size() > 16) inflight.pop_front();
        }
        hold.lastComposed = false;
        if (composeOn(routeReads())) { const int hr = hold.composeHolds(*this, *graph, b, gap, sourceIndex, holdAnimNow.load(), !xroute.on() && !vplOn, { costFull.pct(kP95), sourceIntervalMs(), multiplier, pushmpc::eabi::BudgetShare(settings) }); if (hr != PUSHCORE_OK) return hr; }
        else hold.holdPrevReal = nullptr;   // no queue: the next queued pair starts without a stale previous real frame
        routeFrame(imm.Get(), repair.takeRepaired(sourceIndex), hold.lastComposed);   // the route block's shares and GPU times
        anySent = true; lastSentPtsMs = double(pts) / 1e4;
        b.handoff = Clock::now();   // P343 (diagnostic)
        if (auto iw = ingestWallOf.find(pts); iw != ingestWallOf.end()) b.toGraphMs = std::chrono::duration<double, std::milli>(b.handoff - iw->second).count();
        ingestWallOf.erase(ingestWallOf.begin(), ingestWallOf.upper_bound(pts));
        // One shared fence value after everything this source frame queued (VFG's CUDA work is a
        // queue Wait inside process, so queue order covers generated frames too).
        if (hrFail(ring.queue()->Signal(fence12.Get(), ++value12), "D3D12 Signal(batch)")) return PUSHCORE_ERROR;
        slot.freeValue = value12;
        b.readyValue = value12;
        if (xroute.on()) { if (const int xr = xroute.submit(b, reset); xr != PUSHCORE_OK) return xr; }
        else outflow.push(std::move(b));
        needReset = false; haveReal = true;
        ++submittedCount;
        st.submitCpuMs += msSince(t0);
        collectTimings();
        if (zludaSr) srPlain.store(zludaSr->lost(), std::memory_order_relaxed);   // its worker starts or is lost
        if (graph && graph->pushMpcSrPlain() && !srPlain.load(std::memory_order_relaxed)) {   // route C: a fallback that failed mid-stream
            srPlain.store(true, std::memory_order_relaxed);
            if (runSr == PUSHCORE_SR_METHOD_RTX) losses.bits |= 1u << PUSHCORE_CAP_RTX_VSR;
            veyra::log::warn("pushcore", "upscaler: plain resize from here on (the RTX VSR fallback stopped)");
        }
        // PushFPS Subtitle Hold: its state and the pixels it held, about twice a second at 24 fps (the pixel count reads
        // the pass's own mapped sample; PushOverlayPass::harvest runs on this thread in update(), so it is read here too)
        // the sign part of the pass's zone list masks on animation only, and it is the first thing the budget drops (holdShed,
        // with line art); the band part keeps Subtitle Hold's own rule (On, or the Auto gate below)
        const bool signPartOn = signsOn && holdAnimNow.load(std::memory_order_relaxed) && !hold.holdShed.load(std::memory_order_relaxed);
        if (graph && signsOn) graph->setSubtitlePartOn(veyra::pipeline::pushoverlay::Rule::kSigns, signPartOn);
        if (graph && haveSettings) graph->setSubtitlePartOn(veyra::pipeline::pushoverlay::Rule::kBand, pushmpc::eabi::PushBandOn(settings.subtitleHold, subCompose));   // Auto: the gate below
#ifdef PUSHMPC_NVOF_LINE_PASS
        if (graph && lineNvofOn && graph->lineActive()) {
            const bool want = holdAnimNow.load(std::memory_order_relaxed) && !hold.holdShed.load(std::memory_order_relaxed);
            if (want != lineNvofCompose) { graph->setLineCompose(want); lineNvofCompose = want; }
        }
#endif
        if (graph && (++subtitlePoll % 12) == 0) {
            const uint32_t state = uint32_t(graph->subtitleHoldState()), px = graph->subtitleHoldPixels().value_or(PUSHCORE_PIXELS_NOT_AVAILABLE), found = graph->subtitleFoundPixels(veyra::pipeline::pushoverlay::Rule::kBand);
            // Auto gate: burned-in subtitles (two lines over a 1080p picture upscaled to 4K) hold 78-91 k pixels of the
            // band; natural video without text held at most 6.4 k (study on four shows, eight segments, RTX 5090,
            // 2026-11-25). On at >= 0.4 % of the frame for 3 polls (~1.5 s at 24 fps), off below 0.05 % for 10 polls (~5 s).
            if (state == 1 && haveSettings && settings.subtitleHold == 2) {
                const double area = double(graph->workWidth()) * graph->workHeight();
                subOnRun = found >= area * 0.004 ? subOnRun + 1 : 0;   // the band part's count, on or off (pushoverlay::kFoundOff)
                subOffRun = found < area * 0.0005 ? subOffRun + 1 : 0;
                if (!subCompose && subOnRun >= 3) { subCompose = true; veyra::log::info("pushcore", std::format("subtitle hold Auto: burned-in text found ({} pixels): holding", found)); }
                else if (subCompose && subOffRun >= 10) { subCompose = false; veyra::log::info("pushcore", "subtitle hold Auto: no burned-in text for ~5 s: not holding"); }
            }
            // 4 = Auto with no part on (band gate waiting, sign part off); any part on = 1, as Hold On
            subtitleState.store(state == 1 && haveSettings && settings.subtitleHold == 2 && !subCompose && !signPartOn ? 4u : state, std::memory_order_relaxed);
            subtitlePixels.store(px, std::memory_order_relaxed);
        }
#ifdef PUSHMPC_HUD_LOCK_GATE
        // Live HUD Lock: its state and what it finds (PushHudLock samples every 4 real frames; its harvest runs on this
        // thread in update(), so it is read here too), about twice a second at 24 fps
        if (graph && haveSettings && settings.hudLock == 2 && !hudAutoInit) { graph->setPushHudLockCompose(false); hudAutoInit = true; }
        if (graph && haveSettings && settings.hudLock != 0 && (++hudPoll % 12) == 0) {
            const uint32_t state = uint32_t(eabi.pick(pushmpc::eabi::Impl::Hud) == 2 ? graph->dynamicHudState() : eabi.pick(pushmpc::eabi::Impl::Hud) ? graph->hudLockState() : graph->pushHudLockState()), px = graph->pushHudLockPixels(), moving = graph->pushHudLockMovingPixels();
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

