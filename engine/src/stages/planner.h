// planner.h: the planner: a thread that looks at the source frames while they wait for the graph (what changed, what is held, what flashes) and makes for
// each the plan of its source repair (HeldFrames.h PlanRepairs) and of its holds (HoldPlan.h). CPU only. The submit thread hands it cell grids and takes
// plans; it is given what it reads, never the core.
#pragma once
#include "engine/src/core_state.h"
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

namespace pushmpc::core {

// what the holds of this graph ask for: per side (two only with the verdict split) the animation mode and the hold flags
struct HoldSides { bool on = false, split = false; pushmpc::held::AnimMode mode[2]{}; uint32_t flags[2]{}; };
// the cell grid on the picture: a cell in source pixels and the share of the picture the grid covers (the hold compose reads it)
struct CellCover { std::atomic<float> px{4.f}, coverW{1.f}, coverH{1.f}; };

class FramePlanner {
public:
    struct TestOff { bool vetoes = false, layIn = false; };   // TEST ONLY (PUSHMPC_TEST_OFF), read by the core
    struct Ask { bool final = false, deadline = false, cascade = false, repairedAhead = false, draining = false; };
    struct Backlog { size_t jobs = 0; uint64_t lastQueued = 0, lastPlanned = 0; bool anyQueued = false, anyPlanned = false; };
    void reads(const OpenConfig& config, const SourceInterval& interval) { config_ = &config; interval_ = &interval; }   // both live as long as the planner
    void start(const HoldSides& holds, bool repairs, TestOff off);   // for one graph; running already: the source repair joins the holds
    void stop();
    void forget();   // a seek, a queue that starts over: nothing queued, no plans
    // submit thread: a frame's cell grid to the planner, and the plan of the frame kLookahead before it (its parts' next
    // drawings are classified by then)
    void queueClassify(uint64_t seq, pushmpc::held::CellGrid grid, bool wholly, int64_t pts, bool repeat, bool drawn);
    // submit thread: may seq go to the graph (HeldFrames.h PlanReady)? Never waits: a frame stays in the queue while a
    // plan it needs is being made, and the next pump (a submit, the caller's poll) asks again. final (end of stream, pause,
    // the route going off): the plans not asked for yet are asked for now (their frames + kLookahead will not come).
    // The cascade's rule (s's parts' future ends, <= s + kLookahead, repaired first from their own plans) applies in
    // repair mode only: without the source repair there is no cascade to wait for.
    bool planReady(uint64_t seq, const Ask& ask);
    // the plan of seq off the planner, if it is there (never waits: planReady let the frame go only once its plan and its
    // future ends' plans were made; at the end of a stream a missing one is skipped)
    bool takePlan(uint64_t seq, PlanResult& out);
    Backlog backlog();
    bool trace() const { return planStats.trace; }   // PUSHMPC_REPAIR_TRACE=1 (test only)
    const CellCover& cells() const { return cells_; }
    uint64_t deadlineGone() const { return planDeadlineGone; }
    uint32_t animClass() const { return animClassNow.load(std::memory_order_relaxed); }
    double matchMs() const { return holdMatchMs.load(); }
    uint64_t scrollPairs() const { return holdScrollPairs.load(); }
    float threshold() const { return planThr.load(); }
    float noise() const { return planNoise.load(); }
    // after stop(): the thread's own counts
    uint64_t redrawn() const { return planStats.redrawn; }
    uint64_t movers() const { return repeatMovers; }
    void logClose() const;
    void clearCounts();   // per graph

private:
    void plannerLoop();
    void classifyRegion(uint64_t seq, pushmpc::held::CellGrid grid, bool wholly, bool repeat, bool drawn);
    void holdClassify(uint64_t seq, bool drawn);
    double pairIntervalMs(uint64_t seq) const;

    const OpenConfig* config_ = nullptr;
    const SourceInterval* interval_ = nullptr;
    HoldSides holds_; TestOff off_;
    std::atomic<bool> repairs_{false};   // the source repair runs: every frame is planned for it
    CellCover cells_;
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
    // round 14 (log only): the planner thread's own time per job and its longest backlog, this graph (read after stop)
    uint64_t plClassN = 0, plPlanN = 0; double plClassMs = 0, plClassMax = 0, plPlanMs = 0, plPlanMax = 0; size_t plBacklogMax = 0;
    pushmpc::held::CellCadence cadenceHist;
    pushmpc::held::PlanStats planStats = [] { pushmpc::held::PlanStats p; const char* e = std::getenv("PUSHMPC_REPAIR_TRACE"); p.trace = e && std::atoi(e) == 1; return p; }();   // planner thread (round 16: parts held as drawn); read after stop
    uint64_t planDeadlineGone = 0; Clock::time_point planDeadlineLast{};   // P361: frames that went at the deadline without their plan (per graph)
    std::atomic<float> planThr{pushmpc::held::kCellChangeCodes}, planNoise{0.f};
    // the last frames (planner thread)
    std::map<uint64_t, pushmpc::held::CellGrid> gridOf;
    std::map<uint64_t, pushmpc::held::RegionFrame> regionOf;   // seq -> its change against seq - 1
    std::map<uint64_t, bool> whollyHeld;                       // seq -> the whole frame repeats the one before (strict test, or a phase-locked repeat)
    std::set<uint64_t> repeatSeq;                              // planner thread: the phase-locked repeats among them (round 16)
    uint64_t repeatMovers = 0;                                 // planner thread: repeats with a mover of their own, planned per cell (round 16)
    pushmpc::held::NoiseFloor noiseFloor;                      // the clip's cell noise: the change threshold follows it
    std::map<uint64_t, float> meanOf;                           // planner thread: grid means
    std::map<uint64_t, std::vector<pushmpc::held::ObjectClass>> objOf;
    std::map<uint64_t, pushmpc::held::TransientMarks> marksOf;
    std::map<uint64_t, std::array<pushmpc::held::HoldPlan, 2>> holdOf;
    std::vector<int16_t> slidX, slidY;
    pushmpc::held::ShowClassifier showClass;
    std::atomic<uint32_t> animClassNow{0};
    std::atomic<double> holdMatchMs{0.0};                       // planner CPU per pair for the block match (running mean)
    std::map<uint64_t, std::pair<float, float>> camFixOf;      // planner thread: MatchBlocks' camera correction per pair (compose warp)
    pushmpc::held::FilmTimeDetector filmTime;                  // P9 (off unless PUSHCORE_HOLD_FILM_TIME): 24p-grid drawings in 29.97
    std::map<uint64_t, float> filmSwitchOf;                    // per pair: the drawn layer's film-time switch t (-1: none)
    std::map<uint64_t, int64_t> ptsOf;                         // planner thread: the frames' submitted pts (100 ns)
    std::atomic<uint64_t> holdScrollPairs{0};                   // pairs with a scrolling layer (credits; ScrollPair), planner thread
};

struct PlannerState {
    FramePlanner planner;
};

}  // namespace pushmpc::core
