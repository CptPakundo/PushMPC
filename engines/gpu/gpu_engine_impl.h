// SPDX-License-Identifier: GPL-3.0-or-later
// The portable GPU engine's state (Engine::Impl) and the types it names, private to the engine's own files
// (engines/gpu/gpu_engine.cpp, engines/gpu/gpu_upscale.cpp, engines/gpu/gpu_engine_grain.cpp, engines/gpu/gpu_hud.cpp, engines/gpu/gpu_costs.cpp).
#pragma once
#include "engines/gpu/gpu_engine.h"
#include "engines/grain/back.h"   // kNoTime, Lost
#include <map>
#include <algorithm>
#include "../../base/clock.h"   // the one monotonic clock
#include <cmath>
#include <cstring>
#include <deque>
#include <iterator>
#include <optional>
// HUD Lock: the rule (its constants, scales, the stillOf / edgeOf tables, the Auto gate), without contraction as
// engines/portable/hud_planes.h includes it (clang and gcc with FMA would fuse a * b + c and change the tables)
#if defined(__clang__)
#pragma float_control(push)
#pragma clang fp contract(off)
#elif defined(__GNUC__) && (defined(__aarch64__) || defined(__FMA__) || defined(__powerpc__))
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#define PMVS_GPU_HUD_GCC 1
#endif
#include "../../engine/include/pushmpc/hud_lock.h"
#if defined(__clang__)
#pragma float_control(pop)
#elif defined(PMVS_GPU_HUD_GCC)
#pragma GCC pop_options
#undef PMVS_GPU_HUD_GCC
#endif

namespace pmvs::gpu {

inline VkDeviceSize Align(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; }

enum P { PPyr0, PPyrDown, PDedup, PMe, PMeFinal, PMad, PFb, PInterp, PNis, PEasu, PRcas, PPack, POfConv, PBlur, PTap, PHudUpdate, PHudWeight, PHudCompose, PGrainBack, PShown, PSdrSums, PCount };
// Binding slots as the shaders declare them (hudupdate.comp, hudweight.comp, hudcompose.comp, fbcheck.comp).
enum HudUpdateSlot : uint32_t { kUpBY, kUpBU, kUpBV, kUpAY, kUpAU, kUpAV, kUpState };
enum HudWeightSlot : uint32_t { kWtState, kWtWeight, kWtLut, kWtCount };
enum HudComposeSlot : uint32_t { kCoWeight, kCoAY, kCoAU, kCoAV, kCoOut, kCoMY, kCoMU, kCoMV, kCoPairs };
enum FbSlot : uint32_t { kFbOwn, kFbOther, kFbStats, kFbCons };
// Pair::stats: 256-byte records; the MAD pass writes record 2, the forward and backward consistency checks 3 and 4.
constexpr VkDeviceSize kStatsRecord = 256, kStatsMad = 2 * kStatsRecord, kStatsFbF = 3 * kStatsRecord, kStatsFbK = 4 * kStatsRecord;
// Workgroups that cover n items with groups of `size` (the shader's local_size).
inline uint32_t Groups(int n, int size) { return uint32_t((n + size - 1) / size); }
constexpr VkDescriptorType CIS = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SI = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SB = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           SBD = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, UB = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SMP = VK_DESCRIPTOR_TYPE_SAMPLER,
                           SIM = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
struct GlobalMotion { float a[6] = {}; bool valid = false; };

struct Engine::Impl {
    std::shared_ptr<Context> ctx;
    Config cfg;
    int outW = 0, outH = 0, cw = 0, ch = 0, ocw = 0, och = 0, bps = 1;
    float kRaw = 255.f, maxV = 255.f;
    int levels = 4, finest = 1;
    std::vector<int> lw, lh;        // pyramid level sizes
    int fbx = 0, fby = 0, fbs = 16; // the finest grid (the field)
    bool useOf = false;
    Timing times;
    std::shared_ptr<Synthesizer> synth;

