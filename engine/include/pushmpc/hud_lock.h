// PushMPC HUD Lock: the rule as plain C++ (header-only, C++17, no platform calls; the per-pixel functions also build as
// CUDA __host__ __device__ code). It is PushFPS's Live HUD Lock with PushMPC's additions, the same arithmetic as the
// D3D12 passes in the patched PushFPS tree (shaders/PushHudLockUpdate.hlsl, PushHudLockCompose.hlsl,
// PushMpcHudCount.hlsl, src/pipeline/PushHudLock.cpp) and pushcore's Auto gate (engine/src/PushCoreGpu.cpp):
//
//  - update, once per real frame B of a pair A -> B, before the frames between A and B are composed: per pixel, how
//    long it has stayed the same (x), the contrast it held while still (y) and the proof (w: stillness grown only while
//    the picture moves, so a still picture proves nothing). The state is rounded to half precision after every update,
//    as the R16G16B16A16_FLOAT state texture stores it.
//  - weight: a pixel still for about a second (smoothstep 0.80..0.95 of min(x, w)) that has, or sits beside a pixel
//    that has, an edge (smoothstep of y), times that neighbour's stillness. 0 = frame generation's pixel.
//  - compose, every generated frame between A and B: out = lerp(generated, A, weight) where the weight is above 0, the
//    generated pixel untouched everywhere else (so a picture with nothing to lock is bit-identical to the lock off).
//  - count, every 4th real frame: pixels with weight > 1/2 and pixels that changed in that pair (x == 0); summed one
//    sample later (the GPU's readback lag), it sets the proof mode of the updates after it and feeds the Auto gate.
//    A seek starts all of it over: the samples and the polls behind it fall on the same pictures wherever the film was before.
//  - AutoGate, polled after every 12th real frame: composes while a static overlay over a moving picture is found
//    (>= 0.05 % of the frame locked for 3 polls in which a quarter of the frame moved; off below 0.02 % for 10 polls).
//
// Engines that work on Y'CbCr planes use the Y'CbCr form of the rule (YuvView): the three channels are Y', Cb, Cr
// scaled to the full 0..1 range (limited range expanded), the contrast is taken on Y' (the D3D12 pass takes it on the
// BT.709 luma of R'G'B'). The RGB form (Rgba8View) is the one checked bit for bit against the D3D12 passes on WARP.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// The rule's arithmetic is exact only without fused multiply-adds (the D3D12 passes and every port agree on separate
// roundings): contraction is turned off for this header (clang, gcc; MSVC contracts only on ARM64), restored at its end.
#if defined(__clang__)
#pragma float_control(push)
#pragma clang fp contract(off)
#elif defined(__GNUC__) && !defined(__CUDACC__)
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#elif defined(_MSC_VER) && defined(_M_ARM64)
#pragma fp_contract(off)
#endif

#if defined(__CUDACC__)
#define PM_HUD_HD __host__ __device__ inline
#else
#define PM_HUD_HD inline
#endif

