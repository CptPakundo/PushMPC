// pushmpc.Enhance, backend "nvidia" (nvl::Engine): HUD Lock on the CUDA engine. The rule is PushMPC's
// engine/include/pushmpc/hud_lock.h (its PM_HUD_HD per-pixel functions: UpdatePixel, StillOf, EdgeStillOf, RoundHalf,
// PmRint, Saturate); this header holds the engine's side of it, shared by the CUDA kernels (nvl_hudlock_kernels.cuh)
// and the host unit test (nvl_test.cpp), so the test runs the very code the GPU runs:
//
//  - the per-thread bodies of the three kernels on the engine's packed R'G'B' frames (RGBA8 or RGB10A2 at the output
//    size, nvl_colour.h): update (Lock::Update's per-pixel step: the largest channel change, the BT.709 luma contrast
//    to the 4 neighbours, UpdatePixel), weight (Lock::BuildWeights: StillOf times the 3x3 clamped maximum of
//    EdgeStillOf) with the count's two tests (weight > 1/2, x == 0), and compose (ComposeRgba8 on one packed word:
//    lerp from the held real frame A where the weight is above 0, rounded as a UNORM store, alpha kept);
//  - the state as three halves in 8 bytes per pixel (the values are already rounded to half by UpdatePixel, so the
//    packing is exact both ways);
//  - the host cadence (HudCadence): Lock::Update's count every 4th real frame, summed one sample later (the readback
//    lag), the proof mode, resets; its counts feed hud::AutoGate (Poll takes any lock-like type).
//
// The channels are R'G'B' / 255 or / 1023 and the contrast is on the BT.709 luma, as Rgba8View; outputMode 0 for SDR,
// 2 for PQ (the same thresholds). Pure C++ / CUDA, no CUDA headers needed on the host.
#pragma once
#include <cstdint>
#include <cstring>
#include "nvl_colour.h"
#if defined(__CUDACC__)   // the areas' weight is a kernel's too (area_weight.hlsli)
#define PM_AREA_FN __host__ __device__ constexpr
#define PM_AREA_STATIC constexpr
#endif
#include "../../logic/picture/areas.h"   // "Areas left alone"
// path-independent (the Kodi, mpv and capture builds compile the kernels with only this folder on the include path)
#include "../../engine/include/pushmpc/hud_lock.h"

