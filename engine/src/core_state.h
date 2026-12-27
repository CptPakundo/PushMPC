// core_state.h: the state of the core itself, one struct per concern: what the host asked for, what runs, what was admitted.
// A stage's own state stands in stages/<stage>_state.h, the devices and rings in core_device.h.
#pragma once
#include "../../base/env.h"   // the one environment reader
#include "engine/src/core_types.h"
#include "pushmpc/cold_groups.h"            // P71: the first groups after the GPU idled (a seek) are kept out of the costs
#include "../../logic/content/content_detect.h"   // IntervalMeter: the source frame interval from the submitted timestamps
#include "pushmpc/dlssg_route.h"   // RTX 30: Transfusion or the port, per open, from the stored per-backend record
#include "pushmpc/unlocks.h"   // T5b: off switches and self-test results of the vendor unlocks
#include "pushmpc/worker_life.h"   // GraphLosses: the upscalers this instance lost
#include "engine/src/PushCoreAnimeSr.h"    // anime upscalers (srMethod PMML) through pmml in the RTX VSR slot
#include "engine/src/own_methods.h"   // the maker's files the graph opens itself, and their notes
#include "engine/src/player_context.h"   // the way to the player's Direct3D 11 context
#include "engine/src/playback_shape.h"   // the multiplier and the colour mode that play (E-ABI values, the output HDR info)
#include "engine/src/StageCost.h"          // GPU ms per stage (PushCoreStats stage block, the "stage cost" log line)
#include "logic/auto/sizes.h"    // SrWay: the optional way to enlarge
#include "logic/auto/motion.h"   // the motion-provider rule (Decide): which optical flow serves this graph
#include "engine/src/graph_spans.h"   // when each stage of a source frame ran (PushCoreStats span block), and the timers
#include <atomic>
#include <cstdlib>
#include <deque>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
extern "C" {
#include <libavutil/frame.h>
}

namespace pushmpc::core {

// F-T1 diagnostics: the step an open, reload or close is in
struct OpenPhase {
    // ---- F-T1 diagnostics: the step a reload / close / open is in (pushcore_debugPhase; each change is logged) ----
    std::atomic<const char*> phase{ "idle" };
    std::atomic<int64_t> phaseAt{ 0 };   // Clock ticks
};

// what the host opened the core with, and PushMPC's settings
struct OpenConfig {
    // ---- configuration ----
    PushCoreStreamInfo stream{};
    std::wstring dataDir, runtimeDir;
    int cfgSr = -1, cfgFg = -1, cfgMultiplier = -1, cfgVfgQuality = -1;
    uint32_t flags = 0;
    // ABI 3: PushMPC's own settings (absent = the PushFPS chain session in dataDir)
    bool haveSettings = false;
    PushCoreSettings settings{};
    // P40: Animation Off's flash / impact test only (PUSHCORE_HELD_FLASH_ONLY): the held test and the transient queue run,
    // nothing of the route does (no arming, planner work, re-timing, source repair, sign hold, line art, held-share stats)
    bool flashOnly() const { return haveSettings && uint32_t(settings.heldFrames) == pushmpc::held::kHeldFlashOnly; }
};

// the methods that are tried and the ones that run
struct RunningMethods {
    // PushMPC 0.6: the frame generation method that is tried now (the fallback chain moves it), what runs, why
    uint32_t tryFg = PUSHCORE_FG_VFG, tryMultiplierCap = PUSHCORE_MAX_MULTIPLIER;
    uint32_t runFg = PUSHCORE_FG_NONE, runSr = PUSHCORE_SR_METHOD_RTX;
    // the upscalers that did not start or stopped in this instance (the next choice from the next build on), and what the hosts are told of it
    pmz::GraphLosses losses;
    std::atomic<uint32_t> srLost{0};
    // anime upscaler: the running one
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
    std::shared_ptr<pushmpc::AnimeSr> animeSr;
#endif