namespace pushmpc::hud {

// the HLSL constants (PushHudLockUpdate.hlsl, PushHudLockCompose.hlsl)
constexpr float kRise = 0.06f;       // stillness: about 38 frames to 0.9
constexpr float kStill = 0.02f;      // largest channel change still counted as the same pixel
constexpr float kFade = 0.97f;       // held contrast fades about 3 % a frame
constexpr float kProofRise = 0.15f;  // the proof grows faster than the stillness
constexpr float kProven = 0.95f;     // a full proof, held while the picture stands still
constexpr unsigned kCountEvery = 4;  // PushHudLock::kCountEvery
constexpr unsigned kPollEvery = 12;  // pushcore's Auto gate polls every 12 real frames

enum Mode : int { kOff = 0, kOn = 1, kAuto = 2 };

PM_HUD_HD float PmRint(float v) {   // round to nearest, ties to even
#if defined(__CUDA_ARCH__)
    return rintf(v);
#else
    return std::nearbyint(v);
#endif
}
PM_HUD_HD float PmTrunc(float v) {   // toward zero
#if defined(__CUDA_ARCH__)
    return truncf(v);
#else
    return std::trunc(v);
#endif
}
// float -> half -> float, rounded toward zero: what the D3D12 state texture (R16G16B16A16_FLOAT) keeps. Measured on WARP
// (intel-video 46179186482, the "hud ref" check): with round-to-nearest-even the rule matched the passes' counts on all
// 382 frames but 29 composed frames differed (up to 13 code values, exactly the frames where the weight ramps); with
// truncation it reproduces those differences one for one, so the passes' float -> half store truncates on WARP (the
// adapter CI can run). A hardware GPU may round its store to nearest instead; on the check's sequence the two roundings differed only in
// the frames in which a weight ramps between 0 and 1 (up to 13 code values there), with the same counts.
PM_HUD_HD float RoundHalf(float f) {
    uint32_t b;
#if defined(__CUDA_ARCH__)
    b = __float_as_uint(f);
#else
    std::memcpy(&b, &f, 4);
#endif
    const uint32_t sign = b & 0x80000000u, a = b & 0x7FFFFFFFu;
    if (a >= 0x7F800000u) return f;                                       // inf / NaN
    uint32_t r;
    if (a >= 0x477FE000u) r = 0x477FE000u;                                // 65504 and above: the largest half
    else if (a < 0x38800000u) {                                           // below 2^-14: a half subnormal (steps of 2^-24)
        float m;
        const uint32_t aa = a;
#if defined(__CUDA_ARCH__)
        m = __uint_as_float(aa);
#else
        std::memcpy(&m, &aa, 4);
#endif
        const float q = PmTrunc(m * 16777216.0f) * (1.0f / 16777216.0f);  // both scalings are exact (powers of two)
#if defined(__CUDA_ARCH__)
        r = __float_as_uint(q);
#else
        std::memcpy(&r, &q, 4);
#endif
    } else {
        r = a & ~0x1FFFu;                                                 // keep 10 mantissa bits (toward zero)
    }
    r |= sign;
    float out;
#if defined(__CUDA_ARCH__)
    out = __uint_as_float(r);
#else
    std::memcpy(&out, &r, 4);
#endif
    return out;
}

PM_HUD_HD float Saturate(float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }
// HLSL smoothstep
PM_HUD_HD float Smooth(float e0, float e1, float x) {
    const float t = Saturate((x - e0) / (e1 - e0));
    return t * t * (3.f - 2.f * t);
}

struct State { float x = 0, y = 0, w = 0; };   // the texture's x, y, w (z, the still rule's, is not used for video)

// PushHudLockUpdate.hlsl for one pixel: change = the largest channel change against the previous real frame,
// contrast = the largest luma difference to the 4 neighbours, proof 0 / 1 / 2 (PushHudLock::proofMode)
PM_HUD_HD State UpdatePixel(State was, float change, float contrast, unsigned proof) {
    const bool same = change < kStill;
    State s;
    s.x = same ? was.x + (1.f - was.x) * kRise : 0.f;
    const float faded = was.y * kFade;
    s.y = same ? (contrast > faded ? contrast : faded) : contrast;
    s.w = proof == 2 ? s.x : !same ? 0.f : proof == 1 ? was.w + (1.f - was.w) * kProofRise : was.w >= kProven ? was.w : 0.f;
    s.x = RoundHalf(s.x); s.y = RoundHalf(s.y); s.w = RoundHalf(s.w);
    return s;
}
PM_HUD_HD float StillOf(State s) { return Smooth(0.80f, 0.95f, s.x < s.w ? s.x : s.w); }
// outputMode as PushHudLock (0 sRGB / encoded, 1 scRGB linear, 2 PQ)
PM_HUD_HD float EdgeOf(State s, unsigned outputMode) {
    const float edge = outputMode == 1 ? 0.03f : 0.04f;
    return Smooth(edge, edge * 2.5f, s.y);
}
// what one pixel adds to its neighbours' weights (the compose's edgeOf(q) * stillOf(q))
PM_HUD_HD float EdgeStillOf(State s, unsigned outputMode) { return EdgeOf(s, outputMode) * StillOf(s); }

// ---- frame views: the channels of a pixel on the rule's 0..1 scale -------------------------------------------------
// RGBA8, as the D3D12 test feeds the pass (outputMode 0: the values are already perceptual)
struct Rgba8View {
    const uint8_t* data = nullptr;
    size_t stride = 0;   // bytes per row
    void channels(int x, int y, float c[3]) const {
        const uint8_t* p = data + size_t(y) * stride + size_t(x) * 4;
        c[0] = float(p[0]) / 255.f; c[1] = float(p[1]) / 255.f; c[2] = float(p[2]) / 255.f;
    }
    float luma(int x, int y) const {
        float c[3]; channels(x, y, c);
        return c[0] * 0.2126f + c[1] * 0.7152f + c[2] * 0.0722f;
    }
};
// Y'CbCr planes (8-bit in uint8_t or 9..16-bit in uint16_t samples), chroma subsampled by 2^cx, 2^cy
template <class T>
struct YuvView {
    const T* y = nullptr; const T* u = nullptr; const T* v = nullptr;
    size_t ys = 0, cs = 0;          // samples per row (luma, chroma)
    size_t cstep = 1;               // samples between chroma values in a row (2: interleaved Cb Cr, NV12 / P010: u = plane, v = plane + 1)
    unsigned bits = 8, cx = 1, cy = 1;
    bool limited = true;
    float lumaScale() const { const float m = float(1u << (bits - 8)); return limited ? 1.f / (219.f * m) : 1.f / float((1u << bits) - 1); }
    float lumaOffset() const { return limited ? 16.f * float(1u << (bits - 8)) : 0.f; }
    float chromaScale() const { const float m = float(1u << (bits - 8)); return limited ? 1.f / (224.f * m) : 1.f / float((1u << bits) - 1); }
    void channels(int x, int yy, float c[3]) const {
        c[0] = (float(y[size_t(yy) * ys + size_t(x)]) - lumaOffset()) * lumaScale();
        const size_t k = size_t(yy >> cy) * cs + size_t(x >> cx) * cstep;
        c[1] = float(u[k]) * chromaScale(); c[2] = float(v[k]) * chromaScale();   // offsets cancel in a difference
    }
    float luma(int x, int yy) const { return (float(y[size_t(yy) * ys + size_t(x)]) - lumaOffset()) * lumaScale(); }
};

// ---- the lock: state, update, weights, count, compose ---------------------------------------------------------------
class Lock {
public:
    // sized on the first update; outputMode as PushHudLock
    explicit Lock(unsigned outputMode = 0) : mode_(outputMode) {}
    void SetCountEnabled(bool on) { counted_ = on; }   // without the count the proof is the stillness (proof 2)
    int width() const { return w_; }
    int height() const { return h_; }