namespace pmvs::nvl {

namespace hud = pushmpc::hud;

// "Areas left alone" as a kernel's argument: areas.h List and its soft edge
struct HudAreas { uint16_t side[pm::areas::kMost][4]; float feather; };
inline HudAreas HudAreasOf(const pm::areas::List& l, int h)
{
    HudAreas a; a.feather = pm::areas::Feather(uint32_t(h));
    static_assert(sizeof a.side == sizeof l); std::memcpy(a.side, l.data(), sizeof a.side); return a;
}

// ---- the state: x, y, w as half bits (x | y << 16 in word 0, w in word 1) --------------------------------------------
NVL_HD uint32_t HudFloatBits(float f)
{
#if defined(__CUDA_ARCH__)
    return __float_as_uint(f);
#else
    uint32_t b; std::memcpy(&b, &f, 4); return b;
#endif
}
NVL_HD float HudBitsFloat(uint32_t b)
{
#if defined(__CUDA_ARCH__)
    return __uint_as_float(b);
#else
    float f; std::memcpy(&f, &b, 4); return f;
#endif
}
// a float that is exactly a half (hud::RoundHalf's output) -> its half bits (exact; no rounding happens here)
NVL_HD uint32_t HudHalfBits(float f)
{
    const uint32_t b = HudFloatBits(f), sign = (b >> 16) & 0x8000u, a = b & 0x7FFFFFFFu;
    if (a >= 0x7F800000u) return sign | 0x7C00u | (a > 0x7F800000u ? 0x200u : 0u);   // inf / NaN (never stored)
    const uint32_t e = a >> 23;
    if (e >= 113u) return sign | ((e - 112u) << 10) | ((a >> 13) & 0x3FFu);             // normal half
    if (e < 103u) return sign;                                                          // zero (nothing smaller is a half)
    return sign | (((a & 0x7FFFFFu) | 0x800000u) >> (126u - e));                        // subnormal half: steps of 2^-24
}
NVL_HD float HudHalfFloat(uint32_t h)
{
    const uint32_t sign = (h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    if (e == 31u) return HudBitsFloat(sign | 0x7F800000u | (m << 13));
    if (e != 0u) return HudBitsFloat(sign | ((e + 112u) << 23) | (m << 13));
    const float v = float(m) * (1.0f / 16777216.0f);                                     // exact (m < 2^10, power-of-two scale)
    return sign ? -v : v;
}
struct HudCell { uint32_t xy, w; };   // 8 bytes per pixel in device memory
NVL_HD HudCell HudPack(const hud::State& s) { return HudCell{ HudHalfBits(s.x) | (HudHalfBits(s.y) << 16), HudHalfBits(s.w) }; }
NVL_HD hud::State HudUnpack(HudCell c) { hud::State s; s.x = HudHalfFloat(c.xy & 0xFFFFu); s.y = HudHalfFloat(c.xy >> 16); s.w = HudHalfFloat(c.w & 0xFFFFu); return s; }

// ---- the per-pixel steps -------------------------------------------------------------------------------------------
NVL_HD float HudMax(float a, float b) { return a < b ? b : a; }   // std::max's choice (no NaN here)
NVL_HD int HudClamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
NVL_HD uint32_t HudWord(const uint32_t* img, unsigned pitch, int x, int y) { return reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(img) + size_t(y) * pitch)[x]; }
// Rgba8View::luma on a packed word (R'G'B' / 255 or / 1023, BT.709 weights)
NVL_HD float HudLuma(uint32_t wd, bool tenBit)
{
    float r, g, b;
    Unpack(wd, tenBit, r, g, b);
    return r * 0.2126f + g * 0.7152f + b * 0.0722f;
}

// nvl_hud_update for pixel (x, y): cur = the real frame B, prev = A (the frame before it); reset: the state starts over
NVL_HD void HudUpdateThread(int x, int y, const uint32_t* cur, unsigned curPitch, const uint32_t* prev, unsigned prevPitch, bool tenBit, int w, int h,
                            bool reset, unsigned proof, HudCell* state)
{
    HudCell& cell = state[size_t(y) * size_t(w) + size_t(x)];
    if (reset) { cell = HudCell{ 0u, 0u }; return; }
    float c[3], p[3];
    Unpack(HudWord(cur, curPitch, x, y), tenBit, c[0], c[1], c[2]);
    Unpack(HudWord(prev, prevPitch, x, y), tenBit, p[0], p[1], p[2]);
    const float d0 = fabsf(c[0] - p[0]), d1 = fabsf(c[1] - p[1]), d2 = fabsf(c[2] - p[2]);
    const float change = HudMax(d0, HudMax(d1, d2));
    const float l = HudLuma(HudWord(cur, curPitch, x, y), tenBit);
    const int xr = x + 1 < w - 1 ? x + 1 : w - 1, xl = x - 1 > 0 ? x - 1 : 0, yd = y + 1 < h - 1 ? y + 1 : h - 1, yu = y - 1 > 0 ? y - 1 : 0;
    const float c1 = fabsf(l - HudLuma(HudWord(cur, curPitch, xr, y), tenBit)), c2 = fabsf(l - HudLuma(HudWord(cur, curPitch, xl, y), tenBit));
    const float c3 = fabsf(l - HudLuma(HudWord(cur, curPitch, x, yd), tenBit)), c4 = fabsf(l - HudLuma(HudWord(cur, curPitch, x, yu), tenBit));
    const float contrast = HudMax(HudMax(c1, c2), HudMax(c3, c4));
    cell = HudPack(hud::UpdatePixel(HudUnpack(cell), change, contrast, proof));
}

// nvl_hud_weight for pixel (x, y): the compose weight (0 = frame generation's pixel); locked / moving: the count's tests
NVL_HD float HudWeightThread(int x, int y, const HudCell* state, int w, int h, unsigned outputMode, float* weight, bool& locked, bool& moving)
{
    const hud::State s = HudUnpack(state[size_t(y) * size_t(w) + size_t(x)]);
    const float still = hud::StillOf(s);
    float out = 0.f;
    if (still > 0.f) {
        float edge = 0.f;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const int xx = HudClamp(x + dx, 0, w - 1), yy = HudClamp(y + dy, 0, h - 1);
                edge = HudMax(edge, hud::EdgeStillOf(HudUnpack(state[size_t(yy) * size_t(w) + size_t(xx)]), outputMode));
            }
        out = still * edge;
    }
    weight[size_t(y) * size_t(w) + size_t(x)] = out;
    locked = out > 0.5f;
    moving = s.x <= 0.f;
    return out;
}

