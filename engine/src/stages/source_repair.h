// source_repair.h: the source repair in the form stage.h asks for: the held parts of a source frame get the span stream's picture between their two drawings,
// in the frame's ingress slot, before the graph takes it (HeldFrames.h PlanRepairs makes the plans: planner.h). Its passes stand in source_repair.cpp, the
// generators it draws the pictures with in span_streams.cpp. It is given what it reads and one call for a plan, never the core.
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include "engine/src/core_state.h"
#include "engine/src/gpu_timers.h"
#include "engine/src/gpu_work.h"
#include "engine/src/stages/frame_keys.h"
#include "engine/src/stages/held_state.h"
#include "engine/src/stages/hold_compose.h"
#include "engine/src/stages/planner.h"
#include "engine/src/stages/stage.h"
#include "logic/auto/caps.h"   // AmdRuntimes: the GPU family table
#include "engine/src/PushCoreRegion.h"   // per-region re-timing: source repair (held parts between their drawings)
#include "engine/src/PushCoreSpanGuard.h"   // ... and the hold on cuts of its span streams
#include "logic/picture/HeldQueue.h"   // round 7: the source repair's steps (the cascade's future ends, then the frame itself)
#include "veyra/pipeline/VfgBackend.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include "veyra/pushflow/PushFlowBackend.h"
#include "veyra/gfx/AmfFrcBackend.h"
#include "veyra/gfx/FsrFgPresenter.h"   // VEYRA_FSR_PAIR_API: the anime FSR pair hunks of the engine patch named in scripts/engine-pin.json
#include <atomic>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <thread>
#include <tuple>
#include <utility>

namespace pushmpc::core {

class HeldPump;   // the frames that wait (held_pump.h)

class SourceRepairStage {
public:
    static constexpr stagecost::Stage kStage = stagecost::Repair;
    // what the repair reads; all of it lives as long as the stage
    struct Reads {
        const OpenConfig* config = nullptr; const SourceInterval* interval = nullptr; const IngressRing* slots = nullptr;
        HeldRoute* route = nullptr; HeldPump* queue = nullptr;         // the drawn evidence (a planned frame adds its own); the frames that wait
        HoldComposeStage* hold = nullptr; const std::atomic<bool>* drawnNow = nullptr;   // the animation mode; it is told each whole lay-in (laidWhole)
        const FramePlanner* planner = nullptr; StageTiming* timing = nullptr; pushmpc::stagecost::GroupCosts::Window* costFull = nullptr;
        std::function<bool(uint64_t, PlanResult&)> takePlan;           // a frame's plan through the held route's still gate, asked when its turn comes
        const RunningMethods* running = nullptr;                        // the GPU family (AMD FRC runs on AMD's runtimes)
    };
    // what the graph being opened asks for
    struct Ask { bool wanted = false, vfgStream = false; uint32_t vfgQuality = 0, graphMultiplier = 1; bool noBudget = false, lineArt = false; };
    void reads(GpuWork& gpu, Reads on) { gpu_ = &gpu; on_ = std::move(on); }
    bool open(Device11& device);   // its shaders; false = not available here (why())
    bool ready() const { return repairPass.ready(); }
    const std::string& why() const { return repairPass.why(); }
    bool start(const Ask& ask);    // for one graph, after open: a span stream and its textures; true = it runs (every frame needs a plan)
    bool runs() const { return spanVfgOk && repairPass.ready(); }
    void logClose(uint64_t repeats);   // the close line of one graph; repeats: the phase-locked repeats the held test found
    void close();                  // the span streams of one graph
    // the full cascade (research P8); PUSHMPC_REPAIR_CASCADE=0 turns it off (the queue then still looks 6 ahead)
    static bool cascadeOn() { const char* e = pm_env("PUSHMPC_REPAIR_CASCADE"); return !(e && std::atoi(e) == 0); }
    static bool repairEnvOff() { const char* e = pm_env("PUSHMPC_REGION_REPAIR"); return e && std::atoi(e) == 0; }
    // a midpoint span stream can start: AMD FRC on an AMD GPU with the AMF runtime, else FSR 3.1's pair call
    static bool midStreamPossible(uint32_t family) {
        if (pm::AmdRuntimes(family) && veyra::gfx::AmfFrcBackend::runtimeInstalled()) return true;
#ifdef VEYRA_FSR_PAIR_API
        return true;
#else
        return false;
#endif
    }
    void lowSpanEager(bool quickGateArmed);   // with the open: see lowEager

    // the frames: every tested frame's slot; a frame taken for the graph while its repair runs
    void ingested(uint64_t seq, uint32_t slot) { keys.ingested(seq, slot, IngressRing::kIngressSlots); }
    void begin(Pending p, const ReadyGraph& r) { repJob.active = true; repJob.p = std::move(p); repJob.r = r; repairStart(); }
    int repairAdvance(bool& done);   // runs the steps; done = every step's lay-in issued (the frame may go to the graph; always within this call)
    bool busy() const { return repJob.active; }
    const Pending& frame() const { return repJob.p; }
    std::pair<Pending, ReadyGraph> take() { std::pair<Pending, ReadyGraph> out{ std::move(repJob.p), repJob.r }; repJob = {}; return out; }
    bool isAhead(uint64_t seq) const { return keys.repairedAhead.count(seq) != 0; }       // repaired already, as a future end
    bool takeRepaired(uint64_t seq) { return repairedSeq.erase(seq) != 0; }          // once, when the frame goes to the graph
    double takePendingMs() { return std::exchange(pendingRepairMs, 0.0); }           // the repair queued ahead of the next frame's graph work
    void drop() { repJob = {}; repSeq.Reset(); layIn = {}; }                         // the queue is emptied: no frame under repair
    SpanKeys& seekKeys() { return keys; }                                            // what StartOver (frame_keys.h) forgets with the queue
    void warmed() { repairedSeq.clear(); pendingRepairMs = 0; }                      // the warm-up's frames are not the stream's

