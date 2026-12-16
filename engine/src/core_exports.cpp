// core_exports.cpp: pushcore's C ABI (the extern "C" exports and the process-wide open count / quick-graph registry). Its own unit over core.h.
// ---------------------------------------------------------------------------------------------
// C ABI
#include "engine/src/core.h"
#include "../../base/env.h"   // the one environment reader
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

static std::atomic<int> gOpenInstances{0};   // host process GPU priority goes back to Normal with the last one

// Round 12b: the live quick-start graphs (opened with PUSHCORE_FLAG_QUICK_GRAPH, until their handover or close), so a full
// graph's open can see the gate the handover will carry (SourceRepairStage::lowSpanEager; HeldFrames.h QuickGateArmedFor)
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
uint32_t pushcore_features2(void) { return PUSHCORE_FEATURE2_GRAIN | PUSHCORE_FEATURE2_EABI | PUSHCORE_FEATURE2_NR_DIALS | PUSHCORE_FEATURE2_IMPL_PICK | PUSHCORE_FEATURE2_DLSS_SR | PUSHCORE_FEATURE2_SDR_CURVE; }
uint32_t pushcore_settingsExtent(void) { return uint32_t(sizeof(PushCoreSettings)); }
uint32_t pushcore_hdrCurvePresets(char* out, uint32_t size) { return pushmpc::hdrcurve::Presets(out, size); }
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
        core->gateFeed.reads({ core, core, core, &core->pump, core, core, &core->repair, &core->planner, &core->hold });   // the route's gate feed (route_feed.h)
        core->pump.reads({ core, &core->testReads, core, core, &core->repair, &core->planner, core, &core->gateFeed, core, core });   // the held pump (held_pump.h)
        core->graphView.g = core;   // the one view of the graph the three units below read (graph_view.h)
        core->xroute.reads({ core, core, core, &core->graphView });   // the XeFG route (xefg_route.h)
        core->egress.reads({ core, core, &core->graphView, core, &core->st, &core->stage, &core->spans, &core->hold.composeAfter11 });   // the egress (egress.h)
        core->outflow.reads({ core, core, &core->graphView, &core->egress, core, core, core });   // the poll's pass (outflow.h)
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
            core->hdrInfo.setCurve(pushmpc::hdrcurve::Resolve(core->settings));
        }
        if (core->quickGraph) veyra::log::info("pushcore", "quick-start graph (PUSHCORE_FLAG_QUICK_GRAPH): the held-frame route measures here and never arms; the live flash / impact hold runs as on every graph");
        if (gTestOptions.flags) veyra::log::info("pushcore", std::format("TEST ONLY pushcore_testOptions: flags {:#x}", gTestOptions.flags));
        core->grain.gmClock.Reset(); core->grain.gmDedupe.Reset();
        {
            // AMD NR on RX 9000 (lmxxf) runs PushFPS's HIP self-test in a child process first (issue 88); PushFPS uses its
            // own exe for it, pushcore the small pushcore_hip_preflight.exe beside this DLL
            const auto preflight = moduleDirectory() / L"pushcore_hip_preflight.exe";
            if (std::filesystem::exists(preflight)) veyra::pipeline::amdhip::setPreflightExecutable(preflight.wstring());
        }
        warm::logPrewarm();
        veyra::log::info("pushcore", std::format("open root={} shaders={} runtime={} data={}", pm::stored::Bytes(root.wstring()),
                                                 pm::stored::Bytes(veyra::runtime::shaderDirectory().wstring()), pm::stored::Bytes(core->runtimeDir), pm::stored::Bytes(core->dataDir)));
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
        // handover will carry) found held drawings (SourceRepairStage::lowSpanEager; never for live action, never on a quick graph)
        if (!core->quickGraph && core->repair.runs()) {
            const bool quickArmed = quickGateArmedFor(*core);
            if (quickArmed) { core->setPhase("open: VFG Low span stream (the quick graph's gate found held drawings)"); core->repair.lowSpanEager(true); core->setPhase("open: warm-up"); }
        }
        // beside a playing picture this thread may wait for the upscaler's worker, outside the graph lock; one that fails: FSR, by the rebuild
        bool warm = false;
        if ((core->swapOpen || (core->flags & PUSHCORE_FLAG_WARMUP_GPU_ONLY)) && core->zludaSr) {
            core->setPhase("open: waiting for the upscaler's worker");
            if ((warm = !core->zludaSr->await())) core->losses.bits |= pmz::kWorkerCaps;
            if (warm && core->reload() != PUSHCORE_OK) { report(core->error); core->close(); delete core; return nullptr; }
            core->setPhase("open: warm-up");
        }
        if (!warm && !(core->flags & PUSHCORE_FLAG_NO_WARMUP)) core->warmUp();   // the reload ran its own
        core->setPhase("idle");
        warm::openDone();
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
int pushcore_presented(PushCore* core, uint64_t lease, ID3D11DeviceContext* c) { PUSHCORE_GUARD(core, core->egress.presented(lease, c)); }
int pushcore_reload(PushCore* core) { PUSHCORE_GUARD(core, core->reload()); }
int pushcore_applySettings(PushCore* core) { PUSHCORE_GUARD(core, core->applySettingsLive()); }
int pushcore_flush(PushCore* core) { PUSHCORE_GUARD(core, core->flush()); }
int pushcore_testOptions(const PushCoreTestOptions* o) { if (!o || o->structSize < sizeof gTestOptions) return PUSHCORE_ERROR; gTestOptions = *o; return PUSHCORE_OK; }
int pushcore_drain(PushCore* core, uint32_t on) { PUSHCORE_GUARD(core, core->drain(on != 0)); }
// round 8 (PUSHCORE_FEATURE_QUICK_GRAPH): the full graph takes the quick graph's route gate, or the quick graph stays
int pushcore_routeHandover(PushCore* quick, PushCore* full) {
    if (!quick || quick == full) return PUSHCORE_ERROR;
    try { quickUnregister(quick); } catch (...) {}   // round 12b: its gate is handed over (or it is the graph from here): no longer a quick graph to look at
    try {
        if (full) full->gateFeed.carryFrom(quick->pump.gate());
        else quick->gateFeed.quickStays();
        return PUSHCORE_OK;
    } catch (const std::exception& e) { return (full ? full : quick)->fail(std::string("exception: ") + e.what()); }
    catch (...) { return (full ? full : quick)->fail("unknown exception"); }
}
// round 8b (PUSHCORE_FEATURE_ROUTE_STATE): the gate across a reopen with one instance alive at a time; a new file
int pushcore_routeState(PushCore* core, void* buffer, uint32_t capacity, uint32_t* size) {
    if (!core || !size) return PUSHCORE_ERROR;
    try {
        const std::vector<uint8_t> b = core->pump.gate().Export();
        *size = uint32_t(b.size());
        if (!buffer || capacity < b.size()) return PUSHCORE_ERROR;
        std::memcpy(buffer, b.data(), b.size());
        return PUSHCORE_OK;
    } catch (...) { return PUSHCORE_ERROR; }
}
int pushcore_routeAdopt(PushCore* core, const void* buffer, uint32_t size) {
    if (!core || !buffer) return PUSHCORE_ERROR;
    try { return core->gateFeed.adopt(static_cast<const uint8_t*>(buffer), size) ? PUSHCORE_OK : PUSHCORE_ERROR; } catch (...) { return PUSHCORE_ERROR; }
}
int pushcore_routeReset(PushCore* core) {
    if (!core) return PUSHCORE_ERROR;
    try { core->gateFeed.newFile(); return PUSHCORE_OK; } catch (...) { return PUSHCORE_ERROR; }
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
    core->hdrInfo.setCurve(core->haveSettings ? pushmpc::hdrcurve::Resolve(core->settings) : pushmpc::hdrcurve::Resolved{});   // under the resolve's lock
    if (core->graph) core->resolveHdrHint();   // PASS-6: a curve change is published here (hosts may call setSettings alone)
    return PUSHCORE_OK;   // the deband choice applies from the next submit; the rest with applySettings / reload
}
int pushcore_outputInfo(PushCore* core, PushCoreOutputInfo* info) {
    if (!core || !info || !core->graph) return PUSHCORE_ERROR;
    *info = {};
    info->width = core->graph->workWidth(); info->height = core->graph->workHeight();
    info->dxgiFormat = uint32_t(core->egress.format());
    info->multiplier = core->multiplier;
    info->egressMode = core->egress.mode();
    info->adapterLuid = core->ctx.adapter().luid;
    info->hdrInput = core->hdrIn ? 1 : 0;
    info->hdrOutput = core->graph->hdr10Output() || core->egress.sdrCurve() ? 1 : 0;
    core->hdrInfo.Read(*info);
    const size_t n = std::min(core->description.size(), sizeof(info->description) - 1);
    std::memcpy(info->description, core->description.data(), n);
    return PUSHCORE_OK;
}
int pushcore_stats(PushCore* core, PushCoreStats* s) {
    if (!core || !s || s->structSize < PUSHCORE_STATS_SIZE_M2C) return PUSHCORE_ERROR;
    const uint32_t size = std::min<uint32_t>(s->structSize, uint32_t(sizeof(PushCoreStats)));
    core->st.structSize = size;
    core->st.debandActive = core->deband.active(*core) ? 1u : 0u;
    core->st.debandMs = core->st.debandActive ? core->deband.pass().medianMs() : -1.0;
    core->st.leasesOut = core->egress.leaseCount();
    core->st.pendingFrames = core->pendingOut();   // batches not handed out, XeFG's, the source frames pushcore holds for re-timing
    core->st.heldActive = core->heldDetecting(core->routeReads()) && !core->flashOnly() ? 1u : 0u;   // the test runs (the route itself may wait for held drawings; P40: not Animation Off's flash test)
    core->st.heldTested = core->flashOnly() ? 0u : uint32_t(core->heldRatio.Size());
    core->st.heldRatioPermille = core->flashOnly() ? 0u : uint32_t(core->heldRatio.Ratio() * 1000.0 + 0.5);
    core->st.heldGraphMultiplier = core->graphMultiplier;
    core->st.heldFrames = core->heldCounts.frames; core->st.heldDropped = core->heldCounts.dropped; core->st.heldSpans = core->heldCounts.spans;
    core->st.repairActive = core->repairOn() ? 1u : 0u;
    core->st.repairedFrames = core->repair.frames();
    core->st.repairedParts = core->repair.parts();
    core->st.holdActive = core->hold.sides().on ? 1u : 0u;
    core->st.animClass = core->planner.animClass();
    core->st.holdPairs = core->hold.holdPairs; core->st.holdFrames = core->hold.holdFrames; core->st.holdFlashes = core->hold.holdFlashes;
    core->st.animeSrModel = ~0u; core->st.animeSrMs = -1.f;
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
    if (core->animeSr && !core->losses.Has(PUSHCORE_CAP_ANIME_SR) && core->runSr == PUSHCORE_SR_METHOD_PMML) { core->st.animeSrModel = core->animeSr->model(); core->st.animeSrMs = core->animeSr->lastMs(); }
#endif
    {
        // the last 3 s (not aged): the upper median + count, and the nearest-rank p95 below (each read's own rank rule)
        const auto f = core->costFull.since(Clock::now() - kRecent);
        const auto r = core->costReduced.since(Clock::now() - kRecent);
        core->st.fullCostRecentMs = pushmpc::stagecost::UpperMedian(f); core->st.fullCostRecentN = uint32_t(f.size());
        core->st.reducedCostRecentMs = pushmpc::stagecost::UpperMedian(r); core->st.reducedCostRecentN = uint32_t(r.size());
        core->st.fullCostWindowMs = core->costFull.pct(0.5);
        core->st.reducedCostWindowMs = core->costReduced.pct(0.5);
        // the route block (round 6): measured only; the timings themselves are collected on the submit thread
        core->st.fullCostRecentP95Ms = pushmpc::stagecost::Quantile(core->costFull.since(Clock::now() - kRecent), kP95);
        core->st.repairMsP50 = core->costRepair.pct(0.5); core->st.repairMsP95 = core->costRepair.pct(kP95);
        core->st.composeMsP50 = core->costCompose.pct(0.5); core->st.composeMsP95 = core->costCompose.pct(kP95);
        core->st.testMsP50 = core->costTest.pct(0.5); core->st.testMsP95 = core->costTest.pct(kP95);
        const auto sh = core->routeShares();
        core->st.repairShare = sh.first; core->st.composeShare = sh.second;
        core->st.routeArmed = core->retimingOn(core->routeReads()) ? 1u : 0u;
    }
    if (s->structSize >= PUSHCORE_STATS_SIZE_STAGE_COST) {   // the stage block (measured only; collected on the submit thread, like the route block); only for a caller that reads it
        namespace sc = pushmpc::stagecost;
        auto& S = core->stage;
        const auto now = sc::Clock::now();
        auto q = [&](int k, double& p50, double& p95) { const auto x = S.w[size_t(k)].values(now); p50 = sc::Quantile(x, 0.5); p95 = sc::Quantile(x, kP95); };
        auto& t = core->st;
        q(sc::Color, t.colorMsP50, t.colorMsP95); q(sc::Sr, t.srMsP50, t.srMsP95); q(sc::Flow, t.flowMsP50, t.flowMsP95);
        q(sc::FgBatch, t.fgBatchMsP50, t.fgBatchMsP95); q(sc::Fg1, t.fg1MsP50, t.fg1MsP95); q(sc::VideoHdr, t.videoHdrMsP50, t.videoHdrMsP95);
        q(sc::Unstaged, t.unstagedMsP50, t.unstagedMsP95);
        q(sc::HeldTest, t.heldTestMsP50, t.heldTestMsP95); q(sc::FlashTest, t.flashTestMsP50, t.flashTestMsP95);
        q(sc::ComposeLine, t.composeLineMsP50, t.composeLineMsP95); q(sc::ComposeFlash, t.composeFlashMsP50, t.composeFlashMsP95);
        q(sc::ComposeMask, t.composeMaskMsP50, t.composeMaskMsP95);
        t.stageSamples = S.graphFrames(now);
    }
    if (s->structSize >= PUSHCORE_STATS_SIZE_SPANS) core->spans.write(core->st);
    core->st.fgBackend = core->runFg;
    core->st.fgFallback = core->fgFellBack ? 1u : 0u;
    // route C: the plain-resize tier is reported as such, not as the RTX VSR that was asked for
    core->st.srMethod = !core->srRuns ? PUSHCORE_SR_METHOD_NONE : (core->runSr == PUSHCORE_SR_METHOD_RTX || core->runSr == PUSHCORE_SR_METHOD_ZLUDA_VSR) && core->srPlain.load(std::memory_order_relaxed) ? PUSHCORE_SR_METHOD_PLAIN : core->runSr;
    core->st.cutGuardActive = core->cutGuardOn ? 1u : 0u;
    // P492: the VFG fast model block (ladder rung 2): loaded = the engine really loaded it on this VFG graph (fastAsked after
    // vfgFastReady; false when the graph did not start, on every other route, and with the test switch off); fgFast is counted on submit
    core->st.vfgFastLoaded = core->fastLive() ? 1u : 0u;
    // P663: the live multiplier block: the one rule (liveMultiplierOk) is monotone in k (true for every 2..graphMultiplier once its
    // route test passes), so its value at 2 says whether every k up to the built multiplier can be set live
    core->st.liveMultiplierMax = core->liveMultiplierOk(2) ? core->graphMultiplier : 0u;
    core->st.srLost = core->srLost.load(std::memory_order_relaxed);
    core->st.cutGuardCuts = core->cutsSeen.load(std::memory_order_relaxed) + core->xroute.cuts();   // + the XeFG route's own guard
    core->st.subtitleHoldState = core->subtitleState.load(std::memory_order_relaxed);
    core->st.subtitleHoldPixels = core->subtitlePixels.load(std::memory_order_relaxed);
    core->st.hudLockState = core->hudState.load(std::memory_order_relaxed);
    core->st.hudLockPixels = core->hudPixels.load(std::memory_order_relaxed);
    core->st.hudLockMovingPixels = core->hudMoving.load(std::memory_order_relaxed); core->st.implRun = core->implRun;
    core->st.quickVsr = core->qvsr.active() ? 1u : 0u;
    std::snprintf(core->st.fgNote, sizeof(core->st.fgNote), "%s%s%s", core->fgNote.c_str(), core->fgNote.empty() || core->fgHeld.empty() ? "" : "; ", core->fgHeld.c_str());
    (void)size;
    pushmpc::CopyStatsPrefix(s, core->st, uint32_t(sizeof(PushCoreStats)));   // never past the caller's structSize (stats_copy.h)
    return PUSHCORE_OK;
}
int pushcore_takeGpuTimingsSized(PushCore* core, void* samples, uint32_t sampleSize, uint32_t capacity, uint32_t* count) {
    if (!core || !count) return PUSHCORE_ERROR;
    *count = 0;
    if (sampleSize < PUSHCORE_GPU_TIMING_SIZE_ABI3) { core->error = std::format("takeGpuTimings refused: sample size {} is below the ABI-3 sample ({} bytes)", sampleSize, PUSHCORE_GPU_TIMING_SIZE_ABI3); return PUSHCORE_ERROR; }
    try { core->collectTimings(); } catch (...) { pushmpc::WarnCaughtOnce("GPU timing collection (feeds Auto's frame-time measurement)", "only the samples already queued are handed out"); }
    while (*count < capacity && !core->timings.empty()) { pushmpc::CopyTimingSample(samples, (*count)++, sampleSize, core->timings.front()); core->timings.pop_front(); }   // stats_copy.h
    return PUSHCORE_OK;
}
int pushcore_takeGpuTimings(PushCore* core, PushCoreGpuTiming* samples, uint32_t capacity, uint32_t* count) { return pushcore_takeGpuTimingsSized(core, samples, PUSHCORE_GPU_TIMING_SIZE_ABI3, capacity, count); }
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
        if (!store.load(session)) return report("chain session not loaded: " + pm::stored::Bytes(store.error()));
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
        r.extMask = PUSHCORE_EXT_NR_DIALS | PUSHCORE_EXT_NR_HDR_PROTECT;
        r.nrIntensity = layer.model.intensity; r.nrSkin = layer.model.skin; r.nrResidualTotal = layer.residual.total;
        r.nrStyle = uint32_t(std::max(0, layer.model.style)); r.nrAutoMask = uint32_t(std::max(0, layer.model.autoMask));
        r.nrTemporal = layer.temporal ? 1u : 0u; r.nrSize = uint32_t(layer.sizePolicy); r.nrModel = layer.model.performance ? 0u : 1u;
        r.nrHdrProtect = layer.model.hdrHighlightProtection ? 1u : 0u;
        r.videoHdr = s.videoHdr.enabled ? 1 : 0;
        *out = r;
        return PUSHCORE_OK;
    } catch (const std::exception& e) { return report(std::string("exception: ") + e.what()); }
    catch (...) { return report("unknown exception"); }
}

const PushCoreApi* pushcore_getApi(uint32_t abiVersion) {
    static const PushCoreApi api{sizeof(PushCoreApi), PUSHCORE_ABI_VERSION, pushcore_abiVersion, pushcore_open, pushcore_canSubmit,
                                 pushcore_submit, pushcore_poll, pushcore_presented, pushcore_reload, pushcore_flush,
                                 pushcore_outputInfo, pushcore_stats, pushcore_takeGpuTimings, pushcore_lastError, pushcore_close,
                                 pushcore_submit2, pushcore_applySettings, pushcore_setSettings,
                                 pushcore_importChainSession, pushcore_takeGpuTimingsSized};
    return abiVersion == PUSHCORE_ABI_VERSION ? &api : nullptr;
}

}  // extern "C"