    struct Pipe { VkDescriptorSetLayout dsl = VK_NULL_HANDLE; VkPipelineLayout pl = VK_NULL_HANDLE; VkPipeline p = VK_NULL_HANDLE; std::vector<VkDescriptorType> types; uint32_t push = 0; };
    Pipe pipes[PCount];
    VkSampler nearest = VK_NULL_HANDLE, linear = VK_NULL_HANDLE;
    VkSemaphore timeline = VK_NULL_HANDLE;
    uint64_t value = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    // stage: what the job is of a picture's cost (GpuCalibration's, or one of those below: no part of a pair's or a made picture's); part: more jobs of the same stage follow for this picture; after: it waits for work
    // on another queue (the optical flow), which counts with it; open: handed over, its times not read yet; trial: a trial's. hostMs: recording it;
    // sentMs, wallMs: SeeDone's
    struct Job { static constexpr int kNothing = -1, kGrain = -2, kLay = -3, kEnlarge = -4, kCurve = -5;
        VkCommandBuffer cb = VK_NULL_HANDLE; VkDescriptorPool dp = VK_NULL_HANDLE; uint64_t value = 0; int stage = kNothing; bool part = false, after = false, open = false, trial = false; double startMs = 0, hostMs = 0, sentMs = 0, wallMs = -1; };
    std::vector<Job> jobs;
    size_t nextJob = 0;
    // what pictures cost: the times of each job, read when its place in the ring comes round again (its work is done then)
    VkQueryPool stamps = VK_NULL_HANDLE; uint64_t stampMask = 0, stampEnd = 0; double stampMs = 0, partMs = 0, partHostMs = 0, doneMs = 0;
    std::optional<pm::measure::EngineCosts<GpuCalibration>::Film> film;
    std::optional<pm::measure::EngineCosts<EnlargeCost>::Film> enlarged;   // the same film's enlarging, where it does
    std::optional<pm::measure::EngineCosts<CurveCost>::Film> curved;        // ... and what is done to it last
    pm::measure::Account trialTimes;
    void Stamp(Job& j, int which) { if (stamps) vkCmdWriteTimestamp(j.cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, stamps, uint32_t(&j - jobs.data()) * 2 + uint32_t(which)); }
    bool MakeStamps(std::string& err);
    void SeeDone(uint64_t v);
    void ReadTimes(Job& j);
    void ReadAll() { for (size_t i = 0; i < jobs.size(); ++i) ReadTimes(jobs[(nextJob + i) % jobs.size()]); }   // all done; the oldest first
    template <class V> V TrialOf(std::string& err);
    void EndFilm();   // all jobs done: the last stamps, then the film's times count from the next open on
    void StartFilm()   // at its first picture; a trial is none
    {
        if (trial || film) return;
        film.emplace(Costs(), KeyOf(ctx->Info(), cfg)); if (cfg.upscaler != Upscaler::None) enlarged.emplace(EnlargeCosts(), EnlargeKeyOf(ctx->Info(), cfg));
        if (Last()) curved.emplace(CurveCosts(), CurveKeyOf(ctx->Info(), cfg));
    }
    template <class V, class Film> void Time(Film& to, int stage, double ms, bool ofTrial) { if (const auto& w = V::kWork[size_t(stage)]; ofTrial) trialTimes.time(w.what, ms, int64_t(pm::MonoMs() * 1e4), w.side); else if (to) to->Add(size_t(stage), ms); }
    void CountEnlarging(int stage, double ms, bool ofTrial) { Time<EnlargeCost>(enlarged, stage, ms, ofTrial); }
    void Count(int stage, double ms, bool ofTrial) { if (const int of = cfg.upscaler != Upscaler::None ? EnlargeCost::Of(stage) : -1; of >= 0) CountEnlarging(of, ms, ofTrial); else Time<GpuCalibration>(film, stage, ms, ofTrial); }
    void Count(int stage, double ms) { Count(stage, ms, trial); }