    // PushHudLock::update: learn from prev -> cur. reset: no valid previous frame (start, seek, a size change).
    // A size change starts over by itself. After it the weights are those the compose uses for the frames up to the next.
    // par(rows, fn): runs fn(y0, y1) over row ranges covering 0..rows (any split, any threads; Serial by default)
    struct Serial { template <class F> void operator()(int rows, F&& fn) const { fn(0, rows); } };
    template <class View, class Par = Serial>
    void Update(const View& cur, const View& prev, int w, int h, bool reset, const Par& par = Par()) {
        if (w != w_ || h != h_) { w_ = w; h_ = h; state_.assign(size_t(w) * h, State{}); es_.assign(size_t(w) * h, 0.f); reset = true; }
        if (reset) { countPending_ = false; movesKnown_ = false; updates_ = 0; }
        else if (counted_ && updates_ % kCountEvery == 0) Harvest();
        const unsigned proof = ProofMode();
        if (reset) {
            std::fill(state_.begin(), state_.end(), State{});
        } else {
            par(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y)
                for (int x = 0; x < w; ++x) {
                    float c[3], p[3];
                    cur.channels(x, y, c); prev.channels(x, y, p);
                    const float d0 = std::fabs(c[0] - p[0]), d1 = std::fabs(c[1] - p[1]), d2 = std::fabs(c[2] - p[2]);
                    const float change = std::max(d0, std::max(d1, d2));
                    const float l = cur.luma(x, y);
                    const float c1 = std::fabs(l - cur.luma(std::min(x + 1, w - 1), y)), c2 = std::fabs(l - cur.luma(std::max(x - 1, 0), y));
                    const float c3 = std::fabs(l - cur.luma(x, std::min(y + 1, h - 1))), c4 = std::fabs(l - cur.luma(x, std::max(y - 1, 0)));
                    const float contrast = std::max(std::max(c1, c2), std::max(c3, c4));
                    State& s = state_[size_t(y) * w + x];
                    s = UpdatePixel(s, change, contrast, proof);
                }
            });
        }
        BuildWeights(par);
        if (counted_ && !reset && updates_ % kCountEvery == 0) {   // the count of this frame, summed at the next sample
            pendingLocked_ = 0; pendingMoving_ = 0;
            for (size_t i = 0; i < state_.size(); ++i) pendingMoving_ += state_[i].x <= 0.f ? 1u : 0u;
            for (const auto& e : weights_) pendingLocked_ += e.weight > 0.5f ? 1u : 0u;
            countPending_ = true;
        }
        ++updates_;
    }

    // the pixels the compose step changes, in raster order (weight > 0)
    struct Entry { uint32_t index; float weight; };
    const std::vector<Entry>& Weights() const { return weights_; }
    float WeightAt(int x, int y) const {
        auto it = std::lower_bound(weights_.begin(), weights_.end(), uint32_t(y * w_ + x), [](const Entry& e, uint32_t i) { return e.index < i; });
        return it != weights_.end() && it->index == uint32_t(y * w_ + x) ? it->weight : 0.f;
    }
    const State& StateAt(int x, int y) const { return state_[size_t(y) * w_ + x]; }

    // PushHudLockCompose.hlsl on RGBA8: out = lerp(generated, held, weight), alpha kept, rounded as a UNORM store
    void ComposeRgba8(uint8_t* generated, size_t stride, const uint8_t* held, size_t heldStride) const {
        for (const auto& e : weights_) {
            const int x = int(e.index % uint32_t(w_)), y = int(e.index / uint32_t(w_));
            uint8_t* g = generated + size_t(y) * stride + size_t(x) * 4;
            const uint8_t* a = held + size_t(y) * heldStride + size_t(x) * 4;
            for (int c = 0; c < 3; ++c) {
                const float gv = float(g[c]) / 255.f, av = float(a[c]) / 255.f;
                g[c] = uint8_t(PmRint(Saturate(gv + e.weight * (av - gv)) * 255.f));
            }
        }
    }
    // the same on Y'CbCr planes: luma per pixel, each chroma sample by the mean weight of the luma pixels it covers
    template <class T>
    void ComposeYuv(T* gy, T* gu, T* gv, size_t ys, size_t cs, const T* ay, const T* au, const T* av, size_t ays, size_t acs,
                    unsigned cx, unsigned cy, size_t cstep = 1, size_t acstep = 1) const {
        ComposeYuv(weights_, w_, w_, h_, chroma_, gy, gu, gv, ys, cs, ay, au, av, ays, acs, cx, cy, cstep, acstep);
    }
    // ... by any such list of weights: its indices count along rows of `row` places, from the picture's width on. A place past the
    // picture's last column or row counts for the chroma sample it belongs to alone
    template <class T>
    static void ComposeYuv(const std::vector<Entry>& weights, int row, int w, int h, std::vector<float>& chroma, T* gy, T* gu, T* gv, size_t ys, size_t cs,
                           const T* ay, const T* au, const T* av, size_t ays, size_t acs, unsigned cx, unsigned cy, size_t cstep = 1, size_t acstep = 1) {
        if (weights.empty()) return;
        for (const auto& e : weights) {
            const int x = int(e.index % uint32_t(row)), y = int(e.index / uint32_t(row));
            if (x >= w || y >= h) continue;
            T& d = gy[size_t(y) * ys + x];
            const float g = float(d), a = float(ay[size_t(y) * ays + x]);
            d = T(PmRint(g + e.weight * (a - g)));
        }
        const int cw = (w + (1 << cx) - 1) >> cx, ch = (h + (1 << cy) - 1) >> cy;
        chroma.assign(size_t(cw) * ch, 0.f);
        for (const auto& e : weights) {
            const int x = int(e.index % uint32_t(row)), y = int(e.index / uint32_t(row));
            chroma[size_t(y >> cy) * cw + (x >> cx)] += e.weight;
        }
        const float per = 1.f / float(1 << (cx + cy));
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                const float k = chroma[size_t(y) * cw + x] * per;
                if (k <= 0.f) continue;
                T& du = gu[size_t(y) * cs + size_t(x) * cstep]; T& dv = gv[size_t(y) * cs + size_t(x) * cstep];
                const float u = float(du), v = float(dv), uu = float(au[size_t(y) * acs + size_t(x) * acstep]), vv = float(av[size_t(y) * acs + size_t(x) * acstep]);
                du = T(PmRint(u + k * (uu - u))); dv = T(PmRint(v + k * (vv - v)));
            }
    }

    // PushHudLock's count and proof
    unsigned LockedPixels() const { return locked_; }
    unsigned MovingPixels() const { return moving_; }
    uint64_t CountSamples() const { return samples_; }
    bool Counting() const { return counted_; }
    unsigned ProofMode() const { return !counted_ ? 2u : movesKnown_ && uint64_t(moving_) * 4u >= uint64_t(w_) * uint64_t(h_) ? 1u : 0u; }
    void Harvest() {   // PushHudLock::harvest (the GPU test calls it by hand)
        if (!counted_ || !countPending_) return;
        countPending_ = false;
        locked_ = pendingLocked_; moving_ = pendingMoving_;
        ++samples_; movesKnown_ = true;
    }

