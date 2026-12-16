// The life of pushcore's graph in the DirectShow route: prewarm, open, quick start and its handover, the seamless swap, drain, close, the
// output format it needs, and what happens when it or the device is lost.
#include "../../../base/env.h"   // the one environment reader
#include "routes/dshow/src/graph_life.h"
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/page_status.h"
#include "routes/dshow/src/version.h"
#include "platform/gpu/adapter.h"   // the device's video memory (one read)
#include <algorithm>
#include <cmath>
#include <cstring>

using pm::MethodOf;
static constexpr REFERENCE_TIME kLo24p = 417080, kHi24p = 417090, kLo30p = 333660, kHi30p = 333670, kLo60p = 166830, kHi60p = 166840;   // a frame, 100 ns units
static constexpr int kNum24p = 24000, kNum30p = 30000, kNum60p = 60000, kDenNtsc = 1001;
static constexpr int kChromaCosited = 3;   // pushcore's chroma location
static constexpr int kFastModelLevel = 3;                   // rung 2 as pushcore reports it (fgLevel)
static constexpr double kCloseWaitMs = 5000.0;
static constexpr int kReopenWindowMs = 120000;              // device losses are counted over this long

// Round 2 (F8): the NGX core key of the graph that last held pushcore's process-wide warm cache. PushFPS's
// NgxCoreCache::Key is device + runtime folder (fixed within a process) + FG on + FG backend + multiplier; a graph
// with another key closes the warm core (NGX Shutdown + Init: ~2 s of a cold 2.6-s open).
struct NgxKey { bool fg = false; uint32_t backend = 0; uint32_t mult = 1; bool operator==(const NgxKey&) const = default; };
static NgxKey NgxKeyOf(const PushCoreSettings& p) { const bool fg = p.multiplier > 1 && p.fgBackend == PUSHCORE_FG_DLSSG; return { fg, fg ? p.fgBackend : 0u, fg ? p.multiplier : 1u }; }   // as pushcore: only DLSS-G keys the NGX core
static std::mutex g_ngxLock;
static NgxKey g_lastNgx;
static bool g_haveNgx = false;
// P293: when the parked quick graph is released: PUSHMPC_PARKED_RELEASE = retire (default: right after the swap's retire) |
// quiet (only at a quiet moment: pause, seek, file close, low video memory, device loss). Read once.
static bool ParkedReleaseQuiet()
{
    static const bool q = [] {
        wchar_t b[32]; const DWORD r = pm_env_w(L"PUSHMPC_PARKED_RELEASE", b, 32);
        return r > 0 && r < 32 && _wcsicmp(b, L"quiet") == 0; }();
    return q;
}
void CPushMpcFilter::CloseRetired(const char* why)
{
    while (m_parkedQuick.Has()) {
        const bool older = m_parkedQuick.core == nullptr;   // Take: the newest parked first, then an older one
        const char* name = older ? "an older parked graph (from an earlier swap)" : IdleGraphName(m_parkedSwapOld);
        PushCore* q = m_parkedQuick.Take();
        CloseAsync(m_api, q, "an idle graph (parked through a swap)");
        MarkTeardown("a parked idle graph is released");   // P455
        Log(std::format("parked graph released now: {}, parked through the swap ({}{})", name, why, ParkedReleaseQuiet() ? "; release mode quiet" : ""));
    }
    if (!m_retired) return;
    MarkTeardown(m_retiredSwapOld ? "the previous swap's idle old graph closes" : "the idle quick graph closes");   // P455
    CloseAsync(m_api, m_retired, m_retiredSwapOld ? "the previous swap's old graph" : "the quick graph");
    m_retired = nullptr;
    if (m_retiredSwapOld) Log(std::format("seamless swap: the previous swap's idle old graph is closed now ({})", why));
    else Log(std::format("quick start: the idle quick graph is closed now ({})", why));
    m_retiredSwapOld = false;
}
PushCore* CPushMpcFilter::TakeRetired(bool& swapOld)
{
    PushCore* r = m_retired;
    m_retired = nullptr;
    while (PushCore* q = m_parkedQuick.Unpark(r)) CloseAsync(m_api, q, "an idle graph (parked through the swap)");   // P291: a parked one too (P302: each)
    swapOld = m_retiredSwapOld;
    m_retiredSwapOld = false;
    return r;
}
bool CPushMpcFilter::VideoMemoryShort()
{
    uint64_t budget = 0, usage = 0;
    return pm::VideoMemoryOfDevice(m_device.Get(), budget, usage) && usage + (1024ull << 20) > budget;
}
void CPushMpcFilter::SwapDrainOld()
{
    if (!m_facts->swap || !m_facts->old || !g_drainFn) return;
    const int r = g_drainFn(m_facts->old, 1);
    if (r != PUSHCORE_OK && r != PUSHCORE_BUSY && !m_swapDrainErrLogged) {
        m_swapDrainErrLogged = true;
        const char* e = m_api->lastError(m_facts->old);
        Log(std::format("settings reload: pushcore_drain on the swap's old graph -> {} {}", r, e ? e : ""));
    }
}
void CPushMpcFilter::CloseAsync(const PushCoreApi* api, PushCore* core, const char* what, DWORD delayMs)
{
    // counted (pm::reload::Busy): a settings reload waits until no close runs (F-T1: a close beside a reload hung both)
    pm::reload::CloseDetached(DetachSpawn(), api, core, &SehClose, &Log, what, delayMs);
}
void CPushMpcFilter::FastStartKick()
{
    m_openDeferred = false;   // a new connection: its open may wait for the timestamps again
    if (!m_spec && !m_device) {
        auto spec = std::make_shared<SpecDevice>();
        m_spec = spec;
        fs::Detach([spec] {
            const int64_t q0 = Qpc();
            ComPtr<IDXGIFactory1> f; ComPtr<IDXGIAdapter1> a; DXGI_ADAPTER_DESC1 d = {};
            ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
            if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
                for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++, a.Reset())
                    if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414) break;
                const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
                if (a && FAILED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                                  fl, 2, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { dev.Reset(); ctx.Reset(); }
            }
            std::lock_guard<std::mutex> lk(spec->lock);
            spec->dev = dev; spec->ctx = ctx; spec->luid = d.AdapterLuid; spec->ms = QpcMs(Qpc() - q0); spec->done = true;
            spec->cv.notify_all();
        });
    }
    m_displays.Start({ pm::PlayerWindow(), m_appliedSettings.Now().vrr, true });   // NVAPI's start and the driver profile: asked before the connection needs them
}
pm::Display CPushMpcFilter::DisplayForPlan()
{
    const int64_t q0 = Qpc(); const auto a = m_displays.Now({ pm::PlayerWindow(), m_appliedSettings.Now().vrr, m_gpu.nvidia() });
    Log(std::format("display for the plan: {} {:.3f} Hz, waited {:.0f} ms, asked {} ms ago", Narrow(a->d.name), a->d.refreshHz, QpcMs(Qpc() - q0), pm::display::AgeMs(a->asked, pm::DisplayReader::NowMs())));
    return a->d;
}
// what every call into pushcore with a config shares (the prewarm, an open)
static PushCoreConfig GraphConfig(const Runtime& rt, const PushCoreSettings* settings)
{
    PushCoreConfig pc = {};
    pc.structSize = sizeof(pc); pc.abiVersion = PUSHCORE_ABI_VERSION;
    pc.pushfpsDir = rt.root.c_str();
    pc.shaderDir = rt.shaderDir.empty() ? nullptr : rt.shaderDir.c_str();
    pc.settings = settings;
    pc.sr = pc.fg = pc.multiplier = pc.vfgQuality = -1;
    return pc;
}
void CPushMpcFilter::Prewarm()
{
    if (m_prewarmed || LegacyMode() || !m_cfg.prewarm) return;
    m_prewarmed = true;
    std::wstring err;
    if (!LoadApi(m_rt, err)) return;
    if (g_prewarm2Fn) {
        // with the NGX core for the settings Auto picks now (no VRR probe: the core does not depend on the multiplier)
        EnsureGpu(0);
        const pm::Display d = pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Off, m_gpu.nvidia());
        const pm::Settings u = m_appliedSettings.Now();
        PushCoreSettings ps = ToCore(u, DecideNow(u, d), d);
        const PushCoreConfig pc = GraphConfig(m_rt, &ps);
        const int r = g_prewarm2Fn(&pc, &ps, 0);
        Log(std::format("fast start: pushcore prewarm started (NGX core {}) -> {}", (ps.sr && ps.srMethod == PUSHCORE_SR_METHOD_RTX) || ps.nr ? "too" : "not needed", r));
    } else if (g_prewarmFn) { const int r = g_prewarmFn(0); Log(std::format("fast start: pushcore prewarm started -> {}", r)); }
}
void CPushMpcFilter::MarkTeardown(const char* what)
{
    m_lastTeardownQpc = Qpc();
    Log(std::format("FG admission: teardown event: {} (no screen-confirmed step-down for {:.1f} s) [P455]", what, pm::kScrTeardownMs / 1000.0));
}

