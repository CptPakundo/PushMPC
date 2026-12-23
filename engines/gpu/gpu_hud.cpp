// SPDX-License-Identifier: GPL-3.0-or-later
// The portable GPU engine's HUD Lock (Config::hudLock; engine/include/pushmpc/hud_lock.h): its GPU buffers, learning and
// compose steps, and the Engine calls that set, reset and read it. Moved out of gpu_engine.cpp (e18), bodies unchanged.
#include "engines/gpu/gpu_engine_impl.h"

namespace pmvs::gpu {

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
    // without the lock its weights are a placeholder: the compose binds them for the areas left alone too
    const bool there = pipes[PHudUpdate].p && pipes[PHudWeight].p && pipes[PHudCompose].p;   // no shaders: unavailable
    if (mode == ph::kOff || !there) return ctx->CreateImage(1, 1, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT, false, hud.weight, err);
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

// hud::Lock::Harvest: the sample taken last. It is kCountEvery pictures old, so the GPU has it as a rule; where it has not, it is waited for: which count
// a picture is judged by never depends on how busy the PC is
bool Engine::Impl::HudHarvest(std::string& err)
{
    if (!std::exchange(hud.countPending, false)) return true;
    if (!WaitValue(hud.countTicket, err)) return false;
    const uint32_t* c = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(hud.counts.map) + size_t(hud.pendingRing) * 256);
    hud.locked = c[0]; hud.moving = c[1];
    hud.maxLocked = std::max(hud.maxLocked, hud.locked);
    ++hud.samples;
    hud.movesKnown = true;
    return true;
}

