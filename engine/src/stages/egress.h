// egress.h: the egress, a unit of the core: the ONE handout of every output producer (the graph's DIRECT and COPY egress, Intel VPL,
// XeFG) to the host, the copy ring (COPY egress) and the HDR curve ring (PushCoreHdrCurve.h's pass, any egress mode) with the one
// D3D12 list that fills them, and the host's leases and their release. It owns its state (EgressRings) and is given the GPU work, the
// graph, the playback shape, the stats, the stage costs and one interface for what it asks of the core (Calls), never the core; its
// pass stands in egress.cpp.
#pragma once
#include "engine/src/graph_spans.h"
#include "engine/src/gpu_timers.h"
#include "engine/src/gpu_work.h"
#include "engine/src/playback_shape.h"
#include "engine/src/stages/graph_view.h"   // the graph as the core's units see it
#include "engine/src/PushCoreHdrCurve.h"
#include "engine/src/stages/sdr_pass.h"
#include "engine/src/StageCost.h"
#include <atomic>
#include <map>
#include <memory>
#include <vector>

namespace pushmpc::core {

// what the egress owns: its rings, their list, the poll's jobs, the host's leases, the mode
struct EgressRings {
    struct OutSlot { ComPtr<ID3D12Resource> res; ComPtr<ID3D11Texture2D> tex; uint64_t releaseValue = 0; bool held = false; };
    std::vector<OutSlot> outSlots;        // copy mode ring
    uint32_t outNext = 0;
    std::vector<OutSlot> curveSlots;      // HDRC-2d2b: the HDR curve's destination ring (made on first use, any egress mode)
    uint32_t curveNext = 0;
    pushmpc::hdrcurve::Pass curvePass;
    std::atomic<bool> sdrWanted{false};   // (atomic as curveFailed) built for PushMPC's SDR to HDR curve: every frame leaves through the curve ring, 10-bit PQ
    SdrPass sdrPass; pm::hdr::CurveLimiter limiter;
    pm::hdr::SdrCurve sdrLast;            // the last stamped numbers (a frame without a stamp keeps the picture)
    static constexpr uint32_t kCopyLists = 8;
    ComPtr<ID3D12CommandAllocator> copyAlloc[kCopyLists];
    uint64_t copyAllocValue[kCopyLists]{};
    ComPtr<ID3D12GraphicsCommandList> copyList;
    uint32_t copyNext = 0;
    std::atomic<bool> curveFailed{false}; // HDRC-2d3 (atomic: the resolve reads it via curveMode on any thread): the curve ring or pass was not made: the curve stays off until the next egress build
    // HDRC-9: the curve pass's GPU time (StageCost Curve): a timestamp pair per copy list (span of a list of only curve passes / its
    // passes). Not ready = not measured
    GpuTimer12 curveTimer;
    struct CopyJob { ID3D12Resource* src; OutSlot* dst; int mode; pushmpc::hdrcurve::Constants k; uint64_t frame; bool real; int64_t pts; };   // frame: the output's source frame
    std::vector<CopyJob> copyJobs;
    std::vector<uint32_t> copyWaiting;   // indices into the poll's frames[] awaiting the copy's fence value
    std::vector<std::shared_ptr<veyra::pipeline::FrameLease>> pendingCopyLeases;
    std::map<uint64_t, Lease> leases;   // the frames the host holds
    uint64_t nextLease = 1;
    uint32_t egressMode = PUSHCORE_EGRESS_DIRECT;
};

class Egress : private EgressRings {
public:
    // what the egress asks of the core: a producer's slot back (XeFG capture / VPL frame) when its frame is presented
    // (drawn = the host's draw was signalled on value11), and the HDR info re-read after the curve ring or pass was not made
    struct Calls {
        virtual void egressReleased(const Lease& l, bool drawn) = 0;
        virtual void egressCurveOff() = 0;
        virtual uint64_t egressCuts() const = 0;   // scene cuts seen so far (the limiter snaps)
    protected:
        ~Calls() = default;
    };
    static constexpr int kHandoutFull = 1;   // handOut: the host holds the ring the frame goes into (return frames first)
    struct Reads { Calls* calls = nullptr; GpuWork* gpu = nullptr; const GraphView* graph = nullptr; const PlaybackShape* shape = nullptr;
                   PushCoreStats* stats = nullptr; pushmpc::stagecost::Set* stage = nullptr; FrameSpans* spans = nullptr;
                   const uint64_t* composeAfter11 = nullptr; };   // composeAfter11: the hold's D3D11 composes the copies wait for
    void reads(Reads on) { on_ = on; }
    // The ONE handout: o = the frame as its producer made it; graphLease = a graph pool frame (DIRECT: the opened D3D11 texture,
    // COPY: a job for flushCopies); curve = the source frame's record; src = the D3D12 frame the pass reads. kHandoutFull = the
    // caller holds the whole ring (return frames first); nothing is touched before it
    int handOut(PushCoreFrame* frames, uint32_t& count, PushCoreFrame o, Lease l, std::shared_ptr<veyra::pipeline::FrameLease>* graphLease = nullptr,
                const pushmpc::hdrcurve::Constants* curve = nullptr, ID3D12Resource* src = nullptr);
    int flushCopies(PushCoreFrame* frames);   // the poll's one list (copy or curve pass per handed-out frame); readyValue = its signal
    void beginPoll() { copyJobs.clear(); copyWaiting.clear(); }
    // HDRC-6/8/9: the ONE answer "the curve pass runs on this output", no side effects: HDR in FP16/R10, ring + pass not failed. -1 = none
    int curveMode(const pushmpc::hdrcurve::Constants* k) const;
    bool ringFull(const pushmpc::hdrcurve::Constants* k) const;   // the ring the next graph frame goes into is held by the host
    uint32_t room() const;   // free curve ring slots in handout order: XeFG takes no more outputs than this
    // the egress of a new graph: DIRECT (the pool opened in D3D11) or COPY (the ring); XeFG = its captured outputs, nothing to make
    // curve: the record in force; its SDR to HDR curve is made here, so the output info is true before the first frame
    int build(bool shareable, bool xefg, const pushmpc::hdrcurve::Constants& curve = {});
    bool sdrAsked(const pushmpc::hdrcurve::Constants& k) const { return k.sdrOn && !on_.shape->hdrOut; }
    bool sdrBuilt() const { return sdrWanted; }
    bool sdrCurve() const { return sdrWanted && !curveFailed; }   // the frames go out as HDR10
    DXGI_FORMAT format() const { return sdrCurve() ? SdrPass::kOut : on_.graph->format(); }   // what the host gets
    int presented(uint64_t token, ID3D11DeviceContext* c);   // the host's release of a handed-out frame
    void presentAll();   // every lease back without a draw (warm-up's end)
    void reset();        // the rings and the opened graph textures go (egress build, teardown)
    void dropPending() { pendingCopyLeases.clear(); }   // a seek: the copies' graph frames
    void dropLeases() { leases.clear(); }   // close
    void shutdown() { copyList.Reset(); for (auto& a : copyAlloc) a.Reset(); }
    bool leasesOpen() const { return !leases.empty(); }
    size_t leaseCount() const { return leases.size(); }
    uint32_t mode() const { return egressMode; }
    double openDirectMs(bool reset) { return on_.gpu->openTime(reset); }   // P419: actual opens (the poll's start resets)
    void collectTimes();   // the curve pass's GPU times that are done
    uint64_t oldest() const { return std::min(curveTimer.oldest(), copyJobs.empty() ? kNoFrame : copyJobs.front().frame); }
private:
    bool curveReady(uint32_t count);
    bool makeRing(std::vector<OutSlot>& r, uint32_t count, D3D12_RESOURCE_FLAGS flags, DXGI_FORMAT format);
    void recordSdr(const CopyJob& j, uint32_t pair, ID3D12Resource* dst);
    uint32_t curveRingSize() const { return 2 * std::max(on_.shape->graphMultiplier, on_.shape->multiplier) + 2; }   // outputs per source frame (VPL/XeFG: theirs)
    Reads on_;
};
struct EgressUnit {
    Egress egress;
    GraphStateView graphView;   // the one view of the core's graph its units read (egress, outflow, XeFG route)
};

}  // namespace pushmpc::core
