// hold_compose.h: the hold compose in the form stage.h asks for: the generated frames of a pair composed with its hold plans (HoldPlan.h,
// PushCoreHold.h, HoldDefer.h) on the host's device, after the graph and before egress. The planner thread makes the plans (planner.h).
#pragma once
#include "engine/src/core_state.h"
#include "engine/src/gpu_work.h"
#include "engine/src/stages/held_state.h"
#include "engine/src/stages/planner.h"
#include "engine/src/stages/stage.h"
#include "engine/src/PushCoreHold.h"   // the compose pass
#include "logic/picture/HoldDefer.h"   // round 6b: the hold compose without a GPU wait on the host's D3D11 context
#include <atomic>
#include <map>
#include <utility>

namespace pushmpc::core {

class HoldComposeStage : public AreaFills {
public:
    static constexpr stagecost::Stage kStage = stagecost::Compose;
    // what the graph costs against the source's interval: the extras (line art, sign hold) are shed from it
    struct Budget { double graphP95 = 0, intervalMs = 0; uint32_t multiplier = 1; double share = 0; };
    void reads(const OpenConfig& config, StageTiming& timing, const CellCover& cells) { config_ = &config; timing_ = &timing; cells_ = &cells; }   // all live as long as the stage
    void modes(bool flashOnly, bool noBudget);   // the animation mode and the holds of each side, from the settings; noBudget: see below
    // Per side (two only with the verdict split PUSHMPC_SPLIT): the animation mode and hold flags. on: plans are made
    // (planner thread: block match, objects, transients, plans; submit thread: compose after the graph, before egress)
    const HoldSides& sides() const { return sides_; }
    void off() { sides_.on = false; }   // this graph makes no hold plans (until open)
    // P51 (submit thread): the source repair laid frame seq in whole, at t of the pair ending at d1
    void laidWhole(uint64_t seq, float t, uint64_t d1) { wholeLaidOf[seq] = { t, d1 }; while (wholeLaidOf.size() > 16) wholeLaidOf.erase(wholeLaidOf.begin()); }
    bool wanted() const { return sides_.split || sides_.mode[0] != pushmpc::held::AnimMode::Full || sides_.flags[0] != 0; }
    // The areas left alone: asked = this graph was built for them (the settings' bit), boxes = where; none = a text the host could not read (said
    // once). A moved box is taken by the next pair. They need no plan and no queue: every generated frame passes composeHolds or fill
    void openAreas(Device11& device, bool asked);   // for one graph, before the methods behind it start
    void areas(const pm::areas::List& boxes);
    const pm::areas::List& boxes() const { return areas_; }
    bool asked() const override { return areasAsked_; }
    int fill(GpuWork& w, const std::vector<AreaFill>& fills) override;
    bool open(Device11& device);   // for one graph: its shaders, its counts from zero; false = not available here (why())
    void close();
    bool ready() const { return holdPass.ready(); }
    const std::string& why() const { return holdPass.why(); }
    // after graph->process(seq): the pair (seq - 1, seq) composed, or its compose put into b.hold for composeDeferred (mayDefer); plans = the
    // queue runs, so hold plans may come (else the areas alone)
    int composeHolds(GpuWork& w, veyra::pipeline::EnhanceGraph& graph, Batch& b, uint32_t gap, uint64_t seq, bool plans, bool drawn, bool mayDefer, const Budget& at);
    int composeDeferred(GpuWork& w, veyra::pipeline::EnhanceGraph& graph, Batch& b, bool& ready);
    void clipRepairToSplit(PlanResult& r, uint64_t seq) const;
    // The live flash / impact hold (PushCoreSettings.holdFlags transients + PUSHCORE_HOLD_LIVE_TRANSIENTS, Auto's default):
    // while the route is not armed the frames still pass the queue, with only the whole-frame transient test
    // (HoldPlan.h DetectTransientLite on the held test's numbers) and two frames of look-ahead (HeldFrames.h
    // TransientReady): no planner, no re-timing, no source repair, no block match.
    bool transientsWanted() const {
        using namespace pushmpc::held;
        return sides_.on && !sides_.split && (sides_.flags[0] & kHoldTransients) && (sides_.flags[0] & kHoldLiveTransients) && sides_.mode[0] != AnimMode::Off;
    }
    // submit thread, at the frame's turn (the graph's, the repair's): the plan of seq off the planner; its holds through the
    // still gate where the content is not drawn (the route's content gate), kept for composeHolds; the split's side without a repair
    bool takePlan(FramePlanner& planner, HeldRoute& route, TransientState& transients, uint32_t heldFrames, uint64_t seq, PlanResult& out);
    // submit thread: the hold plans of the pair ending at seq, taken with its frame (per side); composeHolds uses them once
    void taken(uint64_t seq, pushmpc::held::HoldPlan a, pushmpc::held::HoldPlan b) {
        holdReady[seq] = { std::move(a), std::move(b) }; while (holdReady.size() > kReadyKept) holdReady.erase(holdReady.begin());
    }
    void logClose(const FramePlanner& plan, bool signsOn);

