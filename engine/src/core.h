// core.h: struct PushCore, the core instance behind the C ABI (pushcore_abi.h): its state (the base list, core_state.h
// and the stage state headers) and one declaration per member. Internal to pushcore.dll; the members are defined in
// PushCoreGpu.cpp (ingress, submit, live state), core_graph.cpp, core_lifecycle.cpp, core_egress.cpp, core_account.cpp,
// stages/grain_hold.cpp and stages/held_route.cpp; the C ABI in core_exports.cpp; the shared helpers in core_util.h.
#pragma once
#include "engine/src/core_device.h"
#include "engine/src/core_state.h"
#include "engine/src/gpu_caps.h"   // the GPU capability unit: pushcore_capabilities and the unlock rules the open reads
#include "engine/src/gpu_work.h"
#include "engine/src/graph_turn.h"
#include "engine/src/stages/cut_guard.h"
#include "engine/src/stages/deband.h"
#include "engine/src/stages/grain.h"
#include "engine/src/stages/grain_hold_state.h"
#include "engine/src/stages/held_reads.h"
#include "engine/src/stages/held_state.h"
#include "engine/src/stages/hold_compose.h"
#include "engine/src/stages/intel_state.h"
#include "engine/src/stages/overlay_state.h"
#include "engine/src/stages/planner.h"
#include "engine/src/stages/quick_vsr_state.h"
#include "engine/src/stages/held_pump.h"   // the held queue and its pump into the graph
#include "engine/src/stages/route_feed.h"
#include "engine/src/stages/source_repair.h"
#include "engine/src/stages/xefg_route.h"   // the XeFG route behind the graph (owns its state: XefgState)
#include "engine/src/stages/egress.h"   // the one handout, the copy + curve rings, the host's leases (owns its state: EgressRings)
#include "engine/src/stages/outflow.h"   // the finished batches and the poll's pass over them into the egress (owns them)
#include "engine/src/warm_state.h"   // the process warm state: graph lock, NGX core cache, VideoSuperRes pool, fast start
#include "engine/modules/amd/upscaler.h"   // who runs in the graph's FSR slot: AMD's FSR, XeSS SR or HLX FSR 4
#include "VfgFastModel.h"          // P477/P583: the per-pair VFG fast model rules (on by default)
#include "../../base/utf8.h"   // the one UTF-8 conversion (D20)
#include "../../logic/auto/caps.h"   // the GPU family table: the one place vendor ids are read (FamilyOf)
#include "../../logic/settings/core_intake.h"   // the core's settings intake (eabi::Intake, copySettings)
#include "CaughtOnce.h"             // an exception a caller survives: logged once per site and text, safe value kept
#include "d3d11_built.h"                   // generated (shaders/d3d11.cmake): every core D3D11 pass's shaders as bytecode
namespace sh = pushmpc::shaders::built;
#include "PushCoreDlssgPort.h"          // DLSS-G on RTX 20 / GTX 16 / RTX 30 through the community port (sdli1995/dlssg_for_sm86)
#include "PushCoreHelix.h"              // HelixSR (community): its frame generation and HLX FSR 4, fetched by Setup
#include "veyra/ngx/FgCompatibilitySession.h"   // processHealthy: Transfusion's in-process patches rolled back cleanly
#include "veyra/pipeline/VfxSrBackend.h"     // runtimeAvailable: the VFX VideoSuperRes files (high bitrate / streaming)
#include "pushmpc/dmlvfg_caps.h"
#include "engine/src/start_rule.h"         // what a failed start takes out of the next one
#include "veyra/pipeline/ResolutionPlan.h"   // srStageExtents: Intel VSR's output size = PushFPS's SR size rule
#include "veyra/pipeline/AmdHipPreflight.h"
#include "veyra/gfx/RifeDmlBackend.h"     // fg.method veyra.rife (E-ABI EXT_IMPL_PICK)
#include "PushCoreSelfTest.h"
#include <cstddef>
#include <cstdio>
#include <cwctype>

#include "veyra/engine/GraphDescription.h"   // StageRequest, describeStages
#include "veyra/engine/EffectChain.h"
#include "veyra/engine/PresetLibrary.h"      // ChainSessionStore
#include "veyra/engine/HdrOutputTuning.h"    // HDR metadata hint (VideoPresenter::applyHdrMetadata)
#include "veyra/pipeline/FramePacket.h"
#include "veyra/gfx/GpuSchedulingPriority.h"
#include "veyra/ngx/FgCompatibilitySession.h"
#include "veyra/diagnostics/FrameMetrics.h"
#include "veyra/RuntimePaths.h"
#include "veyra/Log.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <cstring>
#include <filesystem>
#include <format>

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/pixfmt.h>
}

using namespace pushmpc::core;
#include "engine/src/core_util.h"   // the helpers and process latches the units share

