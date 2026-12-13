// SPDX-License-Identifier: GPL-3.0-or-later
// pushmpc.Enhance, portable GPU engine (see gpu_engine.h).
#include "gpu_engine.h"
#include <map>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <iterator>
#include "NIS_Config.h"
#include "spv_all.h"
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
#include "../../../pushmpc/include/pushmpc/hud_lock.h"
#if defined(__clang__)
#pragma float_control(pop)
#elif defined(PMVS_GPU_HUD_GCC)
#pragma GCC pop_options
#undef PMVS_GPU_HUD_GCC
#endif

namespace pmvs::gpu {

namespace {

double NowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
VkDeviceSize Align(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; }

enum P { PPyr0, PPyrDown, PDedup, PMe, PMeFinal, PMad, PFb, PInterp, PNis, PEasu, PRcas, PPack, POfConv, PBlur, PCells, PRepair8, PRepair16, PTap, PHudUpdate, PHudWeight, PHudCompose, PCount };
// Binding slots as the shaders declare them (hudupdate.comp, hudweight.comp, hudcompose.comp, fbcheck.comp).
enum HudUpdateSlot : uint32_t { kUpBY, kUpBU, kUpBV, kUpAY, kUpAU, kUpAV, kUpState };
enum HudWeightSlot : uint32_t { kWtState, kWtWeight, kWtLut, kWtCount };
enum HudComposeSlot : uint32_t { kCoWeight, kCoAY, kCoAU, kCoAV, kCoOut, kCoMY, kCoMU, kCoMV };
enum FbSlot : uint32_t { kFbOwn, kFbOther, kFbStats, kFbCons };
// Pair::stats: 256-byte records; the MAD pass writes record 2, the forward and backward consistency checks 3 and 4.
constexpr VkDeviceSize kStatsRecord = 256, kStatsMad = 2 * kStatsRecord, kStatsFbF = 3 * kStatsRecord, kStatsFbK = 4 * kStatsRecord;
// Workgroups that cover n items with groups of `size` (the shader's local_size).
inline uint32_t Groups(int n, int size) { return uint32_t((n + size - 1) / size); }
constexpr VkDescriptorType CIS = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SI = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SB = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           SBD = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, UB = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SMP = VK_DESCRIPTOR_TYPE_SAMPLER,
                           SIM = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
constexpr veyra::portable::MotionSettings kBlocks{};   // the block rule's floor, ratio and share: the CPU engine's (Motion.h)
struct PipeDesc { const uint32_t* code; size_t bytes; std::vector<VkDescriptorType> types; uint32_t push; };
std::vector<PipeDesc> Descs()
{
    return {
        { kSpv_pyr0, sizeof(kSpv_pyr0), { CIS, SI }, 16 },
        { kSpv_pyrdown, sizeof(kSpv_pyrdown), { SI, SI }, 16 },
        { kSpv_dedup, sizeof(kSpv_dedup), { SI, SI, SBD }, 8 },
        { kSpv_me, sizeof(kSpv_me), { SI, SI, SB, SB, SB, SB, SB }, 104 },
        { kSpv_mefinal, sizeof(kSpv_mefinal), { SB, SB, SB, SBD }, 32 },
        { kSpv_mad, sizeof(kSpv_mad), { SI, SI, SBD }, 8 },
        { kSpv_fbcheck, sizeof(kSpv_fbcheck), { SB, SB, SBD, SB }, 12 },
        { kSpv_interp, sizeof(kSpv_interp), { CIS, CIS, CIS, CIS, CIS, CIS, SB, SB, SBD, SI, SI, SI, SB, SB, SB }, 112 },
        { kSpv_nis, sizeof(kSpv_nis), { UB, SMP, SIM, SIM, SIM, SI }, 0 },
        { kSpv_easu, sizeof(kSpv_easu), { CIS, SI }, 72 },
        { kSpv_rcas, sizeof(kSpv_rcas), { CIS, SI }, 24 },
        { kSpv_pack, sizeof(kSpv_pack), { CIS, CIS, CIS, SBD }, 64 },
        { kSpv_ofconv, sizeof(kSpv_ofconv), { SB, SB, SI, SI, SB, SB, SBD }, 52 },
        { kSpv_blur, sizeof(kSpv_blur), { SI, SI }, 8 },
        // the held-drawing repair (cells.comp, repair8/16.comp): absent from a build whose SPIR-V predates them (no repair)
#ifdef PMVS_HAVE_REPAIR_SPV
        { kSpv_cells, sizeof(kSpv_cells), { CIS, CIS, CIS, CIS, SB }, 24 },
        { kSpv_repair8, sizeof(kSpv_repair8), { SI, SI, SI, CIS, CIS, CIS, CIS, CIS, CIS, CIS, CIS, CIS, CIS }, 80 },
        { kSpv_repair16, sizeof(kSpv_repair16), { SI, SI, SI, CIS, CIS, CIS, CIS, CIS, CIS, CIS, CIS, CIS, CIS }, 80 },
#else
        { nullptr, 0, {}, 0 }, { nullptr, 0, {}, 0 }, { nullptr, 0, {}, 0 },
#endif
        // ContentDetect's GPU tap (tap.comp): absent from a build whose SPIR-V predates it (the frames are then not measured)
#ifdef PMVS_HAVE_TAP_SPV
        { kSpv_tap, sizeof(kSpv_tap), { CIS, CIS, CIS, SB }, 44 },
#else
        { nullptr, 0, {}, 0 },
#endif
        // HUD Lock (hudupdate, hudweight, hudcompose): absent from a build whose SPIR-V predates them (no lock)
#ifdef PMVS_HAVE_HUD_SPV
        { kSpv_hudupdate, sizeof(kSpv_hudupdate), { CIS, CIS, CIS, CIS, CIS, CIS, SI }, 52 },
        { kSpv_hudweight, sizeof(kSpv_hudweight), { SI, SI, SB, SB }, 16 },
        { kSpv_hudcompose, sizeof(kSpv_hudcompose), { SI, CIS, CIS, CIS, SBD, SI, SI, SI }, 56 },
#else
        { nullptr, 0, {}, 0 }, { nullptr, 0, {}, 0 }, { nullptr, 0, {}, 0 },
#endif
    };
}

struct Cell { int32_t vx, vy, cost, zero; float subx, suby; int32_t pcost, pad; };   // me.comp's Cell (std430: 32 bytes)

uint32_t AsU(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// the global motion of a field: an affine model v(x, y) = (a0 + a1 x + a2 y, a3 + a4 x + a5 y) fitted by iteratively
// reweighted least squares (Huber, 1 px), on up to 6000 blocks. Valid when it explains the field: half the blocks within
// 1.5 px and a median residual under 1 px (a pan, a zoom, a rotation, a camera move behind small objects).
struct GlobalMotion { float a[6] = {}; bool valid = false; };
GlobalMotion FitAffine(const float* field, int bx, int by, int bs)
{
    GlobalMotion g;
    const int n = bx * by;
    if (n < 16) return g;
    const int stride = std::max(1, n / 6000);
    double ax[3] = { 0, 0, 0 }, ay[3] = { 0, 0, 0 };
    std::vector<float> w(size_t(n), 1.f);
    for (int it = 0; it < 5; ++it) {
        double M[3][3] = {}, rx[3] = {}, ry[3] = {};
        for (int k = 0; k < n; k += stride) {
            const double x = (k % bx + 0.5) * bs, y = (k / bx + 0.5) * bs, ww = w[size_t(k)];
            const double b[3] = { 1.0, x, y };
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) M[r][c] += ww * b[r] * b[c];
                rx[r] += ww * b[r] * field[2 * k]; ry[r] += ww * b[r] * field[2 * k + 1];
            }
        }
        // 3x3 solve (Cramer); a singular system (no spread) ends the fit
        auto det3 = [](double m[3][3]) { return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]); };
        const double d = det3(M);
        if (std::abs(d) < 1e-9) return g;
        for (int col = 0; col < 3; ++col) {
            double Mx[3][3], My[3][3];
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) { Mx[r][c] = c == col ? rx[r] : M[r][c]; My[r][c] = c == col ? ry[r] : M[r][c]; }
            ax[col] = det3(Mx) / d; ay[col] = det3(My) / d;
        }
        for (int k = 0; k < n; k += stride) {
            const double x = (k % bx + 0.5) * bs, y = (k / bx + 0.5) * bs;
            const double ex = field[2 * k] - (ax[0] + ax[1] * x + ax[2] * y), ey = field[2 * k + 1] - (ay[0] + ay[1] * x + ay[2] * y);
            const double r = std::sqrt(ex * ex + ey * ey);
            w[size_t(k)] = float(r <= 1.0 ? 1.0 : 1.0 / r);
        }
    }
    std::vector<float> res;
    int inl = 0, cnt = 0;
    for (int k = 0; k < n; k += stride) {
        const double x = (k % bx + 0.5) * bs, y = (k / bx + 0.5) * bs;
        const double ex = field[2 * k] - (ax[0] + ax[1] * x + ax[2] * y), ey = field[2 * k + 1] - (ay[0] + ay[1] * x + ay[2] * y);
        const float r = float(std::sqrt(ex * ex + ey * ey));
        res.push_back(r); inl += r < 1.5f ? 1 : 0; ++cnt;
    }
    std::nth_element(res.begin(), res.begin() + long(res.size() / 2), res.end());
    g.valid = inl * 2 >= cnt && res[res.size() / 2] < 1.0f;
    g.a[0] = float(ax[0]); g.a[1] = float(ax[1]); g.a[2] = float(ax[2]); g.a[3] = float(ay[0]); g.a[4] = float(ay[1]); g.a[5] = float(ay[2]);
    return g;
}

} // namespace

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
    struct Job { VkCommandBuffer cb = VK_NULL_HANDLE; VkDescriptorPool dp = VK_NULL_HANDLE; uint64_t value = 0; };
    std::vector<Job> jobs;
    size_t nextJob = 0;

    // serial: which upload the slot holds (HUD Lock tells frames apart by it, not by the reused slot index)
    struct Slot { Image y, u, v; std::vector<Image> pyr; Image pyrF, ofLuma; bool used = false; uint64_t lastUse = 0, serial = 0; };
    uint64_t nextSerial = 0;
    std::vector<Slot> slots;
    struct Pair { bool used = false; int a = -1, b = -1; Buffer fieldF, fieldK, costF, costK, consF, consK, stats, hold, hostF, hostK; bool holdOn = false; int zx = 0, zy = 0, zw = 0, zh = 0; uint64_t lastUse = 0, meTicket = 0; double t0 = 0; uint64_t hudB = 0; };
    std::vector<Pair> pairs;
    std::vector<Buffer> sweep1, sweep2;   // per level
    Buffer staging[2]; uint64_t stagingUse[2] = { 0, 0 }; int nextStaging = 0;
    Buffer gpuPlanar; uint64_t gpuPlanarUse = 0;   // UploadWith's device-memory staging (made on first use)
    VkDeviceSize stOffU = 0, stOffV = 0;
    Buffer readback; VkDeviceSize outStride = 0, offU = 0, offV = 0; int pitchY = 0, pitchC = 0;
    // an imported output (a player's dma-buf frame buffer) replacing the readback slot for one Generate / Real
    const Buffer* extOut = nullptr;
    std::map<int, Buffer> imports; int nextImport = 1;
    Buffer rectBuf;   // ReadRect's host buffer (grown on demand)
    std::vector<bool> outUsed;
    Buffer dedupStats; int nextDedup = 0;
    Buffer dummy;
    Image midY, midU, midV, upTmp, upY, coefScale, coefUsm;
    Buffer nisUbo;
    // the held-drawing repair (Config::regionRepair): each part's generated picture at the source size, the parts' mask
    // (RGBA8 on the cell grid), the cell grid's readback
    Image rep[3][3], repMask; Buffer repMaskStage, cellsBuf, tapBuf;
    int cellPx = 0, cellsX = 0, cellsY = 0;
    bool repairOk = false;
    bool Pyramid(Job& j, Slot& s, std::string& err);
    // ---- HUD Lock (Config::hudLock; pushmpc/include/pushmpc/hud_lock.h) ----
    // state: x, y, z (0), w as half bits; weight: the compose weight of the frames up to the next real frame; lut: stillOf
    // and edgeOf by half bits (hud_lock.h's own functions); counts: two 256-byte samples (locked, moving), used in turn.
    // The host side keeps what hud::Lock / PushHudLock keep: the update count, the pending sample (one sample late,
    // never waited for), the proof mode, and the Auto gate.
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
        bool internal = false;              // RepairSlot's own pairs: not learned
        // what hud::AutoGate::Poll reads
        int w = 0, h = 0;
        int width() const { return w; }
        int height() const { return h; }
        bool Counting() const { return true; }
        unsigned LockedPixels() const { return locked; }
        unsigned MovingPixels() const { return moving; }
        unsigned ProofMode() const { return movesKnown && uint64_t(moving) * 4u >= uint64_t(w) * uint64_t(h) ? 1u : 0u; }
    } hud;
    void HudFree();
    bool HudSetup(std::string& err);
    void HudHarvest();
    bool HudStep(const Hud::Entry& e, std::string& err);
    bool HudDrainTo(uint64_t b, std::string& err);   // learns every queued pair up to the one whose B is b
    bool HudCompose(Job& j, const Pair& pr, int mode, int target, int out, std::string& err);
    // optical flow
    struct OfSet {
        VkOpticalFlowSessionNV session = VK_NULL_HANDLE;
        Image a, b, flowF, flowB, costF, costB;
        Buffer bufF, bufB, cbufF, cbufB;
        VkCommandBuffer cb = VK_NULL_HANDLE;
        bool cost = false;
        uint64_t last = 0;
    };
    std::vector<OfSet> ofSets;
    size_t ofNext = 0;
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
    Job& Begin(std::string& err, bool& ok);
    uint64_t Submit(Job& j, std::string& err, uint64_t waitValue = 0);
    uint64_t SubmitEx(Job& j, const ExternalSync& s, std::string& err);   // also waits for / signals the owner's semaphores
    bool WaitValue(uint64_t v, std::string& err) const;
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
    bool Interp(Job& j, int sa, int sb, const Pair* pr, float t, int mode, int target, int out, std::string& err, const Image* mids = nullptr);
    bool UpscaleAndPack(Job& j, int out, std::string& err);
    int OutFlags() const { return (cfg.semiPlanarOut ? 1 : 0) | ((cfg.msbOut && bps == 2 ? 16 - cfg.bits : 0) << 8); }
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
    int FreeOut() const { for (size_t i = 0; i < outUsed.size(); ++i) if (!outUsed[i]) return int(i); return -1; }
};

