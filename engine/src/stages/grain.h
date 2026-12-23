// grain.h: the grain removal stage in the form stage.h asks for: tile capture and meter feed (grain_meter.cpp), the residual-weighted
// merge with its GPU align, seed and median (grain_merge.cpp). Which frame waits for the merge is the core's (grain_hold.inl).
#pragma once
#include "engine/src/core_state.h"
#include "engine/src/gpu_timers.h"
#include "engine/src/stages/quick_vsr_state.h"
#include "engine/src/stages/stage.h"
#include "engine/src/stages/grain_exec.h"   // the merge: a plan, run on Direct3D 11
#include "engine/src/stages/grain_passes.h"
#include "engines/grain/feed.h"   // the grain meter: its clock and its worker thread
#include "logic/picture/grain_back.h"   // what goes back over a finished picture
#include "veyra/Log.h"
#include <atomic>
#include <string>
#include <vector>

namespace pushmpc::core {

class GrainStage {
public:
    static constexpr stagecost::Stage kStage = stagecost::Grain;
    // what it reads of the stream: the settings and the stream's shape, whether this is the quick-start graph, the cuts the graph's guard saw, and the
    // driver upscaler in front of it (its source's size); all of them live as long as the stage
    void reads(const OpenConfig& config, const bool& quickGraph, const std::atomic<uint64_t>& cutsSeen, const QuickVsrState& quick) {
        config_ = &config; quickGraph_ = &quickGraph; cutsSeen_ = &cutsSeen; quick_ = &quick.qvsr; quickW_ = &quick.qvsrSrcW; quickH_ = &quick.qvsrSrcH;
    }
    bool open(Device11& device);   // its shaders when the setting is on; false = not available here (why())
    void close();
    bool ready() const { return !gmm.broken; }
    const std::string& why() const { return grainWhy; }
    // ---- the grain meter ----
    // The feed decides which pictures are copied (the caller's slice, before the deband), hands the read copies to its worker and knows the scene's
    // levels; here are the D3D11 copies: one staging texture per buffer, mapped with DO_NOT_WAIT.
    struct MeterTextures final : pushmpc::grainmeter::Buffers {
        ComPtr<ID3D11Device> d11; ComPtr<ID3D11DeviceContext> imm; std::vector<ComPtr<ID3D11Texture2D>> tex; ID3D11Texture2D* src = nullptr; UINT srcSub = 0;   // src: the picture at hand
        bool Make(const pushmpc::grainmeter::Layout& l, int count) override;
        void Copy(int buffer, const pushmpc::grainmeter::Box* boxes, int n) override;
        Back Open(int buffer, const uint8_t*& data, size_t& pitch) override;
        void Close(int buffer) override;
    };
    // ---- the merge on the frame path ----
    // The caller's raw slice (before the deband) goes into an own ring of 3; from the 3rd frame on the plan (logic/picture/grain_plan.h) runs with the previous frame as
    // the centre and the frame before it / this frame as its neighbours, into the shown centre (the core copies it into the held frame's slot).
    // Levels: the meter's, or a test run's (PUSHCORE_TEST_GRAIN_LEVELS).
    struct CutBack { ComPtr<ID3D11Buffer> words; int64_t centre = -1; uint32_t host = 0; bool gated = false; };   // one centre's cut counts on their way back; what its merge was told (log)
    struct GmmState {
        GrainExec exec; bool made = false, broken = false;   // made: the shaders exist (they stay when a size change starts the rest again)
        uint32_t w = 0, h = 0, vw = 0, vh = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;   // the surface and the visible picture the rest was made for
        GrainExec::Held ring[kTriplet], shown; bool merged = false;   // shown: the centre with the merged luma (for its slot)
        uint64_t frames = 0; int64_t prevPts = 0;
        double sd[kBands] = {}, sdLast[kBands] = {}; bool sdPinned = false; int sdLogged = -1, workLogged = -1;   // the levels, the ones last logged; a test run pinned them
        CutBack cuts[8]; size_t cutNext = 0; uint64_t cutDropped = 0;
        bool counted = false;   // the newest centre was merged, and what that took was counted (only when grain goes back)
        uint32_t epSeen = 0, epConsumed = 0;   // scene starts: the newest count read back; the one when the scene clock last ran (the levels belong to it)
    } gmm;
    // ---- what was taken, for who puts it back ----
    // One record for each film picture the player gets merged, found by its time when that picture, or a made one beside it, is handed out. Its merge is done by then (the graph waited
    // for it), so reading its count waits for nothing, and the picture never depends on how fast the card is. A picture without a record kept its grain.
    struct Took { int64_t pts = INT64_MIN; double level[kBands] = {}; pm::grain::Back back; double step = 1; ComPtr<ID3D11Buffer> words; bool read = false; };
    static constexpr size_t kTook = 64;   // only a bound, as the core's other lists by picture: more than are ever between the merge and the hand-out
    std::array<Took, kTook> took; size_t tookNext = 0;
    bool putsBack() const { return grainOn() && !gmm.broken && (config_->settings.extMask & PUSHCORE_EXT_GRAIN_BACK); }
    void shownAs(int64_t pts);              // the merged centre goes to the player as the film picture of that time
    pm::grain::Back back(int64_t film);
    // ---- the shaders ----
    // All of them are compiled with the core (shaders/d3d11.cmake). grainShaders() creates the stage's set at the open, or at the first picture after
    // the setting went on live. A device that refuses one, or a later set-up step that fails, ends in grainOff(): the stage is off and says why.
    std::string grainWhy;
    // ---- the ONE switch: PushCoreSettings.grainRemoval ----
    // 1 (On) and 2 (Auto) run the same stage: the merge's levels are the meter's measured ones, so a shot without grain evidence (or not measured
    // yet) passes through unchanged. Never on the quick-start graph (it ends before a shot's first table).
    bool grainOn() const { return config_ && config_->haveSettings && config_->settings.grainRemoval != 0 && !*quickGraph_; }
    void grainReset();
    // what the merge asks of the meter: the scene it counts, that scene's levels (false: none, all 0), and the cuts the merge's own statistic has found (`more` new ones added)
    uint64_t meterShot() const { return meter_.Shot(); }
    bool meterLevels(double sd[6]) { return meter_.Levels(sd); }
    uint64_t meterCuts(uint64_t more = 0) { return meter_.MergeCuts(more); }
    void meterReset();   // as at open
    bool meterNoLevels() const { return meter_.NoLevels(); }   // any thread (PushCoreStats.grainNoLevels)
    void grainMeterCapture(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint32_t submitFlags);
    bool grainOff(const char* what, HRESULT hr);
    bool grainShaders();
    bool gmmMake(const D3D11_TEXTURE2D_DESC& sd, uint32_t vw, uint32_t vh);
    bool gmmLevels();
    void cutRead(uint64_t s);
    void cutCopy(uint64_t s, const pm::grain::MergeConsts& c);

    void grainMergeRun(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint64_t seq, int64_t pts, uint32_t submitFlags, bool shownUsed);   // seq: the source frame at hand
    GpuTimer11 timer;   // each centre that is shown, on the source frame it is made with (stagecost::Grain)

private:
    MeterTextures meterTex_;
    pushmpc::grainmeter::Feed meter_{ meterTex_, [](const std::string& l) { veyra::log::info("pushcore", l); }, [] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST); } };
    ComPtr<ID3D11Device> d11;
    ComPtr<ID3D11DeviceContext> imm;
    const OpenConfig* config_ = nullptr;
    const bool* quickGraph_ = nullptr;
    const std::atomic<uint64_t>* cutsSeen_ = nullptr;
    const pushmpc::QuickVsr* quick_ = nullptr;
    const uint32_t *quickW_ = nullptr, *quickH_ = nullptr;
};
static_assert(Stage<GrainStage>);

struct GrainState {
    GrainStage grain;
};

}  // namespace pushmpc::core