    bool xessSrOn = false;                  // XeSS SR runs in the graph built last
    uint32_t builtAnimeSr = ~0u;
    bool fgFellBack = false, cutGuardOn = false;
    uint64_t cutBase = 0;                    // cuts of graphs torn down (the guard's count restarts with each graph)
    std::atomic<uint64_t> cutsSeen{0};       // cuts the guard held so far (PushCoreStats.cutGuardCuts)
    std::atomic<bool> srPlain{false};   // route C: the graph's RTX VSR fell to the plain resize (EnhanceGraph::pushMpcSrPlain), per frame
    uint32_t implRun = 0;   // implRun: PushCoreStats.implRun (the E-ABI picks the graph is described with)
    bool srRuns = false;   // an upscaler runs: the graph describes an SR stage, or Intel VSR runs before the graph (feeds the NIS slot + st.srMethod)
    // fgNote: the fallback's; fgHeld: the settings ask for more than the method makes (pm::MostOf); lossNote: what did not start in this instance;
    // srNote: the upscalers passed over for this graph and the one that runs, and the optional way it enlarges by (srWay); PushCoreStats.fgNote = all of them
    std::string fgNote, fgHeld, lossNote, srNote;
    pm::SrWay srWay = pm::SrWay::Once;
    uint32_t family = PUSHCORE_FAMILY_UNKNOWN;
    bool nvidiaFlow = false;   // nvidiaFlowFact(...).usable() for this adapter, set once at open: the motion rule's hardware fact
};

// what was given to the graph and what it costs: admission decides from it
struct AdmissionState : pushmpc::stagecost::GroupCosts {
    // ---- FG admission (PushFPS EngineController admitFg for a file, simplified: see admit()) ----
    struct Inflight { double finishMs; uint64_t fenceValue; };
    std::deque<Inflight> inflight;          // predicted GPU finish of submitted source frames (host ms)
    // of the measured group costs pct(0.75) is the admission cost (p75; p90 kept 1.0x in 2X groups after load spikes), pct(0.5) the queue prediction
    static constexpr double kAdmitPct = 0.75;   // the admission cost's percentile (p75: the reason in the comment above)
    pushmpc::stagecost::ParkByK parkedCosts;   // CAD-4a: the costs below + stage + hand-off history per multiplier (StageCost.h)
    // the pairs given to the graph, by its source frame id, until their timing is back (only a bound: a few are under way)
    struct Given { uint64_t id = 0; int decision = 0; uint32_t gap = 1; };   // 0 full, 1 reduced, 2 none, 3 reset seed, 4 cold (P71), 5 fast model (P477), 6 another k (CAD-4a); gap: the source frames it spans (re-timed > 1)
    pm::Ring<Given, 256> given;
    const Given* givenOf(uint64_t id) { return given.find([&](const Given& g) { return g.id == id; }); }
    pushmpc::ColdGroups coldGroups;         // P71 (cold_groups.h): the groups right after a flush / reload / first frame
    uint64_t coldGroupsKept = 0;            // their timings kept out of the cost windows and the hosts' timings (per graph)
    uint64_t guardSpansLogged = 0;          // A18-F3: the cut guard's span lines (the first frames of each graph)
    Clock::time_point lastAdmitLog{};
    struct AdmitContext { bool clock = false; int32_t level = 0; double queuedMs = 0; };
    AdmitContext admitCtx;
};

// the presentation clock, the measured hand-off lead and the deadline
struct DeadlineClock {
    // the caller's stream clock (PushCoreSubmitTiming.streamNow100ns), extrapolated: the deadline rule (HeldFrames.h DeadlineLeftMs)
    bool haveClock = false; double clockStreamMs = 0; Clock::time_point clockWall{};
    bool anySent = false; double lastSentPtsMs = 0;              // the newest source frame given to the graph
    // P343 (diagnostic only, P342's late bursts): when each source frame was submitted (by pts), and the generated outputs'
    // lead on the caller's stream clock when poll hands them out (pts - stream now). The lateness itself is measured by the
    // host at its deliverer (PushMpcFilter's frames CSV), which this engine cannot see: an output whose lead is more than
    // kLateDiagDropMs under this graph's running median lead is logged (rate-limited), joinable on its source index
    std::map<int64_t, Clock::time_point> ingestWallOf;
    std::deque<double> leadHist;
    uint64_t lateDiagLines = 0, lateDiagGraphBase = 0, lateDiagSeen = 0; Clock::time_point lateDiagLast{};
    // P419 (log-only): per-phase times of one poll, one line when a poll took longer than 20 ms (+ its own timeout; at most 4/s)
    Clock::time_point p419Last{};   // the pass's compose / resolve times: Outflow::passMs (stages/outflow.h)
    static constexpr double kP419LogGapMs = 250.0;
    static constexpr double kP419SlowMs = 20.0;   // NO SOURCE yet: measure (P419's log-only choice); the filter's copy: filter.h kStallLogMs
    static constexpr double kLateDiagDropMs = 4.0;
    // P361 (HeldFrames.h DeadlineLeadMs): the measured graph hand-off -> first generated output handed out, per batch, this
    // graph only (cleared with the graph's cost windows); not cleared at the arm: the measure starts at the hand-off, so
    // the held queue does not change it, and the arm is where it is needed
    std::deque<double> handoutHist; double handoutP95 = 0; bool leadLogged = false, leadCapLogged = false;
    uint64_t deadlineFlushes = 0, deadlineGraphBase = 0; bool inDeadline = false;   // base: the count at this graph's start (round 12's per-graph line)
};

// the percentile of their cost the graph and the stages beside it are held against the budget at (its share: eabi::BudgetShare)
inline constexpr double kP95 = 0.95;
// PushCoreStats' "recent" window (pushcore_abi.h: "Recent" = the last 3 s; the shares: the last 3 s): every read of it uses this
inline constexpr auto kRecent = std::chrono::seconds(3);

// GPU ms per stage, and the D3D11 timer they are read with
struct StageTiming {
    using Window = pm::measure::Times<64>;
    Window costRepair;
    // The route's other GPU work (PushCoreStats route block, round 6): the hold compose per composed pair and the
    // held-frame / flash test per tested frame, D3D11 timestamps (gpu_timers.h), and what the source frames given to
    // the graph carried (repaired, composed) over the last 3 s, for the shares. Measured only: nothing here is estimated.
    Window costCompose, costTest;
    GpuTimer11 routeTimer, ingressTimer;   // ingress: the source's copy into the graph's slot (stagecost::Ingress)
    struct GraphMark { Clock::time_point t; bool repaired, composed; };
    std::deque<GraphMark> graphMarks;                        // per source frame given to the graph (the last 3 s)
    static constexpr uint32_t kComposeSpan = 0x100;   // a span's tag: a compose | what the pair carried; without it a test
    FrameSpans spans; std::vector<PushCoreStageSpan> spansOut;   // spansOut: the spans of the frame the last stats named
    int64_t calibratedAt = 0;   // the graph queue's clock
    // the stage block (PushCoreStats, measured only): GPU ms per stage of this stream; the test span's mid point splits the
    // held-frame test from the flash test, a compose span's class says what the pair carried (stagecost::kLine / kWhole / kMask)
    pushmpc::stagecost::Set stage;
    int64_t ownTime = 0;   // what keeping the account took on the processor since it last closed a frame (100 ns)
    bool stageLogOn = [] { const char* e = pm_env("PUSHMPC_STAGE_TIMING"); return e && std::atoi(e) == 1; }();   // the "stage cost" line every 5 s
    Clock::time_point stageLogNext{};
    // a source frame given to the graph: its mark for the shares (the last 3 s), then the route's GPU spans read back
    void routeFrame(PlayerContext& player, bool repaired, bool composed) {
        const auto now = Clock::now(), cut = now - kRecent;
        graphMarks.push_back({now, repaired, composed});
        while (!graphMarks.empty() && (graphMarks.front().t < cut || graphMarks.size() > 4096)) graphMarks.pop_front();
        namespace sc = pushmpc::stagecost;
        if (routeTimer.oldest() == kNoFrame) return;   // no hold for nothing
        routeTimer.collect(player.held(), [&](const TickSpan& s) {
            if (s.tag & kComposeSpan) { costCompose.add(s.ms(), s.seen); stage.pushCompose(s.ms(), uint8_t(s.tag), s.seen); spans.add(sc::Compose, s); return; }
            costTest.add(s.ms(), s.seen); stage.pushTest(s.ms(), s.firstMs(), s.seen);
            TickSpan test = s, flash = s;   // the mid point ends the held-frame test, the flash test follows
            if (s.mid) { test.end = flash.begin = s.mid; spans.add(sc::FlashTest, flash); }
            spans.add(sc::HeldTest, test);
        });
    }
    std::pair<float, float> routeShares() const {   // repaired, composed: share of the source frames given to the graph in the last 3 s
        const auto cut = Clock::now() - kRecent;
        uint32_t n = 0, r = 0, c = 0;
        for (const auto& m : graphMarks) if (m.t >= cut) { ++n; r += m.repaired; c += m.composed; }
        return n ? std::pair<float, float>{float(r) / float(n), float(c) / float(n)} : std::pair<float, float>{0.f, 0.f};
    }
};

// the source frame interval as measured
struct SourceInterval {
    // the source frame interval: measured from the submitted timestamps (per segment), the stream's nominal rate only until
    // 8 steps exist (a "29.97" tag on a 24p body would make the budget 33 ms instead of 42 ms)
    pushmpc::content::IntervalMeter intervalMeter;   // submit thread
    std::atomic<double> measuredIntervalMs{0.0};
};
inline double SourceIntervalMs(const OpenConfig& config, const SourceInterval& interval) {
    constexpr double kMsPerSecond = 1000.0, kFilmFps = 23.976;   // a stream without a rate counts as film
    const double m = interval.measuredIntervalMs.load(std::memory_order_relaxed);
    if (m > 1.0) return m;
    const auto& stream = config.stream;
    return stream.fpsNum > 0 && stream.fpsDen > 0 ? kMsPerSecond * double(stream.fpsDen) / double(stream.fpsNum) : kMsPerSecond / kFilmFps;
}

// the frame description handed to the graph
struct FrameInput {
    AVFrame* frame = nullptr;
    veyra::pipeline::ColorDescription color;
    bool dvP5Logged = false;
};

// counters, the stats block and the error text
struct StreamCounters {
    uint64_t sequence = 0, submittedCount = 0;
    bool haveReal = false, needReset = true;

