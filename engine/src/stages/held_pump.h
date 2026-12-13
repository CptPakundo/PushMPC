// held_pump.h: the held pump, a unit of the core: the held queue (held_queue.h, private here) and its pump into the graph: the test
// results read in order, the re-timer, the frames handed to the graph while it has a slot. It is given what it reads and the calls
// it makes (Reads: the states it works on, and one interface for what it asks of the core), never the core; its pass stands in held_pump.cpp.
#pragma once
#include "engine/src/stages/held_state.h"
#include "pushmpc/src/RepairSequence.h"   // IngressSlotQueued

namespace pushmpc::core {

struct OpenConfig; struct PlaybackShape;
class HeldReads; class RouteFeed; class SourceRepairStage; class FramePlanner; struct HoldState;

class HeldPump : private HeldQueue {
public:
    // what the pump asks of the core: the frame to the graph, and one answer each where it only reads a value
    struct Calls {
        virtual int toGraph(const Pending& p, const ReadyGraph& r) = 0;   // the frame to the graph (processFrame)
        virtual bool deadlineDue(bool ahead) = 0;   // the presentation deadline is reached (ahead: one source interval early)
        virtual bool planReady(uint64_t seq, bool final, bool deadline) = 0;
        virtual bool repeatOf(bool compared, const pushmpc::held::DiffStats& d) = 0;
        virtual bool graphSlotFree() const = 0; virtual bool drainOn() const = 0; virtual size_t grainHeld() const = 0;
    protected:
        ~Calls() = default;
    };
    // what the pump reads and calls; all of it lives as long as the core
    struct Reads {
        Calls* calls = nullptr; HeldReads* reads = nullptr; HeldRoute* route = nullptr; TransientState* marks = nullptr;
        SourceRepairStage* repair = nullptr; FramePlanner* planner = nullptr;
        HoldState* hold = nullptr; RouteFeed* feed = nullptr; const OpenConfig* config = nullptr; const PlaybackShape* shape = nullptr;
    };
    void reads(Reads on) { on_ = std::move(on); }
    int pump(bool final, bool noRead = false, bool deadlineOnly = false);
    // its counts for the stats block (held frames re-timed away; the re-timer's spans at the last pump's end), zeroed with the block
    uint64_t dropped() const { return dropped_; } uint64_t spans() const { return spans_; } void countsReset() { dropped_ = spans_ = 0; }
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
    uint64_t dropped_ = 0, spans_ = 0;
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