    // serial: which upload the slot holds (HUD Lock tells frames apart by it, not by the reused slot index); whole: its pyramid is there, its luma
    // changes no more; cleaned: that luma is without its grain; at: its time in the film (gpu_engine.h YuvView::at)
    struct Slot { Image y, u, v; std::vector<Image> pyr; Image pyrF, ofLuma; bool used = false, whole = false, cleaned = false; uint64_t lastUse = 0, serial = 0; int64_t at = pm::grain::kNoTime; };
    bool Pyramid(Job& j, Slot& s, std::string& err);            // recorded behind what wrote the slot's luma
    // the planes of a new picture are recorded into job j, which is handed on by `send`: its pyramid behind them or, while grain is removed, its place in the
    // stream and the picture before it made whole. The job's ticket (0: failed)
    template <class Send> uint64_t Arrive(Job& j, int slot, int64_t at, std::string& err, Send send)
    {
        Slot& s = slots[size_t(slot)]; const bool waits = GrainRuns(); s.serial = ++nextSerial; s.at = at;
        Barrier(j.cb);
        if (!waits && !Pyramid(j, s, err)) return 0;
        const uint64_t v = send(j); if (!v) return 0;
        s.used = true; s.lastUse = v; s.whole = !waits; s.cleaned = false; if (!trial) BackCame(at);
        if (waits && !GrainNext(slot, j.part, err)) { s.used = false; return 0; }   // the pyramid's job, when one follows, is the rest of this picture's upload
        return v;
    }
    void PlanesIn(Job& j, VkBuffer from, Slot& s);              // a picture in the staging layout into its slot
    Job* RealJob(int slot, int out, int64_t shown, std::string& err);   // Real, RealWith: the job that makes a picture that came a finished frame, not sent yet; null: why in err
    bool HandPacked(Job& j, const PackedRecorder& rec, int out, uint64_t& ticket, std::string& err);   // GenerateWith, RealWith: the finished frame to its host, and the job sent
    bool Whole(int slot, std::string& err);                     // a slot about to be used: as it came if the picture after it has not come yet
    // ---- grain removal (Config::grain; gpu_engine_grain.cpp) ----
    pm::grain::Raw hostLuma{};                                  // the luma of the picture that is being uploaded, where it lies in normal memory: the processor takes the grain out of it there
    struct GrainStage; std::shared_ptr<GrainStage> grain;       // shared: only its own file knows it whole. Null: off, grainLine says why
    std::string grainLine = "grain removal: off"; pm::live::Lack grainLack; pm::GrainMs grainMs;   // grainMs: what it takes here, as the plan counts it (0: it does not run)
    void GrainTook(double ms);                                  // a centre was timed
    pm::grain::ShareWords GrainCounted(int turn) const;         // what the centre of that job of the stream's, which is done, lost
    void GrainOpen();                                           // before the slots and jobs are counted
    int GrainJobs() const;                                      // the jobs it needs at once
    bool GrainRuns() const { return grain && !trial; }          // a trial counts the engine without it
    bool GrainNext(int slot, bool& pyramid, std::string& err);   // slot's planes are there: into the stream, and the picture before it made whole (pyramid: in a job of its own)
    bool GrainNextThere(int slot, Slot* was, std::string& err);  // ... by the card's own stream, and by the processor. was: the picture before, where it can still lose its grain
    bool GrainNextHere(Slot* was, std::string& err);
    // ---- grain put back (Config::grain.back; gpu_engine_back.cpp) ----
    struct BackStage; std::shared_ptr<BackStage> back;          // shared as grain is. Null: nothing is laid
    void BackOpen();                                            // from GrainOpen
    void BackFree();
    int BackJobs() const { return back ? cfg.outSlots + 2 : 0; }   // each finished picture has one more
    void BackCame(int64_t at);                                  // a picture of that time is in; nothing is known to have gone of it
    void BackGiven(int64_t at, const pm::grain::Back& of);      // what goes back over the picture of that time, known already
    void BackLost(int64_t at, const pm::grain::Lost& lost, int turn, uint64_t done);   // its grain went in the stream's job `turn`, done at that value
    void BackCount(int turn);                                   // that job's buffers are used again: what it counted is read now
    void BackTook(double ms);                                   // one picture was timed
    // Behind everything that makes a finished picture and before it leaves in any way: j has written it (output slot `out`, or extOut) and is handed on here, where grain goes over it; the
    // job behind it is the caller's then. shown: its time in the film. A slot never gets any, so what is made of it next is made of the clean picture
    bool LayBack(Job*& j, int64_t shown, int out, std::string& err);
    // ---- what is done to every finished picture last (Config::hdr, Config::seen; gpu_engine_shown.cpp): an ordinary film shown in HDR, Colour vision assist ----
    struct ShownStage; std::shared_ptr<ShownStage> last;       // shared as grain is. Null: the pictures leave as they are drawn
    bool ShownOpen(std::string& err);                           // once the sizes stand: the two sheets, and where a picture is drawn
    void ShownFree();
    void ShownLost(const std::string& why);                     // it cannot be set up here: the film plays without, said once
    bool CurveSums(Job& j, const Slot& s, std::string& err);    // with the pyramid: the limiter's sums of a film picture, whole now
    bool CurveTo(uint64_t serial, std::string& err);            // the limiter over every film picture up to that one, which is shown now
    void CurveScene(uint64_t serial);                           // another scene begins with it
    void CurveAnew();                                           // the next picture does not follow the last one
    bool Last() const { return cfg.hdr || cfg.seen; }
    int ShownJobs() const { return Last() ? cfg.outSlots + 2 : 0; }   // each finished picture has one more
    bool Show(Job*& j, int slot, int out, std::string& err);    // j handed on as at LayBack; slot: the film picture it is, or the one it stands behind
    // What every picture gets last, whatever made it and wherever it goes: its grain (LayBack), then the light and the colours it is shown in (Show)
    bool Finish(Job*& j, int slot, int64_t shown, int out, std::string& err) { return LayBack(j, shown, out, err) && Show(j, slot, out, err); }
    uint64_t nextSerial = 0;
    std::vector<Slot> slots;
    struct Pair { bool used = false; int a = -1, b = -1; Buffer fieldF, fieldK, costF, costK, consF, consK, stats, hold, hostF, hostK; bool holdOn = false; int zx = 0, zy = 0, zw = 0, zh = 0; uint64_t lastUse = 0, meTicket = 0; double t0 = 0; uint64_t hudB = 0; };
    std::vector<Pair> pairs;
    std::vector<Buffer> sweep1, sweep2;   // per level
    Buffer staging[2]; uint64_t stagingUse[2] = { 0, 0 }; int nextStaging = 0;
    Buffer gpuPlanar; uint64_t gpuPlanarUse = 0;   // UploadWith's device-memory staging (made on first use)
    VkDeviceSize stOffU = 0, stOffV = 0;
    // How a finished picture lies in a buffer. The steps that make one write `drawn`, the film's own depth; the host gets `leaves`. They are one and the same but where
    // something is done to it last (ShownOpen)
    struct Sheet : OutputLayout { int bits = 8, bps = 1, shift = 0; bool one = false; int Flags() const { return (one ? 1 : 0) | shift << 8; } };   // one: U and V interleaved; Flags: as the shaders read them
    Sheet SheetOf(int bits, bool one, bool high, int unit = 4) const;   // of the output's size; high: the samples in the upper bits of 16; unit: what a row's bytes are a multiple of
    Sheet drawn, leaves;
    struct Place { const Buffer* buf; VkDeviceSize at, size; };
    Place Leaves(int out) const { return { extOut ? extOut : &readback, extOut ? 0 : leaves.stride * VkDeviceSize(out), leaves.stride }; }   // output `out` as the host gets it
    Place Drawn(int out) const;                                 // ... and where the steps draw it
    Buffer readback;
    // an imported output (a player's dma-buf frame buffer) replacing the readback slot for one Generate / Real
    const Buffer* extOut = nullptr;
    std::map<int, Buffer> imports; int nextImport = 1;
    Buffer rectBuf;   // ReadRect's host buffer (grown on demand)
    VkImageUsageFlags planeUse = 0;   // the source slots' use (Configure): ReadRect copies out of a slot only with TRANSFER_SRC (Config::deviceReadback)
    std::vector<bool> outUsed;
    Buffer dedupStats; int nextDedup = 0;
    Buffer dummy;
    Image midY, midU, midV, coefScale, coefUsm;
    // the luma's way to the output: one step or two, each from the picture before it (the first: midY)
    struct UpStep { Image tmp, y; Buffer nis; };
    std::vector<UpStep> upSteps; Enlarging enlarging;
    bool MakeSteps(std::string& err);                         // gpu_upscale.cpp, as the next one and UpscaleAndPack
    bool LoadNis(Job& j, Buffer& stage, std::string& err);
    void Fit();                                               // gpu_costs.cpp, before anything is made: whether the film has the time for enlarging, for HDR and for the assist (Config::film; byAuto, hdrMayGo)
    Lighting lighting, seeing;   // of HDR, of the assist
    int EnlargeJobs() const { return cfg.upscaler != Upscaler::None ? cfg.outSlots + 2 : 0; }   // each made picture has one more
    // behind what made a picture at the film's size (j, handed on here): a job of its own, for its time is no part of the made picture's. The job is the caller's then
    bool Enlarge(Job*& j, int out, std::string& err);
    Buffer tapBuf;   // Tap's words (made on first use)
    // ---- HUD Lock (Config::hudLock; engine/include/pushmpc/hud_lock.h) ----
    // state: x, y, z (0), w as half bits; weight: the compose weight of the frames up to the next real frame; lut: stillOf
    // and edgeOf by half bits (hud_lock.h's own functions); counts: two 256-byte samples (locked, moving), used in turn.
    // The host side keeps what hud::Lock / PushHudLock keep: the update count, the pending sample (one sample late),
    // the proof mode, and the Auto gate.
    struct Hud {
        int mode = pushmpc::hud::kOff;
        bool on = false;                    // asked for and this build has the shaders
        Image state, weight;
        Buffer lut, counts;
        pushmpc::hud::AutoGate gate{ pushmpc::hud::kOff };
        float lumaOffset = 0, lumaScale = 0, chromaScale = 0;
        uint64_t updates = 0, samples = 0, countTicket = 0, composed = 0, stale = 0;
        bool countPending = false, movesKnown = false;
        int ring = 0, pendingRing = 0;
        unsigned locked = 0, moving = 0, maxLocked = 0;
        // the pairs estimated and not learned yet, in order; serials of the frames learned last
        struct Entry { uint64_t a = 0, b = 0; int slotA = -1, slotB = -1; };
        std::deque<Entry> queue;
        uint64_t lastA = 0, lastB = 0;
        // what hud::AutoGate::Poll reads
        int w = 0, h = 0;
        int width() const { return w; }
        int height() const { return h; }
        bool Counting() const { return true; }
        unsigned LockedPixels() const { return locked; }
        unsigned MovingPixels() const { return moving; }
        unsigned ProofMode() const { return movesKnown && uint64_t(moving) * 4u >= uint64_t(w) * uint64_t(h) ? 1u : 0u; }
    } hud, streamHud;   // streamHud: the stream's while a trial runs (SetTrial; the trial learns into a state of its own)
    void HudFree();
    bool HudSetup(std::string& err);
    bool HudHarvest(std::string& err);
    bool HudStep(const Hud::Entry& e, std::string& err);
    bool HudDrainTo(uint64_t b, std::string& err);   // learns every queued pair up to the one whose B is b
    bool HudCompose(Job& j, const Pair& pr, int mode, int target, int out, std::string& err);   // the lock's weights and the areas left alone
    // optical flow
    struct OfSet {
        VkOpticalFlowSessionNV session = VK_NULL_HANDLE;
        Image a, b, flowF, flowB, costF, costB;
        Buffer bufF, bufB, cbufF, cbufB;
        VkCommandBuffer cb = VK_NULL_HANDLE;
        bool cost = false;
        uint64_t last = 0, run = 0;   // run: of its last pair, whose vectors the session keeps as hints
    };
    std::vector<OfSet> ofSets;
    size_t ofNext = 0;
    uint64_t ofRun = 0;   // the run of pairs at hand, each following the one before
    int ofLevel = 0, ofGw = 0, ofGh = 0;   // the flow's input level (0 full size, 1 half) and its 4x4 grid
    VkCommandPool ofPool = VK_NULL_HANDLE;
    Buffer hintF, hintK, hintCost, hintStats;   // the hybrid mode's flow fields (block-matcher candidates)
    void FreeOf()
    {
        const VkDevice d = ctx->Dev();
        for (auto& s : ofSets) {
            for (Image* i : { &s.a, &s.b, &s.flowF, &s.flowB, &s.costF, &s.costB }) ctx->Destroy(*i);
            for (Buffer* b : { &s.bufF, &s.bufB, &s.cbufF, &s.cbufB }) ctx->Destroy(*b);
            if (s.session) vkDestroyOpticalFlowSessionNV(d, s.session, nullptr);
        }
        ofSets.clear();
        for (Buffer* b : { &hintF, &hintK, &hintCost, &hintStats }) ctx->Destroy(*b);
        if (ofPool) vkDestroyCommandPool(d, ofPool, nullptr);
        ofPool = VK_NULL_HANDLE;
    }