void Engine::Impl::Free()
{
    if (!ctx) return;
    const VkDevice d = ctx->Dev();
    if (ctx->External()) { std::string e; if (timeline) WaitValue(value, e); }   // a shared device: wait for our own work only
    else vkDeviceWaitIdle(d);
    for (auto& s : slots) { ctx->Destroy(s.y); ctx->Destroy(s.u); ctx->Destroy(s.v); for (auto& i : s.pyr) ctx->Destroy(i); ctx->Destroy(s.pyrF); ctx->Destroy(s.ofLuma); }
    slots.clear();
    for (auto& p : pairs) { ctx->Destroy(p.fieldF); ctx->Destroy(p.fieldK); ctx->Destroy(p.costF); ctx->Destroy(p.costK); ctx->Destroy(p.consF); ctx->Destroy(p.consK); ctx->Destroy(p.hostF); ctx->Destroy(p.hostK); ctx->Destroy(p.stats); ctx->Destroy(p.hold); }
    pairs.clear();
    for (auto& b : sweep1) ctx->Destroy(b);
    for (auto& b : sweep2) ctx->Destroy(b);
    sweep1.clear(); sweep2.clear();
    for (auto& b : staging) ctx->Destroy(b);
    for (auto& kv : imports) ctx->Destroy(kv.second);
    imports.clear();
    ctx->Destroy(rectBuf);
    ctx->Destroy(gpuPlanar);
    ctx->Destroy(readback); ctx->Destroy(dedupStats); ctx->Destroy(dummy); ctx->Destroy(nisUbo);
    for (Image* i : { &midY, &midU, &midV, &upTmp, &upY, &coefScale, &coefUsm }) ctx->Destroy(*i);
    for (auto& part : rep) for (Image& i : part) ctx->Destroy(i);
    ctx->Destroy(repMask); ctx->Destroy(repMaskStage); ctx->Destroy(cellsBuf); ctx->Destroy(tapBuf); repairOk = false;
    HudFree();
    FreeOf();
    for (auto& j : jobs) if (j.dp) vkDestroyDescriptorPool(d, j.dp, nullptr);
    jobs.clear();
    if (pool) vkDestroyCommandPool(d, pool, nullptr);
    pool = VK_NULL_HANDLE;
    if (timeline) vkDestroySemaphore(d, timeline, nullptr);
    timeline = VK_NULL_HANDLE;
    for (auto& p : pipes) {
        if (p.p) vkDestroyPipeline(d, p.p, nullptr);
        if (p.pl) vkDestroyPipelineLayout(d, p.pl, nullptr);
        if (p.dsl) vkDestroyDescriptorSetLayout(d, p.dsl, nullptr);
        p = {};
    }
    if (nearest) vkDestroySampler(d, nearest, nullptr);
    if (linear) vkDestroySampler(d, linear, nullptr);
    nearest = linear = VK_NULL_HANDLE;
    outUsed.clear();
    ctx.reset();
}