// The core's state is its base list (explicit structs, core_types.h); the order is the order it is made in and, backwards, destroyed in.
struct PushCore : OpenPhase, OpenConfig, RunningMethods, OverlayState, InteropBridge, IntelState, ZludaState, GpuWork,
                  GraphState, PlaybackShape, AdmissionState, SourceCopies, IngressRing, DebandState,
                  GrainHoldState, GrainState, QuickVsrState, HeldRoute, HeldPumpState, TransientState, DeadlineClock, RepairState,
                  PlannerState, HoldState, StageTiming, SourceInterval,
                  FrameInput, OutflowUnit, EgressUnit, XefgRouteState, StreamCounters, CommunityState, BuiltGraph,
                  DrainState, HeldReadsState, PumpLedger, RouteFeedState, LoadedState, HeldPump::Calls, XefgRoute::Calls, Egress::Calls,
                  Outflow::Calls {
    // defined in PushCoreGpu.cpp
    void setPhase(const char* p);
    double phaseMs() const;
    // the graph lock (warm_state.h) with the waiting and holding steps marked, and this instance recorded as the holder; false (error says why): whoever has it stands (graph_turn.h)
    struct GraphHold {
        PushCore* core;
        std::unique_lock<std::timed_mutex> lk;
        GraphHold(PushCore* c, const char* waiting, const char* held) : core(c), lk(warm::graphLock, std::defer_lock) {
            c->player.waits(waiting);
            c->setPhase(waiting);
            std::string where; double ms = 0;
            const auto stands = [&] {
                std::lock_guard<std::mutex> h(gGraphHolderLock);
                if (gGraphHolder) where = gGraphHolder->phase.load();
                return ms = gGraphHolder ? gGraphHolder->phaseMs() : 0.0;
            };
            if (!TakeTurn(lk, stands)) { (void)c->fail(std::format("another graph of this player has stood for {:.0f} s in: {}", ms / 1000, where)); return; }
            { std::lock_guard<std::mutex> h(gGraphHolderLock); gGraphHolder = c; }
            c->setPhase(held);
        }
        explicit operator bool() const { return lk.owns_lock(); }
        ~GraphHold() { std::lock_guard<std::mutex> h(gGraphHolderLock); if (gGraphHolder == core) gGraphHolder = nullptr; }   // before lk unlocks
        // a fault ran past that end: the lock goes back by hand. One thread calls an instance, so where c is the holder this thread has the lock
        static void raised(PushCore* c) {
            { std::lock_guard<std::mutex> h(gGraphHolderLock); if (!c || gGraphHolder != c) return; gGraphHolder = nullptr; }
            warm::graphLock.unlock();
        }
    };
    bool hdrSource() const;
    bool ensureBridge(std::string& why);
    // defined in grain_hold.cpp
    void gmHeldDrop(const char* why);
    int gmQOut(bool merged, uint64_t copyValue);
    bool gmHeldHandOn(const char* why, bool dropIfBusy);
    bool gmDebandHeld(const PlayerContext::Held& c);
    bool gmDebandOut(uint64_t& copyValue);
    void gmShownToSlot(const PlayerContext::Held& c);
    bool gmMergeHeldNow(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool& merged, uint64_t& cv);
    int gmHeldOut(bool merged, uint64_t copyValue, Clock::time_point t0);
    // defined in PushCoreGpu.cpp
    void setupQuickVsr();
    bool fastLive() const;
    bool repeatOf(bool compared, const pushmpc::held::DiffStats& d) override;
    Reads routeReads() const;
    bool heldRoute() const;
    void lateDiag(uint64_t sourceIndex, double toGraphMs, Clock::time_point handoff, uint32_t subframe, int64_t pts100ns);
    double releaseMarginMs() const;
    void noteHandout(Clock::time_point handoff);
    double handoutPct95() const;
    void clearHandout();
    double deadlineLeadMs();
    bool pastDeadline(double aheadMs = 0.0);
    double deadlineLeftMs(double headPtsMs, double aheadMs = 0.0);   // with a clock only: until the next source frame has to go to the graph (<= 0: past it)
    bool pumpFinal();
    void deadlineSnapshot();
    size_t queuedFrames() const;
    bool slotQueued(uint32_t slot) const;
    void clearHeldQueues();
    void stageLog(const char* why);
    bool repairMode() const;
    bool repairOn() const;
    bool repairPlanned() const;
    bool vfgSpanStream() const;
    double sourceIntervalMs() const;
    int toGraph(const Pending& p, const ReadyGraph& r) override;
    bool deadlineDue(bool ahead) override;
    bool graphSlotFree() const override;
    bool drainOn() const override;
    size_t grainHeld() const override;
    int xefgHandOut(PushCoreFrame* frames, uint32_t& count, const PushCoreFrame& f, uint32_t slot, const Finish& finish,
                    ID3D12Resource* src) override;
    int xefgFlush(PushCoreFrame* frames) override;
    uint32_t xefgRoom() const override;
    void xefgDropped() override;
    void egressReleased(const Lease& l, bool drawn) override;
    void egressCurveOff() override;
    uint64_t egressCuts() const override;
    pm::grain::Back egressGrain(int64_t film) override;
    int outflowCompose(Batch& b, bool& ready) override;
    void outflowSelfTest(CommunityTest& t, const std::string& why) override;
    void outflowGenerated(const Batch& b, const PushCoreFrame& o, bool first) override;
    template <class Pass> void describeOff(const char* name, const Pass& p) { if (!p.ready() && !p.why().empty()) description += std::format("; {} off: {}", name, p.why()); }
    bool buildFromPushMpc(veyra::engine::EnhancementSettings& s, std::optional<veyra::engine::ChainRuntimeOrder>& order);
    bool loadSettings(veyra::engine::EnhancementSettings& s, std::optional<veyra::engine::ChainRuntimeOrder>& order);
    // defined in core_graph.cpp
    int openDevices(ID3D11Device* device);
    LUID adapterLuid() const;
    pmu::Unlock portUnlock() const;
    bool portDlssgAllowed() const;
    std::wstring adapterKey() const;
    std::wstring portKey() const;
    std::wstring routeKey(pmu::DlssgRoute r) const;
    bool dmlVfgAllowed() const;
    bool communityAllowed(pmu::Unlock u, bool files) const;
    bool helixFgAllowed() const;
    bool testBegin(CommunityTest& t, const std::wstring& key);
    void testRecord(CommunityTest& t, bool pass, const std::string& why);
    void testEnd(CommunityTest& t);
    bool transfusionUsable() const;
    pmu::DlssgRouteChoice chooseRoute(bool wantLite);
    pmu::DlssgRoute otherRouteAfterFailure(pmu::DlssgRoute failed) const;
    void routeFailed(const std::string& why);
    void dlssgFailed(const std::string& why);
    void routeGraphEnded();
    std::vector<std::pair<uint32_t, uint32_t>> fallbackChain(uint32_t& asked) const;
 static uint32_t implOf(const PushCoreSettings& s);
    static bool areasAsked(const PushCoreSettings& s) { return (s.extMask & PUSHCORE_EXT_AREAS) != 0; }   // the areas left alone: this bit builds another graph, the boxes are live
    int buildGraph();
    int buildGraphOnce();
    std::vector<OwnMethod> ownMethods(bool anime, bool zluda) const;
    bool runsOwn(veyra::engine::FailedBackend piece) const;
    void preferSystemD3dCompiler();
    void resolveHdrHint();
    // defined in PushCoreGpu.cpp
    bool canSubmit();
    bool ensureIngress(ID3D11Texture2D* src);
    veyra::pipeline::EnhanceGraph::FgDecision admit(const veyra::pipeline::FrameBatch& batch, bool warmingHistory);
    void frameArrived(uint64_t seq, int64_t at); void collectSpans(int64_t began);   // these three: defined in core_account.cpp
    void handOut(const PushCoreGpuTiming& t);
    void collectTimings();
    int busyAt(int site, int64_t pts);
    int submit(ID3D11Texture2D* src, uint32_t slice, int64_t pts, uint32_t submitFlags, const PushCoreSubmitTiming* timing = nullptr);
    // defined in held_route.cpp
    void sourceCopies();
    void keepSource(const PlayerContext::Held& c, ID3D11Texture2D* src, UINT sub, uint64_t seq);
    ID3D11Texture2D* testTex(uint64_t seq, int slot);
    int drain(bool on);
    // defined in PushCoreGpu.cpp
    int processFrame(uint32_t slotIndex, uint64_t copyValue, int64_t pts, uint32_t submitFlags, const PushCoreSubmitTiming* timing,
                     uint32_t perCall, uint32_t gap, uint32_t askedK, uint64_t sourceIndex, Clock::time_point t0);
    // defined in core_lifecycle.cpp
    void initHold();
    bool planReady(uint64_t seq, bool final, bool deadline = false) override;
    void startPlanner(bool repairs);
    // defined in core_egress.cpp
    void outflowVplFailed(const std::string& why) override;
    void dropQueued();
    int flush();
    int poll(PushCoreFrame* frames, uint32_t capacity, uint32_t* countOut, uint32_t timeoutMs);
    uint64_t pendingOut() const;
    // defined in core_lifecycle.inl
    void teardownGraph();
    int applySettingsLive();
    bool liveMultiplierOk(uint32_t k) const;
    void setLiveMultiplier(uint32_t k);
    std::string multText() const;
    int reload();
    void warmUp();
    bool close();   // false: its turn did not come (GraphHold), and everything of it stays where it is, for good
    // defined in PushCoreGpu.cpp
};
