// core_exports.cpp: pushcore's C ABI: the functions of PushCoreApi, the one export pushcore_getApi, the process-wide open count / quick-graph registry. Its own unit over core.h.
// ---------------------------------------------------------------------------------------------
// C ABI
#include "engine/src/core.h"
#include "engine/src/core_exports.h"
#include "engine/src/part_methods.h"
#include "pushmpc/method_host.h"
#include "../../base/env.h"   // the one environment reader
extern "C" {

static int pushcore_debugPhase(PushCore* core, char* buffer, uint32_t size) {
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

static uint32_t pushcore_hdrCurvePresets(char* out, uint32_t size) { return pushmpc::hdrcurve::Presets(out, size); }

// A driver's fault in an open or a close (a vendor's runtime raises it) ends here: in functions without C++ objects of their own, since no destructor runs on its way. What this thread held
// goes back by hand; the graph itself stays as it is, for good: the driver may still be in it. what: whose fault, in the words for the caller (out; may be null) and the log
static void raised(PushCore* core, const char* what, DWORD code, char* out, uint32_t size) {
    PushCore::GraphHold::raised(core);
    if (core) { core->player.raised(); warm::leaveCache(core); }
    try {
        const std::string line = std::format("{} raised an exception ({:#010x}) in: {}", what, uint32_t(code), core ? core->phase.load() : "its first steps");
        if (out && size) { const size_t n = std::min<size_t>(line.size(), size - 1); std::memcpy(out, line.data(), n); out[n] = 0; }
        veyra::log::error("pushcore", line + ": its graph is left as it is");
        veyra::Logger::instance().flush();
    } catch (...) {}
}
// one whose turn does not come is not taken down either
static void closeGraph(PushCore* core) { bool gone = true; try { gone = core->close(); } catch (...) {} if (gone) delete core; }
static void endGraph(PushCore* core) {
    __try { closeGraph(core); } __except (EXCEPTION_EXECUTE_HANDLER) { raised(core, "pushcore_close", GetExceptionCode(), nullptr, 0); }
}

// made: the instance, as soon as there is one
static PushCore* openGraph(const PushCoreConfig* config, const PushCoreStreamInfo* stream, ID3D11Device* device,
                           char* errorBuffer, uint32_t errorBufferSize, PushCore** made) {
    auto report = [&](const std::string& message) {
        if (errorBuffer && errorBufferSize) {
            const size_t n = std::min<size_t>(message.size(), errorBufferSize - 1);
            std::memcpy(errorBuffer, message.data(), n);
            errorBuffer[n] = 0;
        }
    };
    // the first 1.0 layouts are the least a caller states; what a later field lacks in them reads as 0
    constexpr uint32_t kConfigFirst = offsetof(PushCoreConfig, settings) + sizeof(config->settings), kStreamFirst = offsetof(PushCoreStreamInfo, chromaLocation) + sizeof(stream->chromaLocation);
    if (!config || config->structSize < kConfigFirst || config->callerNow < PUSHCORE_OLDEST) { report(std::format("the player module speaks interface {}, this core {} to {}", config ? config->callerNow : 0u, PUSHCORE_OLDEST, PUSHCORE_NOW)); return nullptr; }
    if (!stream || stream->structSize < kStreamFirst || !stream->width || !stream->height) { report("bad stream info"); return nullptr; }
    PushCoreConfig configIn; pmTake(&configIn, sizeof configIn, config); config = &configIn;
    PushCoreStreamInfo streamIn; pmTake(&streamIn, sizeof streamIn, stream); streamIn.structSize = sizeof streamIn; stream = &streamIn;
    if (!device) { report("no D3D11 device"); return nullptr; }
    PushCore* core = nullptr;
    try {
        // RuntimePaths override first: shaders, runtimes and data then resolve from the PushFPS folder.
        const std::filesystem::path root = useFolders(config->pushfpsDir, config->shaderDir);
        if (config->logFile && *config->logFile) {
            // a second instance in the same process (the filter's quick-start graph, then the full one) keeps writing the
            // same file instead of truncating it
            static std::mutex logLock; static std::wstring logPath;
            std::lock_guard<std::mutex> lk(logLock);
            if (logPath != config->logFile && veyra::Logger::instance().openFile(config->logFile)) logPath = config->logFile;
            veyra::Logger::instance().setConsoleEnabled(false);
        }
        *made = core = new PushCore();
        core->gateFeed.reads({ core, core, core, &core->pump, core, core, &core->repair, &core->planner, &core->hold });   // the route's gate feed (route_feed.h)
        core->pump.reads({ core, &core->testReads, core, core, &core->repair, &core->planner, core, &core->gateFeed, core, core });   // the held pump (held_pump.h)
        core->graphView.g = core;   // the one view of the graph the three units below read (graph_view.h)
        core->xroute.reads({ core, core, core, &core->graphView, &core->hold });   // the XeFG route (xefg_route.h)
        core->egress.reads({ core, core, &core->graphView, core, &core->st, &core->stage, &core->spans, &core->hold.composeAfter11 });   // the egress (egress.h)
        core->outflow.reads({ core, core, &core->graphView, &core->egress, core, core, core, &core->hold });   // the poll's pass (outflow.h)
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
        if (gTestOptions.flags) veyra::log::info("pushcore", std::format("TEST ONLY testOptions: flags {:#x}", gTestOptions.flags));
        {
            // AMD NR on RX 9000 (lmxxf) runs PushFPS's HIP self-test in a child process first (issue 88); PushFPS uses its
            // own exe for it, pushcore the small pushcore_hip_preflight.exe beside this DLL
            const auto preflight = moduleDirectory() / L"pushcore_hip_preflight.exe";
            if (std::filesystem::exists(preflight)) veyra::pipeline::amdhip::setPreflightExecutable(preflight.wstring());
        }
        warm::logPrewarm();
        veyra::log::info("pushcore", std::format("open root={} shaders={} runtime={} data={}", pm::stored::Bytes(root.wstring()),
                                                 pm::stored::Bytes(veyra::runtime::shaderDirectory().wstring()), pm::stored::Bytes(core->runtimeDir), pm::stored::Bytes(core->dataDir)));
        core->player.lockedBy(config->lockPlayer, config->unlockPlayer, config->playerLock);
        int built = core->openDevices(device);
        if (built == PUSHCORE_OK) core->setupQuickVsr();
        if (built == PUSHCORE_OK) {
            PushCore::GraphHold lk(core, "open: waiting for the graph lock (another instance builds or closes)", "open: build (NGX core, VFG, RTX VSR init)");
            if (lk) testFault(core->player);
            built = lk ? core->buildGraph() : PUSHCORE_ERROR;
        }
        core->setPhase(built == PUSHCORE_OK ? "open: warm-up" : "open: failed");
        if (built != PUSHCORE_OK) {
            report(core->error);
            endGraph(core);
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
            if (warm && core->reload() != PUSHCORE_OK) { report(core->error); endGraph(core); return nullptr; }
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
    if (core) endGraph(core);
    return nullptr;
}
static PushCore* pushcore_open(const PushCoreConfig* config, const PushCoreStreamInfo* stream, ID3D11Device* device, char* errorBuffer, uint32_t errorBufferSize) {
    PushCore* made = nullptr;
    __try { return openGraph(config, stream, device, errorBuffer, errorBufferSize, &made); }
    __except (EXCEPTION_EXECUTE_HANDLER) { raised(made, "pushcore_open", GetExceptionCode(), errorBuffer, errorBufferSize); return nullptr; }
}

#define PUSHCORE_GUARD(core, expr)                                                         \
    if (!(core)) return PUSHCORE_ERROR;                                                   \
    if ((core)->deviceLost) return PUSHCORE_DEVICE_LOST;                                  \
    try { const int r_ = (expr); return (r_ == PUSHCORE_ERROR && (core)->checkDeviceLost()) ? PUSHCORE_DEVICE_LOST : r_; } \
    catch (const std::exception& e) { return (core)->fail(std::string("exception: ") + e.what()); } \
    catch (...) { return (core)->fail("unknown exception"); }

static int pushcore_canSubmit(PushCore* core) { if (!core) return 0; try { return core->canSubmit() ? 1 : 0; } catch (...) { return 0; } }
static int pushcore_submit(PushCore* core, ID3D11Texture2D* t, uint32_t slice, int64_t pts, uint32_t flags, const PushCoreSubmitTiming* timing) {
    PushCoreSubmitTiming own;
    if (timing) { pmTake(&own, sizeof own, timing); timing = &own; }
    PUSHCORE_GUARD(core, core->submit(t, slice, pts, flags, timing));
}
static int pushcore_poll(PushCore* core, PushCoreFrame* frames, uint32_t frameSize, uint32_t capacity, uint32_t* count, uint32_t timeoutMs) {
    if (!count || !frames) return PUSHCORE_ERROR;
    *count = 0;
    PushCoreFrame own[32];
    const auto hand = [&] {
        const int r = core->poll(own, std::min<uint32_t>(capacity, uint32_t(std::size(own))), count, timeoutMs);
        for (uint32_t i = 0; i < *count; ++i) pmGiveAt(frames, frameSize, i, &own[i], sizeof own[i]);
        return r;
    };
    PUSHCORE_GUARD(core, hand());
}
static int pushcore_presented(PushCore* core, uint64_t lease, ID3D11DeviceContext* c) { PUSHCORE_GUARD(core, core->egress.presented(lease, c != nullptr)); }
static int pushcore_reload(PushCore* core) { PUSHCORE_GUARD(core, core->reload()); }
static int pushcore_applySettings(PushCore* core) { PUSHCORE_GUARD(core, core->applySettingsLive()); }
static int pushcore_flush(PushCore* core) { PUSHCORE_GUARD(core, core->flush()); }
static int pushcore_testOptions(const PushCoreTestOptions* o) {
    if (!o) return PUSHCORE_ERROR;
    pmTake(&gTestOptions, sizeof gTestOptions, o);
    namespace parts = pushmpc::parts;
    parts::gScore = parts::scoreOf({gTestOptions.score, strnlen(gTestOptions.score, sizeof gTestOptions.score)});
    return parts::gScore.method || !gTestOptions.score[0] ? PUSHCORE_OK : PUSHCORE_ERROR;   // a name that the table lacks, or that needs no help
}
static void pushcore_ending(void) { pushmpc::parts::closing(); }
static int pushcore_drain(PushCore* core, uint32_t on) { PUSHCORE_GUARD(core, core->drain(on != 0)); }
// round 8: the full graph takes the quick graph's route gate, or the quick graph stays
static int pushcore_routeHandover(PushCore* quick, PushCore* full) {
    if (!quick || quick == full) return PUSHCORE_ERROR;
    try { quickUnregister(quick); } catch (...) {}   // round 12b: its gate is handed over (or it is the graph from here): no longer a quick graph to look at
    try {
        if (full) full->gateFeed.carryFrom(quick->pump.gate());
        else quick->gateFeed.quickStays();
        return PUSHCORE_OK;
    } catch (const std::exception& e) { return (full ? full : quick)->fail(std::string("exception: ") + e.what()); }
    catch (...) { return (full ? full : quick)->fail("unknown exception"); }
}
// round 8b: the gate across a reopen with one instance alive at a time; a new file
static int pushcore_routeState(PushCore* core, void* buffer, uint32_t capacity, uint32_t* size) {
    if (!core || !size) return PUSHCORE_ERROR;
    try {
        const std::vector<uint8_t> b = core->pump.gate().Export();
        *size = uint32_t(b.size());
        if (!buffer || capacity < b.size()) return PUSHCORE_ERROR;
        std::memcpy(buffer, b.data(), b.size());
        return PUSHCORE_OK;
    } catch (...) { return PUSHCORE_ERROR; }
}
static int pushcore_routeAdopt(PushCore* core, const void* buffer, uint32_t size) {
    if (!core || !buffer) return PUSHCORE_ERROR;
    try { return core->gateFeed.adopt(static_cast<const uint8_t*>(buffer), size) ? PUSHCORE_OK : PUSHCORE_ERROR; } catch (...) { return PUSHCORE_ERROR; }
}
static int pushcore_routeReset(PushCore* core) {
    if (!core) return PUSHCORE_ERROR;
    try { core->gateFeed.newFile(); return PUSHCORE_OK; } catch (...) { return PUSHCORE_ERROR; }
}
// Seamless swap: the native NGX video upscaler hand-over (see pushcore_abi.h). 1 / 0 / < 0 pass through unchanged.
static int pushcore_release_video_sr(PushCore* core) {
    if (!core) return PUSHCORE_ERROR;
    try { return core->graph ? core->graph->pushMpcReleaseVideoSr() : 0; } catch (...) { return PUSHCORE_ERROR; }
}
static int pushcore_upgrade_video_sr(PushCore* core) {
    if (!core) return PUSHCORE_ERROR;
    try { return core->graph ? core->graph->pushMpcUpgradeVideoSr() : 0; } catch (...) { return PUSHCORE_ERROR; }
}
// P290: the next pushcore_open on the calling thread is a seamless swap's (its warm-up runs light, PUSHMPC_SWAP_WARMUP)
static int pushcore_swap_next_open(int on) { tSwapNextOpen = on != 0; return PUSHCORE_OK; }
// P273: the next pushcore_open on the calling thread may take over a running graph's native upscaler (no second create)
static int pushcore_video_sr_share_next_open(int on) {
    try { veyra::pipeline::EnhanceGraph::pushMpcVsrShareNextOpen(on != 0); return PUSHCORE_OK; } catch (...) { return PUSHCORE_ERROR; }
}
static int pushcore_setSettings(PushCore* core, const PushCoreSettings* settings) {
    if (!core) return PUSHCORE_ERROR;
    if (settings && !copySettings(settings, core->settings)) return core->fail("settings version mismatch");
    core->haveSettings = settings != nullptr;
    core->hdrInfo.setCurve(core->haveSettings ? pushmpc::hdrcurve::Resolve(core->settings) : pushmpc::hdrcurve::Resolved{});   // under the resolve's lock
    if (core->graph) core->resolveHdrHint();   // PASS-6: a curve change is published here (hosts may call setSettings alone)
    return PUSHCORE_OK;   // the deband choice applies from the next submit; the rest with applySettings / reload
}
static int pushcore_outputInfo(PushCore* core, PushCoreOutputInfo* info) {
    if (!core || !info || !core->graph) return PUSHCORE_ERROR;
    PushCoreOutputInfo own = pmSized<PushCoreOutputInfo>(), *const out = info; info = &own;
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
    pmGive(out, &own, sizeof own);
    return PUSHCORE_OK;
}
static int pushcore_stats(PushCore* core, PushCoreStats* s) {
    if (!core || !s) return PUSHCORE_ERROR;
    core->st.debandActive = core->deband.active(*core) ? 1u : 0u;
    core->st.debandMs = core->st.debandActive ? core->deband.pass().medianMs() : -1.0;
    core->st.grainNoLevels = core->grain.grainOn() && core->grain.meterNoLevels() ? 1u : 0u;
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
    if (core->animeSr && !core->losses.Has(PUSHCORE_CAP_ANIME_SR) && core->runSr == PUSHCORE_SR_METHOD_PMML) { core->st.animeSrModel = core->animeSr->model(); core->st.animeSrMs = core->animeSr->lastMs(); }
    {
        // the last 3 s (not aged): the upper median + count, and the nearest-rank p95 below (each read's own rank rule)
        const int64_t now = Now100(), recent = now - std::chrono::duration_cast<Qpc100>(kRecent).count();
        pushmpc::stagecost::GroupCosts::Window::Room x;
        const auto f = [&](pushmpc::stagecost::GroupCosts::Window& w) { return w.since(recent, x); };
        core->st.fullCostRecentN = uint32_t(f(core->costFull)); core->st.fullCostRecentMs = pm::measure::upperMedian(x.data(), core->st.fullCostRecentN);
        core->st.fullCostRecentP95Ms = pm::measure::nearestRank(x.data(), core->st.fullCostRecentN, kP95);
        core->st.reducedCostRecentN = uint32_t(f(core->costReduced)); core->st.reducedCostRecentMs = pm::measure::upperMedian(x.data(), core->st.reducedCostRecentN);
        core->st.fullCostWindowMs = core->costFull.pct(0.5, now);
        core->st.reducedCostWindowMs = core->costReduced.pct(0.5, now);
        // the route block (round 6): measured only; the timings themselves are collected on the submit thread
        core->st.repairMsP50 = core->costRepair.pct(0.5, now); core->st.repairMsP95 = core->costRepair.pct(kP95, now);
        core->st.composeMsP50 = core->costCompose.pct(0.5, now); core->st.composeMsP95 = core->costCompose.pct(kP95, now);
        core->st.testMsP50 = core->costTest.pct(0.5, now); core->st.testMsP95 = core->costTest.pct(kP95, now);
        const auto sh = core->routeShares();
        core->st.repairShare = sh.first; core->st.composeShare = sh.second;
        core->st.routeArmed = core->retimingOn(core->routeReads()) ? 1u : 0u;
    }
    {   // the stage block (measured only; collected on the submit thread, like the route block)
        namespace sc = pushmpc::stagecost;
        auto& S = core->stage;
        const int64_t now = Now100();
        auto q = [&](sc::Stage k, double& p50, double& p95) { p50 = S.of(k).pct(0.5, now); p95 = S.of(k).pct(kP95, now); };
        auto& t = core->st;
        q(sc::Color, t.colorMsP50, t.colorMsP95); q(sc::Sr, t.srMsP50, t.srMsP95); q(sc::Flow, t.flowMsP50, t.flowMsP95);
        q(sc::FgBatch, t.fgBatchMsP50, t.fgBatchMsP95); q(sc::Fg1, t.fg1MsP50, t.fg1MsP95); q(sc::VideoHdr, t.videoHdrMsP50, t.videoHdrMsP95);
        q(sc::Unstaged, t.unstagedMsP50, t.unstagedMsP95);
        q(sc::HeldTest, t.heldTestMsP50, t.heldTestMsP95); q(sc::FlashTest, t.flashTestMsP50, t.flashTestMsP95);
        q(sc::ComposeLine, t.composeLineMsP50, t.composeLineMsP95); q(sc::ComposeFlash, t.composeFlashMsP50, t.composeFlashMsP95);
        q(sc::ComposeMask, t.composeMaskMsP50, t.composeMaskMsP95);
        t.stageSamples = S.graphFrames(now);
    }
    core->spans.write(core->st, core->spansOut);   // spansOut: what stageSpans hands out until the next stats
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
    core->st.srLost = core->srLost.load(std::memory_order_relaxed) | (core->losses.bits & PUSHCORE_SRLOST_WAYS);
    core->st.cutGuardCuts = core->cutsSeen.load(std::memory_order_relaxed) + core->xroute.cuts();   // + the XeFG route's own guard
    core->st.subtitleHoldState = core->subtitleState.load(std::memory_order_relaxed);
    core->st.subtitleHoldPixels = core->subtitlePixels.load(std::memory_order_relaxed);
    core->st.hudLockState = core->hudState.load(std::memory_order_relaxed);
    core->st.hudLockPixels = core->hudPixels.load(std::memory_order_relaxed);
    core->st.hudLockMovingPixels = core->hudMoving.load(std::memory_order_relaxed); core->st.implRun = core->implRun;
    core->st.quickVsr = core->qvsr.active() ? 1u : 0u;
    std::string note;
    for (const std::string* n : {&core->fgHeld, &core->srNote, &core->lossNote, &core->fgNote}) if (!n->empty()) note += (note.empty() ? "" : "; ") + *n;
    std::snprintf(core->st.fgNote, sizeof(core->st.fgNote), "%s", note.c_str());
    pmGive(s, &core->st, sizeof core->st);
    return PUSHCORE_OK;
}
static int pushcore_stageSpans(PushCore* core, PushCoreStageSpan* spans, uint32_t spanSize, uint32_t capacity, uint32_t* count) {
    if (!core || !spans || !count) return PUSHCORE_ERROR;
    *count = std::min<uint32_t>(capacity, uint32_t(core->spansOut.size()));
    for (uint32_t i = 0; i < *count; ++i) pmGiveAt(spans, spanSize, i, &core->spansOut[i], sizeof(PushCoreStageSpan));
    return PUSHCORE_OK;
}
static int pushcore_takeGpuTimings(PushCore* core, PushCoreGpuTiming* samples, uint32_t sampleSize, uint32_t capacity, uint32_t* count) {
    if (!core || !count) return PUSHCORE_ERROR;
    *count = 0;
    try { core->collectTimings(); } catch (...) { pushmpc::WarnCaughtOnce("GPU timing collection (feeds Auto's frame-time measurement)", "only the samples already queued are handed out"); }
    while (*count < capacity && !core->timings.empty()) { pmGiveAt(samples, sampleSize, (*count)++, &core->timings.front(), sizeof(PushCoreGpuTiming)); core->timings.pop(); }
    return PUSHCORE_OK;
}
static int pushcore_takeGuardPairs(PushCore* core, PushCoreGuardPair* pairs, uint32_t pairSize, uint32_t capacity, uint32_t* count) {
    if (!core || !pairs || !count) return PUSHCORE_ERROR;
    *count = 0;
    auto* g = core->xroute.on() ? core->xroute.guard() : core->vplOn ? core->vpl.guard() : core->graph ? core->graph->cutSource() : nullptr;
    if (!g) return PUSHCORE_OK;
    const auto seen = g->takeSeen(capacity);
    for (const auto& s : seen) { const PushCoreGuardPair x{ sizeof(PushCoreGuardPair), 0, s.time, s.light, s.change }; pmGiveAt(pairs, pairSize, (*count)++, &x, sizeof x); }
    return PUSHCORE_OK;
}
static int pushcore_account(PushCore* core, uint32_t windowMs, PushCoreAccountSum* sum, PushCoreElementCost* rows, uint32_t rowSize, uint32_t capacity, uint32_t* count) {
    if (!core || !sum || !rows || !count) return PUSHCORE_ERROR;
    namespace ms = pm::measure;
    const auto& from = core->stage;
    const int64_t now = Now100(), window = int64_t(windowMs) * 10000;
    const ms::PictureReading all = from.pictures(now, window);
    auto own = pmSized<PushCoreAccountSum>();
    own.pictures = all.busy.n; own.state = all.state; own.untimed = from.untimedPasses();
    own.busyMsP50 = all.busy.p50; own.busyMsP95 = all.busy.p95; own.spanMsP50 = all.span.p50; own.spanMsP95 = all.span.p95;
    pmGive(sum, &own, sizeof own);
    *count = 0;
    for (const ms::Side side : { ms::Side::Card, ms::Side::Processor })
        for (int e = 0; e < ms::element::Count && *count < capacity; ++e) {
            const ms::Reading r = from.read(ms::Element(e), now, window, side);
            if (!r.n) continue;
            const PushCoreElementCost x{ sizeof(PushCoreElementCost), uint32_t(e), uint32_t(side), r.n, r.p50, r.p95, r.perPicture, r.atMost ? 1u : 0u, r.state };
            pmGiveAt(rows, rowSize, (*count)++, &x, sizeof x);
        }
    return PUSHCORE_OK;
}
static int pushcore_accountNote(PushCore* core, const PushCoreAccountNote* notes, uint32_t noteSize, uint32_t count) {
    if (!core || (count && !notes) || noteSize < sizeof(uint32_t)) return PUSHCORE_ERROR;
    namespace ms = pm::measure;
    for (uint32_t i = 0; i < count; ++i) {
        PushCoreAccountNote n; pmTake(&n, sizeof n, reinterpret_cast<const char*>(notes) + size_t(i) * noteSize);
        if (n.state) core->stage.during(n.state & (ms::kLoaded | ms::kWatched), n.from100ns, n.to100ns);
        else if (n.element < uint32_t(ms::element::Count)) {
            core->stage.wall(ms::Element(n.element), ms::Side::Processor);
            core->stage.time(ms::Element(n.element), double(n.to100ns - n.from100ns) / 1e4, n.to100ns, ms::Side::Processor);
        }
    }
    return PUSHCORE_OK;
}
static const char* pushcore_lastError(PushCore* core) { return core ? core->error.c_str() : "no instance"; }
static void pushcore_close(PushCore* core) {
    if (!core) return;
    try { quickUnregister(core); } catch (...) {}   // round 12b: no full graph's open looks at it any more
    endGraph(core);
    if (--gOpenInstances == 0) {
        try { veyra::gfx::requestGpuPriority(veyra::gfx::GpuPriority::Normal); } catch (...) {}
    }
}

static int pushcore_importChainSession(const wchar_t* dataDir, PushCoreSettings* out, char* errorBuffer, uint32_t errorBufferSize) {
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
        pmGive(out, &r, sizeof r);
        return PUSHCORE_OK;
    } catch (const std::exception& e) { return report(std::string("exception: ") + e.what()); }
    catch (...) { return report("unknown exception"); }
}

const PushCoreApi* pushcore_getApi(uint32_t callerNow) {
    static const PushCoreApi api{
        .structSize = sizeof(PushCoreApi), .now = PUSHCORE_NOW, .oldest = PUSHCORE_OLDEST,
        .open = pushcore_open, .close = pushcore_close, .lastError = pushcore_lastError, .canSubmit = pushcore_canSubmit, .submit = pushcore_submit, .poll = pushcore_poll,
        .presented = pushcore_presented, .flush = pushcore_flush, .setSettings = pushcore_setSettings, .applySettings = pushcore_applySettings, .reload = pushcore_reload,
        .outputInfo = pushcore_outputInfo, .stats = pushcore_stats, .stageSpans = pushcore_stageSpans, .takeGpuTimings = pushcore_takeGpuTimings,
        .capabilities = pushcore_capabilities, .noSpeedTest = [](uint64_t, const wchar_t*, void*) -> int { return PUSHCORE_ERROR; }, .importChainSession = pushcore_importChainSession,
        .hdrCurvePresets = pushcore_hdrCurvePresets, .selfTest = pushcore_selfTest,
        .prewarm = pushcore_prewarm, .prewarmRelease = pushcore_prewarmRelease, .drain = pushcore_drain, .routeHandover = pushcore_routeHandover,
        .routeState = pushcore_routeState, .routeAdopt = pushcore_routeAdopt, .routeReset = pushcore_routeReset, .releaseVideoSr = pushcore_release_video_sr,
        .upgradeVideoSr = pushcore_upgrade_video_sr, .shareVideoSr = pushcore_video_sr_share_next_open, .swapOpen = pushcore_swap_next_open,
        .debugPhase = pushcore_debugPhase, .testOptions = pushcore_testOptions, .ending = pushcore_ending, .account = pushcore_account, .accountNote = pushcore_accountNote, .takeGuardPairs = pushcore_takeGuardPairs};
    return callerNow >= PUSHCORE_OLDEST ? &api : nullptr;
}

}  // extern "C"