    // ---- anime round 5: the hold compose (HoldPlan.h, PushCoreHold.h) ----
    pushmpc::HoldCompose holdPass;
    uint64_t holdSwapAt = UINT64_MAX;                            // PUSHMPC_AB_SWAP=<source frame>: the sides swap there
    // Budget (research §9), round 16 (the user's decision 8): the multiplier drops first, line-art protection and the sign
    // hold stay: they are shed only at 2x, the lowest multiplier (HeldFrames.h HoldShed). holdShedPairs counts the pairs
    // without them.
    static constexpr double kHoldReserveMs = 1.5;                // line-art compose at 8x 4K (1-2 ms) + sign FIND (0.3-0.6 ms), priors
    std::atomic<bool> holdShed{false};
    uint64_t holdShedPairs = 0;
    uint64_t holdCutPairs = 0, holdNoPlanPairs = 0;   // round 17: pairs with over half the cells changed / with no plan (nothing composed)
    uint64_t holdGuardHeld = 0, holdGuardUnknown = 0;   // compose pairs the cut guard held / whose answer was not known (whole holds only)
    bool holdOverLogged = false, noBudget = false;   // noBudget: TEST ONLY (PUSHCORE_TEST_NO_BUDGET), the extras are never shed
    ID3D12Resource* holdPrevReal = nullptr;
    uint64_t holdPairs = 0, holdFrames = 0, holdFlashes = 0, holdLineFrames = 0, holdFail = 0, holdGated = 0;
    uint64_t holdUnexplPairs = 0;   // P55: pairs with an unexplained object (pop-in, smear) held (the close log)
    uint64_t holdAfterLayIn = 0;   // P51: plans whose camera was scaled after a whole-frame lay-in (CameraAfterLayIn)
    bool lastComposed = false;                               // composeHolds: the pair it was given got a compose pass

    // the deferred hold compose (round 6b, HoldDefer.h): the previous-real snapshots and their D3D12 copy lists
    pushmpc::held::SnapshotRing holdSnapRing{4};
    struct HoldSnap { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D12Resource> res; UINT w = 0, h = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN; };
    std::array<HoldSnap, 4> holdSnaps;
    ComPtr<ID3D12CommandAllocator> holdCopyAlloc[4]; ComPtr<ID3D12GraphicsCommandList> holdCopyList;
    uint64_t holdCopyAllocValue[4]{}; uint32_t holdCopyNext = 0;
    uint64_t holdJobSeq = 0, holdDeferred = 0, holdDeferFallback = 0;
    uint64_t composeAfter11 = 0;      // copy egress: the D3D12 copies of composed outputs wait for this fence11 value
    int holdDeferCached = -1;

private:
    static constexpr size_t kReadyKept = 32;   // taken plans kept: the value of the two copies the core had, unchanged
    std::map<uint64_t, std::array<pushmpc::held::HoldPlan, 2>> holdReady;   // submit thread: plans taken with their frame (taken)
    HoldSides sides_;
    std::map<uint64_t, std::pair<float, uint64_t>> wholeLaidOf;   // source frame -> (t, d1) of its whole-frame lay-in (laidWhole)
    pm::areas::List areas_{}; bool areasAsked_ = false; uint64_t areaFrames_ = 0, areaFail_ = 0;
    std::string areasSaid_ = "-";   // the boxes as logged last, once per change ("-": none since the areas were off)
    void budget(const Budget& at);
    bool pickHolds(HoldJob& job, uint64_t seq, bool pair, bool drawn, const Budget& at);
    template <class Run> int onHost(GpuWork& w, Run&& run);
    bool holdDeferOn();
    // what a compose needs before its hold: the batch's generated frames in D3D11 (null: not to be opened), the cut guard's answer for the pair
    struct Ready { std::array<ID3D11Texture2D*, veyra::pipeline::FrameBatch::Capacity> made{}; int guard = -1; };
    Ready readyFor(GpuWork& w, veyra::pipeline::EnhanceGraph& graph, const Batch& b);
    void runCompose(const PlayerContext::Held& player, veyra::pipeline::EnhanceGraph& graph, Batch& b, const HoldJob& j, ID3D11Texture2D* A, ID3D11Texture2D* B, const Ready& ready);
    int snapshotPrev(GpuWork& w, ID3D12Resource* src, ID3D11Texture2D* in11);   // in11 = src opened in D3D11
    const OpenConfig* config_ = nullptr;
    StageTiming* timing_ = nullptr;
    const CellCover* cells_ = nullptr;
};
static_assert(Stage<HoldComposeStage>);

struct HoldState {
    HoldComposeStage hold;
    std::atomic<bool> holdAnimNow{false};   // submit thread: the drawn evidence is there (line art, sign hold, held objects)
};

}  // namespace pushmpc::core
