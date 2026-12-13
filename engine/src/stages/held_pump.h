// held_pump.h: the held pump, a unit of the core: the held queue (held_queue.h, private here) and its pump into the graph: the test
// results read in order, the re-timer, the frames handed to the graph while it has a slot. It is given what it reads and the calls
// it makes (Reads), never the core; its pass stands in held_pump.cpp.
#pragma once
#include "engine/src/stages/held_state.h"
#include "pushmpc/src/RepairSequence.h"   // IngressSlotQueued
#include <functional>

namespace pushmpc::core {

struct OpenConfig; struct PlaybackShape; struct GraphState; struct DrainState; struct GrainHoldState; struct StreamCounters;
struct SourceInterval; struct Device11; class HeldReads; class RouteFeed; class SourceRepairStage; class FramePlanner; struct HoldState;

class HeldPump : private HeldQueue {
public:
    // what the pump reads and calls; all of it lives as long as the core
    struct Reads {
        Device11* device = nullptr; HeldReads* reads = nullptr; HeldRoute* route = nullptr; TransientState* marks = nullptr;
        StreamCounters* counters = nullptr; SourceRepairStage* repair = nullptr; FramePlanner* planner = nullptr;
        HoldState* hold = nullptr; RouteFeed* feed = nullptr; const OpenConfig* config = nullptr; const PlaybackShape* shape = nullptr;
        const GraphState* graph = nullptr; const DrainState* drain = nullptr; const GrainHoldState* grain = nullptr; const SourceInterval* interval = nullptr;
        std::function<int(const Pending&, const ReadyGraph&)> toGraph;   // the frame to the graph (processFrame)
        std::function<bool(double)> pastDeadline; std::function<bool(uint64_t, bool, bool)> planReady;
        std::function<bool(bool, const pushmpc::held::DiffStats&)> repeatOf;
    };
    void reads(Reads on) { on_ = std::move(on); }
    int pump(bool final, bool noRead = false, bool deadlineOnly = false);
    // what the route's gates read (HeldRoute::Reads), taken at each ask: the gate and warming change while a pump runs
    HeldRoute::Reads routeReads() const;
    // repair mode (VFG, the span stream running): held frames are repaired in place, every source frame goes to the graph with k outputs
    bool repairMode() const;
    using HeldQueue::kMaxQueued; using HeldQueue::queued; using HeldQueue::oldest; using HeldQueue::startOver;
    using HeldQueue::fed; using HeldQueue::gateCarry; using HeldQueue::gateAdopt; using HeldQueue::gateRearm;
    void admit(const Pending& p) { pendingIn.push_back(p); }
    const pushmpc::held::RouteGate& gate() const { return routeGate; }
    void gateReset() { routeGate.Reset(); }
    Pending* find(uint64_t seq) { auto w = waiting.find(seq); return w == waiting.end() ? nullptr : &w->second; }
    void configure(uint32_t m, uint32_t gm) { retimer.Configure(m, gm); }
    void setK(uint32_t k) { retimer.SetK(k); }
    bool slotQueued(uint32_t slot, bool repairBusy, uint32_t repairSlot) const { return pushmpc::held::IngressSlotQueued(slot, pendingIn, waiting, repairBusy, repairSlot); }
    // the deadline line's reads of the queue: its sizes, the head frame among the untested, the head pair to the graph
    struct Snapshot { size_t pending, waiting, ready; bool inPending, readyHead; };
    Snapshot snapshot(uint64_t headSeq) const;
    void logClose();   // the graph's close: the head's held time line, then the ledgers start over
private:
    void headHeldAccount(int why);
    bool holdRetimeWanted() const;
    bool cameraOnlyEvidence() const;
    Reads on_;
    // P437 (log only): the drained head waiting for its plan (p437*) and for any reason (p437Head*)
    uint64_t p437Seq = UINT64_MAX; Clock::time_point p437Since{};
    uint64_t p437HeadSeq = UINT64_MAX; int p437HeadWhy = 0; bool p437HeadLogged = false; Clock::time_point p437HeadSince{};
    static constexpr double kP437LogMs = 20.0;   // a drained head held longer than this is logged
    // round 14 (log only): the time the armed queue's head spent held, by what held it at each pump's end (a graph slot,
    // its repair under way, the re-timer's look-ahead, its test read, its plan), this graph
    enum : int { kHeadFree = 0, kHeadSlot, kHeadRepair, kHeadAhead, kHeadRead, kHeadPlan, kHeadWhyCount };
    double headMs[kHeadWhyCount] = {}; uint64_t headN[kHeadWhyCount] = {}; int headWhy = -1; Clock::time_point headSince{};
};
struct HeldPumpState {
    HeldPump pump;
};

}  // namespace pushmpc::core