    PushCoreStats st{};
    pm::Ring<PushCoreGpuTiming, 4096> timings; pm::measure::OpenSamples<PushCoreGpuTiming> openTimings;   // open: their frames' time accounts are not closed yet
    std::deque<double> ivsrMs, vplMs;    // Intel VSR blit GPU ms, VPL ms per source frame (wall time of its job)
    std::string description;
};

// self-tests of the community ports and the DLSS-G route of this graph
struct CommunityState {
    // DLSS-G on the community port (RTX 20 / GTX 16: unlock TuringDlssg, the only DLSS-G there; RTX 30: unlock AmpereDlssg,
    // next to Transfusion): allowed while its self-test is pending or passed; the first DLSS-G graph on the port on a new
    // adapter + driver is the self-test (portTest)
    static constexpr uint64_t kPortSelfTestFrames = 240;
    bool portGraph = false;

    // The community self-tests (the DLSS-G port and DirectML VFG / HelixSR frame generation: 240 valid generated frames;
    // HLX FSR 4: 240 frames with the FSR upscaler measured), each under the one crash guard (pmu::GuardOpen)
    struct CommunityTest { pmu::Unlock u; std::wstring key; bool active = false, recorded = false, joined = false; uint64_t count = 0, seen = 0; };
    CommunityTest portTest{pmu::Unlock::Count}, helixFgTest{pmu::Unlock::HelixFg}, hlxFsrTest{pmu::Unlock::HlxFsr4};
    bool helixFgGraph = false, hlxGraph = false;
    // P633: DirectML VFG's self-test (unlock DmlVfg): 240 valid generated frames, the same crash guard
    CommunityTest dmlVfgTest{pmu::Unlock::DmlVfg};
    bool dmlVfgGraph = false;
    // a valid generated frame counts toward each self-test whose graph runs; record(test, why) once a test reaches
    // kPortSelfTestFrames (Outflow::pass): one loop over the {graph flag, test, what ran} table
    template <class Record> void countGenerated(Record&& record) {
        static constexpr struct { bool CommunityState::* graph; CommunityTest CommunityState::* test; const char* ran; } kCounted[] = {
            {&CommunityState::helixFgGraph, &CommunityState::helixFgTest, "HelixSR frame generation ran"},
            {&CommunityState::dmlVfgGraph, &CommunityState::dmlVfgTest, "DirectML VFG ran"},
            {&CommunityState::portGraph, &CommunityState::portTest, "DLSS-G ran on the community port"}};
        for (const auto& e : kCounted)
            if (this->*e.graph && !(this->*e.test).recorded && ++(this->*e.test).count == kPortSelfTestFrames)
                record(this->*e.test, std::format("{}: {} valid generated frames", e.ran, kPortSelfTestFrames));
    }

