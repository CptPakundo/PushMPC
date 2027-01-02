// xefg_route.h: the XeFG route behind the graph (fgBackend XEFG), a unit of the core: XeFG on a headless swap chain, its own cut
// guard, a source frame in, the outputs out. It owns its state (XefgState) and is given the GPU work, the open's settings, the graph
// and one interface for what it asks of the core (Calls), never the core; its pass stands in xefg_route.cpp.
#pragma once
#include "engine/src/core_state.h"
#include "engine/src/gpu_work.h"
#include "engine/src/stages/graph_view.h"
#include "engine/src/stages/xefg_state.h"
#include <string>

namespace pushmpc::core {

class XefgRoute : private XefgState {
public:
    // what the route asks of the core: its one handout, the copy pass after it, the room it has
    struct Calls {
        virtual int xefgHandOut(PushCoreFrame* frames, uint32_t& count, const PushCoreFrame& f, uint32_t slot,
                                const Finish& finish, ID3D12Resource* src) = 0;
        virtual int xefgFlush(PushCoreFrame* frames) = 0;   // the finishing passes on the graph queue after the holds
        virtual uint32_t xefgRoom() const = 0;   // outputs the egress can take now (a taken output cannot go back)
        virtual void xefgDropped() = 0;   // XeFG presented with no free slot: nothing was captured
    protected:
        ~Calls() = default;
    };
    struct Reads { Calls* calls = nullptr; GpuWork* gpu = nullptr; const OpenConfig* config = nullptr; const GraphView* graph = nullptr; AreaFills* areas = nullptr; };
    void reads(Reads on) { on_ = on; }
    // XeFG on the headless swap chain at the graph's output size, on the graph's queue, with its cut guard; false = it did not start
    bool start(uint32_t multiplier, std::string& why);
    bool on() const { return xefg != nullptr; }
    bool canSubmit() const { return !xefg || xefg->canSubmit(); }   // off, or room for another real frame's group
    int submit(Batch& b, bool reset);
    int poll(PushCoreFrame* frames, uint32_t capacity, uint32_t& count);
    uint64_t stop();   // before the graph goes: the counters logged, XeFG and its guard gone; returns the guard's cuts
    void release(uint32_t slot, ID3D12Fence* fence, uint64_t value) { if (xefg) xefg->release(slot, fence, value); }
    void flush() { if (xefg) { xefg->flush(); xlastPts = INT64_MIN; } }
    uint64_t pending() const { return xefg ? xefg->pending() : 0; }
    uint64_t cuts() const { return xguard ? xguard->cuts() : 0; }
    bool guardOn() const { return xguard != nullptr; }
    veyra::pipeline::CutGuard* guard() { return xguard.get(); }
    uint32_t slotCount() const { return xefg->slotCount(); }
    std::string describe() const;
private:
    bool initGuard();
    ID3D12GraphicsCommandList* begin();
    void end();
    Reads on_;
};
struct XefgRouteState {
    XefgRoute xroute;
};

}  // namespace pushmpc::core
