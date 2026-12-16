// grain.h: the grain removal stage in the form stage.h asks for: tile capture and meter feed (grain_meter.cpp), the residual-weighted
// merge with its GPU align, seed and median (grain_merge.cpp). Which frame waits for the merge is the core's (grain_hold.inl).
#pragma once
#include "engine/src/core_state.h"
#include "engine/src/stages/quick_vsr_state.h"
#include "engine/src/stages/stage.h"
#include "engine/src/PushCoreGrainShaders.h"   // the grain removal stage's shader lists
#include "pushmpc/grain_meter_capture.h"   // P384: the grain meter's tile capture
#include "pushmpc/grain_meter.h"   // P386: the grain meter's maths on a worker thread (front + back end of the CPU reference)
#include "pushmpc/PushCoreGrain.h"   // P410: the grain merge on the frame path
#include <atomic>
#include <deque>
#include <string>
#include <thread>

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
    // ---- P384 (grain_meter_capture.h): the grain meter's tile capture ----
    // The 16 tiles of the source frames of up to 4 triplets per shot are copied (the caller's slice, before the deband) into
    // one of 3 staging textures (P533; was 2) (3 slots of 4 x 4 tiles stacked: 2048 x 6144, the source's format) and read back with
    // DO_NOT_WAIT from 2 submits after the triplet's last copy on. P386: the mapped staging goes to the meter's worker thread
    // (grain_meter.h), which checksums and converts it, releases it (unmapped here on a later submit) and runs the meter maths.
    struct GmStage { ComPtr<ID3D11Texture2D> tex; int state = 0; /* 0 free, 1 filling, 2 waiting, 3 mapped (worker reading) */ uint64_t shot = 0; int triplet = -1; uint64_t lastCopy = 0; int misses = 0;
                     Clock::time_point t0{}; /* P520: its shot's first frame */ std::atomic<int> released{0}; GmStage() = default; GmStage& operator=(GmStage&&) = delete; };
    uint64_t gmFullKey = ~0ull, gmFullWaits = 0;   // P545: the last triplet logged as waiting for a worker slot; how many waited
    GmStage gmStage[3];   // P533: 3 (was 2): at a real submit rate 2 skipped triplets
    DXGI_FORMAT gmFormat = DXGI_FORMAT_UNKNOWN; uint32_t gmW = 0, gmH = 0; bool gmSd = false;   // P833g: gmSd = the stagings hold SD triplets (W x 3H, full picture per slot)
    pushmpc::grainmeter::ShotClock gmClock;   // reset at open and close (the first shot of a stream is shot 1)
    pushmpc::grainmeter::CutDedupe gmDedupe;   // P530: one cut seen by the guard and the merge flag starts one shot (reset with gmClock)
    uint64_t gmMergeCuts = 0;   // P528: cuts the merge's GPU cut flag found (w0 side, read back never-wait); monotonic, fed into gmClock with cutsSeen
    Clock::time_point gmShotT0{};   // P520: the current shot's first frame (the worker's time-to-table lines)
    std::unique_ptr<pushmpc::grainmeter::Worker> gmWorker;   // created at the first read-back
    uint64_t gmSubmits = 0, gmSkipped = 0, gmRead = 0; bool gmBroken = false;
    bool gmAnswered = false; std::atomic<bool> gmNoLevels{false};   // this shot's levels are known; no levels for the newest shot (PushCoreStats.grainNoLevels)
    static constexpr uint64_t kReleaseN = 24;   // NO SOURCE yet: measure (P541's guard, "a guard, not a fix"): submits until a triplet that is not read back is released, twice this for its staging
    // ---- P410 (PushCoreGrain.h): the grain merge on the frame path ----
    // The caller's raw slice (before the deband) goes into an own 3-texture ring; from the 3rd frame on the 4 passes run on luma with centre t = the
    // previous frame and neighbours t-1 / t+1 = the frame before it / this frame, into the shown centre (the core copies it into the held frame's slot).
    // Levels: the meter's, or a test run's (PUSHCORE_TEST_GRAIN_LEVELS).
    struct GmmState : pushmpc::grainshaders::Ring {   // its shaders are kept when a size change starts the state again
        bool init = false, broken = false; uint32_t w = 0, h = 0, vw = 0, vh = 0;   // the surface and the visible picture the set was built for
        DXGI_FORMAT fmt = DXGI_FORMAT_P010; bool nv12 = false;   // P566 (N7): the stream format the set was built for (NV12 = the GM_NV12 shaders, R8_UINT views)
        ComPtr<ID3D11Texture2D> ring[3]; ComPtr<ID3D11ShaderResourceView> ringV[3];
        ComPtr<ID3D11Texture2D> tf[3]; ComPtr<ID3D11ShaderResourceView> tfs[3]; ComPtr<ID3D11UnorderedAccessView> tfu[3];
        ComPtr<ID3D11Buffer> cb;
        uint64_t frames = 0; int64_t prevPts = 0; double sd[6] = {2, 2, kGmSdMid, kGmSdMid, 4, 4};
        bool sdPinned = false; int sdLogged = -1; int workLogged = -1;  /* P558 */   // P499: a test run pinned the levels (pinned wins); the last logged meter state (-1 none, 0 off, 1 on)
        double sdLast[6] = {};   // P510: the levels last logged while on (a change while on is logged as "levels refined")
        ComPtr<ID3D11Texture2D> shown; ComPtr<ID3D11UnorderedAccessView> shownU; bool merged = false;   // P418: the centre frame with the merged luma (for its slot)
        // P527: the cut statistic (GmCut -> 3 uints: active, changed vs w0, changed vs w1), read by GmV2 (t7)
        ComPtr<ID3D11Buffer> cutB, cutSt[8]; ComPtr<ID3D11ShaderResourceView> cutS; ComPtr<ID3D11UnorderedAccessView> cutU;
        int64_t cutTag[8] = {-1, -1, -1, -1, -1, -1, -1, -1}; uint64_t cutAt[8] = {}; int cutNext = 0; uint64_t cutDropped = 0;   // P528: unconditional ring (centre tag, merge index of the copy)
        // P529: GPU cut epoch (cutB element 3, GmEpoch); epSeen = the newest epoch read back, epConsumed = epSeen when the shot clock last ran (the host count
        // the levels belong to, cbuffer p0); cutU3 clears elements 0..2 only; per ring slot the host count and gate-enable this centre's merge used (log)
        ComPtr<ID3D11UnorderedAccessView> cutU3; uint32_t epSeen = 0, epConsumed = 0, epHost[8] = {}; bool epEn[8] = {};
        bool cutLogged = false;
    } gmm;
    // ---- the shaders ----
    // All of them are compiled with the core (shaders/d3d11.cmake). grainShaders() creates the stage's set at the open, or at the first picture after
    // the setting went on live. A device that refuses one, or a later set-up step that fails, ends in grainOff(): the stage is off and says why.
    std::string grainWhy;
    // ---- the aligned chain (P452 .. P619g) on the full picture ----
    // Per neighbour: the GPU phasecorr seed of one 512 tile (grain_seed.hlsl, doubles; nothing is read back) -> 4-level align + 2 refine passes + pix ->
    // GmWarp: the two neighbours the merge above then runs on, with its shaders for float neighbours (GM_WSF; P620g: the cut statistic too). A picture under
    // 512 or a device without doubles keeps the raw neighbours.
    struct Gm2Tex { ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11ShaderResourceView> s; ComPtr<ID3D11UnorderedAccessView> u; uint32_t w = 0, h = 0; };
    struct Gm2Buf { ComPtr<ID3D11Buffer> b; ComPtr<ID3D11UnorderedAccessView> u; };
    struct Gm2State : pushmpc::grainshaders::Chain {
        bool init = false, broken = false, logged = false;
        bool sdPending = false; uint64_t sdFrame = 0;   // the seeds' lagged read-back (log only)
        ComPtr<ID3D11Buffer> cbP, winB, twB, pcB, pcMn, sdB[2], sdSt[2];
        ComPtr<ID3D11ShaderResourceView> winS, twS, sdS[2]; ComPtr<ID3D11UnorderedAccessView> pcBU, pcMnU, sdU[2];
        ComPtr<ID3D11Buffer> cbA;
        ComPtr<ID3D11Texture2D> crop[3]; ComPtr<ID3D11ShaderResourceView> cropV[3];   // the seed tile of the 3 ring frames
        Gm2Buf bq, cl, be, fm, gmd;
        std::deque<Gm2Tex> pool; size_t next = 0;
        uint64_t runs = 0;
        bool medLogged = false; uint64_t splits = 0; bool splitLogged = false;   // P619g
        uint32_t cx = kGm2X, cy = kGm2Y; bool cxySet = false;   // the seed tile's origin (gm2Ready moves it inside a smaller picture, once, before the first init)
    } gm2;
    static constexpr double kGmSdMid = 3;   // the pinned level of the two middle bands
    static constexpr uint32_t kGm2X = 1184, kGm2Y = 554, kGm2C = 512;
    static constexpr int kGm2RC = 8, kGm2RF = 4;   // search radius at the coarsest level / the finer levels (<= RC: Bq holds 17^2 offsets)

    // ---- the passes ----
    // ---- the ONE switch: PushCoreSettings.grainRemoval ----
    // 1 (On) and 2 (Auto) run the same stage: the merge's levels are the meter's measured ones, so a shot without grain evidence (or not measured
    // yet) passes through unchanged. Never on the quick-start graph (it ends before a shot's first table).
    bool grainOn() const { return config_ && config_->haveSettings && config_->settings.grainRemoval != 0 && !*quickGraph_; }
    void grainReset();
    void gmResetStages();
    void gmTell(bool none);
    void grainMeterCapture(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint32_t submitFlags);
    bool grainOff(const char* what, HRESULT hr);
    bool grainShaders(bool nv);
    bool d11Doubles() const { return pushmpc::grainshaders::Doubles(d11.Get()); }
    void cutCopy(uint64_t s, const pushmpc::grainmerge::Consts& c);
    void grainMergeRun(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool shownUsed);
    Gm2Tex& gm2Mk(uint32_t w, uint32_t h, DXGI_FORMAT f);
    bool gm2Init();
    void gm2Chain(ID3D11ShaderResourceView* const src[3], Gm2Tex* fl[2]);
    bool gm2Ready(uint32_t vw, uint32_t vh);
    void gm2Run(uint64_t s, ID3D11ShaderResourceView* (&warped)[2]);

private:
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