private:
    template <class Par>
    void BuildWeights(const Par& par) {
        wmap_.resize(state_.size());
        par(h_, [&](int y0, int y1) {
            for (size_t i = size_t(y0) * w_; i < size_t(y1) * w_; ++i) es_[i] = EdgeStillOf(state_[i], mode_);
        });
        par(h_, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w_; ++x) {
                const State& s = state_[size_t(y) * w_ + x];
                const float still = StillOf(s);
                float& out = wmap_[size_t(y) * w_ + x];
                out = 0.f;
                if (!(still > 0.f)) continue;
                float edge = 0.f;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int xx = std::clamp(x + dx, 0, w_ - 1), yy = std::clamp(y + dy, 0, h_ - 1);
                        edge = std::max(edge, es_[size_t(yy) * w_ + xx]);
                    }
                out = still * edge;
            }
        });
        weights_.clear();
        for (size_t i = 0; i < wmap_.size(); ++i) if (wmap_[i] > 0.f) weights_.push_back({uint32_t(i), wmap_[i]});
    }
    unsigned mode_ = 0;
    int w_ = 0, h_ = 0;
    bool counted_ = true, countPending_ = false, movesKnown_ = false;
    uint64_t updates_ = 0, samples_ = 0;
    unsigned locked_ = 0, moving_ = 0, pendingLocked_ = 0, pendingMoving_ = 0;
    std::vector<State> state_;
    std::vector<float> es_, wmap_;
    std::vector<Entry> weights_;
    mutable std::vector<float> chroma_;
};