// one real frame learned: hud::Lock::Update(B, A) (after Update(A, reset) when the chain broke), the gate polled after
// each, as a CPU port calls them
bool Engine::Impl::HudStep(const Hud::Entry& e, std::string& err)
{
    if (e.slotA < 0 || e.slotB < 0 || slots[size_t(e.slotA)].serial != e.a || slots[size_t(e.slotB)].serial != e.b) return true;   // gone
    const bool fresh = e.a != hud.lastB;
    if (fresh) {   // Update(A, reset): the state starts over; nothing harvested, nothing counted
        hud.countPending = false; hud.movesKnown = false;
        hud.updates = 1;
        hud.gate.Poll(hud, true);
    }
    const bool sample = hud.updates % ph::kCountEvery == 0;
    if (sample && !HudHarvest(err)) return false;
    const unsigned proof = hud.ProofMode();
    bool ok = true;
    Job& j = Begin(err, ok, GpuCalibration::Hud);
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
    hud.gate.Poll(hud, false);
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

// hud::Lock::ComposeYuv on the generated frame of pair pr (modes 0 generated, 2 its B, 3 the blend; 1 is A itself), with
// the larger weight of the lock and the areas left alone, into what the generation path wrote: the packed output (target 0) or the upscaler's intermediates (target 1)
bool Engine::Impl::HudCompose(Job& j, const Pair& pr, int mode, int target, int out, std::string& err)
{
    if (mode == 1) return true;
    const bool learned = hud.on && pr.hudB && hud.lastB, logo = learned && hud.gate.Composing();
    if (learned && pr.hudB != hud.lastB) ++hud.stale;
    // what the pass reaches: the whole picture for the lock, else what the boxes touch (from a multiple of 8: whole output words in both planes)
    constexpr uint32_t kWhole = 8;
    pm::areas::Cells at{ 0, 0, uint32_t(cfg.width), uint32_t(cfg.height) };
    if (!logo) {
        std::swap(at.x0, at.x1); std::swap(at.y0, at.y1);
        for (const pm::areas::Area& a : cfg.areas.boxes) if (a.Valid()) {
            const pm::areas::Cells c = pm::areas::Touched(a, uint32_t(cfg.width), uint32_t(cfg.height));
            at = { std::min(at.x0, c.x0 / kWhole * kWhole), std::min(at.y0, c.y0 / kWhole * kWhole), std::max(at.x1, c.x1), std::max(at.y1, c.y1) };
        }
        if (at.x0 >= at.x1) return true;   // no box: nothing to do
    }
    if (!pipes[PHudCompose].p) return true;   // HudLine says so
    Barrier(j.cb);
    const Slot& A = slots[size_t(pr.a)];
    struct { int W, H, CW, CH, plane, target, bps, pitchY, pitchC, offU, offV, outFlags; float kRaw, maxV; int x0, y0, logo; float feather; pm::areas::List areas; } pc{
        cfg.width, cfg.height, cw, ch, 0, target, bps, pitchY, pitchC, int(offU), int(offV), OutFlags(), kRaw, maxV, 0, 0, logo ? 1 : 0, pm::areas::Feather(uint32_t(cfg.height)), cfg.areas.boxes };
    static_assert(sizeof pc.areas == 2 * sizeof(uint32_t) * pm::areas::kMost);   // the shader's words
    const VkDeviceSize outOff = target == 0 && !extOut ? outStride * VkDeviceSize(out) : 0;
    const Buffer& outB = extOut ? *extOut : readback;
    for (int plane = 0; plane < 2; ++plane) {
        pc.plane = plane;
        const int per = target == 0 ? 4 / bps : 1;
        pc.x0 = int(at.x0) >> plane; pc.y0 = int(at.y0) >> plane;
        const int w = int(at.x1 + uint32_t(plane)) >> plane, h = int(at.y1 + uint32_t(plane)) >> plane;   // the plane's end of it
        if (!Bind(*this, j, PHudCompose).Img(kCoWeight, hud.weight.view).Img(kCoAY, A.y.view).Img(kCoAU, A.u.view).Img(kCoAV, A.v.view).Buf(kCoOut, outB, outOff, outStride)
                 .Img(kCoMY, midY.view).Img(kCoMU, midU.view).Img(kCoMV, midV.view).Run(&pc, Groups(Groups(w - pc.x0, per), 16), Groups(h - pc.y0, 8), err)) return false;
    }
    Barrier(j.cb);
    if (logo) ++hud.composed;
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
// the trial (gpu_engine.h): the stream's HUD Lock is parked, the trial's own is set up as configured and freed after it
bool Engine::SetTrial(bool on)
{
    Impl& I = *m;
    if (on == I.trial) return true;
    I.trial = on; I.trialTimes.clear();
    std::string err;
    if (on) {
        if (!I.hud.on) return true;
        I.streamHud = std::move(I.hud);
        I.hud = Impl::Hud{};
        if (!I.HudSetup(err)) return false;
        if (!I.hud.on) return true;
        bool ok = true;   // the trial's images to the general layout (waits)
        Impl::Job& j = I.Begin(err, ok);
        if (!ok) return false;
        I.ToGeneral(j.cb, I.hud.state.img); I.ToGeneral(j.cb, I.hud.weight.img);
        const uint64_t v = I.Submit(j, err);
        return v && I.WaitValue(v, err);
    }
    if (!I.streamHud.on) return true;
    const bool idle = I.WaitValue(I.value, err);   // nothing in flight reads the trial's images
    I.HudFree();
    I.hud = std::move(I.streamHud);
    I.streamHud = Impl::Hud{};
    return idle;
}
std::string Engine::HudLine() const
{
    const Impl::Hud& h = m->hud;
    std::string s = std::string("HUD Lock: ") + HudModeName(h.mode);
    if (h.mode != ph::kOff && !h.on) s += " (not running: this build has no HUD Lock shaders)";
    if (const std::string left = pm::areas::Words(m->cfg.areas); !left.empty()) s += "; " + left + (m->pipes[PHudCompose].p ? "" : " (not running: this build has no HUD Lock shaders)");
    return s;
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

std::string Engine::UpscaleLine() const { return m->enlarging.words; }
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
    if (vkGetSemaphoreCounterValue(m->ctx->Dev(), m->timeline, &v) != VK_SUCCESS) return false;
    m->SeeDone(v);
    return v >= ticket;
}
}  // namespace pmvs::gpu