    ~Impl() { Free(); }
    void Free();
    bool MakePipes(std::string& err);
    Job& Begin(std::string& err, bool& ok, int stage = Job::kNothing, bool part = false);
    void End(Job& j) { Barrier(j.cb); Stamp(j, 1); vkEndCommandBuffer(j.cb); j.sentMs = pm::MonoMs(); j.hostMs = j.sentMs - j.startMs; j.open = true; }   // the host reads what the job wrote
    uint64_t Submit(Job& j, std::string& err, uint64_t waitValue = 0);
    uint64_t SubmitEx(Job& j, const ExternalSync& s, std::string& err);   // also waits for / signals the owner's semaphores
    bool WaitValue(uint64_t v, std::string& err);
    void Barrier(VkCommandBuffer cb) const;
    void ToGeneral(VkCommandBuffer cb, VkImage img) const;
    // descriptor writing + dispatch for one pipeline
    struct Bind {
        Impl& m; Job& j; P p;
        std::vector<VkWriteDescriptorSet> w;
        std::deque<VkDescriptorImageInfo> ii;
        std::deque<VkDescriptorBufferInfo> bi;
        std::vector<uint32_t> dyn;
        Bind(Impl& mm, Job& jj, P pp) : m(mm), j(jj), p(pp) {}
        Bind& Img(uint32_t b, VkImageView v, VkSampler s = VK_NULL_HANDLE)
        {
            const VkDescriptorType t = m.pipes[p].types[b];
            ii.push_back({ t == CIS || t == SMP ? (s ? s : m.nearest) : VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL });
            VkWriteDescriptorSet x{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            x.dstBinding = b; x.descriptorCount = 1; x.descriptorType = t; x.pImageInfo = &ii.back();
            w.push_back(x);
            return *this;
        }
        Bind& Buf(uint32_t b, const Buffer& buf, VkDeviceSize off = 0, VkDeviceSize range = VK_WHOLE_SIZE)
        {
            const VkDescriptorType t = m.pipes[p].types[b];
            if (t == SBD) { dyn.push_back(uint32_t(off)); bi.push_back({ buf.buf, 0, range }); }
            else bi.push_back({ buf.buf, off, range });
            VkWriteDescriptorSet x{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            x.dstBinding = b; x.descriptorCount = 1; x.descriptorType = t; x.pBufferInfo = &bi.back();
            w.push_back(x);
            return *this;
        }
        Bind& Buf(uint32_t b, const Place& p) { return Buf(b, *p.buf, p.at, p.size); }
        bool Run(const void* push, uint32_t gx, uint32_t gy, std::string& err)
        {
            VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            ai.descriptorPool = j.dp; ai.descriptorSetCount = 1; ai.pSetLayouts = &m.pipes[p].dsl;
            VkDescriptorSet set = VK_NULL_HANDLE;
            if (vkAllocateDescriptorSets(m.ctx->Dev(), &ai, &set) != VK_SUCCESS) { err = "vkAllocateDescriptorSets failed"; return false; }
            for (auto& x : w) x.dstSet = set;
            vkUpdateDescriptorSets(m.ctx->Dev(), uint32_t(w.size()), w.data(), 0, nullptr);
            vkCmdBindPipeline(j.cb, VK_PIPELINE_BIND_POINT_COMPUTE, m.pipes[p].p);
            vkCmdBindDescriptorSets(j.cb, VK_PIPELINE_BIND_POINT_COMPUTE, m.pipes[p].pl, 0, 1, &set, uint32_t(dyn.size()), dyn.data());
            if (m.pipes[p].push && push) vkCmdPushConstants(j.cb, m.pipes[p].pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, m.pipes[p].push, push);
            vkCmdDispatch(j.cb, std::max(1u, gx), std::max(1u, gy), 1);
            return true;
        }
    };
    bool Interp(Job& j, int sa, int sb, const Pair* pr, float t, int mode, int target, int out, std::string& err);
    bool UpscaleAndPack(Job& j, int out, std::string& err);
    bool MotionDir(Job& j, int sa, int sb, const Pair* prev, bool forward, Pair& pr, std::string& err);
    bool MotionOf(int sa, int sb, Pair& pr, bool fresh, bool hint, std::string& err);
    bool hintNow = false;   // the hybrid mode: MotionDir adds the hint fields as candidates
    // both fields' per-block consistency (fbcheck.comp twice) and the agreement counts
    GlobalMotion globalF, globalK;   // fitted to the last pair's fields (FitAffine): the next pair's global candidate
    // the fields into host memory (the global-motion fit reads them after the wait)
    void Mirror(Job& j, Pair& pr)
    {
        Barrier(j.cb);
        VkBufferCopy c{ 0, 0, VkDeviceSize(fbx) * VkDeviceSize(fby) * 8 };
        vkCmdCopyBuffer(j.cb, pr.fieldF.buf, pr.hostF.buf, 1, &c);
        vkCmdCopyBuffer(j.cb, pr.fieldK.buf, pr.hostK.buf, 1, &c);
    }
    bool Consist(Job& j, Pair& pr, std::string& err)
    {
        struct { int bx, by, bs; } pb{ fbx, fby, fbs };
        const uint32_t gx = uint32_t((fbx + 7) / 8), gy = uint32_t((fby + 7) / 8);
        if (!Bind(*this, j, PFb).Buf(kFbOwn, pr.fieldF).Buf(kFbOther, pr.fieldK).Buf(kFbStats, pr.stats, kStatsFbF, kStatsRecord).Buf(kFbCons, pr.consF).Run(&pb, gx, gy, err)) return false;
        if (!Bind(*this, j, PFb).Buf(kFbOwn, pr.fieldK).Buf(kFbOther, pr.fieldF).Buf(kFbStats, pr.stats, kStatsFbK, kStatsRecord).Buf(kFbCons, pr.consK).Run(&pb, gx, gy, err)) return false;
        return true;
    }
    // the stream's budget: slots, pairs and outs [0, n); the trial's reserve [n, size) (Engine::SetTrial). One picker for the three.
    int nSlots = 0, nPairs = 0, nOuts = 0; bool trial = false;
    template <class V, class U> int FreeIn(const V& v, int n, U used) const { for (int i = trial ? n : 0, e = trial ? int(v.size()) : n; i < e; ++i) if (!used(v[size_t(i)])) return i; return -1; }
    int FreeSlot() const { return FreeIn(slots, nSlots, [](const Slot& s) { return s.used; }); }
    int64_t ShownAt(const Pair& p, float t) const { return pm::grain::TimeBetween(slots[size_t(p.a)].at, slots[size_t(p.b)].at, t); }   // a made picture's time in the film
    int FreePair() const { return FreeIn(pairs, nPairs, [](const Pair& p) { return p.used; }); }
    int FreeOut() const { return FreeIn(outUsed, nOuts, [](bool u) { return u; }); }
};

}  // namespace pmvs::gpu
