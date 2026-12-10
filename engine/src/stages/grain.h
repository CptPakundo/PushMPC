// grain.h: the grain removal stage in the form stage.h asks for: tile capture and meter feed (grain_meter.cpp), the residual-weighted
// merge with its GPU align, seed and median (grain_merge.cpp). Which frame waits for the merge is the core's (PushCoreGrainStage.inl).
#pragma once
#include "engine/src/core_state.h"
#include "engine/src/stages/grain_knobs.h"
#include "engine/src/stages/quick_vsr_state.h"
#include "engine/src/stages/stage.h"
#include "pushmpc/src/PushCoreGrainShaders.h"   // the grain removal stage's shader lists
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
    void drain(bool deviceLost);   // TEST ONLY: what the meter still has in hand, read and logged before the close
    // ---- P384 (grain_meter_capture.h): the grain meter's tile capture ----
    // The 16 tiles of the source frames of up to 4 triplets per shot are copied (the caller's slice, before the deband) into
    // one of 3 staging textures (P533; was 2) (3 slots of 4 x 4 tiles stacked: 2048 x 6144, the source's format) and read back with
    // DO_NOT_WAIT from 2 submits after the triplet's last copy on. P386: the mapped staging goes to the meter's worker thread
    // (grain_meter.h), which checksums and converts it, releases it (unmapped here on a later submit) and runs the meter maths.
    struct GmStage { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11Texture2D> dtex; ComPtr<ID3D11ShaderResourceView> dsrv; /* P515 TEST ONLY: GPU meter align source (DEFAULT, luma SRV) */ int state = 0; /* 0 free, 1 filling, 2 waiting, 3 mapped (worker reading) */ uint64_t shot = 0; int triplet = -1; uint64_t lastCopy = 0; int misses = 0;
                     std::shared_ptr<pushmpc::grainmeter::TripFlows> flows; /* P520 TEST ONLY: this triplet's GPU flows for the worker */ Clock::time_point t0{}; /* P520: its shot's first frame */
                     int feedEnt = -1; /* P532 TEST ONLY: the GPU meter feed ring entry whose flows this staging waits for (-1 none) */
                     std::atomic<int> released{0}; GmStage() = default; GmStage& operator=(GmStage&&) = delete; };
    uint64_t gmFullKey = ~0ull, gmFullWaits = 0;   // P545 TEST ONLY: the last triplet logged as waiting for a worker slot; how many waited
    // P548 TEST ONLY: PUSHMPC_TEST_GRAIN_WORKER_REFUSE=1: the first Submit attempt of each triplet is treated as refused (Submit not called), so the
    // P545 worker-full path (the staging waits in state 2 with its flows) runs once per triplet. Unset: no change.
    std::vector<uint64_t> gmRefused;
    GmStage gmStage[3];   // P533: 3 (was 2): with the never-wait GPU feed a staging waits for its flows; at a real submit rate 2 skipped triplets (P533 PGSN)
    DXGI_FORMAT gmFormat = DXGI_FORMAT_UNKNOWN; uint32_t gmW = 0, gmH = 0; bool gmSd = false;   // P833g: gmSd = the stagings hold SD triplets (W x 3H, full picture per slot)
    pushmpc::grainmeter::ShotClock gmClock;   // reset at open and close (the first shot of a stream is shot 1)
    pushmpc::grainmeter::CutDedupe gmDedupe;   // P530 TEST ONLY: one cut seen by the guard and the merge flag starts one shot (reset with gmClock)
    uint64_t gmMergeCuts = 0;   // P528 TEST ONLY: cuts the merge's GPU cut flag found (w0 side, read back never-wait); monotonic, fed into gmClock with cutsSeen
    Clock::time_point gmShotT0{};   // P520: the current shot's first frame (the worker's time-to-table lines)
    std::unique_ptr<pushmpc::grainmeter::Worker> gmWorker;   // created at the first read-back
    uint64_t gmSubmits = 0, gmSkipped = 0, gmRead = 0; bool gmBroken = false;
    // P537 TEST ONLY: wall split of submit() for the call that records a GPU meter feed and the 4 after it (set by gmAFeed)
    int gmTsWatch = 0; uint64_t gmTsRec = 0, gmTsCall = 0; Clock::time_point gmTsCap0{}, gmTsCap1{}, gmTsPf0{}, gmTsRet{};
    // P541 TEST ONLY: one end-state line per capture triplet (to-the-worker | dropped-shot-ended | skipped-no-staging | skipped-worker-full |
    // released-at-shot-end | released-at-discontinuity | released-after-N | released-at-teardown); N = PUSHMPC_TEST_GRAIN_METER_RELEASE_N (default 24)
    uint64_t gmEnds = 0;
    // ---- P410 (PushCoreGrain.h): the grain merge on the frame path ----
    // The caller's raw slice (before the deband, P010 only) goes into an own 3-texture ring; from the 3rd frame on the 4 passes
    // run on luma with centre t = the previous frame and neighbours t-1 / t+1 = the frame before it / this frame, into a test
    // texture. NOT copied into the ingress slot yet (the direct path has no t+1 when t is handed over: the next step).
    // Levels: PUSHMPC_TEST_GRAIN_MERGE_SD (6 numbers, bands 64-192..704-940; default 2 2 3 3 4 4). PUSHMPC_TEST_GRAIN_MERGE_DUMP
    // (a file path): the 512x512 tile at (1184,554) (P556: PUSHMPC_TEST_GRAIN_MERGE_DUMP_XY) of centre frame 4 is read back (DO_NOT_WAIT, later submits) and written there.
    struct GmmState : pushmpc::grainshaders::Ring {   // its shaders are kept when a size change starts the state again
        bool init = false, broken = false; uint32_t w = 0, h = 0;
        DXGI_FORMAT fmt = DXGI_FORMAT_P010; bool nv12 = false, m2Logged = false;   // P566 (N7): the stream format the set was built for (NV12 = the GM_NV12 shaders, R8_UINT views)
        ComPtr<ID3D11Texture2D> ring[3]; ComPtr<ID3D11ShaderResourceView> ringV[3];
        ComPtr<ID3D11Texture2D> tf[3]; ComPtr<ID3D11ShaderResourceView> tfs[3]; ComPtr<ID3D11UnorderedAccessView> tfu[3];
        ComPtr<ID3D11Texture2D> out; ComPtr<ID3D11UnorderedAccessView> outU; ComPtr<ID3D11Buffer> cb;
        ComPtr<ID3D11Texture2D> stage; int stageState = 0; /* 0 none, 1 copied, 2 written */ int misses = 0;
        uint64_t frames = 0, runs = 0; int64_t centrePts = 0, prevPts = 0; double sd[6] = {2, 2, kGmSdMid, kGmSdMid, 4, 4}; std::string dump; uint64_t dumpFrame = 4;   // P502: PUSHMPC_TEST_GRAIN_MERGE_DUMP_FRAME
        uint32_t dx = kGm2X, dy = kGm2Y;   // P556 TEST ONLY: PUSHMPC_TEST_GRAIN_MERGE_DUMP_XY (the dump box origin; unset = 1184,554)
        bool sdPinned = false; int sdLogged = -1; int workLogged = -1;  /* P558 */   // P499: PUSHMPC_TEST_GRAIN_MERGE_SD set (pinned wins); the last logged meter state (-1 none, 0 off, 1 on)
        double sdLast[6] = {};   // P510: the levels last logged while on (a change while on is logged as "levels refined")
        ComPtr<ID3D11Texture2D> shown; ComPtr<ID3D11UnorderedAccessView> shownU; bool merged = false;   // P418: the centre frame with the merged luma (for its slot)
        ComPtr<ID3D11Texture2D> slotStage, origStage; int slotState = 0; int64_t slotPts = 0;   // P423: tile of the SHOWN slot + of the raw centre (P010) read back
        // P527: the cut statistic (GmCut -> 3 uints: active, changed vs w0, changed vs w1), read by GmV2 (t7); TEST ONLY staging ring for the levels log
        int cutGRaw = 0; ComPtr<ID3D11Buffer> cutB, cutSt[8]; ComPtr<ID3D11ShaderResourceView> cutS; ComPtr<ID3D11UnorderedAccessView> cutU;
        int64_t cutTag[8] = {-1, -1, -1, -1, -1, -1, -1, -1}; uint64_t cutAt[8] = {}; int cutNext = 0; uint64_t cutDropped = 0;   // P528: unconditional ring (centre tag, merge index of the copy)
        // P529: GPU cut epoch (cutB element 3, GmEpoch); epSeen = the newest epoch read back, epConsumed = epSeen when the shot clock last ran (the host count
        // the levels belong to, cbuffer p0); cutU3 clears elements 0..2 only; per ring slot the host count and gate-enable this centre's merge used (log)
        ComPtr<ID3D11UnorderedAccessView> cutU3; uint32_t epSeen = 0, epConsumed = 0, epHost[8] = {}; bool epEn[8] = {};
        // P620g: cutPend = this centre's epoch + read-back copy wait for the FULL chain's post-warp statistic (cutPad / cutEpEn = what the copy records)
        bool cutPend = false, cutEpEnP = false, cutLogged = false; uint32_t cutPad = 0; uint64_t cutLate = 0;
    } gmm;
    // ---- the shaders ----
    // All of them are compiled with the core (shaders/d3d11.cmake). grainShaders() creates the stage's set at the open, or at the first picture after
    // the setting went on live. A device that refuses one, or a later set-up step that fails, ends in grainOff(): the stage is off and says why.
    std::string grainWhy;
    // ---- TEST ONLY (P452, R7b-5, PUSHMPC_TEST_GRAIN_MERGE=2): the chain arm on the meter tile (1184,554) 512 ----
    // The offline tools of P445/P449 (gpuchain, gpuwarp, gpuseed) on 512 crops of the 3 ring frames: GPU 4x4 means -> blocking read-back ->
    // PcSeedFromMeans (CPU, reference code) -> seeded neighbour -> 4-level align + 2 refine passes + pix -> GmWarp of the unseeded neighbour
    // crop -> the 4 merge passes with float Ws (GM_WSF) -> the crop's luma pasted over the shown centre at (1184,554) (outside: the =1 merge).
    // Needs PUSHMPC_TEST_GRAIN_MERGE_TILE=1 (the frame grid is R7b-6); without it =2 runs as =1 (logged once). The seed read-back WAITS
    // (the means of t+1 exist only from this submit on): a test-only stall, an open design point.
    struct Gm2Tex { ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11ShaderResourceView> s; ComPtr<ID3D11UnorderedAccessView> u; uint32_t w = 0, h = 0; };
    struct Gm2Buf { ComPtr<ID3D11Buffer> b; ComPtr<ID3D11UnorderedAccessView> u; };
    struct Gm2State : pushmpc::grainshaders::Chain {
        bool init = false, broken = false, logged = false;
        float lastW = -1.0f;   // P551: the =2 crop's last uploaded band-3 sD (strength log once per change)
        // R7b-5e-2b (P476): the GPU phasecorr seed (shaders/grain_seed.hlsl), only with D3D11 doubles + extended doubles; else the CPU seed
        bool pcGpu = false, sdPending = false; uint64_t sdFrame = 0;
        ComPtr<ID3D11Buffer> cbP, winB, twB, pcB, pcMn, sdB[2], sdSt[2];
        ComPtr<ID3D11ShaderResourceView> winS, twS, sdS[2]; ComPtr<ID3D11UnorderedAccessView> pcBU, pcMnU, sdU[2];
        ComPtr<ID3D11Buffer> sfB[2]; ComPtr<ID3D11ShaderResourceView> sfS[2]; ComPtr<ID3D11UnorderedAccessView> sfU[2];   // P641g TEST ONLY (CUT=g)
        ComPtr<ID3D11Buffer> cbA, cbM;
        ComPtr<ID3D11Texture2D> crop[3], outT, qs[3]; ComPtr<ID3D11ShaderResourceView> cropV[3]; ComPtr<ID3D11UnorderedAccessView> outU;
        Gm2Buf bq, cl, be, fm, gmd;
        // P514 (step 3a): the GA_DOUBLE align kernels (bit-exact vs the meter's CPU align, P512): Bq 8 B, Wd (C x C, 8 B) at u7, pc0/pc1 = the
        // double PEND bits, pad0 (HLSL pa0) = refine flag. Nothing sets it yet (the TEST ONLY meter driver of step 3b will); off = today's float arm.
        bool alignDbl = false, meter = false; Gm2Buf wd;   // P515: meter = the TEST ONLY GPU meter align set (gmA): align shaders + buffers only, alignDbl on
        std::deque<Gm2Tex> pool; size_t next = 0;
        uint64_t runs = 0;
        // P560 TEST ONLY (PUSHMPC_TEST_GRAIN_MERGE_FULL=1): the chain's picture size (default the 512 crop = kGm2C); full = the frame-wide arm, meS = the strided median stand-in
        uint32_t cw = 512, ch = 512; bool full = false, medLogged = false; uint64_t splits = 0; bool splitLogged = false;   /* P619g */
        // P584g TEST ONLY (PUSHMPC_TEST_GRAIN_MERGE_CROP_XY="x y"): the crop / seed-tile origin (unset = kGm2X, kGm2Y = today); set once before the first init
        uint32_t cx = kGm2X, cy = kGm2Y; bool cxySet = false;
        // P609g TEST ONLY: the FULLDUMP prefix while the dump frame's chain runs (else empty): gm2Chain appends every pick's Call to <prefix>.calls<n>.bin
        std::string callDump;
    } gm2, gmA;   // P515: gmA = the TEST ONLY GPU meter align set (PUSHMPC_TEST_GPU_METER_ALIGN=1; gmAInit), own shaders, buffers and pool
    static constexpr double kGmSdMid = 3;   // the pinned level of the two middle bands
    static constexpr uint32_t kGm2X = 1184, kGm2Y = 554, kGm2C = 512;
    static constexpr int kGm2RC = 8, kGm2RF = 4;   // search radius at the coarsest level / the finer levels (gm2Run's rf, <= RC: Bq holds 17^2 offsets)
    // P516 (step 3b part 2, TEST ONLY, PUSHMPC_TEST_GPU_METER_ALIGN=1): once per process, the first triplet whose staging reaches state 2: tile
    // kGmATile of it through the meter's CPU align (ref::fe::phasecorr + align, RC/RF = kMeterRC/kMeterRF, run here on the staging read with a
    // blocking Map: a test-only stall) and through gm2Chain on gmA (double kernels) from the DEFAULT copy (dsrv) with the CPU's integer seeds;
    // the flows (fy, fx per pixel, neighbour slot 0 then slot 2) compared bit for bit and logged; PUSHMPC_TEST_GPU_METER_ALIGN_DUMP=path writes
    // path.gpu / path.cpu / path.gpu4 (the negative control: the same chain with RF 4). The worker's own CPU meter is unchanged.
    // P517: PUSHMPC_TEST_GPU_METER_ALIGN_TILES = "all" (tiles 0..15) or a list of tile numbers (unset: tile 5, P516); _TRIPLETS = N (default 1):
    // the first N triplets whose staging reaches state 2. With TILES set, the dumps are per tile: path.s<shot>.p<triplet>.t<j>.<ext>.
    static constexpr int kGmATile = 5;
    int gmADone = 0; Gm2State gmF;   // gmF: the gate's negative control (the float align kernels on the same source; TEST ONLY)
    // P520 (step 3c, TEST ONLY, PUSHMPC_TEST_GPU_METER_FLOWS=1 without _TILES): at a triplet's last copy, all 16 tiles through the GPU seed stage
    // + the null-seed chain on gmA (double), attached to the staging for the worker. No CPU reference here (the gate is gmADrive).
    // Pool order: one warm-up chain (zero seeds) fixes where the seed stage starts.
    // P532: no blocking read-back any more. The seeds and flows are copied into a never-wait ring (3 entries, tagged with shot + triplet + staging);
    // gmAFeedPoll maps them with DO_NOT_WAIT at later submits, a short thread unpacks them off the submit thread, and the flows are attached to their
    // staging when ready (the staging waits for them). A shot that ended before the map succeeded drops the triplet (logged).
    size_t gmAK0 = 0, gmFK0 = 0;   // P541: gmFK0 = the same pool mark for the float control set
    struct GmAFeedEnt { ComPtr<ID3D11Texture2D> fl; ComPtr<ID3D11Buffer> sd; int state = 0; /* 0 free, 1 recorded, 2 mapped (unpacking), 3 unpacked */
                        uint64_t shot = 0; int triplet = -1; int stage = -1; uint64_t rec = 0, mapAt = 0; int misses = 0; double recMs = 0, mapMs = 0; int nOk = 0;
                        std::shared_ptr<pushmpc::grainmeter::TripFlows> out; std::thread th; std::atomic<int> done{0};
                        ComPtr<ID3D11Query> qd, q0, q1; bool qOn = false, qFloat = false; uint64_t qShot = 0; int qTriplet = -1;   // P537 TEST ONLY: the feed chain's GPU time (timestamps, read never-wait)
                        std::vector<ComPtr<ID3D11Query>> pq; std::vector<int> pg; std::vector<std::array<uint64_t, 4>> pc; size_t pn = 0; int pTiles = 0;   // P545 TEST ONLY: per-pass marks
                        ~GmAFeedEnt() { if (th.joinable()) th.join(); } };
    static constexpr int kGmAFeedRing = 3;
    GmAFeedEnt gmAF[kGmAFeedRing];
    uint64_t gmAFDropped = 0;
    static constexpr const char* kGmPName[] = {"seed-input (codes + quarter mean)", "phasecorr seed", "seed copy", "codes + pyramid", "search L3 (coarsest, R 8)", "search L2", "search L1",
                                                 "search L0 (full)", "refine (2 iterations)", "pix (flows out)", "flows copy to ring", "warm-up chain (first triplet)", "end"};
    // P548 TEST ONLY: PUSHMPC_TEST_GPU_METER_PROFILE_SPLIT=1 (with _PROFILE=1): a mark before each search kernel (me, ca, warp, block sums, pick, md) per level;
    // group 13 + level * 6 + kernel. Unset: the P545 marks only.
    static constexpr int kGmPMarks = 13, kGmPSteps = 6, kGmPN = kGmPMarks + 4 * kGmPSteps;   // the marks, then 4 levels of steps
    static_assert(sizeof(kGmPName) / sizeof(*kGmPName) == kGmPMarks);
    bool gm2PSplit = false;   // P561 TEST ONLY: the =2 arm's split profile (PUSHMPC_TEST_GRAIN_MERGE_PROFILE=split) is recording
    GmAFeedEnt* gmProfE = nullptr; uint64_t gmPD = 0, gmPCp = 0, gmPU = 0, gmPG = 0;   // dispatches, copies + clears, cb updates, thread groups
    static constexpr int kGm2PRing = 4;
    GmAFeedEnt gm2PE[kGm2PRing]; uint64_t gm2PNext = 0, gm2PSkip = 0, gm2PDone = 0;
    // P712g TEST ONLY (R7a): meter (c) block table (shaders/grain_meter.hlsl). Own shaders, constants and textures (not the gm2 pool, so the pool's
    // call order is unchanged); a refused shader or no doubles logs once and turns only this off. Binds t0-t6, u0-u3, b0 (gm2Run restores them).
    struct McState { bool tried = false, ok = false; ComPtr<ID3D11ComputeShader> avg, gh, gv, hp, blk; ComPtr<ID3D11Buffer> cb, rec;
        ComPtr<ID3D11UnorderedAccessView> recU; Gm2Tex t[10]; uint32_t w = 0, h = 0; uint64_t runs = 0;
        // P723g TEST ONLY (R7b): staging ring for the table, mapped with DO_NOT_WAIT (oldest first; no free slot = a counted miss), host derivation
        ComPtr<ID3D11Buffer> ring[4]; bool busy[4] = {}; uint64_t rf[4] = {}; uint64_t miss = 0, got = 0; std::unique_ptr<pushmpc::grainmeter::McDerived> dv;
        // P728g TEST ONLY (R7b-2): per slot shot + triplet (-1 = the dump frame, not a centre: derived and logged, never fed); own worker (same meter() + Levels())
        uint64_t rs[4] = {}; int rt[4] = {}; uint64_t dShot = 0, lastShot = 0, dropped = 0, fed = 0, refused = 0; int dTrip = -1; Clock::time_point t0{};
        Clock::time_point rt0[4]{};   // P735g: per slot shot start (the shot clock's first frame with METER=1, else the first dispatch)
        std::unique_ptr<pushmpc::grainmeter::Worker> wk;
        // P790g TEST ONLY (C_TILES): the tile-local instance's own kernels and atlases (0 Gc R32_UINT, 1 FA / 2 FB R32G32 flows, 3 W0 / 4 W1 R32)
        ComPtr<ID3D11ComputeShader> wt, gct; Gm2Tex ta[5]; } mc, mcT;   // mc = frame-wide (c) on the remover's flows; mcT = P790g tile-local (c)
    bool mcNoDoublesLogged = false;   // P728g: once per session (McState is reset on a size change)
    bool mcTNv12Logged = false;   // P790g
    bool mcTDumped = false;   // P800g: the tile dump once per session (outside McState, which the close resets)

    // ---- the passes ----
    // ---- the ONE switch: PushCoreSettings.grainRemoval ----
    // 1 (On) and 2 (Auto) run the same stage: the merge's levels are the meter's measured ones, so a shot without grain evidence (or not measured
    // yet) passes through unchanged. Never on the quick-start graph (it ends before a shot's first table). The TEST knobs only override.
    bool grainOn() const { return config_ && config_->haveSettings && config_->settings.grainRemoval != 0 && !*quickGraph_; }
    int grainMergeMode() const { const int k = grainMergeKnob(); return k ? k : grainOn() ? 2 : 0; }
    bool grainMergeOn() const { return grainMergeMode() != 0; }
    bool grainMeterOn() const { return grainMeterKnob() || grainOn(); }
    bool grainMergeProduct() const { return grainMergeMode() == 2 && !grainMergeTileKnob(); }
    bool grainMergeTileOnly() const { return grainMergeTileKnob() || grainMergeProduct(); }
    bool grainMergeFull() const { return grainMergeFullKnob() || grainMergeProduct(); }
    bool grainMergeMedExact() const { return grainMergeMedKnob() || grainMergeProduct(); }
    void grainReset();
    bool gmRefuseOnce(uint64_t shot, uint64_t triplet);
    void gmEndState(uint64_t shot, int triplet, const std::string& st);
    static uint64_t gmReleaseN() { static const uint64_t n = [] { const char* e = std::getenv("PUSHMPC_TEST_GRAIN_METER_RELEASE_N"); const int v = e ? std::atoi(e) : 24; return uint64_t(v > 0 ? v : 24); }(); return n; }
    void gmResetStages();
    void grainMeterCapture(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint32_t submitFlags);
    bool grainOff(const char* what, HRESULT hr);
    bool grainShaders(bool nv);
    bool d11Doubles() const { return pushmpc::grainshaders::Doubles(d11.Get()); }
    void gmSlotDump();
    void cutCopy(uint64_t s);
    void grainMergeRun(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool shownUsed);
    pushmpc::grainshaders::Arm grainArm(const Gm2State& g) const { return { g.meter, g.alignDbl, grainMergeFull(), grainMergeMedExact(), grainMergeCutG(), gmBlockPerturb() }; }
    // P515 (step 3b part 1, TEST ONLY): the meter path's align set: double kernels (bit-exact vs the meter's CPU align, P512), RC/RF = the meter's
    // (kMeterRC / kMeterRF). Created on first use under the knob; P516: gmADrive = the one-tile gate (origin, stacked-texture source, read-back).
    bool gmAInit() { if (gmA.init) return true; if (gmA.broken) return false; gmA.meter = true; gmA.alignDbl = true; return gm2Init(gmA); }
    Gm2Tex& gm2Mk(uint32_t w, uint32_t h, DXGI_FORMAT f) { return gm2Mk(gm2, w, h, f); }
    Gm2Tex& gm2Mk(Gm2State& g, uint32_t w, uint32_t h, DXGI_FORMAT f);
    static bool gmBlockPerturb() { static const bool on = envIs("PUSHMPC_TEST_GRAIN_BLOCK_PERTURB", "1"); return on; }   // P564 TEST ONLY negative control
    bool gm2Init(Gm2State& g);
    bool gm2Init() { return gm2Init(gm2); }
    void gm2MedDump(Gm2State& g, int n, int l, uint32_t pny, uint32_t pnx);
    void gm2MedSyn(Gm2State& g, int n, int l, uint32_t N);
    void gm2Chain(Gm2State& g, ID3D11ShaderResourceView* const src[3], const unsigned oy[3], const unsigned ox[3], Gm2Tex* centre, const int (*seed)[2], int rf, Gm2Tex* fl[2]);
    static const std::vector<int>& gmATiles();
    static bool gmATilesSet() { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_TILES"); return e && *e; }
    static int gmATriplets() { static const int n = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_ALIGN_TRIPLETS"); const int v = e ? std::atoi(e) : 1; return std::clamp(v, 1, 64); }(); return n; }
    void gmADrive(GmStage& st);
    static void gmAFlowsOf(const std::vector<float>& v, const int sd[2][2], const double gp[2], pushmpc::grainmeter::TileFlows& o);
    static int gmAFeedFloat() { static const int f = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_FLOAT"); return !e ? 0 : std::strcmp(e, "1") == 0 ? 1 : std::strcmp(e, "alt") == 0 ? 2 : 0; }(); return f; }
    void gmAFeedFree(GmAFeedEnt& e);
    void gmAFeedReset() { for (auto& e : gmAF) gmAFeedFree(e); }
    static int gmAFeedWrong() { static const int w = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_FLOWS_WRONG"); return !e ? 0 : std::strcmp(e, "rf4") == 0 ? 1 : std::strcmp(e, "zero") == 0 ? 2 : 0; }(); return w; }
    static const std::vector<int>& gmAFeedDrop();
    // P545 TEST ONLY: PUSHMPC_TEST_GPU_METER_PROFILE=1: timestamp marks at each pass group of the feed chain (inside the P537 disjoint pair) with
    // CPU counts (Dispatch calls, copies + clears, constant-buffer updates, thread groups); one line per group when read. _PROFILE_TILES=N: only the
    // first N tiles are recorded (the triplet then gets no GPU flows: the worker's CPU path). Unset: no marks, no change.
    static bool gmProfOn() { static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_PROFILE")); return on; }
    static int gmProfTiles() { static const int n = [] { const char* e = std::getenv("PUSHMPC_TEST_GPU_METER_PROFILE_TILES"); const int v = e ? std::atoi(e) : 0; return v > 0 ? std::min(v, pushmpc::grainmeter::kTiles) : pushmpc::grainmeter::kTiles; }(); return n; }
    static bool gmProfSplit() { static const bool on = pushmpc::grainmeter::KnobOn(std::getenv("PUSHMPC_TEST_GPU_METER_PROFILE_SPLIT")); return on; }
    void gmPS(int l, int k) { if (gmProfE && (gmProfSplit() || gm2PSplit)) gmPMark(kGmPMarks + l * kGmPSteps + k); }
    static std::string gmPNm(int g);
    void gmPMark(int grp);
    void gmAFeed(GmStage& st);
    void gmAFeedPoll(uint64_t gmShot);
    static int gm2ProfMode();
    void gm2ProfPoll(uint32_t FW, uint32_t FH);
    bool gm2Ready(uint32_t vw, uint32_t vh);
    bool gm2SeedOnly(uint64_t s, uint32_t vw, uint32_t vh);
    int mcPoll(McState& mc, bool block);
    bool mcInit(McState& mc, uint32_t W, uint32_t H);
    bool mcTilesReady() { return mcInit(mcT, 2048, 2048); }   // P790g TEST ONLY: the atlas = the capture stage's 4 x 4 cells of 512
    void mcTileRun(GmStage& st);
    void mcRun(McState& mc, ID3D11ShaderResourceView* g, ID3D11ShaderResourceView* w0, ID3D11ShaderResourceView* w1, ID3D11ShaderResourceView* f0, ID3D11ShaderResourceView* f1, uint32_t W, uint32_t H, const char* dump, uint64_t frame, uint64_t shot = 0, int trip = -1, uint64_t idx = 0, bool cells = false);
    void gm2Run(uint64_t s, uint32_t vw, uint32_t vh, int rf = kGm2RF);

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
