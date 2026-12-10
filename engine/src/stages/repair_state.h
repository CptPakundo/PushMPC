// repair_state.h: the state of the source repair: its span streams, its planner thread and the frames under way
#pragma once
#include "engine/src/core_types.h"
#include "pushmpc/src/PushCoreRegion.h"   // per-region re-timing: source repair (held parts between their drawings)
#include "pushmpc/src/PushCoreSpanGuard.h"   // ... and the hold on cuts of its span streams
#include "pushmpc/src/RepairSequence.h"   // round 7: the source repair's steps (the cascade's future ends, then the frame itself)
#include "veyra/pipeline/VfgBackend.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include "veyra/pushflow/PushFlowBackend.h"
#include "veyra/gfx/AmfFrcBackend.h"
#include "veyra/gfx/FsrFgPresenter.h"   // VEYRA_FSR_PAIR_API: the anime FSR pair hunks of the engine patch named in scripts/engine-pin.json
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>

namespace pushmpc::core {

// source repair: the generators of its span streams
struct SpanStreams {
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
    // Round 12b (HeldFrames.h LowSpanPolicy::WantEager, EagerLowWanted): the Low stream made in the full graph's open,
    // right after its main span stream and before its first frame, when the quick-start graph's gate (the evidence the
    // handover carries) found held drawings: then this graph arms from its first frame, and the lazy make above landed
    // 0.65-1.0 s after that arm, inside drops while the host's output queue was down to 1 (first arms, windows 4-10). The
    // open runs while the quick graph still plays. Made here on the open's thread (the lazy make's worker is for the
    // submit thread, which must never wait); the lazy make stays for every other case, and the idle release applies.
    uint64_t lowEager = 0;
};

// source repair: cells, regions and the cadence evidence per frame
struct RegionState {
    pushmpc::RegionRepair repairPass;
    std::map<uint64_t, pushmpc::held::CellGrid> gridOf;
    std::map<uint64_t, pushmpc::held::RegionFrame> regionOf;   // seq -> its change against seq - 1
    std::map<uint64_t, uint32_t> slotOf;                       // seq -> ingress slot (while it is alive)
    std::map<uint64_t, bool> whollyHeld;                       // seq -> the whole frame repeats the one before (strict test, or a phase-locked repeat)
    std::set<uint64_t> repeatSeq;                              // planner thread: the phase-locked repeats among them (round 16)
    uint64_t repeatMovers = 0;                                 // planner thread: repeats with a mover of their own, planned per cell (round 16)
    pushmpc::held::NoiseFloor noiseFloor;                      // the clip's cell noise: the change threshold follows it
    static constexpr uint32_t kEvidencePairs = 240;            // the pairs the evidence looks back over
    pushmpc::held::CadenceEvidence evidence{kEvidencePairs};              // the live-action gate for partly held frames
    pushmpc::held::CadenceEvidence partialEvidence{kEvidencePairs};       // round 17: exact partial holds only (DrawnEvidence)
};

// source repair: RGB copies, the midpoint and the span stream's line pass
struct MidpointState {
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
};

// the planner thread: its queue and the plans it made
struct PlannerState {
    // ---- the planner thread: classification (CompareRegions) and PlanRepairs off the submit thread (3-4 + 2-9 ms per
    // source frame, measured offline). It owns gridOf, regionOf, whollyHeld, noiseFloor and cadenceHist; the submit thread
    // queues jobs and takes finished plans. A seek bumps planEpoch: the thread then starts over.
    // repeat (round 16): a phase-locked repeat (HeldFrames.h RepeatCadence): wholly held for the plan, no evidence of drawings
    // drawn (round 19): the submit thread's drawn-animation evidence (holdAnimNow) when it queued the frame: the planner reads
    // it from the job, not from the live flag (which the submit thread has moved on by then, by a number of frames that
    // depends on timing)
    struct PlanJob { uint64_t seq = 0, epoch = 0; bool plan = false, wholly = false, repeat = false, drawn = false; int64_t pts = INT64_MIN; pushmpc::held::CellGrid grid; };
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
};

// source repair: thresholds, command lists and timestamp queries
struct RepairPassState {
    std::atomic<float> planThr{pushmpc::held::kCellChangeCodes}, planNoise{0.f};
    ComPtr<ID3D11Texture2D> repairOut;                         // NV12 / P010 with plane UAVs
    uint64_t pairA = UINT64_MAX, pairB = UINT64_MAX; int pairParity = 0;   // what the span stream holds now
    pushmpc::SpanGuard spanGuard;                              // the hold on cuts, for every span stream
    ComPtr<ID3D12CommandAllocator> regionAlloc[8];
    uint64_t regionAllocValue[8]{};
    ComPtr<ID3D12GraphicsCommandList> regionList;
    uint32_t regionListNext = 0, regionCurAlloc = 0;
    uint64_t repairedFrames = 0, repairedParts = 0, repairedWholly = 0, repairSubstitutions = 0, repairShifted = 0, repairCarved = 0;
    uint64_t partlyKept = 0;   // round 18: partly held frames the repair left as they are (LayInAllowed), for the close line
    uint64_t partsKept = 0;    // round 18: per-cell parts of wholly held frames left as they are (LayInPart)
    uint64_t repairWhy[10]{};  // spans / frames not repaired: gate (no animation evidence), budget (graph over it), no part, no RGB copy, capture, generate, copy, composite; 8: budget (one new span per frame); 9: redrawn (held as drawn, round 16)
    enum { kWhyCapture = 4, kWhyGenerate = 5, kWhyCopy = 6 };   // the steps of a span stream among them
    // the repair's GPU time: D3D12 timestamps around its span-stream work, per repaired frame (16 in flight)
    ComPtr<ID3D12QueryHeap> repairQueries; ComPtr<ID3D12Resource> repairQueryBuf; const uint64_t* repairQueryMap = nullptr;
    uint64_t repairQueryValue[16]{}; uint32_t repairQueryNext = 0; int repairQueryCur = -1; double tsPerMs = 0;
};

// source repair: the frames, jobs and lay-ins under way
struct RepairFrames {
    std::set<uint64_t> repairedSeq;                          // repaired source frames not given to the graph yet
    bool lastComposed = false;                               // composeHolds: the pair it was given got a compose pass
    struct GraphMark { Clock::time_point t; bool repaired, composed; };
    std::deque<GraphMark> graphMarks;                        // per source frame given to the graph (the last 3 s)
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
};

}  // namespace pushmpc::core
