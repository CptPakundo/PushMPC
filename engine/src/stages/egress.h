// egress.h: the egress, a unit of the core: the ONE handout of every output producer (the graph's DIRECT and COPY egress, Intel VPL,
// XeFG) to the host, the copy ring (COPY egress) and the ring of finished pictures (any egress mode: the finishing passes, one after the other: grain
// put back, grain_pass.h, then an HDR curve, then Colour vision assist, vision_pass.h) with the one D3D12 list that fills them, and the host's leases and their release. It owns its state (EgressRings) and is given the GPU work, the
// graph, the playback shape, the stats, the stage costs and one interface for what it asks of the core (Calls), never the core; its
// pass stands in egress.cpp.
#pragma once
#include "engine/src/graph_spans.h"
#include "engine/src/gpu_timers.h"
#include "engine/src/gpu_work.h"
#include "engine/src/playback_shape.h"
#include "engine/src/stages/graph_view.h"   // the graph as the core's units see it
#include "engine/src/PushCoreHdrCurve.h"
#include "engine/src/stages/grain_pass.h"
#include "engine/src/stages/sdr_pass.h"
#include "engine/src/stages/vision_pass.h"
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
    std::vector<OutSlot> finishSlots;     // HDRC-2d2b: the finishing passes' destination ring (made on first use, any egress mode)
    uint32_t finishNext = 0;
    pushmpc::hdrcurve::Pass curvePass; GrainPass grainPass; VisionPass visionPass;
    enum { kGrainPass, kCurvePass, kVisionPass, kPasses };   // in this order over a picture
    // each pass is made with its first picture. failed: it could not be, and pictures go out without it until the next egress build (atomic: the resolve reads it on any thread). timer: a timestamp pair per picture; not ready: not measured
    struct PassState { bool made = false; std::atomic<bool> failed{false}; GpuTimer12 timer; } state[kPasses];
    ComPtr<ID3D12Resource> between[kPasses];   // what a pass left for the next one (only where one follows)
    std::atomic<bool> sdrWanted{false};   // (atomic as a pass's failed) built for PushMPC's SDR to HDR curve: every frame leaves through the finish ring, 10-bit PQ
    SdrPass sdrPass; pm::hdr::CurveLimiter limiter;
    pm::hdr::SdrCurve sdrLast;            // the last stamped numbers (a frame without a stamp keeps the picture)
    static constexpr uint32_t kCopyLists = 8;
    ComPtr<ID3D12CommandAllocator> copyAlloc[kCopyLists];
    uint64_t copyAllocValue[kCopyLists]{};
    ComPtr<ID3D12GraphicsCommandList> copyList;
    uint32_t copyNext = 0;
    // frame: the output's source frame; grain: what goes back over it, film = the film picture it is from
    struct CopyJob { ID3D12Resource* src; OutSlot* dst; int mode; pushmpc::hdrcurve::Constants k; uint64_t frame; bool real; int64_t pts; pm::grain::Back grain; int64_t film; pm::vision::Wish vision; };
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
    // (drawn = the host's draw was signalled on value11), and the output info told anew after a finishing pass could not be made
    struct Calls {
        virtual void egressReleased(const Lease& l, bool drawn) = 0;
        virtual void egressPassOff() = 0;
        virtual uint64_t egressCuts() const = 0;   // scene cuts seen so far (the limiter snaps)
        virtual pm::grain::Back egressGrain(int64_t film) = 0;   // what goes back over the film picture of that time; nothing where nothing was taken
    protected:
        ~Calls() = default;
    };
    static constexpr int kHandoutFull = 1;   // handOut: the host holds the ring the frame goes into (return frames first)
    struct Reads { Calls* calls = nullptr; GpuWork* gpu = nullptr; const GraphView* graph = nullptr; const PlaybackShape* shape = nullptr;
                   PushCoreStats* stats = nullptr; pushmpc::stagecost::Set* stage = nullptr; FrameSpans* spans = nullptr;
                   const uint64_t* composeAfter11 = nullptr; };   // composeAfter11: the hold's D3D11 composes the copies wait for
    void reads(Reads on) { on_ = on; }
    // The ONE handout: o = the frame as its producer made it; graphLease = a graph pool frame (DIRECT: the opened D3D11 texture,
    // COPY: a job for flushCopies); finish = the source frame's record; src = the D3D12 frame the passes read. kHandoutFull = the
    // caller holds the whole ring (return frames first); nothing is touched before it
    int handOut(PushCoreFrame* frames, uint32_t& count, PushCoreFrame o, Lease l, std::shared_ptr<veyra::pipeline::FrameLease>* graphLease = nullptr,
                const Finish* finish = nullptr, ID3D12Resource* src = nullptr);
    int flushCopies(PushCoreFrame* frames);   // the poll's one list (copy or finishing passes per handed-out frame); readyValue = its signal
    void beginPoll() { copyJobs.clear(); copyWaiting.clear(); }
    // HDRC-6/8/9: the ONE answer "the curve pass runs on this output", no side effects: HDR in FP16/R10, ring + pass not failed. -1 = none
    int curveMode(const pushmpc::hdrcurve::Constants* k) const;
    bool recolours(const pushmpc::hdrcurve::Constants& k) const { return k.vision.On() && !state[kVisionPass].failed && on_.graph->on(); }   // Colour vision assist runs over what leaves
    bool ringFull(const Finish& f) const;   // the ring the next graph frame goes into is held by the host
    uint32_t room() const;   // free finish ring slots in handout order: XeFG takes no more outputs than this
    // the egress of a new graph: DIRECT (the pool opened in D3D11) or COPY (the ring); XeFG = its captured outputs, nothing to make
    // curve: the record in force; its SDR to HDR curve is made here, so the output info is true before the first frame
    int build(bool shareable, bool xefg, const pushmpc::hdrcurve::Constants& curve = {});
    bool sdrAsked(const pushmpc::hdrcurve::Constants& k) const { return k.sdrOn && !on_.shape->hdrOut; }
    bool sdrBuilt() const { return sdrWanted; }
    bool sdrCurve() const { return sdrWanted && !state[kCurvePass].failed; }   // the frames go out as HDR10
    DXGI_FORMAT format() const { return sdrCurve() ? SdrPass::kOut : on_.graph->format(); }   // what the host gets
    int presented(uint64_t token, bool drawn);   // the host's release of a handed-out frame
    void presentAll();   // every lease back without a draw (warm-up's end)
    void reset();        // the rings and the opened graph textures go (egress build, teardown)
    void dropPending() { pendingCopyLeases.clear(); }   // a seek: the copies' graph frames
    void dropLeases() { leases.clear(); }   // close
    void shutdown() { copyList.Reset(); for (auto& a : copyAlloc) a.Reset(); }
    bool leasesOpen() const { return !leases.empty(); }
    size_t leaseCount() const { return leases.size(); }
    uint32_t mode() const { return egressMode; }
    double openDirectMs(bool reset) { return on_.gpu->openTime(reset); }   // P419: actual opens (the poll's start resets)
    void collectTimes();   // the finishing passes' GPU times that are done
    uint64_t oldest() const { uint64_t o = copyJobs.empty() ? kNoFrame : copyJobs.front().frame; for (const PassState& s : state) o = std::min(o, s.timer.oldest()); return o; }