    void collectRepairTimes();
    uint64_t oldest() const { return repairTimer.oldest(); }
    uint64_t frames() const { return repairedFrames; }
    uint64_t parts() const { return repairedParts; }

private:
    void repairStart();
    int repairWith(Pending& p, PlanResult& plan, bool own);
    int issueLayIn();
    static bool repairDetailOff() { const char* e = pm_env("PUSHMPC_REPAIR_DETAIL"); return e && std::atoi(e) == 0; }
    // the span streams (span_streams.cpp)
    bool lowReady() const { return spanLowState.load(std::memory_order_acquire) == 2 && !spanLowInit.joinable(); }
    void lowSpanRelease(const char* why);
    void lowSpanPoll();
    void layInPathLog();
    ID3D12GraphicsCommandList* regionBegin();
    bool regionSubmit();
    void regionEndTiming();
    bool midpoint(ID3D12Resource* x, uint64_t xKey, ID3D12Resource* y, uint64_t yKey, RgbSlot& out, uint64_t ready11);
    void shutdownMid();
    RgbSlot* rgbOf(uint64_t seq);

    GpuWork* gpu_ = nullptr;
    Reads on_;
    bool noBudget = false;   // TEST ONLY (round 17): every span admitted (deterministic arms)
    // ---- the generators of the span streams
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
    enum { kLowFailed = 3 };
    std::atomic<int> spanLowState{0};                          // 0 none, 1 being made, 2 ready, 3 failed (not again in this graph)
    std::atomic<double> spanLowLoadMs{0.0};
    pushmpc::held::LowSpanPolicy lowPolicy;
    uint32_t spanQuality = 0, spanW = 0, spanH = 0; DXGI_FORMAT spanFmt = DXGI_FORMAT_UNKNOWN;
    int lowParity = 0;
    uint64_t lowMade = 0, lowReleased = 0, lowParts = 0; bool lowMemLogged = false, lowLazyLogged = false;
    // Round 12b (HeldFrames.h LowSpanPolicy::WantEager, EagerLowWanted): the Low stream made in the full graph's open,
    // right after its main span stream and before its first frame, when the quick-start graph's gate (the evidence the
    // handover carries) found held drawings: then this graph arms from its first frame, and the lazy make above landed
    // 0.65-1.0 s after that arm, inside drops while the host's output queue was down to 1 (first arms, windows 4-10). The
    // open runs while the quick graph still plays. Made here on the open's thread (the lazy make's worker is for the
    // submit thread, which must never wait); the lazy make stays for every other case, and the idle release applies.
    uint64_t lowEager = 0;
    // ---- RGB copies, the midpoint and the span stream's line pass
    pushmpc::RegionRepair repairPass;
    std::vector<RgbSlot> rgbSlots;                             // the RGB copies (which frame and version each holds: keys.rgb)
    SpanKeys keys;                                             // every frame key above and below: a seek forgets them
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
    // ---- thresholds, command lists and timestamp queries
    ComPtr<ID3D11Texture2D> repairOut;                         // NV12 / P010 with plane UAVs
    int pairParity = 0;   // with keys.pairA, keys.pairB: what the span stream holds now
    pushmpc::SpanGuard spanGuard;                              // the hold on cuts, for every span stream
    ComPtr<ID3D12CommandAllocator> regionAlloc[8];
    uint64_t regionAllocValue[8]{};
    ComPtr<ID3D12GraphicsCommandList> regionList;
    uint32_t regionListNext = 0, regionCurAlloc = 0;
    uint64_t repairedFrames = 0, repairedParts = 0, repairedWholly = 0, repairSubstitutions = 0, repairShifted = 0, repairCarved = 0;
    uint64_t partlyKept = 0;   // round 18: partly held frames the repair left as they are (LayInAllowed), for the close line
    uint64_t partsKept = 0;    // round 18: per-cell parts of wholly held frames left as they are (LayInPart)
    uint64_t repairWhy[10]{};  // spans / frames not repaired: gate (no animation evidence), budget (graph over it), no part, no RGB copy, capture, generate, copy, composite; 8: budget (one new span per frame); 9: redrawn (held as drawn, round 16)
    enum { kWhyCapture = 4, kWhyGenerate = 5, kWhyCopy = 6, kWhyRedrawn = 9 };   // the steps of a span stream among them
    // the repair's GPU time: D3D12 timestamps around its span-stream work, per repaired frame (16 in flight)
    GpuTimer12 repairTimer; uint32_t repairSpanNext = 0; int repairSpan = -1;   // the open span's slot
    uint64_t repairOf = 0;     // the source frame under repair
    uint64_t gateWhy[4] = {};   // round 17: repair gate decisions by reason (RepairGate), for the close line
    // ---- the frames, jobs and lay-ins under way
    std::set<uint64_t> repairedSeq;                          // repaired source frames not given to the graph yet
    double pendingRepairMs = 0;   // the repair queued for the frame that goes to the graph next (admission's queue prediction)
    std::vector<uint8_t> routes;                               // repairWith: the route (SpanRoute) of each kept part
    uint64_t cascadeEnds = 0, cascadeMissed = 0;               // future ends repaired first / without a plan in time
    // The repair of the frame taken for the graph (round 7's structure, HeldQueue.h RepairSequence): the frame (repJob: out of the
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
};
static_assert(Stage<SourceRepairStage>);

struct RepairState {
    SourceRepairStage repair;
};

}  // namespace pushmpc::core