// Lock::ComposeRgba8 on one packed word: generated g, held real frame a (RGBA8 or RGB10A2), alpha bits kept
NVL_HD uint32_t HudComposeWord(uint32_t g, uint32_t a, float weight, bool tenBit)
{
    if (!(weight > 0.f)) return g;
    const uint32_t mask = tenBit ? 1023u : 255u;
    const unsigned shift = tenBit ? 10u : 8u;
    const float scale = tenBit ? 1023.f : 255.f;
    uint32_t out = g & (tenBit ? 0xC0000000u : 0xFF000000u);
    for (unsigned c = 0; c < 3; ++c) {
        const float gv = float((g >> (shift * c)) & mask) / scale, av = float((a >> (shift * c)) & mask) / scale;
        const uint32_t v = uint32_t(hud::PmRint(hud::Saturate(gv + weight * (av - gv)) * scale));
        out |= v << (shift * c);
    }
    return out;
}
// nvl_hud_compose for pixel (x, y), in place on the generated frame `dst`. src: what the frame is at this point (dst,
// or the cut guard's hold: A, or B after a soft cut's midpoint), held = A (the older real frame of the pair)
// weight: the lock's, null while it does not compose; the larger one of it and the areas' counts
NVL_HD void HudComposeThread(int x, int y, uint32_t* dst, unsigned dstPitch, const uint32_t* src, unsigned srcPitch, const uint32_t* held, unsigned heldPitch,
                             const float* weight, const HudAreas& areas, int w, int h, bool tenBit)
{
    float k = weight ? weight[size_t(y) * size_t(w) + size_t(x)] : 0.f;
    for (const auto& a : areas.side)
        k = HudMax(k, pm::areas::AreaWeight(float(x) + 0.5f, float(y) + 0.5f, float(w), float(h), areas.feather, float(a[0]), float(a[1]), float(a[2]), float(a[3])));
    const uint32_t g = HudWord(src, srcPitch, x, y);
    const uint32_t o = HudComposeWord(g, HudWord(held, heldPitch, x, y), k, tenBit);
    if (src != dst || o != g) reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(dst) + size_t(y) * dstPitch)[x] = o;
}

// ---- the host side: Lock::Update's cadence and the Auto gate ---------------------------------------------------------
// Same names as hud::Lock's count accessors (width, height, LockedPixels, MovingPixels, Counting, ProofMode).
class HudCadence {
public:
    void SetCountEnabled(bool on) { counted_ = on; }
    int width() const { return w_; }
    int height() const { return h_; }
    unsigned LockedPixels() const { return locked_; }
    unsigned MovingPixels() const { return moving_; }
    uint64_t CountSamples() const { return samples_; }
    uint64_t Updates() const { return updates_; }
    bool Counting() const { return counted_; }
    unsigned ProofMode() const { return !counted_ ? 2u : movesKnown_ && uint64_t(moving_) * 4u >= uint64_t(w_) * uint64_t(h_) ? 1u : 0u; }
    void Restart() { w_ = h_ = 0; countPending_ = movesKnown_ = false; updates_ = samples_ = 0; locked_ = moving_ = 0; }

    // before the update kernel of a real frame. reset in/out (a size change starts over). read(locked, moving) fetches
    // the pending sample (it may leave them unchanged: the GPU has not written it yet, the sample before is summed
    // once more, as PushHudLock does). Returns the proof mode for this update.
    template <class Read> unsigned Begin(int w, int h, bool& reset, Read&& read)
    {
        if (w != w_ || h != h_) { w_ = w; h_ = h; reset = true; }
        if (reset) { countPending_ = false; movesKnown_ = false; updates_ = 0; }
        else if (counted_ && updates_ % hud::kCountEvery == 0) Harvest(read);
        return ProofMode();
    }
    // whether this update's weights are counted (the weight kernel then writes the two sums, read at the next sample)
    bool CountNow(bool reset) const { return counted_ && !reset && updates_ % hud::kCountEvery == 0; }
    void End(bool counted) { if (counted) countPending_ = true; ++updates_; }

private:
    template <class Read> void Harvest(Read&& read)
    {
        if (!counted_ || !countPending_) return;
        countPending_ = false;
        unsigned l = locked_, m = moving_;
        read(l, m);
        locked_ = l; moving_ = m;
        ++samples_; movesKnown_ = true;
    }
    int w_ = 0, h_ = 0;
    bool counted_ = true, countPending_ = false, movesKnown_ = false;
    uint64_t updates_ = 0, samples_ = 0;
    unsigned locked_ = 0, moving_ = 0;
};

inline const char* HudModeName(int mode) { return mode == hud::kOn ? "on" : mode == hud::kAuto ? "auto" : "off"; }

} // namespace pmvs::nvl
