// outflow.h: the outflow, a unit of the core: the finished batches and the poll's pass over them into the egress (the deferred hold
// compose, the graph's resolve, Intel VPL's frames between real frames, the community self-test counts) and the poll's wait for the
// next output. It owns its state (the batches, the pass's P419 times) and is given the GPU work, the graph's view, the
// egress, the Intel stages, the stats, the self-tests and one interface for what it asks of the core (Calls), never the core; its
// pass stands in outflow.cpp.
#pragma once
#include "engine/src/core_state.h"   // StreamCounters, CommunityState
#include "engine/src/stages/egress.h"
#include "engine/src/stages/intel_state.h"
#include <deque>
#include <string>
#include <utility>

namespace pushmpc::core {

class Outflow {
public:
    // what the outflow asks of the core: the batch's deferred hold compose (ready = issued), Intel VPL failed mid-stream (the
    // core's FG state), a community self-test passed, a generated frame handed out (first = the batch's first: its hand-off time
    // is sampled)
    struct Calls {
        virtual int outflowCompose(Batch& b, bool& ready) = 0;
        virtual void outflowVplFailed(const std::string& why) = 0;
        virtual void outflowSelfTest(CommunityState::CommunityTest& t, const std::string& why) = 0;
        virtual void outflowGenerated(const Batch& b, const PushCoreFrame& o, bool first) = 0;
    protected:
        ~Calls() = default;
    };
    struct Reads { Calls* calls = nullptr; GpuWork* gpu = nullptr; const GraphView* graph = nullptr; Egress* egress = nullptr; IntelState* intel = nullptr; StreamCounters* counters = nullptr; CommunityState* community = nullptr; };
    void reads(Reads on) { on_ = on; }
    int pass(PushCoreFrame* frames, uint32_t capacity, uint32_t& count);   // the poll's one pass: the outputs that are ready
    enum class Wait { Again, Stop, Lost };   // Stop: nothing queued, or nothing changes until the host returns frames; Lost: device removed
    Wait wait(Clock::time_point deadline);   // the poll's wait for the next output (GPU fence, VPL job) until the deadline
    void push(Batch&& b) { batches.push_back(std::move(b)); }
    bool empty() const { return batches.empty(); }
    uint64_t oldest() const { return batches.empty() ? kNoFrame : batches.front().sourceIndex; }
    uint64_t pending() const;   // the outputs not handed out yet
    void drop() { batches.clear(); }   // a seek: the batches go
    std::pair<double, double> passMs(bool reset) { const std::pair<double, double> r{composeMs, resolveMs}; if (reset) composeMs = resolveMs = 0; return r; }   // P419: compose, resolve
private:
    std::deque<Batch> batches;
    double composeMs = 0, resolveMs = 0;
    Reads on_;
};
struct OutflowUnit {
    Outflow outflow;
};

}  // namespace pushmpc::core
