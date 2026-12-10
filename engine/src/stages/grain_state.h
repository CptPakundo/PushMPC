// grain_state.h: the state of the grain removal stage (its passes: PushCoreGrainStage.inl)
#pragma once
#include "engine/src/core_types.h"
#include "pushmpc/src/PushCoreGrainShaders.h"   // the grain removal stage's shader lists
#include "pushmpc/grain_meter_capture.h"   // P384: the grain meter's tile capture
#include "pushmpc/grain_meter.h"   // P386: the grain meter's maths on a worker thread (front + back end of the CPU reference)
#include "pushmpc/PushCoreGrain.h"   // P410: the grain merge on the frame path
#include <atomic>
#include <deque>
#include <string>
#include <thread>

namespace pushmpc::core {

// grain removal: tile capture and meter feed, the merge, its GPU align, seed and median, meter (c)
struct GrainState {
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
    // P418: hold-one-frame on the direct path while the merge runs: frame t waits for t+1's submit, gets the merged
    // luma in its slot there and goes to the graph then (same pts/flags/timing). EOF/pause: poll hands it out unmerged after 250 ms;
    // seek/reload/close drop it. Counts in pendingOut().
    int64_t gmSkipPts = INT64_MIN;   // P664g: the frame whose merge already ran in the hold-off branch (its BUSY resubmit skips it)
    // P686g (route Q, TEST ONLY): q = the held frame entered on the queue path; it leaves into pendingIn (gmQOut), never straight to the graph
    struct GmHeld { bool on = false, debandPending = false, q = false; uint32_t slot = 0; uint64_t copyValue = 0, seq = 0; int64_t pts = 0; uint32_t flags = 0; bool haveTiming = false; PushCoreSubmitTiming timing{}; } gmHeld;
    int gmNoHoldSeen = 0;   // P637g TEST ONLY: non-warm-up submits counted for PUSHMPC_TEST_GRAIN_MERGE_NOHOLD
    uint64_t gmHeldMerged = 0, gmHeldPlain = 0, gmDebandHeldRuns = 0; bool gmNv12DebandLogged = false;   // P566; P567: deband runs on held frames
    uint64_t gmHeldEntered = 0, gmHeldDropped = 0, gmSwitchMerged = 0, gmSwitchCut = 0, gmBusySite[6] = {};   // P671g TEST ONLY: closed hold totals + BUSY per site (knob on)
    int64_t gmBusyPts = INT64_MIN; std::chrono::steady_clock::time_point gmBusyT0{};
    uint64_t gmQHeldRefused = 0;   // P686g TEST ONLY: canSubmit refusals the q held frame decided (cap or slot)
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
    static constexpr const char* kGmPName[13] = {"seed-input (codes + quarter mean)", "phasecorr seed", "seed copy", "codes + pyramid", "search L3 (coarsest, R 8)", "search L2", "search L1",
                                                 "search L0 (full)", "refine (2 iterations)", "pix (flows out)", "flows copy to ring", "warm-up chain (first triplet)", "end"};
    // P548 TEST ONLY: PUSHMPC_TEST_GPU_METER_PROFILE_SPLIT=1 (with _PROFILE=1): a mark before each search kernel (me, ca, warp, block sums, pick, md) per level;
    // group 13 + level * 6 + kernel. Unset: the P545 marks only.
    static constexpr int kGmPN = 13 + 4 * 6;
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
};

}  // namespace pushmpc::core