// Whether something still lies over the picture, by the pixels counted of it: the one rule of the Auto gates (HUD Lock's below, Subtitle Hold's in the core). Asked after every real frame,
// it looks at every 12th, about twice a second: found at three looks in a row from `on` of the picture's area on, gone at ten in a row under `off` of it. A seek keeps what it
// found and starts the counts over, so behind one it decides at the same picture always
class FoundGate {
public:
    FoundGate(double on, double off) : on_(on), off_(off) {}
    void Next(bool reset) { if (reset) poll_ = onRun_ = offRun_ = 0; ++poll_; }
    bool Due() const { return poll_ % kPollEvery == 0; }   // after Next: this picture is one it looks at
    bool Found() const { return found_; }
    bool Look(double pixels, double area)   // true: what it says has changed
    {
        onRun_ = pixels >= area * on_ ? onRun_ + 1 : 0;
        offRun_ = pixels < area * off_ ? offRun_ + 1 : 0;
        if (found_ ? offRun_ < 10 : onRun_ < 3) return false;
        found_ = !found_; return true;
    }

private:
    double on_, off_; uint32_t poll_ = 0, onRun_ = 0, offRun_ = 0; bool found_ = false;
};

// the Auto gate of every engine, polled after every real frame's update; Mode kOn composes always, kOff never (the caller
// then runs no lock at all)
class AutoGate {
public:
    explicit AutoGate(int mode = kAuto) : mode_(mode) {}
    int Mode() const { return mode_; }
    bool Due() const { return gate_.Due(); }   // after Poll: that picture was one the gate looks at
    bool Composing() const { return mode_ == kOn || gate_.Found(); }
    // the stats' state: 0 not asked for, 1 composing, 4 Auto counting only
    unsigned State() const { return mode_ == kOff ? 0u : Composing() ? 1u : 4u; }
    // after each real frame's update, with that update's reset; returns true when the decision changed. A seek keeps the
    // decision and starts its counts over; a new stream takes a new gate. The lock is read on the pictures Due names and on no
    // other: reading may cost (PushHudLock::harvest sums the count of every block). Which picture that is does not matter to the lock
    template <class L>   // Lock, or an engine's own bookkeeping with width(), height(), Counting(), LockedPixels(), MovingPixels()
    bool Poll(const L& lock, bool reset) {
        gate_.Next(reset);
        if (mode_ != kAuto || !Due() || !lock.Counting()) return false;
        const double area = double(lock.width()) * lock.height();
        const unsigned px = lock.LockedPixels(), moving = lock.MovingPixels();
        return moving >= area * 0.25 && gate_.Look(px, area);
    }

private:
    int mode_ = kAuto;
    FoundGate gate_{ 0.0005, 0.0002 };
};

}  // namespace pushmpc::hud

#if defined(__clang__)
#pragma float_control(pop)
#elif defined(__GNUC__) && !defined(__CUDACC__)
#pragma GCC pop_options
#endif