private:
    bool goes(int pass, const Finish* f) const {   // over a picture with that record
        return pass == kCurvePass ? curveMode(f ? &f->curve : nullptr) >= 0 : f && (pass == kVisionPass ? recolours(f->curve) : f->grain && !state[pass].failed && on_.graph->on()); }
    pm::Light shown() const { return on_.graph->format() == DXGI_FORMAT_R16G16B16A16_FLOAT ? pm::Light::Linear : on_.shape->hdrOut ? pm::Light::Pq : pm::Light::Sdr; }   // the graph's pictures
    bool finishRing(uint32_t count);
    bool ready(int pass);
    bool makeRing(std::vector<OutSlot>& r, uint32_t count, D3D12_RESOURCE_FLAGS flags, DXGI_FORMAT format);
    void recordSdr(const CopyJob& j, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst);
    void recordCurve(const CopyJob& j, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst);
    void recordGrain(const CopyJob& j, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst);
    void recordVision(const CopyJob& j, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst);
    // a finishing pass: what it is called, what is said where it cannot be made, whose time it is, what it writes (graphs: in the graph's format, else the host's), how it is made for so many pictures
    // in flight, given up, and recorded; runs(): the ones of a picture
    struct Pass { const char* name; const char* without; pushmpc::stagecost::Stage stage; bool graphs; bool (*make)(Egress&, uint32_t pairs); void (*drop)(Egress&);
                  void (Egress::*record)(const CopyJob&, uint32_t, ID3D12Resource*, ID3D12Resource*); };
    static const Pass kPass[kPasses];
    bool runs(int pass, const CopyJob& j) const { return pass == kGrainPass ? j.grain.any() : pass == kCurvePass ? j.mode >= 0 : j.vision.On(); }
    uint32_t finishRingSize() const { return 2 * std::max(on_.shape->graphMultiplier, on_.shape->multiplier) + 2; }   // outputs per source frame (VPL/XeFG: theirs)
    Reads on_;
};
struct EgressUnit {
    Egress egress;
    GraphStateView graphView;   // the one view of the core's graph its units read (egress, outflow, XeFG route)
};

}  // namespace pushmpc::core
