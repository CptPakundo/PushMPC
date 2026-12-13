// route_feed.h: the held route's gate feed, a unit of the core: each tested frame's result to the route's gate (held_queue.h RouteGate),
// the gate handed over (quick graph -> full graph, the graph before -> this one, a new file) and the route's log lines. It is given
// what it reads (Reads), never the core; its passes stand in route_feed.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace pushmpc::held { class RouteGate; }
namespace pushmpc::core {

struct OpenConfig; struct DeadlineClock; struct HeldRoute; struct HeldQueue; struct TransientState; struct PumpLedger;
class SourceRepairStage; class FramePlanner; class HoldComposeStage;

class RouteFeed {
public:
    // what the feed reads; all of it lives as long as the core
    struct Reads {
        const OpenConfig* config = nullptr; const DeadlineClock* clock = nullptr;   // the settings; the deadline count of the close line
        HeldRoute* route = nullptr; HeldQueue* queue = nullptr;                      // the route's flags; its gate and the queue it arms
        const TransientState* marks = nullptr; PumpLedger* ledger = nullptr;         // the flash test's totals; the disarms by pump
        SourceRepairStage* repair = nullptr; FramePlanner* planner = nullptr; const HoldComposeStage* hold = nullptr;   // what an arm forgets; the arm line
    };
    enum : int { kSiteDirect = 1, kSiteQueue = 2 };   // feed()'s caller in the TEST ONLY per-seq record: the pump / direct path, the queue
    void reads(Reads on) { on_ = on; }
    // one frame's strict whole-frame result to the route's gate (both paths, source order); logs and starts / ends the route
    void feed(int site, bool compared, bool isHeld, uint64_t seq, int64_t pts);
    void carryFrom(const pushmpc::held::RouteGate& quick);   // round 8, pushcore_routeHandover: this full graph takes the quick graph's gate
    bool adopt(const uint8_t* p, size_t n);                  // round 8b, pushcore_routeAdopt: the gate of the graph before (closed, the same file)
    void newFile();                                          // round 8b, pushcore_routeReset: a new file: the route's measurements start from zero
    void quickStays();                                       // round 8, pushcore_routeHandover(quick, NULL): this quick graph is the graph from here
    std::string quickWaitNote() const;
    void logClose(bool armedNow);                            // the route's close line of one graph; armedNow: the route is armed now
private:
    void logArmed(uint64_t seq, int64_t pts, const char* how);
    std::string stillNote() const;
    void gateMirror();
    Reads on_;
    // the first frame after a handover (carryPending) or an adopted gate (adoptPending) logs where this graph starts; an arm after
    // quickStays is logged at the next frame (armLogPending); carriedArmed: the gate handed in said armed
    bool carryPending = false, armLogPending = false, adoptPending = false, carriedArmed = false;
};
struct RouteFeedState {
    RouteFeed gateFeed;
};

}  // namespace pushmpc::core