bool Engine::Impl::MakePipes(std::string& err)
{
    const VkDevice d = ctx->Dev();
    const auto descs = Descs();
    for (int i = 0; i < PCount; ++i) {
        const PipeDesc& pd = descs[size_t(i)];
        Pipe& p = pipes[i];
        if (!pd.code) continue;   // a shader this build does not have (the repair's): its pipeline stays empty
        p.types = pd.types; p.push = pd.push;
        std::vector<VkDescriptorSetLayoutBinding> b(pd.types.size());
        for (size_t k = 0; k < b.size(); ++k) { b[k].binding = uint32_t(k); b[k].descriptorType = pd.types[k]; b[k].descriptorCount = 1; b[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT; }
        VkDescriptorSetLayoutCreateInfo li{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        li.bindingCount = uint32_t(b.size()); li.pBindings = b.data();
        if (vkCreateDescriptorSetLayout(d, &li, nullptr, &p.dsl) != VK_SUCCESS) { err = "vkCreateDescriptorSetLayout failed"; return false; }
        VkPushConstantRange pr{ VK_SHADER_STAGE_COMPUTE_BIT, 0, pd.push };
        VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pli.setLayoutCount = 1; pli.pSetLayouts = &p.dsl; pli.pushConstantRangeCount = pd.push ? 1 : 0; pli.pPushConstantRanges = &pr;
        if (vkCreatePipelineLayout(d, &pli, nullptr, &p.pl) != VK_SUCCESS) { err = "vkCreatePipelineLayout failed"; return false; }
        VkShaderModuleCreateInfo si{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        si.codeSize = pd.bytes; si.pCode = pd.code;
        VkShaderModule mod = VK_NULL_HANDLE;
        if (vkCreateShaderModule(d, &si, nullptr, &mod) != VK_SUCCESS) { err = "vkCreateShaderModule failed (shader " + std::to_string(i) + ")"; return false; }
        VkComputePipelineCreateInfo ci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        ci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr };
        ci.layout = p.pl;
        const VkResult r = vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, &p.p);
        vkDestroyShaderModule(d, mod, nullptr);
        if (r != VK_SUCCESS) { err = "vkCreateComputePipelines failed (shader " + std::to_string(i) + ", " + std::to_string(int(r)) + ")"; return false; }
    }
    VkSamplerCreateInfo s{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    s.magFilter = s.minFilter = VK_FILTER_NEAREST; s.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    s.addressModeU = s.addressModeV = s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; s.maxLod = 0;
    if (vkCreateSampler(d, &s, nullptr, &nearest) != VK_SUCCESS) { err = "vkCreateSampler failed"; return false; }
    s.magFilter = s.minFilter = VK_FILTER_LINEAR;
    if (vkCreateSampler(d, &s, nullptr, &linear) != VK_SUCCESS) { err = "vkCreateSampler failed"; return false; }
    return true;
}

void Engine::Impl::Barrier(VkCommandBuffer cb) const
{
    VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

void Engine::Impl::ToGeneral(VkCommandBuffer cb, VkImage img) const
{
    VkImageMemoryBarrier ib{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    ib.srcAccessMask = 0; ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = img; ib.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
}

bool Engine::Impl::WaitValue(uint64_t v, std::string& err) const
{
    if (v == 0) return true;
    VkSemaphoreWaitInfo wi{ VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
    wi.semaphoreCount = 1; wi.pSemaphores = &timeline; wi.pValues = &v;
    const VkResult r = vkWaitSemaphores(ctx->Dev(), &wi, 10ull * 1000 * 1000 * 1000);
    if (r != VK_SUCCESS) { err = r == VK_TIMEOUT ? "the GPU did not finish within 10 s" : "vkWaitSemaphores failed (" + std::to_string(int(r)) + ")"; return false; }
    return true;
}

Engine::Impl::Job& Engine::Impl::Begin(std::string& err, bool& ok)
{
    Job& j = jobs[nextJob];
    nextJob = (nextJob + 1) % jobs.size();
    ok = WaitValue(j.value, err);
    vkResetDescriptorPool(ctx->Dev(), j.dp, 0);
    vkResetCommandBuffer(j.cb, 0);
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(j.cb, &bi);
    Barrier(j.cb);   // after everything submitted before (the scratch images and buffers are shared)
    return j;
}

uint64_t Engine::Impl::Submit(Job& j, std::string& err, uint64_t waitValue)
{
    Barrier(j.cb);   // the host reads what this job wrote
    vkEndCommandBuffer(j.cb);
    const uint64_t v = ++value;
    VkTimelineSemaphoreSubmitInfo ts{ VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    ts.signalSemaphoreValueCount = 1; ts.pSignalSemaphoreValues = &v;
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    if (waitValue) { ts.waitSemaphoreValueCount = 1; ts.pWaitSemaphoreValues = &waitValue; }
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.pNext = &ts;
    si.commandBufferCount = 1; si.pCommandBuffers = &j.cb;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &timeline;
    if (waitValue) { si.waitSemaphoreCount = 1; si.pWaitSemaphores = &timeline; si.pWaitDstStageMask = &waitStage; }
    const VkResult r = ctx->Submit(si, VK_NULL_HANDLE);
    if (r != VK_SUCCESS) { err = "vkQueueSubmit failed (" + std::to_string(int(r)) + ")"; return 0; }
    j.value = v;
    return v;
}

// ---- HUD Lock --------------------------------------------------------------------------------------------------------
namespace {
namespace ph = pushmpc::hud;
// half bits -> float (exact)
float HalfValue(uint32_t h)
{
    const uint32_t s = (h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, mnt = h & 0x3FFu;
    if (e == 0) { const float v = float(mnt) * (1.0f / 16777216.0f); return s ? -v : v; }
    const uint32_t b = e == 31 ? (s | 0x7F800000u | (mnt << 13)) : (s | ((e + 112u) << 23) | (mnt << 13));
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}
const char* HudModeName(int mode) { return mode == ph::kOn ? "on" : mode == ph::kAuto ? "auto" : "off"; }
}

void Engine::Impl::HudFree()
{
    if (ctx) { ctx->Destroy(hud.state); ctx->Destroy(hud.weight); ctx->Destroy(hud.lut); ctx->Destroy(hud.counts); }
    hud = Hud{};
}

bool Engine::Impl::HudSetup(std::string& err)
{
    HudFree();
    const int mode = std::clamp(cfg.hudLock, int(ph::kOff), int(ph::kAuto));
    hud.mode = mode;
    hud.gate = ph::AutoGate(mode);
    hud.w = cfg.width; hud.h = cfg.height;
    if (mode == ph::kOff) return true;                                                          // off: nothing at all
    if (!pipes[PHudUpdate].p || !pipes[PHudWeight].p || !pipes[PHudCompose].p) return true;   // no shaders: unavailable
    // the rule's 0..1 scale of this source (hud_lock.h YuvView: limited range expanded)
    ph::YuvView<uint16_t> yv;
    yv.bits = unsigned(cfg.bits); yv.limited = !cfg.hudFullRange;
    hud.lumaOffset = yv.lumaOffset(); hud.lumaScale = yv.lumaScale(); hud.chromaScale = yv.chromaScale();
    const VkImageUsageFlags use = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const VkBufferUsageFlags bu = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (!ctx->CreateImage(cfg.width, cfg.height, VK_FORMAT_R16G16B16A16_UINT, use, false, hud.state, err)
        || !ctx->CreateImage(cfg.width, cfg.height, VK_FORMAT_R32_SFLOAT, use, false, hud.weight, err)
        || !ctx->CreateBuffer(65536 * 4, bu, true, hud.lut, err) || !ctx->CreateBuffer(512, bu, true, hud.counts, err)) return false;
    // stillOf and edgeOf of every half value the state can hold, by hud_lock.h's own functions (outputMode 0)
    float* lut = static_cast<float*>(hud.lut.map);
    for (uint32_t h = 0; h < 32768; ++h) {
        const float v = (h & 0x7C00u) == 0x7C00u ? 0.f : HalfValue(h);
        ph::State s; s.x = v; s.y = v; s.w = v;
        lut[h] = ph::StillOf(s);
        lut[32768 + h] = ph::EdgeOf(s, 0);
    }
    std::memset(hud.counts.map, 0, 512);
    hud.on = true;
    return true;
}

// PushHudLock::harvest / hud::Lock::Harvest: the sample taken last, if the GPU has made it; else the one before it counts
// once more (nothing waits, unless Config::hudWaitCount)
void Engine::Impl::HudHarvest()
{
    if (!hud.countPending) return;
    hud.countPending = false;
    uint64_t v = 0;
    bool done = vkGetSemaphoreCounterValue(ctx->Dev(), timeline, &v) == VK_SUCCESS && v >= hud.countTicket;
    if (!done && cfg.hudWaitCount) { std::string e; done = WaitValue(hud.countTicket, e); }
    if (done) {
        const uint32_t* c = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(hud.counts.map) + size_t(hud.pendingRing) * 256);
        hud.locked = c[0]; hud.moving = c[1];
        hud.maxLocked = std::max(hud.maxLocked, hud.locked);
    }
    ++hud.samples;
    hud.movesKnown = true;
}

// one real frame learned: hud::Lock::Update(B, A) (after Update(A, reset) when the chain broke), the gate polled after
// each, as a CPU port calls them
bool Engine::Impl::HudStep(const Hud::Entry& e, std::string& err)
{
    if (e.slotA < 0 || e.slotB < 0 || slots[size_t(e.slotA)].serial != e.a || slots[size_t(e.slotB)].serial != e.b) return true;   // gone
    const bool fresh = e.a != hud.lastB;
    if (fresh) {   // Update(A, reset): the state starts over; nothing harvested, nothing counted
        hud.countPending = false; hud.movesKnown = false;
        ++hud.updates;
        hud.gate.Poll(hud);
    }
    const bool sample = hud.updates % ph::kCountEvery == 0;
    if (sample) HudHarvest();
    const unsigned proof = hud.ProofMode();
    bool ok = true;
    Job& j = Begin(err, ok);
    if (!ok) return false;
    const Slot& A = slots[size_t(e.slotA)];
    const Slot& B = slots[size_t(e.slotB)];
    if (sample) { vkCmdFillBuffer(j.cb, hud.counts.buf, VkDeviceSize(hud.ring) * 256, 256, 0); Barrier(j.cb); }
    struct { int W, H, fresh, proof; float kRaw, lumaOffset, lumaScale, chromaScale, kRise, kStill, kFade, kProofRise, kProven; } pu{
        cfg.width, cfg.height, fresh ? 1 : 0, int(proof), kRaw, hud.lumaOffset, hud.lumaScale, hud.chromaScale, ph::kRise, ph::kStill, ph::kFade, ph::kProofRise, ph::kProven };
    if (!Bind(*this, j, PHudUpdate).Img(kUpBY, B.y.view).Img(kUpBU, B.u.view).Img(kUpBV, B.v.view).Img(kUpAY, A.y.view).Img(kUpAU, A.u.view).Img(kUpAV, A.v.view).Img(kUpState, hud.state.view)
             .Run(&pu, Groups(cfg.width, 16), Groups(cfg.height, 8), err)) { Submit(j, err); return false; }
    Barrier(j.cb);
    struct { int W, H, count, pad; } pw{ cfg.width, cfg.height, sample ? 1 : 0, 0 };
    if (!Bind(*this, j, PHudWeight).Img(kWtState, hud.state.view).Img(kWtWeight, hud.weight.view).Buf(kWtLut, hud.lut).Buf(kWtCount, hud.counts, VkDeviceSize(hud.ring) * 256, 256)
             .Run(&pw, Groups(cfg.width, 16), Groups(cfg.height, 16), err)) { Submit(j, err); return false; }
    const uint64_t v = Submit(j, err);
    if (!v) return false;
    if (sample) { hud.countPending = true; hud.pendingRing = hud.ring; hud.countTicket = v; hud.ring ^= 1; }
    ++hud.updates;
    hud.gate.Poll(hud);
    hud.lastA = e.a; hud.lastB = e.b;
    return true;
}

bool Engine::Impl::HudDrainTo(uint64_t b, std::string& err)
{
    while (!hud.queue.empty() && hud.queue.front().b <= b) {
        const Hud::Entry e = hud.queue.front();
        hud.queue.pop_front();
        if (!HudStep(e, err)) return false;
    }
    return true;
}

// hud::Lock::ComposeYuv on the generated frame of pair pr (modes 0 generated, 2 its B, 3 the blend; 1 is A itself),
// into what the generation path wrote: the packed output (target 0) or the upscaler's intermediates (target 1)
bool Engine::Impl::HudCompose(Job& j, const Pair& pr, int mode, int target, int out, std::string& err)
{
    if (!hud.on || mode == 1 || !pr.hudB || !hud.lastB) return true;
    if (pr.hudB != hud.lastB) ++hud.stale;
    if (!hud.gate.Composing()) return true;
    Barrier(j.cb);
    const Slot& A = slots[size_t(pr.a)];
    struct { int W, H, CW, CH, plane, target, bps, pitchY, pitchC, offU, offV, outFlags; float kRaw, maxV; } pc{
        cfg.width, cfg.height, cw, ch, 0, target, bps, pitchY, pitchC, int(offU), int(offV), OutFlags(), kRaw, maxV };
    const VkDeviceSize outOff = target == 0 && !extOut ? outStride * VkDeviceSize(out) : 0;
    const Buffer& outB = extOut ? *extOut : readback;
    for (int plane = 0; plane < 2; ++plane) {
        pc.plane = plane;
        const int per = target == 0 ? 4 / bps : 1;
        const int w = plane ? cw : cfg.width, h = plane ? ch : cfg.height;
        if (!Bind(*this, j, PHudCompose).Img(kCoWeight, hud.weight.view).Img(kCoAY, A.y.view).Img(kCoAU, A.u.view).Img(kCoAV, A.v.view).Buf(kCoOut, outB, outOff, outStride)
                 .Img(kCoMY, midY.view).Img(kCoMU, midU.view).Img(kCoMV, midV.view).Run(&pc, Groups(Groups(w, per), 16), Groups(h, 8), err)) return false;
    }
    Barrier(j.cb);
    ++hud.composed;
    return true;
}

HudStats Engine::Hud() const
{
    const Impl::Hud& h = m->hud;
    HudStats s;
    s.mode = h.mode; s.available = h.on;
    s.state = h.mode == ph::kOff ? 0u : !h.on ? 2u : h.gate.State();
    s.locked = h.locked; s.moving = h.moving; s.maxLocked = h.maxLocked;
    s.samples = h.samples; s.updates = h.updates; s.composed = h.composed; s.stale = h.stale;
    return s;
}
bool Engine::SetHudLock(int mode, std::string& err)
{
    Impl& I = *m;
    if (!I.ctx) { err = "GPU engine: not configured"; return false; }
    if (I.cfg.hudLock == mode && (I.hud.on || mode == ph::kOff || I.hud.mode == mode)) return true;
    if (!I.WaitValue(I.value, err)) return false;   // nothing in flight reads the lock's images
    I.cfg.hudLock = mode;
    if (!I.HudSetup(err)) return false;
    if (!I.hud.on) return true;
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return false;
    I.ToGeneral(j.cb, I.hud.state.img); I.ToGeneral(j.cb, I.hud.weight.img);
    const uint64_t v = I.Submit(j, err);
    return v && I.WaitValue(v, err);
}
std::string Engine::HudLine() const
{
    const Impl::Hud& h = m->hud;
    std::string s = std::string("HUD Lock: ") + HudModeName(h.mode);
    if (h.mode != ph::kOff && !h.on) s += " (not running: this build has no HUD Lock shaders)";
    return s;
}
void Engine::HudReset()
{
    Impl::Hud& h = m->hud;
    h.queue.clear();
    h.lastA = h.lastB = 0;
    h.updates = h.samples = h.composed = h.stale = 0;
    h.countPending = h.movesKnown = false;
    h.locked = h.moving = h.maxLocked = 0;
    h.gate.Reset();
}
bool Engine::HudRead(std::vector<float>& weights, std::vector<uint16_t>& state, std::string& err)
{
    Impl& I = *m;
    if (!I.hud.on) { err = "HUD Lock is not running"; return false; }
    const size_t n = size_t(I.cfg.width) * size_t(I.cfg.height);
    const size_t at = (n * 4 + 7) & ~size_t(7);   // the state's offset: a multiple of its 8-byte texel (odd sizes)
    Buffer st;
    if (!I.ctx->CreateBuffer(VkDeviceSize(at + n * 8), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, st, err)) return false;
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) { I.ctx->Destroy(st); return false; }
    VkBufferImageCopy r{};
    r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    r.imageExtent = { uint32_t(I.cfg.width), uint32_t(I.cfg.height), 1 };
    vkCmdCopyImageToBuffer(j.cb, I.hud.weight.img, VK_IMAGE_LAYOUT_GENERAL, st.buf, 1, &r);
    r.bufferOffset = VkDeviceSize(at);
    vkCmdCopyImageToBuffer(j.cb, I.hud.state.img, VK_IMAGE_LAYOUT_GENERAL, st.buf, 1, &r);
    const uint64_t v = I.Submit(j, err);
    ok = v && I.WaitValue(v, err);
    if (ok) {
        const uint8_t* p = static_cast<const uint8_t*>(st.map);
        weights.resize(n); state.resize(n * 4);
        std::memcpy(weights.data(), p, n * 4);
        std::memcpy(state.data(), p + at, n * 8);
    }
    I.ctx->Destroy(st);
    return ok;
}

Engine::Engine() : m(std::make_unique<Impl>()) {}
Engine::~Engine() = default;
const Config& Engine::Cfg() const { return m->cfg; }
const DeviceInfo& Engine::Device() const { static DeviceInfo none; return m->ctx ? m->ctx->Info() : none; }
bool Engine::OpticalFlowActive() const { return m->useOf; }
std::shared_ptr<Context> Engine::Ctx() const { return m->ctx; }
void Engine::SetSynthesizer(std::shared_ptr<Synthesizer> s) { m->synth = std::move(s); }
bool Engine::PairResources(int pair, PairGpu& o) const
{
    if (pair < 0 || pair >= int(m->pairs.size()) || !m->pairs[size_t(pair)].used) return false;
    const Impl::Pair& p = m->pairs[size_t(pair)];
    const Impl::Slot& a = m->slots[size_t(p.a)];
    const Impl::Slot& b = m->slots[size_t(p.b)];
    o.aY = a.y.view; o.aU = a.u.view; o.aV = a.v.view; o.bY = b.y.view; o.bU = b.u.view; o.bV = b.v.view;
    o.fieldF = p.fieldF.buf; o.fieldK = p.fieldK.buf; o.costF = p.costF.buf; o.costK = p.costK.buf;
    o.blocksX = m->fbx; o.blocksY = m->fby; o.blockSize = m->fbs; o.width = m->cfg.width; o.height = m->cfg.height; o.bits = m->cfg.bits;
    return true;
}
int Engine::OutWidth() const { return m->outW; }
int Engine::OutHeight() const { return m->outH; }
const Engine::Timing& Engine::Times() const { return m->times; }
bool Engine::Done(uint64_t ticket) const
{
    uint64_t v = 0;
    return vkGetSemaphoreCounterValue(m->ctx->Dev(), m->timeline, &v) == VK_SUCCESS && v >= ticket;
}
bool Engine::Wait(uint64_t ticket, std::string& err) const
{
    const double t0 = NowMs();
    const bool ok = m->WaitValue(ticket, err);
    m->times.waitMs += NowMs() - t0;
    return ok;
}

bool Engine::Configure(const Config& c, const DeviceRequest& req, std::string& err)
{
    m->Free();
    if (c.width < 64 || c.height < 64 || c.bits < 8 || c.bits > 16) { err = "GPU engine: the picture must be at least 64x64, 8..16 bits"; return false; }
    std::shared_ptr<Context> ctx = Context::Get(req, err);
    if (!ctx) return false;
    return Configure(c, ctx, err);
}
bool Engine::Configure(const Config& c, std::shared_ptr<Context> ctx, std::string& err)
{
    m->Free();
    if (c.width < 64 || c.height < 64 || c.bits < 8 || c.bits > 16) { err = "GPU engine: the picture must be at least 64x64, 8..16 bits"; return false; }
    if (!ctx) { err = "GPU engine: no Vulkan context"; return false; }
    m->ctx = std::move(ctx);
    Impl& I = *m;
    I.cfg = c;
    I.outW = c.outWidth > 0 ? c.outWidth : c.width; I.outH = c.outHeight > 0 ? c.outHeight : c.height;
    if (I.outW == c.width && I.outH == c.height) I.cfg.upscaler = Upscaler::None;
    if (I.cfg.upscaler == Upscaler::None) { I.outW = c.width; I.outH = c.height; }
    I.cw = (c.width + 1) / 2; I.ch = (c.height + 1) / 2; I.ocw = (I.outW + 1) / 2; I.och = (I.outH + 1) / 2;
    I.bps = c.bits > 8 ? 2 : 1;
    I.kRaw = c.bits > 8 ? 65535.f : 255.f;
    I.maxV = float((1 << c.bits) - 1);
    // the pyramid: PushFPS's rule (halve while the level above is wider and taller than 8 px)
    const int want = c.levels > 0 ? c.levels : (c.height > 1200 ? 5 : 4);
    I.lw = { c.width }; I.lh = { c.height };
    while (int(I.lw.size()) < want && I.lw.back() > 8 && I.lh.back() > 8) { I.lw.push_back((I.lw.back() + 1) / 2); I.lh.push_back((I.lh.back() + 1) / 2); }
    I.levels = int(I.lw.size());
    I.finest = std::clamp(c.quality <= 0 ? 2 : c.quality == 1 ? 1 : 0, 0, I.levels - 1);
    I.fbx = (I.lw[size_t(I.finest)] + 7) / 8; I.fby = (I.lh[size_t(I.finest)] + 7) / 8; I.fbs = 8 << I.finest;
    const VkDevice d = I.ctx->Dev();
    if (!I.MakePipes(err)) return false;

    VkSemaphoreTypeCreateInfo st{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE; st.initialValue = 0;
    VkSemaphoreCreateInfo sci{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    sci.pNext = &st;
    if (vkCreateSemaphore(d, &sci, nullptr, &I.timeline) != VK_SUCCESS) { err = "vkCreateSemaphore failed"; return false; }
    I.value = 0;
    VkCommandPoolCreateInfo pci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pci.queueFamilyIndex = I.ctx->Family();
    if (vkCreateCommandPool(d, &pci, nullptr, &I.pool) != VK_SUCCESS) { err = "vkCreateCommandPool failed"; return false; }
    I.jobs.resize(size_t(std::max(12, c.outSlots + 6)));
    for (auto& j : I.jobs) {
        VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = I.pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(d, &ai, &j.cb) != VK_SUCCESS) { err = "vkAllocateCommandBuffers failed"; return false; }
        const VkDescriptorPoolSize sizes[] = { { CIS, 256 }, { SI, 256 }, { SB, 256 }, { SBD, 128 }, { UB, 16 }, { SMP, 16 }, { SIM, 64 } };
        VkDescriptorPoolCreateInfo dpi{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        dpi.maxSets = 96; dpi.poolSizeCount = uint32_t(std::size(sizes)); dpi.pPoolSizes = sizes;
        if (vkCreateDescriptorPool(d, &dpi, nullptr, &j.dp) != VK_SUCCESS) { err = "vkCreateDescriptorPool failed"; return false; }
    }
    I.nextJob = 0;

    const VkFormat planeFmt = c.bits > 8 ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
    const VkImageUsageFlags planeUse = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (c.deviceReadback ? VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT : c.importable ? VK_IMAGE_USAGE_STORAGE_BIT : 0u)
                                       | (c.regionRepair ? VK_IMAGE_USAGE_STORAGE_BIT : 0u);   // the repair composites into the slot
    const VkImageUsageFlags pyrUse = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    I.useOf = I.ctx->OpticalFlow() && !c.blockMatcherOnly;
    if (const char* v = std::getenv("PUSHMPC_GPU_MOTION")) { if (std::strcmp(v, "blocks") == 0) I.useOf = false; }
    // the flow's input: the half-size luma above 1440 lines (Auto), else the full size; its 4x4 grid
    I.ofLevel = std::min(I.levels - 1, c.nvofInput == 2 || (c.nvofInput == 0 && c.height > 1440) ? 1 : 0);
    I.ofGw = (I.lw[size_t(I.ofLevel)] + 3) / 4; I.ofGh = (I.lh[size_t(I.ofLevel)] + 3) / 4;
    I.slots.resize(size_t(std::max(3, c.sourceSlots)));
    for (auto& s : I.slots) {
        if (!I.ctx->CreateImage(c.width, c.height, planeFmt, planeUse, false, s.y, err) || !I.ctx->CreateImage(I.cw, I.ch, planeFmt, planeUse, false, s.u, err)
            || !I.ctx->CreateImage(I.cw, I.ch, planeFmt, planeUse, false, s.v, err)) return false;
        s.pyr.resize(size_t(I.levels));
        for (int l = 0; l < I.levels; ++l) if (!I.ctx->CreateImage(I.lw[size_t(l)], I.lh[size_t(l)], VK_FORMAT_R8_UINT, pyrUse, false, s.pyr[size_t(l)], err)) return false;
        if (I.finest == 0 && c.prefilter && !I.ctx->CreateImage(c.width, c.height, VK_FORMAT_R8_UINT, pyrUse, false, s.pyrF, err)) return false;
    }
    auto host = [&](VkDeviceSize n, VkBufferUsageFlags u, Buffer& b) { return I.ctx->CreateBuffer(n, u | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, b, err); };
    auto dev = [&](VkDeviceSize n, Buffer& b) { return I.ctx->CreateBuffer(n, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false, b, err); };
    // field buffers large enough for the block grid and for the flow's dense grid
    const VkDeviceSize cellsMax = std::max(VkDeviceSize(I.fbx) * VkDeviceSize(I.fby), I.useOf ? VkDeviceSize(I.ofGw) * VkDeviceSize(I.ofGh) : 0);
    const VkDeviceSize fieldBytes = cellsMax * 8, costBytes = cellsMax * 4;
    I.pairs.resize(size_t(std::max(3, c.sourceSlots)));
    for (auto& p : I.pairs)
        if (!dev(fieldBytes, p.fieldF) || !dev(fieldBytes, p.fieldK) || !dev(costBytes, p.costF) || !dev(costBytes, p.costK) || !dev(costBytes, p.consF) || !dev(costBytes, p.consK) || !host(fieldBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, p.hostF) || !host(fieldBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, p.hostK) || !host(1536, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, p.stats)) return false;
    I.sweep1.resize(size_t(I.levels)); I.sweep2.resize(size_t(I.levels));
    for (int l = 0; l < I.levels; ++l) {
        const VkDeviceSize n = VkDeviceSize((I.lw[size_t(l)] + 7) / 8) * VkDeviceSize((I.lh[size_t(l)] + 7) / 8) * sizeof(Cell);
        if (!dev(n, I.sweep1[size_t(l)]) || !dev(n, I.sweep2[size_t(l)])) return false;
    }
    // staging: one source frame, planes at 256-byte offsets
    const VkDeviceSize ySz = VkDeviceSize(c.width) * VkDeviceSize(c.height) * VkDeviceSize(I.bps), cSz = VkDeviceSize(I.cw) * VkDeviceSize(I.ch) * VkDeviceSize(I.bps);
    I.stOffU = Align(ySz, 256); I.stOffV = Align(I.stOffU + cSz, 256);
    for (auto& b : I.staging) if (!host(I.stOffV + cSz, 0, b)) return false;
    // readback: packed rows, 4-byte pitch, planes at 256-byte offsets; one slot per output in flight
    I.pitchY = int(Align(VkDeviceSize(I.outW) * VkDeviceSize(I.bps), 4)); I.pitchC = int(Align(VkDeviceSize(I.ocw) * VkDeviceSize(I.bps), 4));
    if (c.semiPlanarOut) I.pitchC = int(Align(VkDeviceSize(I.ocw) * 2 * VkDeviceSize(I.bps), 16));   // U V pairs; whole 8-byte groups
    const VkDeviceSize align = std::max<VkDeviceSize>(256, I.ctx->Limits().minStorageBufferOffsetAlignment);
    I.offU = Align(VkDeviceSize(I.pitchY) * VkDeviceSize(I.outH), align); I.offV = c.semiPlanarOut ? I.offU : Align(I.offU + VkDeviceSize(I.pitchC) * VkDeviceSize(I.och), align);
    I.outStride = Align(I.offV + VkDeviceSize(I.pitchC) * VkDeviceSize(I.och), align);
    I.outUsed.assign(size_t(std::max(2, c.outSlots)), false);
    if (c.deviceReadback ? !dev(I.outStride * I.outUsed.size(), I.readback) : !host(I.outStride * I.outUsed.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, I.readback)) return false;
    if (!host(256 * 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, I.dedupStats)) return false;
    // the held-drawing repair: cells of f x f luma pixels (f = width / 480, at least 2, as PushCoreHeld.h), up to 3 parts
    if (c.regionRepair && I.pipes[PCells].p && I.pipes[PRepair8].p && I.pipes[PRepair16].p) {
        I.cellPx = std::max(2, c.width / 480); I.cellsX = c.width / I.cellPx; I.cellsY = c.height / I.cellPx;
        const VkImageUsageFlags repUse = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        bool ok = host(VkDeviceSize(I.cellsX) * VkDeviceSize(I.cellsY) * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, I.cellsBuf)
               && host(VkDeviceSize(I.cellsX) * VkDeviceSize(I.cellsY) * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, I.repMaskStage)
               && I.ctx->CreateImage(I.cellsX, I.cellsY, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false, I.repMask, err);
        for (auto& part : I.rep)
            ok = ok && I.ctx->CreateImage(c.width, c.height, VK_FORMAT_R16_UNORM, repUse, false, part[0], err)
                    && I.ctx->CreateImage(I.cw, I.ch, VK_FORMAT_R16_UNORM, repUse, false, part[1], err) && I.ctx->CreateImage(I.cw, I.ch, VK_FORMAT_R16_UNORM, repUse, false, part[2], err);
        if (!ok) return false;
        I.repairOk = true;
    }
    if (!dev(256, I.dummy)) return false;
    if (!I.HudSetup(err)) return false;
    // intermediates for the upscaler (1x1 placeholders without one: interp.comp binds them either way)
    const VkImageUsageFlags midUse = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const bool up = I.cfg.upscaler != Upscaler::None;
    if (!I.ctx->CreateImage(up ? c.width : 1, up ? c.height : 1, VK_FORMAT_R16_UNORM, midUse, true, I.midY, err)
        || !I.ctx->CreateImage(up ? I.cw : 1, up ? I.ch : 1, VK_FORMAT_R16_UNORM, midUse, false, I.midU, err)
        || !I.ctx->CreateImage(up ? I.cw : 1, up ? I.ch : 1, VK_FORMAT_R16_UNORM, midUse, false, I.midV, err)) return false;
    if (up) {
        if (!I.ctx->CreateImage(I.outW, I.outH, VK_FORMAT_R16_UNORM, midUse, false, I.upTmp, err) || !I.ctx->CreateImage(I.outW, I.outH, VK_FORMAT_R16_UNORM, midUse, false, I.upY, err)) return false;
        if (I.cfg.upscaler == Upscaler::Nis) {
            if (!I.ctx->CreateImage(kFilterSize / 4, kPhaseCount, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false, I.coefScale, err)
                || !I.ctx->CreateImage(kFilterSize / 4, kPhaseCount, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false, I.coefUsm, err)) return false;
            if (!host(256, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, I.nisUbo)) return false;
            NISConfig nc{};
            if (!NVScalerUpdateConfig(nc, std::clamp(I.cfg.sharpness, 0.f, 1.f), 0, 0, uint32_t(c.width), uint32_t(c.height), uint32_t(c.width), uint32_t(c.height), 0, 0,
                                      uint32_t(I.outW), uint32_t(I.outH), uint32_t(I.outW), uint32_t(I.outH), NISHDRMode::None)) { err = "NIS: unsupported scale"; return false; }
            std::memcpy(I.nisUbo.map, &nc, 28 * 4);
        }
    }
    // optical flow: two sets (session, its input copies, flow and cost images and their readable copies), used in turn so
    // the flow of one pair runs while the previous pair's frames are made
    if (I.useOf) {
        std::string ofErr;
        bool ok = true;
        const uint32_t inUse = VK_OPTICAL_FLOW_USAGE_INPUT_BIT_NV, outUse = VK_OPTICAL_FLOW_USAGE_OUTPUT_BIT_NV, costUse = VK_OPTICAL_FLOW_USAGE_COST_BIT_NV;
        const int iw = I.lw[size_t(I.ofLevel)], ih = I.lh[size_t(I.ofLevel)];
        const VkOpticalFlowPerformanceLevelNV levels[3] = { VK_OPTICAL_FLOW_PERFORMANCE_LEVEL_SLOW_NV, VK_OPTICAL_FLOW_PERFORMANCE_LEVEL_MEDIUM_NV, VK_OPTICAL_FLOW_PERFORMANCE_LEVEL_FAST_NV };
        VkCommandPoolCreateInfo opi{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        opi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; opi.queueFamilyIndex = I.ctx->OfFamily();
        ok = vkCreateCommandPool(d, &opi, nullptr, &I.ofPool) == VK_SUCCESS;
        I.ofSets.resize(2);
        for (auto& s : I.ofSets) {
            if (!ok) break;
            const VkDeviceSize cells = VkDeviceSize(I.ofGw) * VkDeviceSize(I.ofGh);
            ok = I.ctx->CreateImage(iw, ih, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, false, s.a, ofErr, inUse)
              && I.ctx->CreateImage(iw, ih, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, false, s.b, ofErr, inUse)
              && I.ctx->CreateImage(I.ofGw, I.ofGh, VK_FORMAT_R16G16_S10_5_NV, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, false, s.flowF, ofErr, outUse)
              && I.ctx->CreateImage(I.ofGw, I.ofGh, VK_FORMAT_R16G16_S10_5_NV, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, false, s.flowB, ofErr, outUse)
              && dev(cells * 4, s.bufF) && dev(cells * 4, s.bufB) && dev(Align(cells, 4), s.cbufF) && dev(Align(cells, 4), s.cbufB);
            // the cost output is optional: the session works without it (no rejection then)
            s.cost = ok && I.cfg.nvofCost && I.ctx->CreateImage(I.ofGw, I.ofGh, VK_FORMAT_R8_UINT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, false, s.costF, ofErr, costUse)
                  && I.ctx->CreateImage(I.ofGw, I.ofGh, VK_FORMAT_R8_UINT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, false, s.costB, ofErr, costUse);
            if (ok) {
                VkOpticalFlowSessionCreateInfoNV oi{ VK_STRUCTURE_TYPE_OPTICAL_FLOW_SESSION_CREATE_INFO_NV };
                oi.width = uint32_t(iw); oi.height = uint32_t(ih);
                oi.imageFormat = VK_FORMAT_R8_UNORM; oi.flowVectorFormat = VK_FORMAT_R16G16_S10_5_NV;
                if (s.cost) oi.costFormat = VK_FORMAT_R8_UINT;
                oi.outputGridSize = VK_OPTICAL_FLOW_GRID_SIZE_4X4_BIT_NV;
                oi.performanceLevel = levels[std::clamp(I.cfg.nvofPreset, 0, 2)];
                oi.flags = VK_OPTICAL_FLOW_SESSION_CREATE_BOTH_DIRECTIONS_BIT_NV | (s.cost ? VK_OPTICAL_FLOW_SESSION_CREATE_ENABLE_COST_BIT_NV : 0);
                ok = vkCreateOpticalFlowSessionNV(d, &oi, nullptr, &s.session) == VK_SUCCESS;
                if (!ok) ofErr = "vkCreateOpticalFlowSessionNV failed";
            }
            if (ok) {
                auto bind = [&](VkOpticalFlowSessionBindingPointNV p, const Image& img) { return vkBindOpticalFlowSessionImageNV(d, s.session, p, img.view, VK_IMAGE_LAYOUT_GENERAL) == VK_SUCCESS; };
                ok = bind(VK_OPTICAL_FLOW_SESSION_BINDING_POINT_INPUT_NV, s.a) && bind(VK_OPTICAL_FLOW_SESSION_BINDING_POINT_REFERENCE_NV, s.b)
                  && bind(VK_OPTICAL_FLOW_SESSION_BINDING_POINT_FLOW_VECTOR_NV, s.flowF) && bind(VK_OPTICAL_FLOW_SESSION_BINDING_POINT_BACKWARD_FLOW_VECTOR_NV, s.flowB)
                  && (!s.cost || (bind(VK_OPTICAL_FLOW_SESSION_BINDING_POINT_COST_NV, s.costF) && bind(VK_OPTICAL_FLOW_SESSION_BINDING_POINT_BACKWARD_COST_NV, s.costB)));
                if (!ok) ofErr = "vkBindOpticalFlowSessionImageNV failed";
            }
            if (ok) {
                VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
                ai.commandPool = I.ofPool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
                ok = vkAllocateCommandBuffers(d, &ai, &s.cb) == VK_SUCCESS;
            }
        }
        if (ok && I.cfg.nvofHybrid && !dev(VkDeviceSize(I.ofGw) * VkDeviceSize(I.ofGh) * 8, I.hintF)) ok = false;
        if (ok && I.cfg.nvofHybrid && (!dev(VkDeviceSize(I.ofGw) * VkDeviceSize(I.ofGh) * 8, I.hintK) || !dev(VkDeviceSize(I.ofGw) * VkDeviceSize(I.ofGh) * 4, I.hintCost) || !host(1024, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, I.hintStats))) ok = false;
        if (!ok) { I.FreeOf(); I.useOf = false; }
        else if (!I.cfg.nvofHybrid && I.cfg.nvofDense) { I.fbx = I.ofGw; I.fby = I.ofGh; I.fbs = 4 << I.ofLevel; }   // the field at the flow's own resolution
    }

    // every image to GENERAL; the NIS tables
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return false;
    auto gen = [&](const Image& i) { if (i.img) I.ToGeneral(j.cb, i.img); };
    for (auto& s : I.slots) { gen(s.y); gen(s.u); gen(s.v); for (auto& p : s.pyr) gen(p); gen(s.pyrF); }
    for (const Image* i : { &I.midY, &I.midU, &I.midV, &I.upTmp, &I.upY, &I.coefScale, &I.coefUsm }) gen(*i);
    for (auto& part : I.rep) for (const Image& i : part) gen(i);
    gen(I.repMask);
    gen(I.hud.state); gen(I.hud.weight);
    for (auto& s : I.ofSets) for (const Image* i : { &s.a, &s.b, &s.flowF, &s.flowB, &s.costF, &s.costB }) gen(*i);
    Buffer coefStage;
    if (I.coefScale.img) {
        if (!host(sizeof(coef_scale_fp16) + sizeof(coef_usm_fp16), 0, coefStage)) return false;
        std::memcpy(coefStage.map, coef_scale_fp16, sizeof(coef_scale_fp16));
        std::memcpy(static_cast<uint8_t*>(coefStage.map) + sizeof(coef_scale_fp16), coef_usm_fp16, sizeof(coef_usm_fp16));
        VkBufferImageCopy r{};
        r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; r.imageExtent = { uint32_t(kFilterSize / 4), uint32_t(kPhaseCount), 1 };
        vkCmdCopyBufferToImage(j.cb, coefStage.buf, I.coefScale.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        r.bufferOffset = sizeof(coef_scale_fp16);
        vkCmdCopyBufferToImage(j.cb, coefStage.buf, I.coefUsm.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    }
    vkCmdFillBuffer(j.cb, I.dummy.buf, 0, VK_WHOLE_SIZE, 0);
    const uint64_t v = I.Submit(j, err);
    if (!v || !I.WaitValue(v, err)) { I.ctx->Destroy(coefStage); return false; }
    I.ctx->Destroy(coefStage);
    I.times = {};
    return true;
}

int Engine::FreeSlots() const { int n = 0; for (auto& s : m->slots) n += s.used ? 0 : 1; return n; }
void Engine::ReleaseSlot(int slot)
{
    if (slot < 0 || slot >= int(m->slots.size())) return;
    // HUD Lock: a pair still to be learned that reads this picture is learned now, before the slot can be reused
    uint64_t upTo = 0;
    for (const auto& e : m->hud.queue) if (e.slotA == slot || e.slotB == slot) upTo = e.b;
    if (upTo) { std::string err; m->HudDrainTo(upTo, err); }
    m->slots[size_t(slot)].used = false;
}
void Engine::ReleasePair(int pair)
{
    if (pair < 0 || pair >= int(m->pairs.size())) return;
    std::string e;
    m->WaitValue(m->pairs[size_t(pair)].meTicket, e);   // its stats buffer is rewritten by the host when reused
    m->pairs[size_t(pair)].used = false;
}
int Engine::FreeOuts() const { int n = 0; for (bool u : m->outUsed) n += u ? 0 : 1; return n; }
void Engine::ReleaseOut(int out) { if (out >= 0 && out < int(m->outUsed.size())) m->outUsed[size_t(out)] = false; }

int Engine::Upload(const YuvView& v, std::string& err)
{
    Impl& I = *m;
    if (v.width != I.cfg.width || v.height != I.cfg.height || v.bits != I.cfg.bits) { err = "GPU engine: the frame's size or depth changed"; return -1; }
    int slot = -1;
    for (size_t i = 0; i < I.slots.size(); ++i) if (!I.slots[i].used) { slot = int(i); break; }
    if (slot < 0) { err = "GPU engine: no free picture slot"; return -1; }
    const double t0 = NowMs();
    const int sb = I.nextStaging;
    I.nextStaging ^= 1;
    if (!I.WaitValue(I.stagingUse[sb], err)) return -1;
    Buffer& st = I.staging[sb];
    uint8_t* base = static_cast<uint8_t*>(st.map);
    for (int p = 0; p < 3; ++p) {
        const int w = p ? I.cw : I.cfg.width, h = p ? I.ch : I.cfg.height;
        const size_t row = size_t(w) * size_t(I.bps);
        uint8_t* dst = base + (p == 0 ? 0 : p == 1 ? I.stOffU : I.stOffV);
        for (int y = 0; y < h; ++y) std::memcpy(dst + size_t(y) * row, v.data[p] + ptrdiff_t(y) * v.stride[p], row);
    }
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return -1;
    Impl::Slot& s = I.slots[size_t(slot)];
    const Image* planes[3] = { &s.y, &s.u, &s.v };
    for (int p = 0; p < 3; ++p) {
        VkBufferImageCopy r{};
        r.bufferOffset = p == 0 ? 0 : p == 1 ? I.stOffU : I.stOffV;
        r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        r.imageExtent = { uint32_t(planes[p]->w), uint32_t(planes[p]->h), 1 };
        vkCmdCopyBufferToImage(j.cb, st.buf, planes[p]->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    }
    I.Barrier(j.cb);
    struct { int w, h, shift; float kRaw; } p0{ I.cfg.width, I.cfg.height, std::max(0, I.cfg.bits - 8), I.kRaw };
    if (!Impl::Bind(I, j, PPyr0).Img(0, s.y.view).Img(1, s.pyr[0].view).Run(&p0, uint32_t((I.cfg.width + 15) / 16), uint32_t((I.cfg.height + 7) / 8), err)) return -1;
    for (int l = 1; l < I.levels; ++l) {
        I.Barrier(j.cb);
        struct { int sw, sh, dw, dh; } pd{ I.lw[size_t(l - 1)], I.lh[size_t(l - 1)], I.lw[size_t(l)], I.lh[size_t(l)] };
        if (!Impl::Bind(I, j, PPyrDown).Img(0, s.pyr[size_t(l - 1)].view).Img(1, s.pyr[size_t(l)].view).Run(&pd, uint32_t((pd.dw + 15) / 16), uint32_t((pd.dh + 7) / 8), err)) return -1;
    }
    if (s.pyrF.img) {   // the prefiltered full-size luma the block matcher searches on at quality 2
        struct { int w, h; } pb{ I.cfg.width, I.cfg.height };
        if (!Impl::Bind(I, j, PBlur).Img(0, s.pyr[0].view).Img(1, s.pyrF.view).Run(&pb, uint32_t((pb.w + 15) / 16), uint32_t((pb.h + 7) / 8), err)) return -1;
    }
    const uint64_t val = I.Submit(j, err);
    if (!val) return -1;
    I.stagingUse[sb] = val;
    s.used = true; s.lastUse = val; s.serial = ++I.nextSerial;
    I.times.uploads++;
    I.times.uploadMs += NowMs() - t0;
    return slot;
}

int Engine::UploadWith(const std::function<bool(VkCommandBuffer, const PlanarDesc&, std::string&)>& rec, uint64_t& ticket, std::string& err)
{
    Impl& I = *m;
    ticket = 0;
    int slot = -1;
    for (size_t i = 0; i < I.slots.size(); ++i) if (!I.slots[i].used) { slot = int(i); break; }
    if (slot < 0) { err = "GPU engine: no free picture slot"; return -1; }
    const double t0 = NowMs();
    const VkDeviceSize cSz = VkDeviceSize(I.cw) * VkDeviceSize(I.ch) * VkDeviceSize(I.bps);
    if (!I.gpuPlanar.buf && !I.ctx->CreateBuffer(I.stOffV + Align(cSz, 4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                                 VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, I.gpuPlanar, err)) return -1;
    if (!I.WaitValue(I.gpuPlanarUse, err)) return -1;
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return -1;
    PlanarDesc d;
    d.buffer = I.gpuPlanar.buf; d.offU = I.stOffU; d.offV = I.stOffV;
    d.width = I.cfg.width; d.height = I.cfg.height; d.cw = I.cw; d.ch = I.ch; d.bps = I.bps;
    if (!rec(j.cb, d, err)) { I.Submit(j, err); return -1; }   // submitted empty: the job's buffer is recycled in order
    I.Barrier(j.cb);
    Impl::Slot& s = I.slots[size_t(slot)];
    const Image* planes[3] = { &s.y, &s.u, &s.v };
    for (int p = 0; p < 3; ++p) {
        VkBufferImageCopy r{};
        r.bufferOffset = p == 0 ? 0 : p == 1 ? I.stOffU : I.stOffV;
        r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        r.imageExtent = { uint32_t(planes[p]->w), uint32_t(planes[p]->h), 1 };
        vkCmdCopyBufferToImage(j.cb, I.gpuPlanar.buf, planes[p]->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    }
    I.Barrier(j.cb);
    struct { int w, h, shift; float kRaw; } p0{ I.cfg.width, I.cfg.height, std::max(0, I.cfg.bits - 8), I.kRaw };
    if (!Impl::Bind(I, j, PPyr0).Img(0, s.y.view).Img(1, s.pyr[0].view).Run(&p0, uint32_t((I.cfg.width + 15) / 16), uint32_t((I.cfg.height + 7) / 8), err)) return -1;
    for (int l = 1; l < I.levels; ++l) {
        I.Barrier(j.cb);
        struct { int sw, sh, dw, dh; } pd{ I.lw[size_t(l - 1)], I.lh[size_t(l - 1)], I.lw[size_t(l)], I.lh[size_t(l)] };
        if (!Impl::Bind(I, j, PPyrDown).Img(0, s.pyr[size_t(l - 1)].view).Img(1, s.pyr[size_t(l)].view).Run(&pd, uint32_t((pd.dw + 15) / 16), uint32_t((pd.dh + 7) / 8), err)) return -1;
    }
    if (s.pyrF.img) {
        struct { int w, h; } pb{ I.cfg.width, I.cfg.height };
        if (!Impl::Bind(I, j, PBlur).Img(0, s.pyr[0].view).Img(1, s.pyrF.view).Run(&pb, uint32_t((pb.w + 15) / 16), uint32_t((pb.h + 7) / 8), err)) return -1;
    }
    const uint64_t val = I.Submit(j, err);
    if (!val) return -1;
    I.gpuPlanarUse = val;
    s.used = true; s.lastUse = val; s.serial = ++I.nextSerial;
    I.times.uploads++;
    I.times.uploadMs += NowMs() - t0;
    ticket = val;
    return slot;
}

bool Engine::GenerateWith(int pair, float t, int mode, const std::function<bool(VkCommandBuffer, const PackedDesc&, std::string&)>& rec,
                          int& out, uint64_t& ticket, std::string& err)
{
    Impl& I = *m;
    out = I.FreeOut();
    ticket = 0;
    if (out < 0) { err = "GPU engine: no free readback slot"; return false; }
    Impl::Pair& pr = I.pairs[size_t(pair)];
    if (I.hud.on && pr.hudB && !I.HudDrainTo(pr.hudB, err)) return false;   // HUD Lock: this pair learned (and those before it)
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return false;
    const bool up = I.cfg.upscaler != Upscaler::None;
    const int sa = mode == 2 ? pr.b : pr.a, sb = mode == 1 ? pr.a : pr.b;
    if (!I.Interp(j, sa, sb, &pr, t, mode == 2 ? 1 : mode, up ? 1 : 0, out, err)) { I.Submit(j, err); return false; }
    if (!I.HudCompose(j, pr, mode, up ? 1 : 0, out, err)) { I.Submit(j, err); return false; }
    if (up && !I.UpscaleAndPack(j, out, err)) { I.Submit(j, err); return false; }
    I.Barrier(j.cb);
    PackedDesc d;
    d.buffer = I.readback.buf; d.offset = I.outStride * VkDeviceSize(out); d.offU = I.offU; d.offV = I.offV;
    d.pitchY = I.pitchY; d.pitchC = I.pitchC; d.width = I.outW; d.height = I.outH; d.cw = I.ocw; d.ch = I.och; d.bps = I.bps;
    const bool recOk = rec(j.cb, d, err);
    ticket = I.Submit(j, err);
    if (!ticket) return false;
    pr.lastUse = ticket;
    I.outUsed[size_t(out)] = true;
    I.times.outputs++;
    return recOk;
}

bool Engine::Duplicate(int prevSlot, int slot, DedupStats& st, std::string& err)
{
    Impl& I = *m;
    st = {};
    const int lv = std::min(2, I.levels - 1);
    const VkDeviceSize off = VkDeviceSize(I.nextDedup) * 256;
    I.nextDedup = (I.nextDedup + 1) % 64;
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return false;
    vkCmdFillBuffer(j.cb, I.dedupStats.buf, off, 256, 0);
    I.Barrier(j.cb);
    struct { int w, h; } pc{ I.lw[size_t(lv)], I.lh[size_t(lv)] };
    if (!Impl::Bind(I, j, PDedup).Img(0, I.slots[size_t(prevSlot)].pyr[size_t(lv)].view).Img(1, I.slots[size_t(slot)].pyr[size_t(lv)].view).Buf(2, I.dedupStats, off, 256)
             .Run(&pc, uint32_t(((pc.w + 3) / 4 + 7) / 8), uint32_t(((pc.h + 3) / 4 + 7) / 8), err)) return false;
    const uint64_t v = I.Submit(j, err);
    if (!v || !I.WaitValue(v, err)) return false;
    const uint32_t* r = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(I.dedupStats.map) + off);
    st.maxBlock = float(r[0]) / 1024.f;
    st.mean = float(double(r[1]) / (double(pc.w) * double(pc.h)));
    st.duplicate = st.maxBlock < 3.0f && st.mean < 0.8f;   // PushFPS's DedupSettings
    return true;
}

bool Engine::Impl::MotionDir(Job& j, int sa, int sb, const Pair* prev, bool forward, Pair& pr, std::string& err)
{
    const Slot& A = slots[size_t(sa)];
    const Slot& B = slots[size_t(sb)];
    const int coarsest = levels - 1;
    const int range = std::clamp(cfg.searchRange, 1, 32);
    const bool usePrev = prev != nullptr;
    const Buffer* parent = &dummy;
    int pbx = 1, pby = 1;
    for (int level = coarsest; level >= finest; --level) {
        const int W = lw[size_t(level)], H = lh[size_t(level)], bx = (W + 7) / 8, by = (H + 7) / 8;
        struct {
            int w, h, bx, by, pbx, pby, flags, range;
            float lambda, scale;
            int prevBx, prevBy, prevBs, limX, limY, pad;
            float g[6];
            int hbx, hby, hbs, pad2;
        } pc{ W, H, bx, by, pbx, pby, 0, range, std::max(0.f, cfg.smoothness), float(1 << level), fbx, fby, fbs, W / 2 + range * 2, H / 2 + range * 2, 0, {}, ofGw, ofGh, 4 << ofLevel, 0 };
        const Buffer& hint = hintNow ? (forward ? hintF : hintK) : dummy;
        // lambda per level: below the half-size level a pixel of vector difference is half the motion, so the penalty doubles
        if (cfg.lambdaScale && level == 0) pc.lambda *= 2.f;
        const GlobalMotion& gm = forward ? globalF : globalK;
        const bool useGlobal = cfg.globalCandidate && usePrev && gm.valid;
        if (useGlobal) for (int q = 0; q < 6; ++q) pc.g[q] = gm.a[q];
        const VkImageView va = level == 0 && A.pyrF.img ? A.pyrF.view : A.pyr[size_t(level)].view;
        const VkImageView vb = level == 0 && B.pyrF.img ? B.pyrF.view : B.pyr[size_t(level)].view;
        const bool last = level == finest;
        const int base = (level == coarsest ? 1 : 0) | (usePrev ? 8 : 0) | (useGlobal ? 64 : 0) | (last && level == 0 && cfg.equiangular ? 32 : 0) | (hintNow ? 128 : 0);
        const Buffer& prevField = usePrev ? (forward ? prev->fieldF : prev->fieldK) : dummy;
        const int sweeps = std::clamp(cfg.sweeps, 1, 2);
        pc.flags = base | (last && sweeps == 1 ? 2 : 0);
        if (!Bind(*this, j, PMe).Img(0, va).Img(1, vb).Buf(2, *parent).Buf(3, dummy).Buf(4, prevField).Buf(5, sweep1[size_t(level)]).Buf(6, hint)
                 .Run(&pc, uint32_t(bx), uint32_t(by), err)) return false;
        Barrier(j.cb);
        const Buffer* outGrid = &sweep1[size_t(level)];
        if (sweeps == 2) {
            pc.flags = base | 4 | (cfg.extended ? 16 : 0) | (last ? 2 : 0);
            if (!Bind(*this, j, PMe).Img(0, va).Img(1, vb).Buf(2, *parent).Buf(3, sweep1[size_t(level)]).Buf(4, prevField).Buf(5, sweep2[size_t(level)]).Buf(6, hint)
                     .Run(&pc, uint32_t(bx), uint32_t(by), err)) return false;
            Barrier(j.cb);
            outGrid = &sweep2[size_t(level)];
        }
        parent = outGrid; pbx = bx; pby = by;
    }
    struct { int bx, by; float scale, cutFloor, cutRatio; int merge; float mergeSpread, mergeGain; } pf{ fbx, fby, float(1 << finest), kBlocks.sceneCutFloor, kBlocks.sceneCutRatio,
        finest == 0 && cfg.merge ? 1 : 0, cfg.mergeSpread, cfg.mergeGain };
    if (!Bind(*this, j, PMeFinal).Buf(0, *parent).Buf(1, forward ? pr.fieldF : pr.fieldK).Buf(2, forward ? pr.costF : pr.costK).Buf(3, pr.stats, forward ? 0 : 256, 256)
             .Run(&pf, uint32_t((fbx + 7) / 8), uint32_t((fby + 7) / 8), err)) return false;
    Barrier(j.cb);
    return true;
}

// the optical flow of a pair into the pair's fields (hint = false), or into the hybrid mode's hint fields (hint = true;
// the block matcher then runs with them as candidates). fresh: no temporal hints (after a cut, a seek or a Dedup jump).
bool Engine::Impl::MotionOf(int sa, int sb, Pair& pr, bool fresh, bool hint, std::string& err)
{
    OfSet& s = ofSets[ofNext];
    ofNext = (ofNext + 1) % ofSets.size();
    if (!WaitValue(s.last, err)) return false;   // this set's previous pair is done (the other set may still run)
    // 1: the two luma pictures (full or half size) into the session's input images (compute queue)
    bool ok = true;
    Job& j1 = Begin(err, ok);
    if (!ok) return false;
    VkImageCopy ic{};
    ic.srcSubresource = ic.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    ic.extent = { uint32_t(lw[size_t(ofLevel)]), uint32_t(lh[size_t(ofLevel)]), 1 };
    vkCmdCopyImage(j1.cb, slots[size_t(sa)].pyr[size_t(ofLevel)].img, VK_IMAGE_LAYOUT_GENERAL, s.a.img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
    vkCmdCopyImage(j1.cb, slots[size_t(sb)].pyr[size_t(ofLevel)].img, VK_IMAGE_LAYOUT_GENERAL, s.b.img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
    const uint64_t v1 = Submit(j1, err);
    if (!v1) return false;
    // 2: the flow, both directions (optical-flow queue)
    vkResetCommandBuffer(s.cb, 0);
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s.cb, &bi);
    VkOpticalFlowExecuteInfoNV ei{ VK_STRUCTURE_TYPE_OPTICAL_FLOW_EXECUTE_INFO_NV };
    if (fresh) ei.flags = VK_OPTICAL_FLOW_EXECUTE_DISABLE_TEMPORAL_HINTS_BIT_NV;
    vkCmdOpticalFlowExecuteNV(s.cb, s.session, &ei);
    vkEndCommandBuffer(s.cb);
    const uint64_t v2 = ++value;
    VkTimelineSemaphoreSubmitInfo ts{ VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    ts.waitSemaphoreValueCount = 1; ts.pWaitSemaphoreValues = &v1; ts.signalSemaphoreValueCount = 1; ts.pSignalSemaphoreValues = &v2;
    const VkPipelineStageFlags ws = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.pNext = &ts; si.waitSemaphoreCount = 1; si.pWaitSemaphores = &timeline; si.pWaitDstStageMask = &ws;
    si.commandBufferCount = 1; si.pCommandBuffers = &s.cb; si.signalSemaphoreCount = 1; si.pSignalSemaphores = &timeline;
    if (ctx->SubmitOf(si) != VK_SUCCESS) { err = "optical flow: submit failed"; return false; }
    // 3: the flow (and its cost) into the engine's fields and measures (compute queue)
    Job& j3 = Begin(err, ok);
    if (!ok) return false;
    VkBufferImageCopy r{};
    r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; r.imageExtent = { uint32_t(ofGw), uint32_t(ofGh), 1 };
    vkCmdCopyImageToBuffer(j3.cb, s.flowF.img, VK_IMAGE_LAYOUT_GENERAL, s.bufF.buf, 1, &r);
    vkCmdCopyImageToBuffer(j3.cb, s.flowB.img, VK_IMAGE_LAYOUT_GENERAL, s.bufB.buf, 1, &r);
    if (s.cost) {
        vkCmdCopyImageToBuffer(j3.cb, s.costF.img, VK_IMAGE_LAYOUT_GENERAL, s.cbufF.buf, 1, &r);
        vkCmdCopyImageToBuffer(j3.cb, s.costB.img, VK_IMAGE_LAYOUT_GENERAL, s.cbufB.buf, 1, &r);
    }
    Barrier(j3.cb);
    // the target grid: the pair's field (dense: the flow's own grid; else the block grid), or the hint field (flow grid)
    const int tbx = hint ? ofGw : fbx, tby = hint ? ofGh : fby, tbs = hint ? (4 << ofLevel) : fbs;
    const int dense = hint || (cfg.nvofDense && fbx == ofGw && fby == ofGh) ? 1 : 0;
    struct { int w, h, bx, by, bs, gw, gh, ofScale, dense, useCost; float maxCost, cutFloor, cutRatio; } pc{
        cfg.width, cfg.height, tbx, tby, tbs, ofGw, ofGh, 1 << ofLevel, dense, s.cost ? 1 : 0, cfg.nvofMaxCost, kBlocks.sceneCutFloor, kBlocks.sceneCutRatio };
    const Buffer& outF = hint ? hintF : pr.fieldF; const Buffer& outK = hint ? hintK : pr.fieldK;
    const Buffer& cF = hint ? hintCost : pr.costF; const Buffer& cK = hint ? hintCost : pr.costK;
    const Buffer& stb = hint ? hintStats : pr.stats;
    if (!Bind(*this, j3, POfConv).Buf(0, s.bufF).Buf(1, s.cost ? s.cbufF : dummy).Img(2, slots[size_t(sa)].pyr[0].view).Img(3, slots[size_t(sb)].pyr[0].view).Buf(4, outF).Buf(5, cF).Buf(6, stb, 0, 256)
             .Run(&pc, uint32_t((tbx + 7) / 8), uint32_t((tby + 7) / 8), err)) return false;
    if (!Bind(*this, j3, POfConv).Buf(0, s.bufB).Buf(1, s.cost ? s.cbufB : dummy).Img(2, slots[size_t(sb)].pyr[0].view).Img(3, slots[size_t(sa)].pyr[0].view).Buf(4, outK).Buf(5, cK).Buf(6, stb, 256, 256)
             .Run(&pc, uint32_t((tbx + 7) / 8), uint32_t((tby + 7) / 8), err)) return false;
    if (!hint) {
        Barrier(j3.cb);
        struct { int w, h; } pm{ lw[size_t(finest)], lh[size_t(finest)] };
        if (!Bind(*this, j3, PMad).Img(0, slots[size_t(sa)].pyr[size_t(finest)].view).Img(1, slots[size_t(sb)].pyr[size_t(finest)].view).Buf(2, pr.stats, kStatsMad, kStatsRecord)
                 .Run(&pm, uint32_t((pm.w + 15) / 16), uint32_t((pm.h + 15) / 16), err)) return false;
        if (!Consist(j3, pr, err)) return false;
        Mirror(j3, pr);
    }
    const uint64_t v3 = Submit(j3, err, v2);
    if (!hint) pr.meTicket = v3;
    s.last = v3;
    return v3 != 0;
}

int Engine::Estimate(int slotA, int slotB, int prevPair, PairStats& st, std::string& err)
{
    const int p = EstimateBegin(slotA, slotB, prevPair, err);
    if (p < 0 || !EstimateEnd(p, st, err)) return -1;
    return p;
}

int Engine::EstimateBegin(int slotA, int slotB, int prevPair, std::string& err)
{
    Impl& I = *m;
    int pi = -1;
    for (size_t i = 0; i < I.pairs.size(); ++i) if (!I.pairs[i].used) { pi = int(i); break; }
    if (pi < 0) { err = "GPU engine: no free pair"; return -1; }
    Impl::Pair& pr = I.pairs[size_t(pi)];
    const Impl::Pair* prev = prevPair >= 0 && prevPair < int(I.pairs.size()) && I.pairs[size_t(prevPair)].used ? &I.pairs[size_t(prevPair)] : nullptr;
    const double t0 = NowMs();
    std::memset(pr.stats.map, 0, 1536);
    pr.holdOn = false;
    if (I.useOf && !I.cfg.nvofHybrid) {
        if (!I.MotionOf(slotA, slotB, pr, prev == nullptr, false, err)) return -1;
    } else {
        // the hybrid mode: the flow first, as candidates of the block matcher
        I.hintNow = I.useOf && I.cfg.nvofHybrid;
        if (I.hintNow && !I.MotionOf(slotA, slotB, pr, prev == nullptr, true, err)) return -1;
        bool ok = true;
        Impl::Job& j = I.Begin(err, ok);
        if (!ok) return -1;
        if (!I.MotionDir(j, slotA, slotB, prev, true, pr, err) || !I.MotionDir(j, slotB, slotA, prev, false, pr, err)) return -1;
        struct { int w, h; } pm{ I.lw[size_t(I.finest)], I.lh[size_t(I.finest)] };
        if (!Impl::Bind(I, j, PMad).Img(0, I.slots[size_t(slotA)].pyr[size_t(I.finest)].view).Img(1, I.slots[size_t(slotB)].pyr[size_t(I.finest)].view).Buf(2, pr.stats, kStatsMad, kStatsRecord)
                 .Run(&pm, uint32_t((pm.w + 15) / 16), uint32_t((pm.h + 15) / 16), err)) return -1;
        struct { int bx, by, bs; } pb{ I.fbx, I.fby, I.fbs };
        if (!I.Consist(j, pr, err)) return -1;
        I.Mirror(j, pr);
        pr.meTicket = I.Submit(j, err);
        if (!pr.meTicket) return -1;
    }
    pr.t0 = t0;
    pr.used = true; pr.a = slotA; pr.b = slotB;
    // HUD Lock: the pair joins the queue of pairs to learn (each newer real frame once, in order; learned when its
    // first generated frame is made). A pair estimated again (the same B) or RepairSlot's own is not learned again.
    pr.hudB = 0;
    if (I.hud.on && !I.hud.internal) {
        const uint64_t a = I.slots[size_t(slotA)].serial, b = I.slots[size_t(slotB)].serial;
        pr.hudB = b;
        if (b > I.hud.lastB && (I.hud.queue.empty() || b > I.hud.queue.back().b)) I.hud.queue.push_back({ a, b, slotA, slotB });
    }
    return pi;
}

bool Engine::EstimateEnd(int pair, PairStats& st, std::string& err)
{
    Impl& I = *m;
    st = {};
    Impl::Pair& pr = I.pairs[size_t(pair)];
    if (!I.WaitValue(pr.meTicket, err)) return false;
    const uint32_t* s = static_cast<const uint32_t*>(pr.stats.map);
    const double n = std::max(1u, s[2]);
    st.blocks = int(s[2]);
    st.unexplainedF = float(s[0] / n); st.meanCostF = float(s[1] / 256.0 / n);
    st.unexplainedB = float(s[64] / std::max(1.0, double(s[66]))); st.meanCostB = float(s[65] / 256.0 / std::max(1.0, double(s[66])));
    st.zeroCost = float(double(s[128]) / (double(I.lw[size_t(I.finest)]) * double(I.lh[size_t(I.finest)])));
    st.consistent = float(s[192] / n); st.moving = float(s[193] / n);
    st.cutRule = double(s[0]) > n * kBlocks.sceneCutShare || double(s[64]) > std::max(1.0, double(s[66])) * kBlocks.sceneCutShare;
    // the global motion of this pair: the next pair's candidate (none across a cut)
    if (st.cutRule || st.consistent < 0.3f) { I.globalF.valid = I.globalK.valid = false; }
    else {
        I.globalF = FitAffine(static_cast<const float*>(pr.hostF.map), I.fbx, I.fby, I.fbs);
        I.globalK = FitAffine(static_cast<const float*>(pr.hostK.map), I.fbx, I.fby, I.fbs);
    }
    st.ms = NowMs() - pr.t0;
    I.times.pairs++;
    I.times.meMs += st.ms;
    return true;
}

bool Engine::SetHold(int pair, const HoldPairYuv* hold, std::string& err)
{
    Impl& I = *m;
    Impl::Pair& pr = I.pairs[size_t(pair)];
    if (!I.WaitValue(pr.lastUse, err)) return false;   // the host rewrites the buffer: its earlier readers are done
    pr.holdOn = false;
    if (!hold || hold->held == 0) return true;
    const VkDeviceSize n = hold->data.size() * sizeof(float);
    // the previous use of this buffer is over: a pair's outputs are waited for before the pair is reused
    if (pr.hold.size < n) {
        I.ctx->Destroy(pr.hold);
        if (!I.ctx->CreateBuffer(n, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, pr.hold, err)) return false;
    }
    std::memcpy(pr.hold.map, hold->data.data(), size_t(n));
    pr.holdOn = true; pr.zx = hold->x; pr.zy = hold->y; pr.zw = hold->w; pr.zh = hold->h;
    return true;
}

bool Engine::Impl::Interp(Job& j, int sa, int sb, const Pair* pr, float t, int mode, int target, int out, std::string& err, const Image* mids)
{
    const Slot& A = slots[size_t(sa)];
    const Slot& B = slots[size_t(sb)];
    struct {
        int W, H, CW, CH, mode, plane, target, bps, pitchY, pitchC, offU, offV, fbx, fby, fbs, hold, zx, zy, zw, zh;
        float t, maxV, kRaw, errLow, errHigh;
        int refined; float boundaryPx;
        int outFlags;
    } pc{ cfg.width, cfg.height, cw, ch, mode, 0, target, bps, pitchY, pitchC, int(offU), int(offV), fbx, fby, fbs,
          pr && pr->holdOn && mode == 0 ? 1 : 0, pr ? pr->zx : 0, pr ? pr->zy : 0, pr ? pr->zw : 0, pr ? pr->zh : 0, t, maxV, kRaw, cfg.errorLow, cfg.errorHigh, cfg.refined ? 1 : 0, cfg.boundaryPx, OutFlags() };
    const VkDeviceSize outOff = target == 0 && !extOut ? outStride * VkDeviceSize(out) : 0;
    const Buffer& outB = extOut ? *extOut : readback;
    for (int plane = 0; plane < 2; ++plane) {
        pc.plane = plane;
        const int per = target == 0 ? 4 / bps : 1;
        const int w = plane ? cw : cfg.width, h = plane ? ch : cfg.height;
        Bind b(*this, j, PInterp);
        b.Img(0, A.y.view).Img(1, A.u.view).Img(2, A.v.view).Img(3, B.y.view).Img(4, B.u.view).Img(5, B.v.view)
         .Buf(6, pr ? pr->fieldF : dummy).Buf(7, pr ? pr->fieldK : dummy).Buf(8, outB, outOff, outStride)
         .Img(9, mids ? mids[0].view : midY.view).Img(10, mids ? mids[1].view : midU.view).Img(11, mids ? mids[2].view : midV.view)
         .Buf(12, pc.hold ? pr->hold : dummy).Buf(13, pr ? pr->consF : dummy).Buf(14, pr ? pr->consK : dummy);
        if (!b.Run(&pc, uint32_t(((w + per - 1) / per + 15) / 16), uint32_t((h + 7) / 8), err)) return false;
    }
    return true;
}

bool Engine::Impl::UpscaleAndPack(Job& j, int out, std::string& err)
{
    Barrier(j.cb);
    if (cfg.upscaler == Upscaler::Nis) {
        Bind b(*this, j, PNis);
        b.Buf(0, nisUbo, 0, 256).Img(1, VK_NULL_HANDLE, linear).Img(2, midY.viewRRR).Img(3, coefScale.view).Img(4, coefUsm.view).Img(5, upY.view);
        if (!b.Run(nullptr, uint32_t((outW + 31) / 32), uint32_t((outH + 23) / 24), err)) return false;
    } else {
        const float iw = float(cfg.width), ih = float(cfg.height), ow = float(outW), oh = float(outH);
        struct { uint32_t con[16]; int ow, oh; } pe{};
        pe.con[0] = AsU(iw / ow); pe.con[1] = AsU(ih / oh); pe.con[2] = AsU(0.5f * iw / ow - 0.5f); pe.con[3] = AsU(0.5f * ih / oh - 0.5f);
        pe.con[4] = AsU(1.f / iw); pe.con[5] = AsU(1.f / ih); pe.con[6] = AsU(1.f / iw); pe.con[7] = AsU(-1.f / ih);
        pe.con[8] = AsU(-1.f / iw); pe.con[9] = AsU(2.f / ih); pe.con[10] = AsU(1.f / iw); pe.con[11] = AsU(2.f / ih);
        pe.con[12] = AsU(0.f); pe.con[13] = AsU(4.f / ih); pe.con[14] = 0; pe.con[15] = 0;
        pe.ow = outW; pe.oh = outH;
        if (!Bind(*this, j, PEasu).Img(0, midY.view, linear).Img(1, upTmp.view).Run(&pe, uint32_t((outW + 7) / 8), uint32_t((outH + 7) / 8), err)) return false;
        Barrier(j.cb);
        struct { uint32_t con[4]; int w, h; } pr{};
        const float stops = 2.f * (1.f - std::clamp(cfg.sharpness, 0.f, 1.f));
        pr.con[0] = AsU(std::exp2(-stops)); pr.w = outW; pr.h = outH;
        if (!Bind(*this, j, PRcas).Img(0, upTmp.view).Img(1, upY.view).Run(&pr, uint32_t((outW + 7) / 8), uint32_t((outH + 7) / 8), err)) return false;
    }
    Barrier(j.cb);
    struct { int OW, OH, OCW, OCH, SW, SH, SCW, SCH, plane, bps, pitchY, pitchC, offU, offV; float maxV; int outFlags; } pp{
        outW, outH, ocw, och, cfg.width, cfg.height, cw, ch, 0, bps, pitchY, pitchC, int(offU), int(offV), maxV, OutFlags() };
    const int per = 4 / bps;
    for (int plane = 0; plane < 2; ++plane) {
        pp.plane = plane;
        const int w = plane ? ocw : outW, h = plane ? och : outH;
        if (!Bind(*this, j, PPack).Img(0, upY.view).Img(1, midU.view).Img(2, midV.view).Buf(3, extOut ? *extOut : readback, extOut ? 0 : outStride * VkDeviceSize(out), outStride)
                 .Run(&pp, uint32_t(((w + per - 1) / per + 15) / 16), uint32_t((h + 7) / 8), err)) return false;
    }
    return true;
}

bool Engine::Generate(int pair, float t, int mode, int& out, uint64_t& ticket, std::string& err)
{
    Impl& I = *m;
    out = I.extOut ? 0 : I.FreeOut();
    if (out < 0) { err = "GPU engine: no free readback slot"; return false; }
    Impl::Pair& pr = I.pairs[size_t(pair)];
    if (I.hud.on && pr.hudB && !I.HudDrainTo(pr.hudB, err)) return false;   // HUD Lock: this pair learned (and those before it)
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return false;
    const bool up = I.cfg.upscaler != Upscaler::None;
    const int sa = mode == 2 ? pr.b : pr.a, sb = mode == 1 ? pr.a : pr.b;
    // modes: 0 generated, 1 / 2 real A / B, 3 the plain blend of A and B (a dissolve or fade)
    if (mode == 0 && I.synth && !I.cfg.semiPlanarOut) {
        // a plugged-in synthesis stage (Subtitle Hold is interp.comp's and does not apply)
        PairGpu pg;
        Engine::PairResources(pair, pg);
        SynthTarget st;
        st.packed = !up; st.buffer = I.extOut ? I.extOut->buf : I.readback.buf; st.offset = I.extOut ? 0 : I.outStride * VkDeviceSize(out); st.pitchY = I.pitchY; st.pitchC = I.pitchC; st.offU = I.offU; st.offV = I.offV;
        st.midY = I.midY.view; st.midU = I.midU.view; st.midV = I.midV.view;
        if (!I.synth->Record(j.cb, pg, t, st, err)) return false;
        I.Barrier(j.cb);
    } else if (!I.Interp(j, sa, sb, &pr, t, mode == 2 ? 1 : mode, up ? 1 : 0, out, err)) return false;
    // HUD Lock: the one choke point after every generation path (interp.comp with Subtitle Hold, the Synthesizer)
    if (!I.HudCompose(j, pr, mode, up ? 1 : 0, out, err)) return false;
    if (up && !I.UpscaleAndPack(j, out, err)) return false;
    ticket = I.Submit(j, err);
    if (!ticket) return false;
    pr.lastUse = ticket;
    if (!I.extOut) I.outUsed[size_t(out)] = true;
    I.times.outputs++;
    return true;
}

// ---- the held-drawing repair (pushmpc/src/HeldFrames.h on the portable routes) ----
bool Engine::Impl::Pyramid(Job& j, Slot& s, std::string& err)
{
    struct { int w, h, shift; float kRaw; } p0{ cfg.width, cfg.height, std::max(0, cfg.bits - 8), kRaw };
    if (!Bind(*this, j, PPyr0).Img(0, s.y.view).Img(1, s.pyr[0].view).Run(&p0, uint32_t((cfg.width + 15) / 16), uint32_t((cfg.height + 7) / 8), err)) return false;
    for (int l = 1; l < levels; ++l) {
        Barrier(j.cb);
        struct { int sw, sh, dw, dh; } pd{ lw[size_t(l - 1)], lh[size_t(l - 1)], lw[size_t(l)], lh[size_t(l)] };
        if (!Bind(*this, j, PPyrDown).Img(0, s.pyr[size_t(l - 1)].view).Img(1, s.pyr[size_t(l)].view).Run(&pd, uint32_t((pd.dw + 15) / 16), uint32_t((pd.dh + 7) / 8), err)) return false;
    }
    if (s.pyrF.img) {
        Barrier(j.cb);
        struct { int w, h; } pb{ cfg.width, cfg.height };
        if (!Bind(*this, j, PBlur).Img(0, s.pyr[0].view).Img(1, s.pyrF.view).Run(&pb, uint32_t((pb.w + 15) / 16), uint32_t((pb.h + 7) / 8), err)) return false;
    }
    return true;
}
bool Engine::RepairAvailable() const { return m->repairOk; }
bool Engine::Cells(int slot, int prevSlot, CellGridOut& out, std::string& err)
{
    Impl& I = *m;
    if (!I.repairOk || slot < 0 || slot >= int(I.slots.size())) { err = "GPU engine: no cell grid (repair off)"; return false; }
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return false;
    I.Barrier(j.cb);
    const Impl::Slot& s = I.slots[size_t(slot)];
    const bool hasPrev = prevSlot >= 0 && prevSlot < int(I.slots.size());
    const Impl::Slot& p = hasPrev ? I.slots[size_t(prevSlot)] : s;
    struct { int cx, cy, cell, hasPrev; float kRaw, maxV; } pc{ I.cellsX, I.cellsY, I.cellPx, hasPrev ? 1 : 0, I.kRaw, I.maxV };
    if (!Impl::Bind(I, j, PCells).Img(0, s.y.view).Img(1, p.y.view).Img(2, s.u.view).Img(3, s.v.view).Buf(4, I.cellsBuf)
             .Run(&pc, uint32_t((I.cellsX + 7) / 8), uint32_t((I.cellsY + 7) / 8), err)) return false;
    const uint64_t v = I.Submit(j, err);
    if (!v || !I.WaitValue(v, err)) return false;
    const size_t n = size_t(I.cellsX) * size_t(I.cellsY);
    out.w = I.cellsX; out.h = I.cellsY; out.cell = I.cellPx;
    const float* f = static_cast<const float*>(I.cellsBuf.map);
    out.v.assign(f, f + n);
    out.aux.resize(n);
    std::memcpy(out.aux.data(), f + n, n * 4);
    return true;
}
bool Engine::TapAvailable() const { return m->pipes[PTap].p != VK_NULL_HANDLE; }
bool Engine::Tap(int slot, bool clip, std::vector<uint32_t>& words, int& cw, int& ch, std::string& err)
{
    Impl& I = *m;
    if (!TapAvailable()) { err = "GPU engine: this build has no content tap shader"; return false; }
    if (slot < 0 || slot >= int(I.slots.size())) { err = "GPU engine: no such slot"; return false; }
    const int w = I.cfg.width, h = I.cfg.height;
    cw = 480; ch = std::max(1, int(std::lround(480.0 * h / w)));   // pushmpc/content_detect.h kCellsW, CellsHeight
    const size_t nCells = size_t(cw) * size_t(ch), n = nCells + (clip ? size_t(224 * 224) : 0);
    if (!I.tapBuf.buf && !I.ctx->CreateBuffer(VkDeviceSize(nCells + 224 * 224) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, I.tapBuf, err))
        return false;
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return false;
    I.Barrier(j.cb);
    const Impl::Slot& s = I.slots[size_t(slot)];
    const uint32_t side = uint32_t(std::min(w, h));
    struct { uint32_t w, h, cw, ch, mode, base, side, x0, y0; float kRaw, maxCode; } pc{ uint32_t(w), uint32_t(h), uint32_t(cw), uint32_t(ch), 0u, 0u,
        side, uint32_t((w - int(side)) / 2), uint32_t((h - int(side)) / 2), I.kRaw, I.maxV };
    if (!Impl::Bind(I, j, PTap).Img(0, s.y.view).Img(1, s.u.view).Img(2, s.v.view).Buf(3, I.tapBuf).Run(&pc, uint32_t((nCells + 63) / 64), 1, err)) return false;
    if (clip) {
        pc.mode = 1; pc.base = uint32_t(nCells);
        if (!Impl::Bind(I, j, PTap).Img(0, s.y.view).Img(1, s.u.view).Img(2, s.v.view).Buf(3, I.tapBuf).Run(&pc, uint32_t((224 * 224 + 63) / 64), 1, err)) return false;
    }
    const uint64_t v = I.Submit(j, err);
    if (!v || !I.WaitValue(v, err)) return false;
    const uint32_t* p = static_cast<const uint32_t*>(I.tapBuf.map);
    words.assign(p, p + n);
    return true;
}
bool Engine::RepairSlot(int slot, const RepairPart* parts, int n, float featherCells, bool detail, std::string& err)
{
    Impl& I = *m;
    if (!I.repairOk || n < 1 || n > 3 || slot < 0 || slot >= int(I.slots.size())) { err = "GPU engine: repair not available"; return false; }
    const size_t cells = size_t(I.cellsX) * size_t(I.cellsY);
    // 1. each part's pair (its motion, both directions) and its picture at the part's phase, at the source size
    std::vector<int> made;
    auto releaseAll = [&] { for (int p : made) ReleasePair(p); };
    bool ok = true;
    for (int i = 0; i < n; ++i) {
        const RepairPart& rp = parts[i];
        if (!rp.mask || rp.mask->size() != cells) { releaseAll(); err = "GPU engine: a repair mask does not match the cell grid"; return false; }
        PairStats st;
        I.hud.internal = true;   // HUD Lock: a part's pair is not a pair of the stream (nothing learned from it)
        const int pr = Estimate(rp.slotA, rp.slotB, -1, st, err);
        I.hud.internal = false;
        if (pr < 0) { releaseAll(); return false; }
        made.push_back(pr);
        Impl::Job& j = I.Begin(err, ok);
        if (!ok) { releaseAll(); return false; }
        I.Barrier(j.cb);
        if (!I.Interp(j, rp.slotA, rp.slotB, &I.pairs[size_t(pr)], rp.t, 0, 1, 0, err, I.rep[i])) { I.Submit(j, err); releaseAll(); return false; }
        if (!I.Submit(j, err)) { releaseAll(); return false; }
    }
    // 2. the masks into the RGBA8 cell texture
    uint8_t* mk = static_cast<uint8_t*>(I.repMaskStage.map);
    std::memset(mk, 0, cells * 4);
    for (int i = 0; i < n; ++i) { const auto& m8 = *parts[i].mask; for (size_t c = 0; c < cells; ++c) mk[c * 4 + size_t(i)] = m8[c]; }
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) { releaseAll(); return false; }
    I.Barrier(j.cb);
    VkBufferImageCopy r{};
    r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    r.imageExtent = { uint32_t(I.cellsX), uint32_t(I.cellsY), 1 };
    vkCmdCopyBufferToImage(j.cb, I.repMaskStage.buf, I.repMask.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    I.Barrier(j.cb);
    // 3. one composite pass for all parts (luma, then chroma), in place
    Impl::Slot& s = I.slots[size_t(slot)];
    const float fe = std::clamp(featherCells, 0.25f, 2.0f);
    struct {
        int W, H, CW, CH, parts, plane, detail, pad;
        float msx, msy, lo, hi, kRaw, maxV;
        float sh[6];
    } pc{ I.cfg.width, I.cfg.height, I.cw, I.ch, n, 0, detail ? 1 : 0, 0, fe / float(I.cellsX), fe / float(I.cellsY), 0.15f, 0.85f, I.kRaw, I.maxV, {} };
    for (int i = 0; i < n; ++i) { pc.sh[2 * i] = parts[i].shiftX; pc.sh[2 * i + 1] = parts[i].shiftY; }
    const P comp = I.cfg.bits > 8 ? PRepair16 : PRepair8;
    for (int plane = 0; plane < 2; ++plane) {
        pc.plane = plane;
        Impl::Bind b(I, j, comp);
        b.Img(0, s.y.view).Img(1, s.u.view).Img(2, s.v.view);
        for (int i = 0; i < 3; ++i) { const int k = i < n ? i : 0; for (int q = 0; q < 3; ++q) b.Img(uint32_t(3 + i * 3 + q), I.rep[k][q].view, I.linear); }
        b.Img(12, I.repMask.view, I.linear);
        const int w = plane ? I.cw : I.cfg.width, h = plane ? I.ch : I.cfg.height;
        if (!b.Run(&pc, uint32_t((w + 15) / 16), uint32_t((h + 7) / 8), err)) { I.Submit(j, err); releaseAll(); return false; }
        I.Barrier(j.cb);
    }
    // 4. the slot's pyramid again (the motion of its next pairs sees the repaired picture)
    if (!I.Pyramid(j, s, err)) { I.Submit(j, err); releaseAll(); return false; }
    const uint64_t v = I.Submit(j, err);
    const bool done = v && I.WaitValue(v, err);
    releaseAll();
    if (done) s.lastUse = v;
    return done;
}

bool Engine::Real(int slot, int& out, uint64_t& ticket, std::string& err)
{
    Impl& I = *m;
    out = I.extOut ? 0 : I.FreeOut();
    if (out < 0) { err = "GPU engine: no free readback slot"; return false; }
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return false;
    const bool up = I.cfg.upscaler != Upscaler::None;
    if (!I.Interp(j, slot, slot, nullptr, 0.f, 1, up ? 1 : 0, out, err)) return false;
    if (up && !I.UpscaleAndPack(j, out, err)) return false;
    ticket = I.Submit(j, err);
    if (!ticket) return false;
    if (!I.extOut) I.outUsed[size_t(out)] = true;
    I.times.outputs++;
    return true;
}

bool Engine::DmaBufImport() const { return m->ctx && m->ctx->DmaBuf(); }

int Engine::ImportOutput(int fd, uint64_t size, std::string& err)
{
    Impl& I = *m;
    if (size < I.outStride) { err = "imported buffer smaller than one output (" + std::to_string(size) + " < " + std::to_string(I.outStride) + ")"; return -1; }
    Buffer b;
    if (!I.ctx->ImportDmaBuf(fd, I.outStride, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, b, err)) return -1;
    const int id = I.nextImport++;
    I.imports[id] = b;
    return id;
}

uint64_t Engine::HostImportAlignment() const { return m->ctx ? m->ctx->HostImportAlignment() : 0; }

int Engine::ImportHostOutput(void* ptr, uint64_t size, std::string& err)
{
    Impl& I = *m;
    if (size < I.outStride) { err = "imported range smaller than one output"; return -1; }
    Buffer b;
    if (!I.ctx->ImportHost(ptr, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, b, err)) return -1;
    const int id = I.nextImport++;
    I.imports[id] = b;
    return id;
}

void Engine::ReleaseOutput(int id)
{
    Impl& I = *m;
    auto it = I.imports.find(id);
    if (it == I.imports.end()) return;
    std::string err;
    I.ctx->WaitIdle();   // no submitted work may still write into it
    I.ctx->Destroy(it->second);
    I.imports.erase(it);
}

OutputLayout Engine::Layout() const
{
    const Impl& I = *m;
    return OutputLayout{ I.pitchY, I.pitchC, uint64_t(I.offU), uint64_t(I.offV), uint64_t(I.outStride) };
}

bool Engine::GenerateInto(int pair, float t, int mode, int output, uint64_t& ticket, std::string& err)
{
    Impl& I = *m;
    auto it = I.imports.find(output);
    if (it == I.imports.end()) { err = "unknown imported output"; return false; }
    I.extOut = &it->second;
    int out = -1;
    const bool ok = Generate(pair, t, mode, out, ticket, err);
    I.extOut = nullptr;
    return ok;
}

bool Engine::RealInto(int slot, int output, uint64_t& ticket, std::string& err)
{
    Impl& I = *m;
    auto it = I.imports.find(output);
    if (it == I.imports.end()) { err = "unknown imported output"; return false; }
    I.extOut = &it->second;
    int out = -1;
    const bool ok = Real(slot, out, ticket, err);
    I.extOut = nullptr;
    return ok;
}

void Engine::Read(int out, const YuvOut& o)
{
    Impl& I = *m;
    if (!I.readback.map) { I.outUsed[size_t(out)] = false; return; }   // deviceReadback: Export, not Read
    const uint8_t* base = static_cast<const uint8_t*>(I.readback.map) + I.outStride * VkDeviceSize(out);
    for (int p = 0; p < 3; ++p) {
        if (p == 2 && I.cfg.semiPlanarOut) break;   // U and V share plane 1
        const int w = p ? I.ocw * (I.cfg.semiPlanarOut ? 2 : 1) : I.outW, h = p ? I.och : I.outH, pitch = p ? I.pitchC : I.pitchY;
        const uint8_t* src = base + (p == 0 ? 0 : p == 1 ? I.offU : I.offV);
        const size_t row = size_t(w) * size_t(I.bps);
        for (int y = 0; y < h; ++y) std::memcpy(o.data[p] + ptrdiff_t(y) * o.stride[p], src + size_t(y) * size_t(pitch), row);
    }
    I.outUsed[size_t(out)] = false;
}

bool Engine::InjectFields(int pair, const veyra::portable::MotionField& f, const veyra::portable::MotionField& k, std::string& err)
{
    Impl& I = *m;
    if (f.blocksX != I.fbx || f.blocksY != I.fby || f.blockSize != I.fbs || k.blocksX != I.fbx || k.blocksY != I.fby) {
        err = "InjectFields: the CPU field's grid differs from the engine's"; return false;
    }
    const size_t n = size_t(I.fbx) * size_t(I.fby);
    Buffer st;
    if (!I.ctx->CreateBuffer(n * 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, st, err)) return false;
    float* p = static_cast<float*>(st.map);
    for (size_t i = 0; i < n; ++i) { p[2 * i] = f.vx[i]; p[2 * i + 1] = f.vy[i]; p[2 * n + 2 * i] = k.vx[i]; p[2 * n + 2 * i + 1] = k.vy[i]; }
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) { I.ctx->Destroy(st); return false; }
    VkBufferCopy c{ 0, 0, n * 8 };
    vkCmdCopyBuffer(j.cb, st.buf, I.pairs[size_t(pair)].fieldF.buf, 1, &c);
    c.srcOffset = n * 8;
    vkCmdCopyBuffer(j.cb, st.buf, I.pairs[size_t(pair)].fieldK.buf, 1, &c);
    I.Barrier(j.cb);
    if (!I.Consist(j, I.pairs[size_t(pair)], err)) { I.ctx->Destroy(st); return false; }
    const uint64_t v = I.Submit(j, err);
    ok = v && I.WaitValue(v, err);
    I.ctx->Destroy(st);
    return ok;
}

bool Engine::ReadFields(int pair, veyra::portable::MotionField& f, veyra::portable::MotionField& k, std::string& err)
{
    Impl& I = *m;
    const size_t n = size_t(I.fbx) * size_t(I.fby);
    Buffer st;
    if (!I.ctx->CreateBuffer(n * 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, st, err)) return false;
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) { I.ctx->Destroy(st); return false; }
    VkBufferCopy c{ 0, 0, n * 8 };
    vkCmdCopyBuffer(j.cb, I.pairs[size_t(pair)].fieldF.buf, st.buf, 1, &c);
    c.dstOffset = n * 8;
    vkCmdCopyBuffer(j.cb, I.pairs[size_t(pair)].fieldK.buf, st.buf, 1, &c);
    const uint64_t v = I.Submit(j, err);
    ok = v && I.WaitValue(v, err);
    if (ok) {
        for (auto* m2 : { &f, &k }) {
            m2->blocksX = I.fbx; m2->blocksY = I.fby; m2->blockSize = I.fbs; m2->width = I.cfg.width; m2->height = I.cfg.height;
            m2->vx.resize(n); m2->vy.resize(n);
        }
        const float* p = static_cast<const float*>(st.map);
        for (size_t i = 0; i < n; ++i) { f.vx[i] = p[2 * i]; f.vy[i] = p[2 * i + 1]; k.vx[i] = p[2 * n + 2 * i]; k.vy[i] = p[2 * n + 2 * i + 1]; }
    }
    I.ctx->Destroy(st);
    return ok;
}


// ---- frames of an external device -----------------------------------------------------------------------------------
uint64_t Engine::Impl::SubmitEx(Job& j, const ExternalSync& s, std::string& err)
{
    Barrier(j.cb);
    vkEndCommandBuffer(j.cb);
    const uint64_t v = ++value;
    std::vector<VkSemaphore> sig = { timeline };
    std::vector<uint64_t> sigVal = { v };
    for (size_t i = 0; i < s.signal.size(); ++i) { sig.push_back(s.signal[i]); sigVal.push_back(i < s.signalValue.size() ? s.signalValue[i] : 0); }
    std::vector<VkPipelineStageFlags> stages(s.wait.size(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkTimelineSemaphoreSubmitInfo ts{ VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    ts.signalSemaphoreValueCount = uint32_t(sigVal.size()); ts.pSignalSemaphoreValues = sigVal.data();
    ts.waitSemaphoreValueCount = uint32_t(s.waitValue.size()); ts.pWaitSemaphoreValues = s.waitValue.data();
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.pNext = &ts;
    si.commandBufferCount = 1; si.pCommandBuffers = &j.cb;
    si.signalSemaphoreCount = uint32_t(sig.size()); si.pSignalSemaphores = sig.data();
    si.waitSemaphoreCount = uint32_t(s.wait.size()); si.pWaitSemaphores = s.wait.data(); si.pWaitDstStageMask = stages.data();
    if (s.wait.size() != s.waitValue.size()) { err = "GPU engine: wait semaphores and values differ in count"; return 0; }
    const VkResult r = ctx->Submit(si, VK_NULL_HANDLE);
    if (r != VK_SUCCESS) { err = "vkQueueSubmit failed (" + std::to_string(int(r)) + ")"; return 0; }
    j.value = v;
    return v;
}

int Engine::Import(const ImportRecorder& rec, const ExternalSync& sync, std::string& err, uint64_t* ticket)
{
    Impl& I = *m;
    if (!I.cfg.deviceReadback && !I.cfg.importable) { err = "GPU engine: Import needs Config::deviceReadback or importable"; return -1; }
    int slot = -1;
    for (size_t i = 0; i < I.slots.size(); ++i) if (!I.slots[i].used) { slot = int(i); break; }
    if (slot < 0) { err = "GPU engine: no free picture slot"; return -1; }
    const double t0 = NowMs();
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return -1;
    Impl::Slot& s = I.slots[size_t(slot)];
    SlotTarget t;
    t.y = s.y.img; t.u = s.u.img; t.v = s.v.img; t.yv = s.y.view; t.uv = s.u.view; t.vv = s.v.view;
    t.w = I.cfg.width; t.h = I.cfg.height; t.cw = I.cw; t.ch = I.ch; t.bits = I.cfg.bits;
    if (!rec(j.cb, t, err)) { vkEndCommandBuffer(j.cb); return -1; }
    I.Barrier(j.cb);
    struct { int w, h, shift; float kRaw; } p0{ I.cfg.width, I.cfg.height, std::max(0, I.cfg.bits - 8), I.kRaw };
    if (!Impl::Bind(I, j, PPyr0).Img(0, s.y.view).Img(1, s.pyr[0].view).Run(&p0, uint32_t((I.cfg.width + 15) / 16), uint32_t((I.cfg.height + 7) / 8), err)) return -1;
    for (int l = 1; l < I.levels; ++l) {
        I.Barrier(j.cb);
        struct { int sw, sh, dw, dh; } pd{ I.lw[size_t(l - 1)], I.lh[size_t(l - 1)], I.lw[size_t(l)], I.lh[size_t(l)] };
        if (!Impl::Bind(I, j, PPyrDown).Img(0, s.pyr[size_t(l - 1)].view).Img(1, s.pyr[size_t(l)].view).Run(&pd, uint32_t((pd.dw + 15) / 16), uint32_t((pd.dh + 7) / 8), err)) return -1;
    }
    if (s.pyrF.img) {   // as Upload: the prefiltered full-size luma the block matcher searches on at quality 2
        struct { int w, h; } pb{ I.cfg.width, I.cfg.height };
        if (!Impl::Bind(I, j, PBlur).Img(0, s.pyr[0].view).Img(1, s.pyrF.view).Run(&pb, uint32_t((pb.w + 15) / 16), uint32_t((pb.h + 7) / 8), err)) return -1;
    }
    const uint64_t val = I.SubmitEx(j, sync, err);
    if (!val) return -1;
    if (ticket) *ticket = val;
    s.used = true; s.lastUse = val; s.serial = ++I.nextSerial;
    I.times.uploads++;
    I.times.uploadMs += NowMs() - t0;
    return slot;
}

bool Engine::Export(int out, const ExportRecorder& rec, const ExternalSync& sync, uint64_t& ticket, std::string& err)
{
    Impl& I = *m;
    if (out < 0 || out >= int(I.outUsed.size()) || !I.outUsed[size_t(out)]) { err = "GPU engine: Export of a free readback slot"; return false; }
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);   // its barrier orders the copy after the job that made the output
    if (!ok) return false;
    OutSource s;
    s.buffer = I.readback.buf; s.offset = I.outStride * VkDeviceSize(out); s.offU = I.offU; s.offV = I.offV;
    s.pitchY = I.pitchY; s.pitchC = I.pitchC; s.w = I.outW; s.h = I.outH; s.cw = I.ocw; s.ch = I.och; s.bits = I.cfg.bits;
    if (!rec(j.cb, s, err)) { vkEndCommandBuffer(j.cb); return false; }
    ticket = I.SubmitEx(j, sync, err);
    if (!ticket) return false;
    // the slot is rewritten only by a later job, which the queue orders after this one
    I.outUsed[size_t(out)] = false;
    return true;
}


bool Engine::ReadRect(int slot, int x, int y, int w, int h, std::vector<uint8_t> (&planes)[3], std::string& err)
{
    Impl& I = *m;
    if (slot < 0 || slot >= int(I.slots.size()) || w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > I.cfg.width || y + h > I.cfg.height) {
        err = "GPU engine: ReadRect outside the picture"; return false;
    }
    const int bps = I.cfg.bits > 8 ? 2 : 1, cx = x / 2, cy = y / 2, cw = w / 2, ch = h / 2;
    const VkDeviceSize ySz = VkDeviceSize(w) * VkDeviceSize(h) * VkDeviceSize(bps), cSz = VkDeviceSize(cw) * VkDeviceSize(ch) * VkDeviceSize(bps);
    const VkDeviceSize offU = Align(ySz, 256), offV = Align(offU + cSz, 256), need = offV + cSz;
    if (I.rectBuf.size < need) {
        I.ctx->Destroy(I.rectBuf);
        if (!I.ctx->CreateBuffer(need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, I.rectBuf, err)) return false;
    }
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok);
    if (!ok) return false;
    const Impl::Slot& s = I.slots[size_t(slot)];
    const VkImage img[3] = { s.y.img, s.u.img, s.v.img };
    const VkDeviceSize off[3] = { 0, offU, offV };
    for (int p = 0; p < 3; ++p) {
        VkBufferImageCopy r{};
        r.bufferOffset = off[p];
        r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        r.imageOffset = { p ? cx : x, p ? cy : y, 0 };
        r.imageExtent = { uint32_t(p ? cw : w), uint32_t(p ? ch : h), 1 };
        vkCmdCopyImageToBuffer(j.cb, img[p], VK_IMAGE_LAYOUT_GENERAL, I.rectBuf.buf, 1, &r);
    }
    const uint64_t v = I.Submit(j, err);
    if (!v || !I.WaitValue(v, err)) return false;
    for (int p = 0; p < 3; ++p) {
        const size_t n = size_t(p ? cSz : ySz);
        planes[p].resize(n);
        std::memcpy(planes[p].data(), static_cast<const uint8_t*>(I.rectBuf.map) + off[p], n);
    }
    return true;
}

} // namespace pmvs::gpu