    // RTX 30: which DLSS-G backend runs (pmu::ChooseDlssgRoute), its per-backend record (runs, fails, crashes, GPU ms per
    // generated frame at 4K), and the crash guard of the backend whose graph runs. One backend per process (gDlssgLatch).
    pmu::DlssgRoute routeGraph = pmu::DlssgRoute::None;   // the backend of the current graph (RTX 30 DLSS-G only)
    pmu::DlssgRoute routeForce = pmu::DlssgRoute::None;   // this build attempt: the other backend after a failed start
    uint32_t routeTried = 0;                              // bit 1 << route: backends that failed to start in this open
    bool routeCrashesChecked = false;
    std::vector<double> routeSamples;                     // fgBatchMs / (M - 1) at 4K, full-batch frames of this graph
};

// what the running graph was built with, and what failed before it
struct BuiltGraph {
    pm::motion::Plan motionPlan;   // the motion rule's answer for the graph being built (buildFromPushMpc)
    veyra::engine::FailedBackend lastFailed = veyra::engine::FailedBackend::None;
    OwnMethods own;   // of this graph
    pmu::DlssgRoute lastRouteFailed = pmu::DlssgRoute::None;   // RTX 30: the backend whose start just failed
    uint32_t builtFg = ~0u, builtSr = ~0u, builtTier = ~0u; bool builtGuard = true, builtSubtitles = false, builtHeld = false, builtHud = false; int32_t builtAnimMode = 0; uint32_t builtHoldFlags = 0, builtImpl = 0; bool builtAreas = false;
    bool builtIntelSr = false, settingsProbe = false; uint32_t builtIntelTarget = 0, builtIntelMult = 0;   // Intel VSR / VPL rebuild test; probe = no stage side effects
};

// the drain at the end of a stream
struct DrainState {
    // ---- the drain before a reload (pushcore_drain; HeldFrames.h DrainGate) ----
    pushmpc::held::DrainGate drainGate;
    Clock::time_point drainStart{};
    uint64_t drainFrom = 0;
};

// the settings the graph runs with
struct LoadedState {
    veyra::engine::EnhancementSettings loadedSettings;
    std::optional<veyra::engine::ChainRuntimeOrder> loadedOrder;
    uint64_t liveTimingsUpTo = 0;   // graph source frame ids up to here ran before the last live multiplier change
    std::string descMult;   // the multiplier part of the description (multText at the build, then at each live change)
    bool gpuOnlyInput = false;   // set during a PUSHCORE_FLAG_WARMUP_GPU_ONLY warm-up
};

}  // namespace pushmpc::core
