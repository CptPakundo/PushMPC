// core_state.h: the state of the core itself, one struct per concern: what the host asked for, what runs, what was admitted.
// A stage's own state stands in stages/<stage>_state.h, the devices and rings in core_device.h.
#pragma once
#include "engine/src/core_types.h"
#include "pushmpc/cold_groups.h"            // P71: the first groups after the GPU idled (a seek) are kept out of the costs
#include "pushmpc/src/PushCoreAnimeSr.h"    // anime upscalers (srMethod PMML) through pmml in the RTX VSR slot
#include "pushmpc/src/PushCoreEabi.h"       // E-ABI: the extMask block -> engine values (eabi_settings.h, also checked in auto_test)
#include "pushmpc/src/PushCoreHdrOut.h"     // PASS-5: the curve record in force + the published output HDR info (one lock)
#include "pushmpc/src/StageCost.h"          // GPU ms per stage (PushCoreStats stage block, the "stage cost" log line)
#include <atomic>
#include <deque>
#include <map>
#include <string>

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
};

// the methods that are tried and the ones that run
struct RunningMethods {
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
    std::atomic<bool> srPlain{false};   // route C: the graph's RTX VSR fell to the plain resize (EnhanceGraph::pushMpcSrPlain), per frame
    uint32_t implRun = 0;   // implRun: PushCoreStats.implRun (the E-ABI picks the graph is described with)
    bool srRuns = false;   // an upscaler runs: the graph describes an SR stage, or Intel VSR runs before the graph (feeds the NIS slot + st.srMethod)
    std::string fgNote;
    uint32_t family = PUSHCORE_FAMILY_UNKNOWN;
    bool nvidiaFlow = false;   // nvidiaFlowFact(...).usable() for this adapter, set once at open: the motion rule's hardware fact
};

// the multiplier and the colour mode that play
struct PlaybackShape {
    uint32_t multiplier = 1;              // outputs per source frame (what the renderer paces by)
    uint32_t graphMultiplier = 1;         // the graph's built multiplier (> multiplier only with held-frame re-timing)
    uint32_t retimeK = 0;                 // buildFromPushMpc: multiplier when the graph is built larger for re-timing
    pushmpc::eabi::Resolved eabi;         // buildFromPushMpc: the E-ABI values of this graph (mask 0 = none applied)
    bool fg = false;
    bool hdrIn = false, hdrOut = false;
    pushmpc::hdrout::State hdrInfo;   // HDRC-2 curve record (Batch::curve stamps its k) + PASS-4 output HDR info: PushCoreHdrOut.h
};

// what was given to the graph and what it costs: admission decides from it
struct AdmissionState {
    // ---- FG admission (PushFPS EngineController admitFg for a file, simplified: see admit()) ----
    struct Inflight { double finishMs; uint64_t fenceValue; };
    std::deque<Inflight> inflight;          // predicted GPU finish of submitted source frames (host ms)
    // measured GPU ms (StageCost.h Window: the last 20 s, at most 64 samples, never aged below `keep`); pct(0.75) is the
    // admission cost (p75; p90 kept 1.0x in 2X groups after load spikes), pct(0.5) the queue prediction
    static constexpr double kAdmitPct = 0.75;   // the admission cost's percentile (p75: the reason in the comment above)
    pushmpc::stagecost::Window costFull{.cap = 64, .keep = 8}, costReduced{.cap = 64, .keep = 4};   // graph span (full/reduced groups)
    pushmpc::stagecost::Window costFirst{.cap = 64, .keep = 8}, costFirstBatch{.cap = 64, .keep = 8};   // FG1, FG batch
    pushmpc::stagecost::Window costFast{.cap = 64, .keep = 8};   // P477: graph span of fast-model pairs (code 5), never in costFull
    pushmpc::stagecost::ParkByK parkedCosts;   // CAD-4a: the costs below + stage + hand-off history per multiplier (StageCost.h)
    std::map<uint64_t, int> decisionOf;     // graph source frame id -> 0 full, 1 reduced, 2 none, 3 reset seed, 4 cold (P71), 5 fast model (P477), 6 another k (CAD-4a)
    pushmpc::ColdGroups coldGroups;         // P71 (cold_groups.h): the groups right after a flush / reload / first frame
    uint64_t coldGroupsKept = 0;            // their timings kept out of the cost windows and the hosts' timings (per graph)
    std::map<uint64_t, uint32_t> gapOf;     // graph source frame id -> source frames its pair spans (re-timed > 1)
    Clock::time_point lastAdmitLog{};
    struct AdmitContext { bool clock = false; int32_t level = 0; double queuedMs = 0; };
    AdmitContext admitCtx;
};

}  // namespace pushmpc::core