// ------------------------------------------------------------------------------------------------ pushcore
// Round 2 (F8): a later file in this process whose media-type frame rate gives another NGX key than the warm core
// waits for the first 8 timestamp steps (~0.33 s at 24 fps; at most 0.7 s) and opens once for the measured rate.
// Opening at once on the type's rate would close the warm core for a graph that the timestamps then replace, and the
// right graph would open cold (fix round 1: 3.3 s to active). The first file of a process and a type whose choice
// keeps the warm key open at once, as before.
bool CPushMpcFilter::ShouldDeferOpen(const pm::Settings& u)
{
    if (m_openDeferred || LegacyMode() || !m_cfg.warmCache || m_baseStepMs.load() > 0) return false;
    NgxKey last;
    { std::lock_guard<std::mutex> lk(g_ngxLock); if (!g_haveNgx) return false; last = g_lastNgx; }
    EnsureGpu(m_gpuLuid);
    const pm::Display d = DisplayForPlan();
    const NgxKey want = NgxKeyOf(ToCore(u, DecideNow(u, d), d));
    if (want == last) return false;
    m_openDeferred = true;
    m_deferQpc = Qpc();
    Log(std::format("open deferred: the media type's {:.3f} fps gives an NGX key ({}x) other than the warm core's ({}x); waiting for the first timestamps (at most 700 ms)",
        1e7 / double(m_atpf > 0 ? m_atpf : kFrame24p), want.mult, last.mult));
    return true;
}
// one engine log per process (F-T1: the single pushcore-engine-filter.log was overwritten by the next start, so a hang
// run's engine log never survived); pruned with the filter's own logs (PushMpcLogs.h). The open and a swap share it.
static const std::wstring& EngineLogFile()
{
    static const std::wstring f = LogDir() + L"\\pushcore-engine-filter-" + Stamp() + L".log";
    return f;
}
// One open of pushcore, for every graph; settings: none = the legacy chain session in the data folder
static PushCore* OpenGraph(const PushCoreApi* api, const Runtime& rt, const Config& cfg, const PushCoreStreamInfo& si, ID3D11Device* dev,
                           const PushCoreSettings* settings, uint32_t flags, std::string& err)
{
    PushCoreConfig pc = GraphConfig(rt, settings);
    pc.logFile = EngineLogFile().c_str();
    pc.dataDir = settings ? L"" : rt.dataDir.c_str();
    pc.flags = flags | (cfg.warmCache ? 0 : PUSHCORE_FLAG_NO_WARM_CACHE);
    char eb[1024] = {};
    PushCore* core = SehOpen(api, &pc, &si, dev, eb, sizeof(eb));
    if (!core) err = eb[0] ? eb : "pushcore_open failed";
    return core;
}
void CPushMpcFilter::StartOpen(IMediaSample* first)
{
    if (m_openStarted) return;
    // S37: ONE snapshot per open, the fresh store read, stored in the owner first: the plan, the deferral key and every reader of the owner
    // below (DisplayForPlan, SetItm, ConfigureMpcVr) see the same values (callers run before Active: the Auto tick exits NotSteady meanwhile)
    const pm::Settings u = LegacyMode() ? m_appliedSettings.Now() : m_appliedSettings.Take(UserSettings());
    if (ShouldDeferOpen(u)) return;
    m_openStarted = true;
    GraphBegins();
    ShowChoiceOnce();
    PushCoreStreamInfo si = {};
    si.structSize = sizeof(si);
    si.width = m_visW; si.height = m_visH;
    si.format = m_inP010 ? PUSHCORE_INPUT_P010 : PUSHCORE_INPUT_NV12;
    // the nominal rate pushcore starts from: the measured interval when the timestamps already gave one (a "29.97" tag on
    // a 24p body), else the media type's (a prior; pushcore measures the submitted timestamps itself as well)
    const REFERENCE_TIME atpf = m_baseStepMs.load() > 1.0 ? REFERENCE_TIME(std::llround(m_baseStepMs.load() * 1e4)) : m_atpf;
    si.fpsNum = 10000000; si.fpsDen = int32_t(atpf);
    if (atpf >= kLo24p && atpf <= kHi24p) { si.fpsNum = kNum24p; si.fpsDen = kDenNtsc; }
    else if (atpf >= kLo30p && atpf <= kHi30p) { si.fpsNum = kNum30p; si.fpsDen = kDenNtsc; }
    else if (atpf >= kLo60p && atpf <= kHi60p) { si.fpsNum = kNum60p; si.fpsDen = kDenNtsc; }
    DXVA2_ExtendedFormat ex; ex.value = m_inCtrl;   // the media type's control flags carry DXVA2_ExtendedFormat as is
    const bool hdr = InputHdr();
    si.range = m_inCtrl ? FfRange(ex.NominalRange) : 1;
    si.matrix = m_inCtrl ? FfMatrix(ex.VideoTransferMatrix) : 2;
    si.primaries = m_inCtrl ? FfPrimaries(ex.VideoPrimaries) : 2;
    si.transfer = m_inCtrl ? FfTransfer(ex.VideoTransferFunction) : 2;
    if (si.range == 0) si.range = 1;
    // chroma siting as the engine reads a capture card's type (CaptureMediaType.h): MPEG-2 left, MPEG-1 centre, co-sited
    // top-left; anything else stays unspecified (pushcore takes left)
    if (m_inCtrl) {
        const unsigned cs = ex.VideoChromaSubsampling & ~unsigned(DXVA2_VideoChromaSubsampling_ProgressiveChroma);
        si.chromaLocation = cs == DXVA2_VideoChromaSubsampling_MPEG2 ? 1 : cs == DXVA2_VideoChromaSubsampling_MPEG1 ? 2 : cs == DXVA2_VideoChromaSubsampling_Cosited ? kChromaCosited : 0;
    }
    if (hdr) {
        if (si.matrix == 2) si.matrix = kH273Bt2020;
        if (si.primaries == 2) si.primaries = kH273Bt2020;
        const auto m = [&] { std::lock_guard<std::mutex> sl(m_sideLock); return m_hdrSide.m; }();   // Receive replaces it under the lock
        if (auto it = m.find(IID_MediaSideDataHDR); it != m.end() && it->second.size() == sizeof(MediaSideDataHDR))
            si.masteringPeakNits = float(reinterpret_cast<const MediaSideDataHDR*>(it->second.data())->max_display_mastering_luminance);
        if (auto it = m.find(IID_MediaSideDataHDRContentLightLevel); it != m.end() && it->second.size() == sizeof(MediaSideDataHDRContentLightLevel)) {
            si.maxCllNits = float(reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(it->second.data())->MaxCLL);
            si.maxFallNits = float(reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(it->second.data())->MaxFALL);
        }
        // HDR10 (Y410) to MPC-VR: PushFPS's rule useHdrPreview(hdr, displayHdr = 1) gives its HDR10 output;
        // HDR to SDR by PushMPC (m_coreToneMap: a BGRA connection): an SDR presenter, so PushFPS tone-maps (BT.2390) to SDR
        // RGB8, encoded for the SDR display's 2.2, with SDR white at MPC Video Renderer's own "display nits" (DisplayNits,
        // default 125) so both routes give the same brightness
        si.displayHdr = (!m_coreToneMap && IsHdrFmt(OutFmtNow().fmt)) ? 1 : 0;
        if (!si.displayHdr) {
            const int nits = pm::mpcvr::MpcVrSdrNits();
            SetEnvironmentVariableW(L"VEYRA_HDR_SDR_WHITE_NITS", std::to_wstring(nits).c_str());
            Log(std::format("HDR to SDR in PushMPC: BT.2390 to SDR white {} cd/m2 (MPC Video Renderer's DisplayNits), gamma 2.2", nits));
        }
    } else {
        // SDR source in an HDR10 connection (SDR to HDR): pushcore presents HDR10 when RTX Video HDR is on
        si.displayHdr = IsHdrFmt(OutFmtNow().fmt) ? 1 : 0;
        if (si.matrix == 2) si.matrix = 1;
        if (si.primaries == 2) si.primaries = 1;
        if (si.transfer == 2) si.transfer = 1;
    }
    m_si = si;
    m_openQpc = Qpc();
    Log(std::format("opening pushcore: {}x{} {}, {}/{} fps, range {} matrix {} primaries {} transfer {}{}; {}", si.width, si.height,
        m_inP010 ? "P010" : "NV12", si.fpsNum, si.fpsDen, si.range, si.matrix, si.primaries, si.transfer,
        hdr ? std::format(" (HDR: mastering peak {} MaxCLL {} MaxFALL {}, displayHdr {})", si.masteringPeakNits, si.maxCllNits, si.maxFallNits, si.displayHdr) : std::string(),
        Narrow(m_rt.Describe())));
    // PushMPC's settings, Auto resolved for this stream and the window's display (legacy: the PushFPS chain session)
    PlanSettings ps = {};
    const bool legacy = LegacyMode();
    if (!legacy) {
        EnsureGpu(m_gpuLuid);
        UpdateDisplay(DisplayForPlan());
        const pm::Choice c = DecideNow(u, m_display);
        ps = ToCore(u, c, m_display);
        { const bool hdrFmt = HdrLightFor(c, m_display.hdr); ItmLimitRestart();
          DXVA2_ExtendedFormat ex2; ex2.value = m_inCtrl;
          m_hlgOut = hdr && hdrFmt && m_inCtrl && ex2.VideoTransferFunction == kTransHLG;
          if (m_display.hdr) ConfigureMpcVr(); }
        {   // the renderer's VP off for our format, this session; one line per open either way (done, or why not)
            ComPtr<IVideoRenderer> vr; if (m_down) m_down.As(&vr);
            const pm::vrr::VpOff why = pm::vrr::RendererVpOff(u.vrr == pm::VrrMode::Off,
                m_display.vrr || m_display.vrrCapable ? pm::vrr::Tri::Yes : m_display.vrrKnown ? pm::vrr::Tri::No : pm::vrr::Tri::Unknown);
            const pm::mpcvr::Identity id = pm::mpcvr::Identify(m_down.Get());
            Log("MPC Video Renderer video processor: " + pm::mpcvr::VpResultText(m_rendererVp.Begin(vr, id, pm::vrr::VpSwitchFor(m_pOutput->CurrentMediaType().subtype.Data1), why), id));
        }
        {
            std::lock_guard<std::mutex> lk(m_autoLock);
            AdoptOpenPlanLocked(u, c, ps);
        }
        PublishNotes(u, c);
        LogChoice("open", c);
    }
    // fast start: a quick-start graph first when the full one waits for slow NGX work (RTX VSR), see QuickStartWanted
    std::string quickWhy;
    const bool quick = !legacy && QuickStartWanted(ps, quickWhy);
    PlanSettings psQuick = ps;
    // the quick graph: Image Scaling for RTX VSR and no Neural Rendering; everything else as the full graph
    if (quick) { psQuick.srMethod = PUSHCORE_SR_METHOD_NIS; psQuick.nr = 0; }
    if (quick && !m_cfg.quickTransients && (psQuick.holdFlags & PUSHCORE_HOLD_LIVE_TRANSIENTS)) {
        psQuick.holdFlags &= ~PUSHCORE_HOLD_LIVE_TRANSIENTS;
        Log("quick start: TEST ONLY (debug QuickTransients 0): the quick graph opens without the live flash / impact hold; the full graph keeps it");
    }
    { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); m_runSettings = m_asked = quick ? psQuick : ps; m_haveRunSettings = !legacy; m_noSwapOnce = false; }   // TryHandover: ps once the full graph took over
    if (!legacy) Log(quick ? std::string("quick start: a quick graph (") + (m_cfg.quickVsr && (g_coreFeatures & PUSHCORE_FEATURE_QUICK_VSR) ? "debug QuickVsr 1: the driver's RTX VSR through D3D11 if it answers, else NVIDIA Image Scaling" : "NVIDIA Image Scaling")
                               + " instead of NGX RTX VSR, the same frame generation) opens first; the full graph follows and takes over"
                           : "quick start: not used (" + quickWhy + ")");
    struct Ctx { std::shared_ptr<OpenJob> job; PushCoreStreamInfo si; ComPtr<ID3D11Device> dev; Config cfg; Runtime rt; HMODULE self; int64_t q0; PushCoreSettings ps; bool legacy; bool quick; PushCoreSettings psQuick; };
    auto* ctx = new Ctx{ std::make_shared<OpenJob>(), si, m_device, m_cfg, m_rt, nullptr, m_openQpc, ps, legacy, quick, psQuick };
    m_job = ctx->job;
    // a reference on this DLL for the thread's lifetime: an abandoned open may outlive the filter
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Log), &ctx->self);
    auto proc = [](void* p) -> DWORD {
        HMODULE self = nullptr;
        {
            std::unique_ptr<Ctx> c(static_cast<Ctx*>(p));
            self = c->self;
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            std::wstring err;
            const PushCoreApi* api = LoadApi(c->rt, err);
            auto openOne = [&](const PushCoreSettings* settings, uint32_t flags, std::string& openErr) -> PushCore* {
                if (!api) { openErr = Narrow(err); return nullptr; }
                return OpenGraph(api, c->rt, c->cfg, c->si, c->dev.Get(), c->legacy ? nullptr : settings, flags, openErr);
            };
            // the quick graph (no warm NGX cache: it has no NGX stage, and the full graph keeps the process-wide one)
            PushCore* core = nullptr;
            std::string openErr;
            bool published = false;
            if (c->quick) {
                // NVIDIA Image Scaling (round 10, "Use NIS"); Route B (the driver's RTX VSR through the D3D11 video
                // processor where it answers, pushcore checks it) only with the debug QuickVsr 1
                const uint32_t qf = c->cfg.quickVsr && (g_coreFeatures & PUSHCORE_FEATURE_QUICK_VSR) ? PUSHCORE_FLAG_QUICK_VSR : 0u;
                // round 8 ("Wait for the full setup."): the held-frame route never arms on the quick graph, its gate only
                // measures (TryHandover hands that to the full graph); a core without it arms there, as before
                const uint32_t qg = g_routeHandoverFn ? PUSHCORE_FLAG_QUICK_GRAPH : 0u;
                core = openOne(&c->psQuick, PUSHCORE_FLAG_NO_WARM_CACHE | qf | qg, openErr);
                if (core && qf && api->stats) {
                    PushCoreStats qs = {}; qs.structSize = sizeof(qs);
                    if (api->stats(core, &qs) == PUSHCORE_OK) Log(std::string("quick start: the quick graph upscales with ") + (qs.quickVsr ? "the driver's RTX VSR (D3D11 video processor; debug QuickVsr 1)" : "NVIDIA Image Scaling (the driver's RTX VSR did not answer; see quick-vsr in the engine log)"));
                } else if (core) Log("quick start: the quick graph upscales with NVIDIA Image Scaling (shipped; the driver's RTX VSR only with the debug QuickVsr 1)");
                const double ms = QpcMs(Qpc() - c->q0);
                bool abandoned = false;
                if (core) {
                    std::lock_guard<std::mutex> lk(c->job->lock);
                    abandoned = c->job->abandoned;
                    if (!abandoned) { c->job->api = api; c->job->core = core; c->job->ms = ms; c->job->quick = true; published = true; }
                    c->job->done = !abandoned;
                }
                if (abandoned) { SehClose(api, core); core = nullptr; }
                Log(std::format("quick start: quick graph open {} after {:.0f} ms{}", published ? "OK" : "FAILED", ms,
                    published ? "" : abandoned ? " (abandoned: the filter closed meanwhile)" : ": " + openErr + "; the full graph opens next"));
                if (abandoned) {
                    std::lock_guard<std::mutex> lk(c->job->lock);
                    c->job->done = true;
                }
                core = nullptr;
            }
            // the quick graph's first frames run cold: the full graph's allocations wait a moment (FullOpenDelayMs)
            if (published && c->cfg.fullOpenDelayMs > 0) Sleep(DWORD(c->cfg.fullOpenDelayMs));
            bool stop = false;   // the filter closed meanwhile: the full graph is not opened at all
            { std::lock_guard<std::mutex> lk(c->job->lock); stop = c->job->abandoned; }
            if (!stop) {
                openErr.clear();
                core = openOne(&c->ps, 0, openErr);
                const double ms = QpcMs(Qpc() - c->q0);
                bool abandoned = false;
                {
                    std::lock_guard<std::mutex> lk(c->job->lock);
                    abandoned = c->job->abandoned;
                    if (published) {
                        if (!abandoned) { c->job->next = core; c->job->nextErr = openErr; c->job->nextMs = ms; }
                        c->job->nextDone = true;
                    } else {
                        if (!abandoned) { c->job->api = api; c->job->core = core; c->job->err = openErr; c->job->ms = ms; }
                        c->job->done = true;
                    }
                }
                if (abandoned && core) SehClose(api, core);
                Log(std::format("pushcore open {} after {:.0f} ms{}{}{}", core ? "OK" : "FAILED", ms, published ? " (the full graph)" : "", openErr.empty() ? "" : ": " + openErr,
                    abandoned ? " (abandoned: the filter closed meanwhile; this instance was closed by the open thread)" : ""));
            } else {
                std::lock_guard<std::mutex> lk(c->job->lock);
                c->job->done = c->job->nextDone = true;
            }
            if (api) ArmExitHelper(); // pushcore_open loads the NGX/CUDA DLLs (also when abandoned or failed); the helper must be initialised after them
            c->dev.Reset();
            CoUninitialize();
        }
        if (self) FreeLibraryAndExitThread(self, 0);
        return 0;
    };
    HANDLE th = CreateThread(nullptr, 0, proc, ctx, 0, nullptr);
    if (th) CloseHandle(th);
    else { Log("CreateThread for the open failed"); if (ctx->self) FreeLibrary(ctx->self); std::lock_guard<std::mutex> lk(m_job->lock); m_job->done = true; m_job->err = "no open thread"; delete ctx; }
}
Opened CPushMpcFilter::OpenFinished()
{
    if (!m_job) return Opened::NotYet;
    std::lock_guard<std::mutex> lk(m_job->lock);
    if (!m_job->done) return Opened::NotYet;
    std::lock_guard<std::mutex> l2(m_coreLock);
    const bool again = m_job->taken;
    const Opened r = TakeOpened(*m_job, m_api, m_core, m_openError, m_faulted);
    if (again) { Log(std::format("the output was connected again: {}", r == Opened::Runs ? "the running graph goes on" : "no running graph")); return r; }
    m_quickPhase = m_core && m_job->quick;   // the full graph follows (TryHandover); it may be ready already
    if (m_quickPhase) m_quickQpc = Qpc();
    return r;
}
// Fast start: a quick-start graph is worth it when the full open is slow because of NGX (RTX VSR / Neural Rendering start the
// NGX core: ~2 s, measured 1.8-2.3 s on an RTX 5090, most of it NGX loading and checking every feature it knows) and the
// frame generation itself starts fast without NGX (NVIDIA VFG ~0.4 s, FSR / NVOF). The quick graph is the same graph with
// NVIDIA Image Scaling in place of RTX VSR (same output size, same frame generation and cut guard), so the motion is
// smooth from the first frames; the full graph opens right after it on the same thread and takes over seamlessly.
bool CPushMpcFilter::QuickStartWanted(const PushCoreSettings& ps, std::string& why)
{
    if (!m_cfg.quickStart) { why = "switched off (QuickStart 0)"; return false; }
    if (!(g_coreFeatures & PUSHCORE_FEATURE_FG_METHODS)) { why = "this pushcore.dll has no upscaler choice"; return false; }
    if (!m_gpu.nvidia()) { why = "not an NVIDIA GPU: the graph has no NGX stage"; return false; }
    if (ps.multiplier < 2) { why = "no frame generation"; return false; }
    if (ps.fgBackend != PUSHCORE_FG_VFG && ps.fgBackend != PUSHCORE_FG_NVOF && ps.fgBackend != PUSHCORE_FG_FSR) { why = "the frame generation method needs NGX or starts slowly itself"; return false; }
    if (ps.videoHdr) { why = "RTX Video HDR sets the output signal"; return false; }
    const bool ngx = (ps.sr && ps.srMethod == PUSHCORE_SR_METHOD_RTX) || ps.nr;
    if (!ngx) { why = "the full graph has no NGX stage: it opens fast"; return false; }
    if (m_cfg.warmCache) {
        std::lock_guard<std::mutex> lk(g_ngxLock);
        if (g_haveNgx && g_lastNgx == NgxKeyOf(ps)) { why = "the NGX core of the last file is still warm: the full graph opens fast"; return false; }
    }
    // two graphs live for a moment: room for both on the GPU (estimate: the graph's pools at the output size plus the
    // frame generation buffers and the SDK contexts; 1.7 GB + 0.5 GB + ~0.4 GB at 3840x2080 8x, measured)
    uint64_t budget = 0, usage = 0;
    if (pm::VideoMemoryOfDevice(m_device.Get(), budget, usage)) {
        const OutFmt out = OutFmtNow();
        const double frame = double(std::max(out.w, 640u)) * std::max(out.h, 360u) * 4.0;
        const double graph = frame * (200.0 + 4.0 * ps.multiplier) + 600.0 * 1048576.0;
        const double room = budget > usage ? double(budget - usage) : 0.0;
        if (room < 2.0 * graph + 512.0 * 1048576.0) { why = std::format("not enough free video memory for two graphs ({:.1f} GB free, {:.1f} GB needed)", room / 1073741824.0, (2.0 * graph + 512.0 * 1048576.0) / 1073741824.0); return false; }
    }
    return true;
}
// Fast start handover (Receive, under m_coreLock, right after source frame pts went into the quick graph): when the full
// graph is ready it gets the SAME source frame as its first one (it then holds it as history; its own output for it, the
// real frame alone, is dropped), the quick graph still delivers the in-between frames up to and including that real
// frame, and from the next source frame on the full graph generates. No gap, no repeated or missing frame, the
// timestamps never change; only the upscaler changes (Image Scaling -> RTX VSR).
void CPushMpcFilter::TryHandover(REFERENCE_TIME pts, const PushCoreSubmitTiming& t)
{
    if (!m_quickPhase || m_facts->old) return;
    if (m_swapJob) { TrySwapHandover(pts, t); return; }
    if (!m_job) return;
    PushCore* next = nullptr; std::string err; double ms = 0;
    {
        std::lock_guard<std::mutex> lk(m_job->lock);
        if (!m_job->nextDone) return;
        next = m_job->next; err = m_job->nextErr; ms = m_job->nextMs;
        m_job->next = nullptr;
    }
    // round 8: the quick graph that stays is the graph from here (its route arms by its own evidence)
    auto stays = [&] { if (g_routeHandoverFn) g_routeHandoverFn(m_core, nullptr); };
    if (!next) { m_quickPhase = false; stays(); Log("quick start: the full graph did not open (" + err + "): the quick graph stays"); return; }
    // round 8: the full graph takes the quick graph's route gate before its first frame, so it re-times from that frame
    // when the evidence already says so (the quick graph itself never armed the route)
    const int hr = g_routeHandoverFn ? g_routeHandoverFn(m_core, next) : PUSHCORE_ERROR;
    PushCoreSubmitTiming tt = t;
    const int r = m_api->submit2(next, m_upload.Get(), 0, pts, PUSHCORE_SUBMIT_DISCONTINUITY, &tt);
    if (r != PUSHCORE_OK) {
        Log(std::format("quick start: the full graph refused its first frame ({} {}): the quick graph stays", r, m_api->lastError(next)));
        CloseAsync(m_api, next, "the full graph");
        m_quickPhase = false;
        stays();
        return;
    }
    if (g_routeHandoverFn) Log(hr == PUSHCORE_OK ? "quick start: the held-frame route's gate goes from the quick graph to the full graph (see the engine log)" : std::format("quick start: pushcore_routeHandover -> {}: the full graph measures afresh", hr));
    const PushCoreOutputInfo before = m_oi;
    m_facts.Run(FactsBy::QuickHandover, [&](char a, FactsChange& ch) {   // R14: the row (O, F) runs the site; R9: the old graph and the multiplier change in one scope
    if (a == 'O') { ch.old = m_core; m_core = next; return; }
    m_handoverPts = pts; m_discardUpTo = pts;
    // P289: the admission trace covers the quick start's overlap too (quick handover -> quick retire + 2 s), times from here
    { const int64_t qh = Qpc(); m_trQuick = true; m_trSwapQpc = qh; m_trHandoverQpc = qh; m_trEndQpc = 0; ++m_trSwapId; m_trSwapOpen = true; }
    MarkTeardown("quick handover (the quick graph steps aside)");   // P455
    { std::lock_guard<std::mutex> al(m_autoLock); m_runSettings = m_asked = m_applied; }   // the full graph's (Auto waits during the quick phase)
    m_oi = {};
    m_api->outputInfo(m_core, &m_oi);
    ch.mult = PlanMult(m_oi, m_runSettings); });
    Log(std::format("quick start: handover at pts {:.3f} s, {:.0f} ms after the quick graph took over ({:.0f} ms after the open started): {} (output {}x{}, x{}; quick graph {}x{} x{})",
        pts / 1e7, QpcMs(Qpc() - m_quickQpc), ms, m_oi.description, m_oi.width, m_oi.height, m_oi.multiplier, before.width, before.height, before.multiplier));
    SetStatus(L"active: " + Widen(m_oi.description));
    m_sizeAfterHandover = m_oi.width != before.width || m_oi.height != before.height;
}
// a new graph runs (a retire, a reload, a live apply): Auto's timings start again for it
int64_t CPushMpcFilter::NoteGraphChanged() { const int64_t q = Qpc(); std::lock_guard<std::mutex> al(m_autoLock); m_autoTimings.clear(); m_graphGen++; m_graphQpc = q; return q; }
// the quick graph after its last frame (the copier) or at a flush: closed on its own thread; Auto starts measuring now
void CPushMpcFilter::RetireOld(const char* why)
{
    if (!m_facts->old) return;
    PushCore* old = m_facts->old; const bool swap = m_facts->swap; int was = 0; pm::AdmNewGraph ng = {};
    m_facts.Run(FactsBy::Retire, [&](char a, FactsChange& ch) { switch (a) {   // R14: the row (O, S, N, F) runs the site; R9: one scope for the old graph, the swap's end, the new graph's word and the multiplier; m_discardUpTo stays: the full graph's copy of the handover frame may still come
    case 'O': ch.old = nullptr; break;
    case 'S':
    SrvsClear();
    // kept, idle, until a quiet moment (pause, seek, stop) or until video memory runs short: tearing a VFG graph down
    // while another one plays stalls the GPU for one or two frames at 8x (CUDA frees wait for the device)
    if (m_retired) CloseAsync(m_api, m_retired, m_retiredSwapOld ? "the previous swap's old graph" : "the quick graph");
    m_retired = old;
    m_retiredSwapOld = m_facts->swap;   // P302: a swap's old graph (the swap is still open here), or the quick graph
    m_quickPhase = false;
    NoteGraphChanged();
    AdmPost(pm::step::PostGrace(pm::step::kParams.graceStart));
    // P259: the old graph sent its last frame: the new graph's multiplier paces from here (its frames come only now:
    // the copier polls the old graph until it retires), and the FG admission starts as after a reload
    if (swap) SwapEnd(ch);
    break;
    case 'N':
    if (swap) {
        m_holdsOnlyPending = false;   // P260: a holds-only change is in (the new graph runs them)
        was = m_fgLevel.load();
        ng = pm::AdmissionNewGraph(was);
        NewGraph(ch, pm::step::Graph::SwapRetire, ng.level, ng.grace);   // P498 (c)
    } else {
    Log(std::format("quick start: the quick graph retired ({}), {:.0f} ms after it took over", why, QpcMs(Qpc() - m_quickQpc)));
    // P289 (PushMpcAdmission.h AdmissionAtQuickRetire): the full graph starts at full groups, as after a swap's retire
    // (the quick start's grace of 8 windows above stays); one line when the level changes
    const pm::AdmQuickRetire qr = pm::AdmissionAtQuickRetire(m_cfg.admission, m_fgLevel.load());
    NewGraph(ch, qr.reset ? pm::step::Graph::QuickRetire : pm::step::Graph::QuickRetireOff, qr.level);   // P498 (c)
    if (qr.changed) Log(qr.line);
    SwapTraceEnd();   // P289: the quick start's trace span ends 2 s from here
    } break;
    default: if (swap) ch.mult = m_swapMult ? m_swapMult : 1;
    } });
    if (swap) {
        Log(std::format("settings reloaded seamlessly ({}): the old graph retired {:.0f} ms after the swap started; {}; output {}x{} x{}{}", why, QpcMs(Qpc() - m_swapQpc),
            m_oi.description, m_oi.width, m_oi.height, m_oi.multiplier,
            was != ng.level && m_cfg.admission ? (ng.level == 0 ? "; FG admission: the new graph starts at full groups" : "; FG admission: the new graph starts at 2X midpoints") : ""));
        ReloadDone(L"reloaded");
        m_lateAdoptQpc = Qpc();   // Auto's "upgrade did not hold" window counts from the take-over, as for a late reload
        // P271: the native upscaler goes from the parked old graph to the new one (which opened on the stand-in when the
        // second NGX create was refused). Here (copier, or the flush / stop thread; never Receive) under m_coreLock: the
        // old graph sent its last frame and nothing closes it meanwhile. Once per swap
        HandOverVideoSr(old);
        // P291: the quick graph kept idle through the swap goes now, on its own thread (never this one), after the hand-over
        // P302: one graph per TakeAtRetire; an older one parked from an earlier swap (quiet mode) goes here too
        while (m_parkedQuick.Has()) {
            const bool older = m_parkedQuick.HasOlder();
            const char* name = older ? "an older parked graph (from an earlier swap)" : IdleGraphName(m_parkedSwapOld);
            PushCore* q = m_parkedQuick.TakeAtRetire(ParkedReleaseQuiet());
            if (!q) break;
            CloseAsync(m_api, q, "an idle graph (parked through the swap)");
            MarkTeardown("a parked idle graph is released after the retire");   // P455
            Log(std::format("parked graph released after the swap's retire: {} (kept idle through the swap{})", name, older ? "; release mode quiet" : ""));
        }
        if (m_parkedQuick.Has()) Log(std::format("parked graph stays parked after the swap's retire: {} (release mode quiet: it goes at the next quiet moment)", IdleGraphName(m_parkedSwapOld)));
    }
}
// P271 (under m_coreLock, RetireOld's swap tail): release the native upscaler on the old graph, then upgrade the new graph
// to it (only after a release of 1). A missing export = not available: the new graph stays on the stand-in upscaler
void CPushMpcFilter::HandOverVideoSr(PushCore* old)
{
    const int64_t q0 = Qpc();
    const bool haveR = g_releaseSrFn != nullptr && old != nullptr;
    const bool haveU = g_upgradeSrFn != nullptr && m_core != nullptr && m_core != old;
    const int r = haveR ? SehVideoSr(g_releaseSrFn, old) : 0;
    const double msR = QpcMs(Qpc() - q0);
    const bool tryU = haveR && haveU;   // P273: also after a release of 0 / < 0 (a waiting new graph then creates its own live)
    const int u = tryU ? SehVideoSr(g_upgradeSrFn, m_core) : 0;
    const double msU = QpcMs(Qpc() - q0) - msR;
    Log(std::format("settings reload: native upscaler handed over to the new graph (release {}, upgrade {}) in {:.1f} + {:.1f} ms{}{}",
        haveR ? std::to_string(r) : std::string("n/a"), tryU ? std::to_string(u) : std::string("n/a"), msR, msU,
        !g_releaseSrFn || !g_upgradeSrFn ? " (this pushcore.dll has no hand-over export)" : "",
        haveR && r < 0 ? "; the release failed, no upgrade tried" : tryU && u < 0 ? "; the new graph stays on the stand-in upscaler" : ""));
}
// P259, copier (no lock held), after the live path said rebuild: the seamless swap when pm::reload::SwapVerdict allows it.
// The running graph gets its own settings back (the new ones went in for the live path) and plays on; the new graph opens
// on its own thread with the stream as opened and the new settings. The idle quick graph (if any) stays parked through
// the swap (P291, m_parkedQuick; it was closed on that thread first) and goes after the retire. true = started (no drain, no rebuild).
bool CPushMpcFilter::TryStartSwap(bool noSwap)
{
    pm::reload::SwapIn in;
    in.enabled = m_cfg.seamlessReload;
    in.legacy = LegacyMode();
    in.settingsOnly = m_settingsPending && !noSwap && !m_reloadWanted;
    PlanSettings ps; bool user = false;
    { std::lock_guard<std::mutex> lk(m_autoLock); ps = m_pending; user = m_planUser; }
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        in.haveCore = m_core && m_api && m_facts->mode == Mode::Active && !m_faulted && m_haveRunSettings;
        in.busy = m_facts->old || m_swapJob || m_quickPhase;
    }
    const OutFmt out = OutFmtNow();
    in.needBytes = pm::reload::GraphVideoBytes(out.w, out.h, uint32_t(std::max<int>(int(ps.multiplier), 1)));
    {
        uint64_t budget = 0, usage = 0;
        if (pm::VideoMemoryOfDevice(m_device.Get(), budget, usage)) {
            in.memoryKnown = true;
            in.roomBytes = budget > usage ? double(budget - usage) : 0.0;
        }
    }
    pm::reload::SwapStep v = pm::reload::SwapVerdict(in);
    // CAD-13 TEST ONLY (no host sets it): PUSHMPC_TEST_SWAP_REFUSE=N turns the first N swaps of this process into a refusal (Busy),
    // so a host run can show keep + retry
    static std::atomic<int> refuseLeft{ [] { const char* e = pm_env("PUSHMPC_TEST_SWAP_REFUSE"); return e && *e ? std::atoi(e) : 0; }() };
    if (v == pm::reload::SwapStep::Swap && refuseLeft.load() > 0 && refuseLeft.fetch_sub(1) > 0) Log("TEST ONLY PUSHMPC_TEST_SWAP_REFUSE: this swap is refused as busy [CAD-13]"), v = pm::reload::SwapStep::Busy;
    if (pm::reload::SwapKeepsRunning(v, user) && !m_holdsOnlyPending) {   // CAD-11: the running graph plays on; the plan is tried again after a back-off
        Log(std::format("settings reload: no seamless swap now ({}{}): the running graph plays on, the plan is tried again later (no rebuild in place)", pm::reload::SwapWhy(v),
            v == pm::reload::SwapStep::NoMemory ? std::format("; {:.1f} GB free, {:.1f} GB needed", in.roomBytes / 1073741824.0, (in.needBytes + pm::reload::kSwapMarginBytes) / 1073741824.0) : std::string()));
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        DropPlan(true);
        return true;
    }
    if (v != pm::reload::SwapStep::Swap) {
        if (v != pm::reload::SwapStep::Off && v != pm::reload::SwapStep::Legacy)
            Log(std::format("settings reload: no seamless swap ({}{}): the graph is rebuilt in place (the source frames meanwhile)", pm::reload::SwapWhy(v),
                v == pm::reload::SwapStep::NoMemory ? std::format("; {:.1f} GB free, {:.1f} GB needed", in.roomBytes / 1073741824.0, (in.needBytes + pm::reload::kSwapMarginBytes) / 1073741824.0) : std::string()));
        return false;
    }
    // P765 (orchestrator 12-06): a cost ask (or its pending bit) moved since Auto made this plan: the plan is dropped here, at the swap
    // start (no swap, no frame-rate rung, no hold); Auto's next tick plans under the ask and swaps once. true = handled (no drain, no reload)
    {
        int planAsk = 0; bool planPend = false; { std::lock_guard<std::mutex> lk(m_autoLock); planAsk = m_pendingLadAsk; planPend = m_pendingLadPend; }
        const pm::LadderWord lw = LadNow();
        if (pm::LadderSwapStartDrop(true, planAsk, planPend, lw.costAsk, lw.costPending)) {
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); DropPlan(false); }
            Log(std::format("FG ladder: the plan was made before the upscaler step's ask moved (ask {}{} -> {}{}): dropped at the swap start (no swap); Auto plans again under the ask [P765]",
                            planAsk, planPend ? " pending" : "", lw.costAsk, lw.costPending ? " pending" : ""));
            return true;
        }
    }
    auto job = std::make_shared<OpenJob>();
    bool parked = false;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        // P291: the idle quick graph is parked, not closed: its close at the swap's start stalled the renderer's Deliver
        // 8-13 ms (P288 onset A, 6 of 6 runs); it is released after the swap's retire (RetireOld) or with the retired slot
        // P302 (P299 review 7): quiet mode: a graph still parked from the previous swap is kept (released at this swap's
        // retire), not closed here at the swap's start
        const bool hadParked = m_parkedQuick.Has(), wasSwapOld = m_retiredSwapOld, moving = m_retired != nullptr;
        if (PushCore* prev = m_parkedQuick.Park(m_retired, ParkedReleaseQuiet())) {
            CloseAsync(m_api, prev, "an idle graph (parked before)");
            Log("settings reload: an idle graph parked before is released at the swap's start (not expected)");
        }
        if (moving) {
            if (hadParked && m_parkedQuick.HasOlder())
                Log("settings reload: release mode quiet: the graph parked through the previous swap stays parked through this one; it goes at this swap's retire (not at its start)");
            m_parkedSwapOld = wasSwapOld;
            m_retiredSwapOld = false;
        }
        parked = m_parkedQuick.Has();
        AskCore(m_runSettings);   // the running graph plays on as it was built
        m_swapJob = job; m_facts.Run(FactsBy::SwapStart, [](char, FactsChange& ch) { ch.swap = true; }); m_swapPs = ps; m_swapQpc = Qpc(); m_quickQpc = m_swapQpc;
        AdmPost(pm::step::PostSwapStart());   // P278: the swap's excuse counts start again (the tick's own, taken at its top)
        m_trQuick = false; m_trSwapQpc = m_swapQpc; m_trHandoverQpc = 0; m_trEndQpc = 0; ++m_trSwapId; m_trSwapOpen = true;   // P282: trace only
        m_quickPhase = true;   // Auto and further reloads wait until the new graph took over (as at the quick start)
    }
    m_settingsPending = false;
    // P302 (P299 review 6c): the release mode only when something is parked
    if (parked) Log(std::format("settings reload: parked graph release mode: {}", ParkedReleaseQuiet() ? "quiet (only at pause, seek, file close, low video memory or device loss)" : "retire (right after the swap's retire)"));
    Log(std::format("settings reload: seamless swap: the running graph keeps playing while a new graph opens beside it ({:.1f} GB free, {:.1f} GB needed){}",
        in.roomBytes / 1073741824.0, (in.needBytes + pm::reload::kSwapMarginBytes) / 1073741824.0,
        !parked ? std::string() : std::format("; the idle {} stays parked through the swap (its video memory stays in use until the old graph's retire; the free figure already counts it)",
                                              m_parkedSwapOld ? "previous swap's old graph" : "quick graph")));
    const PushCoreApi* api = m_api;
    ComPtr<ID3D11Device> dev = m_device;
    const Config cfg = m_cfg;
    const Runtime rt = m_rt;
    const PushCoreStreamInfo si = m_si;
    fs::Detach([job, api, dev, cfg, rt, si, ps] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const int64_t q0 = Qpc();
        bool stop = false;
        { std::lock_guard<std::mutex> lk(job->lock); stop = job->abandoned; }
        PushCore* core = nullptr;
        std::string err;
        if (!stop) {
            // P273: the swap's graph takes over the running graph's native upscaler at the retire instead of creating its own
            // (a second create froze the running graph ~0.8 s); the flag holds for this thread's open only
            if (g_shareSrFn && g_releaseSrFn && g_upgradeSrFn) SehShareSr(1);
            // P290: the swap's graph warms up light (seed group only) next to the playing graph; thread-local like the above
            if (g_swapOpenFn) SehSwapOpen(1);
            while (TestStuckOpen()) { { std::lock_guard<std::mutex> lk(job->lock); if (job->abandoned) break; } Sleep(1); }
            core = OpenGraph(api, rt, cfg, si, dev.Get(), &ps, 0, err);
            if (g_swapOpenFn) SehSwapOpen(0);
            if (g_shareSrFn && g_releaseSrFn && g_upgradeSrFn) SehShareSr(0);
        }
        const double ms = QpcMs(Qpc() - q0);
        bool abandoned = false;
        {
            std::lock_guard<std::mutex> lk(job->lock);
            abandoned = job->abandoned;
            if (!abandoned) { job->api = api; job->core = core; job->err = err; job->ms = ms; }
            job->done = true;
        }
        if (abandoned && core) SehClose(api, core);
        Log(std::format("settings reload: the swap's new graph {} after {:.0f} ms{}{}", stop ? "was not opened (abandoned before the open)" : core ? "opened" : "did not open", ms,
            err.empty() ? "" : ": " + err,
            abandoned && core ? " (abandoned meanwhile: closed by its thread)" : ""));
        CoUninitialize();
    });
    return true;
}
// P259, Receive (under m_coreLock, right after source frame pts went into the running graph): the swap's handover, as the
// quick start's TryHandover: the new graph gets the same source frame as its first one (its own output for it is dropped),
// the old graph delivers up to and including that real frame, then retires (RetireOld: idle, closed at a quiet moment or
// when video memory runs short; never on this thread). Pts never change, no frame is repeated or skipped. Anything that
// does not fit (no graph, another output format, a refused first frame, 20 s without an open) goes back to the rebuild.
void CPushMpcFilter::TrySwapHandover(REFERENCE_TIME pts, const PushCoreSubmitTiming& t)
{
    PushCore* next = nullptr; std::string err; double ms = 0;
    bool done = false;
    {
        std::lock_guard<std::mutex> lk(m_swapJob->lock);
        done = m_swapJob->done;
        if (done) { next = m_swapJob->core; err = m_swapJob->err; ms = m_swapJob->ms; m_swapJob->core = nullptr; }
    }
    if (!done) {
        return;   // an open that runs the bound is abandoned by the copier (output health)
    }
    auto fail = [&](const std::string& why) {
        if (next) CloseAsync(m_api, next, "the swap's new graph (not taken over)");
        next = nullptr;
        Log("settings reload: seamless swap not made (" + why + ")");
        AbandonSwap("not made", true);
    };
    if (!next) { fail(err.empty() ? "the new graph did not open" : "the new graph did not open: " + err); return; }
    PushCoreOutputInfo noi = {};
    if (m_api->outputInfo(next, &noi) != PUSHCORE_OK) { fail("no output info from the new graph"); return; }
    if (noi.dxgiFormat != m_oi.dxgiFormat || noi.hdrOutput != m_oi.hdrOutput) {
        fail(std::format("the new graph's output format differs: {} HDR {} (running {} HDR {})", noi.dxgiFormat, noi.hdrOutput, m_oi.dxgiFormat, m_oi.hdrOutput));
        return;
    }
    PushCoreSubmitTiming tt = t;
    // P278: the new graph starts at its own level (PushMpcAdmission.h AdmissionNewGraph: full groups) from its first frame,
    // not at the old graph's level until the retire (P275: a level-1 handover kept 2X midpoints queued past the retire);
    // RetireOld then finds the level already set (no second line) and gives the new graph its grace windows as before
    // P282: the decision is PushMpcAdmission.h AdmissionAtHandover (moved there unchanged, so logic_test drives it)
    const int levelWas = m_fgLevel.load();
    const pm::AdmHandover ho = pm::AdmissionAtHandover(m_cfg.admission, levelWas);
    if (ho.submitLevel >= 0) tt.fgLevel = ho.submitLevel;
    if (tt.fgLevel == kFastModelLevel) tt.fgLevel = 0;   // P498 (c): the new graph starts on the normal model (rung 2 cleared below)
    const int r = m_api->submit2(next, m_upload.Get(), 0, pts, PUSHCORE_SUBMIT_DISCONTINUITY, &tt);
    if (r != PUSHCORE_OK) { fail(std::format("the new graph refused its first frame: {} {}", r, m_api->lastError(next))); return; }
    m_facts.Run(FactsBy::SwapHandover, [&](char a, FactsChange& ch) {   // R14: the row (N, O) runs the site; R9: the handover's word and the old graph change in one scope
    if (a == 'N') { NewGraph(ch, pm::step::Graph::Handover, ho.submitLevel); return; }   // P659: the level the handover decided, in the same atomic step (-1 = admission off: kept)
    if (ho.changed) {
        // P659: the level was stored by NewGraph above
        Log(ho.line);
    }
    m_trHandoverQpc = Qpc();   // P282: trace only (the trace's phase)
    m_swapJob.reset();
    ch.old = m_core; m_core = next; });
    m_handoverPts = pts; m_discardUpTo = pts;
    // P260: the old graph gets no further source frame, so what its held-frame route still queues (possibly this frame)
    // goes to its graph now (pushcore_drain, as before a tear-down reload); the copier repeats it until the old graph retires
    m_swapDrainErrLogged = false;
    SwapDrainOld();
    m_runSettings = m_asked = m_swapPs;
    m_swapMult = PlanMult(noi, m_runSettings);
    const PushCoreOutputInfo before = m_oi;
    m_oi = noi;   // m_facts->mult stays the old graph's until its last frame went out (RetireOld)
    Log(std::format("settings reload: swap handover at pts {:.3f} s, {:.0f} ms after the swap started (open {:.0f} ms): {} (output {}x{} x{}; old graph {}x{} x{}); the held-frame route of the new graph measures afresh",
        pts / 1e7, QpcMs(Qpc() - m_swapQpc), ms, m_oi.description, m_oi.width, m_oi.height, m_oi.multiplier, before.width, before.height, before.multiplier));
    m_sizeAfterHandover = m_oi.width != before.width || m_oi.height != before.height;
}
// P259 (under m_coreLock): the swap ends without a handover: the new graph is closed on its own thread (or by its open
// thread when the open still runs); retry = the settings go the tear-down way once (the copier drains and rebuilds)
void CPushMpcFilter::AbandonSwap(const char* why, bool retry)
{
    if (!m_swapJob) return;
    {
        std::lock_guard<std::mutex> lk(m_swapJob->lock);
        if (!m_swapJob->done) m_swapJob->abandoned = true;   // its thread closes what it opens
        else if (m_swapJob->core) { CloseAsync(m_api, m_swapJob->core, "the swap's new graph (abandoned)"); m_swapJob->core = nullptr; }
        TestStuckOpen() = 0;   // the test knob holds the first settings swap only
    }
    m_swapJob.reset();
    if (!m_facts->old) { SwapEnd(); m_quickPhase = false; }
    // P291: no retire follows: the parked quick graph goes back to the retired slot (closed at the next quiet moment, or
    // first on a rebuild's thread, DoReload); should that slot be taken, it is closed on its own thread
    { const bool back = m_parkedQuick.core && !m_retired; const bool so = m_parkedSwapOld;   // P302: one graph per Unpark
      while (PushCore* q = m_parkedQuick.Unpark(m_retired)) CloseAsync(m_api, q, "an idle graph (parked through the swap)");
      if (back) m_retiredSwapOld = so; }
    bool user = false; { std::lock_guard<std::mutex> lk(m_autoLock); user = m_planUser; }
    const pm::reload::AbandonStep a = pm::reload::AbandonRoute(retry, m_holdsOnlyPending, user);   // CAD-12: the user's own change is rebuilt in place
    Log(std::format("settings reload: seamless swap abandoned ({}){}", why, pm::reload::AbandonText(a)));
    // CAD-11: the running graph plays on (DropPlan, the retry's back-off); a holds-only change keeps m_holdsOnlyPending, so
    // DrainBeforeReload keeps the holds as they run (HoldsSwapRefused) and applies the rest live
    if (a == pm::reload::AbandonStep::Holds || a == pm::reload::AbandonStep::InPlace) { m_noSwapOnce = true; m_settingsPending = true; SetEvent(m_hSubmit); }
    else if (a == pm::reload::AbandonStep::Keep) DropPlan(true);
    else m_holdsOnlyPending = false;
}
void CPushMpcFilter::SwapOff(const char* why)
{
    AbandonSwap(why, false);
    SwapEnd();
    m_quickPhase = false;
}
CPushMpcFilter::PlanSettings CPushMpcFilter::RunsAsAsked()
{
    std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
    return m_runSettings = m_asked;
}
// P765 / CAD-11 (m_coreLock held): Auto's plan is dropped and the running graph plays on as it was built (its settings back,
// pending = applied = what it runs); swapFailed = the plan's swap was refused or failed (pm::reload::SwapRetry: tried again after
// a back-off, at most kTries times). The serial is bumped before the pending flag clears (that lets Auto tick again)
void CPushMpcFilter::DropPlan(bool swapFailed)
{
    AskCore(m_runSettings);
    { std::lock_guard<std::mutex> al(m_autoLock); DropPlanLocked(swapFailed); }
    m_holdsOnlyPending = false;
    ++m_planDropSerial;
    m_settingsPending = false;
}
void CPushMpcFilter::ClearHeldBack()   // under m_coreLock: a flush or a late take-over holds nothing back any more (the next pts may be earlier)
{
    m_discardUpTo = m_shownUpTo = INT64_MIN;
}
void CPushMpcFilter::DrainCore(bool flush)
{
    std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
    if (m_facts->old) {
        // a flush during the handover: the quick graph's remaining frames go, and so does the quick graph
        PushCoreFrame of[16]; uint32_t on = 0;
        while (m_api->poll(m_facts->old, of, 16, &on, 0) == PUSHCORE_OK && on) { for (uint32_t i = 0; i < on; i++) m_api->presented(m_facts->old, of[i].lease, nullptr); on = 0; }
        RetireOld("flush");
    }
    ClearHeldBack();   // a flush
    CloseRetired("seek");
    if (!m_core || m_faulted) return;
    PushCoreFrame fr[16]; uint32_t n = 0;
    int dropped = 0;
    while (m_api->poll(m_core, fr, 16, &n, 0) == PUSHCORE_OK && n) { for (uint32_t i = 0; i < n; i++) m_api->presented(m_core, fr[i].lease, nullptr); dropped += n; n = 0; }
    if (flush) {
        const int r = m_api->flush(m_core);
        if (r != PUSHCORE_OK) Log(std::format("pushcore flush -> {} {}", r, m_api->lastError(m_core)));
    }
    if (dropped) Log(std::format("drained {} pushcore frames", dropped));
}
void CPushMpcFilter::CloseCore(bool openAgain)
{
    // m_late is the copier's: touched here only once it was joined; while it runs, the veto makes it give the late reload up
    if (!m_threadsRunning) ReleaseLate(); else m_veto.Bump();
    bool quickPending = false;
    if (m_job) {
        std::lock_guard<std::mutex> lk(m_job->lock);
        if (!m_job->done) {
            m_job->abandoned = true; // never wait for an open: its thread closes what it opened
            Log(std::format("pushcore open still running ({:.0f} ms): abandoned, the close does not wait for it", QpcMs(Qpc() - m_openQpc)));
        } else if (m_job->core) {
            std::lock_guard<std::mutex> l2(m_coreLock);
            if (!m_core) { m_api = m_job->api; m_core = m_job->core; }
            m_job->core = nullptr;
        }
        if (m_job->done && m_job->quick) {
            // fast start: the full graph still opening is closed by its thread; one that opened but never took over, here
            if (!m_job->nextDone) { m_job->abandoned = true; Log("quick start: the full graph is still opening: abandoned, its thread closes it"); }
            else if (m_job->next) { CloseAsync(m_job->api, m_job->next, "the full graph (never took over)"); m_job->next = nullptr; }
            quickPending = !m_job->nextDone;
        }
    }
    m_job.reset();
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        // P259: a swap's new graph still opening is closed by its thread (the running graph then closes on its own thread
        // too, below: its close would wait for that build); one that opened but never took over closes here
        bool swapPending = false;
        if (m_swapJob) { { std::lock_guard<std::mutex> jl(m_swapJob->lock); swapPending = !m_swapJob->done; } AbandonSwap("the file closes", false); }
        SwapEnd();
        if (m_facts->old) CloseAsync(m_api, TakeOld(), "the quick graph");
        CloseRetired("the file closes");
        m_quickPhase = false; m_discardUpTo = INT64_MIN;
        // the quick graph while the full one still builds: pushcore_close would wait for that build (one graph build at a
        // time in a process), so it closes on its own thread and the player never waits for it
        if ((quickPending || swapPending) && m_core) { CloseAsync(m_api, m_core, swapPending ? "pushcore (a swap's new graph was still opening)" : "the quick graph"); m_core = nullptr; }
    }
    if (!LegacyMode() && m_cfg.warmCache && m_haveChoice) {
        bool have = false;
        { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); have = m_core != nullptr; }
        if (have) {   // F8 (round 2): this graph's NGX key is the one the warm core keeps after the close
            PushCoreSettings a; { std::lock_guard<std::mutex> al(m_autoLock); a = m_applied; }
            std::lock_guard<std::mutex> nl(g_ngxLock); g_lastNgx = NgxKeyOf(a); g_haveNgx = true;
        }
    }
    // An abandoned reload still runs (pushcore stuck), or a close started above / earlier outlives 5 s: either may hold
    // pushcore's graph lock for a long time, so the player does not wait for this close either (F-T1). Otherwise the
    // close is synchronous, as before (the warm NGX cache is free again for the next file's open).
    bool detach = false;
    { bool have = false; { std::lock_guard<std::mutex> l0(m_coreLock); have = m_core != nullptr; }
      if (have) detach = pm::reload::Busy().Reloads() > 0 || !pm::reload::Busy().WaitNoClose(kCloseWaitMs); }
    std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
    if (m_core && detach) {
        Log(std::format("pushcore closes on its own thread ({} close(s), {} reload(s) still running)", pm::reload::Busy().Closes(), pm::reload::Busy().Reloads()));
        CloseAsync(m_api, m_core, "pushcore");
        m_core = nullptr;
    }
    if (m_core) { const int64_t q0 = Qpc(); SehClose(m_api, m_core); m_core = nullptr; Log(std::format("pushcore closed in {:.0f} ms", QpcMs(Qpc() - q0))); }
    SrvsClear();
    if (openAgain) m_openStarted = false;
}
// Changes the output SIZE for the next samples (dynamic media type change on the sample), never the format: the format
// is chosen at connect time (a runtime switch from BGRA to NV12 D3D11 samples crashed stock MPC-VR 2638). The
// downstream pin is asked first (QueryAccept); refused: frames are drawn scaled into the current size. In MPC-VR a
// same-format size change goes PrepareReceive -> SetMediaType -> InitMediaType (source texture / VP re-created for the
// new size), then CopySample copies the new size from our texture (BGRA: CopySubresourceRegion on the shader path;
// Y410/P010: its D3D11 VP input view on our texture).
void CPushMpcFilter::RequestOutSize(UINT w, UINT h, const char* why)
{
    const OutFmt cur = OutFmtNow(), want{ cur.fmt, w, h };
    if (want == cur) return;
    CMediaType mt;
    BuildMediaType(want, &mt);
    IPin* peer = m_pOutput->GetConnected();
    const HRESULT hr = peer ? peer->QueryAccept(&mt) : E_FAIL;
    Log(std::format("output change {} -> {} ({}): downstream QueryAccept -> 0x{:08X}", cur.Str(), want.Str(), why, uint32_t(hr)));
    if (hr == S_OK) SetOutFmt(want);
    else Log("output size kept: frames are scaled into the connected size");
}
void CPushMpcFilter::SetOutFmt(const OutFmt& f)   // the one writer of m_outFmt; the Auto loop reads it under the lock
{
    std::lock_guard<std::mutex> lk(m_fmtLock);
    m_outFmt = f;
}
// a reload's graph takes over (in time or late): the old textures' views go, the output keeps its format at the new size
void CPushMpcFilter::ReloadTakesOver(const PushCoreOutputInfo& oi, const char* why)
{
    m_oi = oi;
    SrvsClear();
    RequestOutSize(oi.width, oi.height, why);
    if (LegacyMode()) NoteSettingsSig();
}
// Copier thread, on the source frames after a reload abandoned at the timeout: when that reload succeeded after all, its
// graph takes over (as a reload that finished in time would have), for the rest of this file
void CPushMpcFilter::AdoptLate()
{
    if (!m_veto.StillValid(m_lateGen)) {   // a fallback, a lost device or an interlaced verdict since the timeout
        Log("settings reload: the file has to stay on the source frames (vetoed since the timeout): a late reload is not taken over");
        ReleaseLate();
        return;
    }
    PushCoreOutputInfo oi = {}; PlanSettings run = {};
    double ms = 0;
    PushCore* c = pm::reload::TakeLate(m_late, &oi, &ms);
    if (!c) return;
    ReleaseLate();   // the slot: its graph is ours now
    if (m_deviceLostSeen || DeviceGone()) { CloseAsync(m_api, c, "pushcore (a late reload, device lost)"); return; }
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        if (m_core) { CloseAsync(m_api, c, "pushcore (a late reload, another instance runs)"); return; }
        m_core = c; run = m_runSettings;
        SubmitRestartLocked(); ClearHeldBack();
    }
    SidePtsClear();
    m_facts.Run(FactsBy::LateTakeOver, [&](char a, FactsChange& ch) {   // R14: the row (N, F, M) runs the site; R9: the word, the multiplier and the mode change in one scope
    if (a == 'N') { NewGraph(ch, pm::step::Graph::LateTakeOver, -1, pm::AdmissionNewGraph(m_fgLevel.load()).grace); return; }   // a05: a new graph as every other (the clean count starts over too)
    if (a == 'F') { ch.mult = PlanMult(oi, run); return; }
    ReloadTakesOver(oi, "a late settings reload (size only)");
    m_activeQpc = NoteGraphChanged();
    m_lateAdoptQpc = Qpc();   // Auto re-arms its "upgrade did not hold" window from here (its own thread)
    GraphBegins();
    ch.mode = Mode::Active; });
    Log(std::format("settings reload: the late reload ({:.0f} ms) is taken over: {}; output {}x{} x{}", ms, oi.description, oi.width, oi.height, oi.multiplier));
    ReloadDone(L"reloaded", L", late");
}
bool CPushMpcFilter::TryActivate(REFERENCE_TIME pts)
{
    std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
    if (!m_core) return false;
    m_oi = {};
    m_api->outputInfo(m_core, &m_oi);
    m_facts.Run(FactsBy::Activate, [&](char, FactsChange& ch) { ch.mult = PlanMult(m_oi, m_runSettings); });
    m_activeQpc = NoteGraphChanged();   // an open is a graph change (RULING E04-20)
    ClearOsd();   // the status thread composes this session's lines (P814b: no previous file's box)
    OsdBrief();
    Log(std::format("pushcore ACTIVE{} at input frame {} (pts {:.3f} s) {:.0f} ms after the open started: {} (output {}x{} format {}, x{}, HDR in {} out {})",
        m_quickPhase ? " (quick graph; the full graph follows)" : "", m_inFrames, pts / 1e7, QpcMs(m_activeQpc - m_openQpc), m_oi.description, m_oi.width, m_oi.height, m_oi.dxgiFormat, m_oi.multiplier, m_oi.hdrInput, m_oi.hdrOutput));
    SetStatus(L"active: " + Widen(m_oi.description));
    return true;
}
bool CPushMpcFilter::SyncRunningInfo()
{
    return SyncOutputInfo(m_api, m_core, m_oi, Log);
}
uint32_t CPushMpcFilter::Fault(const std::wstring& why)
{
    m_faulted = true;
    return Fallback(why);
}
void CPushMpcFilter::GiveUpGraph()
{
    Fault(L"PushFPS stopped giving frames back: the source frames are shown");
    // the stuck instance closes on its own thread now: the player's stop never waits for it
    std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
    if (m_facts->old) CloseAsync(m_api, TakeOld(), "the quick graph (no output)");
    if (m_core) { CloseAsync(m_api, m_core, "pushcore (no output)"); m_core = nullptr; }
    SwapOff("no output");
}
uint32_t CPushMpcFilter::Fallback(const std::wstring& why)
{
    const uint32_t g = m_veto.Bump();   // a late reload is not taken over after this (also when already on the source frames)
    if (m_facts->mode == Mode::PassD3D) return g;
    // The established output type is kept: the source frames are converted into it on our device (as during the
    // warm-up). A live switch to NV12 D3D11 samples is NOT done: stock MPC-VR 2638 crashed on it (access violation in
    // d3d11.dll under its D3D11 VP input setup, 2026-11-22 19:46, pid 71616), although its QueryAccept said S_OK.
    LogW(L"runtime fallback: no PushFPS, the source frames are converted into the current output type: " + why);
    SetMode(Mode::PassD3D);
    SetStatus(L"no PushFPS (source frames converted by the filter, at the source rate): " + why);
    return g;
}
bool CPushMpcFilter::DeviceGone()
{
    return m_device && FAILED(m_device->GetDeviceRemovedReason());
}
// where: 1 = pushcore reported it, 2 = our device (shared with MPC-VR) is gone
void CPushMpcFilter::DeviceLost(int where, const std::string& what)
{
    m_veto.Bump();
    if (m_deviceLostSeen.exchange(true)) return;   // a late reload (m_late) is not adopted after this (AdoptLate), released at the stop
    const bool gone = where == 2 || DeviceGone();
    Log(std::format("device lost ({}); the shared D3D11 device {}", what, gone ? "is gone: MPC-HC is asked to reopen the file" : "still works: source format"));
    m_faulted = true;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        if (m_facts->old) SehClose(m_api, TakeOld());
        if (m_retired) { SehClose(m_api, m_retired); m_retired = nullptr; }
        while (PushCore* q = m_parkedQuick.Take()) SehClose(m_api, q);   // P291 (P302: each parked one)
        m_retiredSwapOld = false;
        SwapOff("device lost");
        if (m_core) { SehClose(m_api, m_core); m_core = nullptr; }
    }
    if (gone) {
        SetStatus(L"stopped: the GPU device was lost; the file is reopened");
        if (!(m_cfg.reopenOnLost && RequestReopen())) NotifyEvent(EC_ERRORABORT, DXGI_ERROR_DEVICE_REMOVED, 0);
    } else {
        Fallback(L"GPU device lost in pushcore (" + Widen(what) + L")");
    }
}
bool CPushMpcFilter::RequestReopen()
{
    static std::mutex s_lock;
    static std::deque<ULONGLONG> s_times;
    {
        std::lock_guard<std::mutex> lk(s_lock);
        const ULONGLONG now = GetTickCount64();
        while (!s_times.empty() && now - s_times.front() > kReopenWindowMs) s_times.pop_front();
        if (s_times.size() >= 2) { Log("not reopening again (2 reopens in the last 2 minutes)"); return false; }
        s_times.push_back(now);
    }
    const std::string host = Narrow(pm::HostName());
    if (!pm::HostCanReopen(pm::HostPlayer())) { Log(std::format("{} has no known reopen command: the file is not reopened", host)); return false; }
    const HWND wnd = pm::PlayerWindow();
    if (!wnd) { Log(std::format("no {} main window found to reopen the file", host)); return false; }
    const BOOL ok = PostMessageW(wnd, WM_COMMAND, 976 /* ID_FILE_REOPEN (MPC-HC and MPC-BE) */, 0);
    Log(std::format("asked {} to reopen the file (WM_COMMAND 976: {})", host, ok ? "posted" : "failed"));
    return !!ok;
}
std::wstring GraphKey(const PushCoreSettings& p)
{
    // round 15a: the fields SameGraph compares that the key left out are appended (the user's log showed "deband -1 -> 3"
    // for a rebuild whose cause was the holds: line art and sign hold on)
    return std::format(L"{} {}x q{} t{} sr{} m{} L{} style{} nr{} hdr{} deband{} sub{} hud{} held{} holds{} anim{} guard{} target{} lite{} asr{}", pm::FgMethodLabel(MethodOf(p.fgBackend)), p.multiplier, p.vfgQuality, p.fgTier,
                       p.sr, p.srMethod, p.srQuality, p.srFamily, p.nr, p.videoHdr, p.deband ? int(p.debandStrength) : -1, p.subtitleHold, p.hudLock, p.heldFrames,
                       p.holdFlags, p.animationMode, p.cutGuard, p.srTarget, p.fgLite, p.animeSrModel) + pm::NrKeyPart(p) + pm::wire::KeyPart(p) +
           (p.extMask & PUSHCORE_EXT_HDR_CURVE ? std::format(L" curve {}:{}", Widen(std::string(p.hdrCurve, strnlen(p.hdrCurve, sizeof(p.hdrCurve)))), p.hdrCurvePeakNits) : std::wstring());
}
