// pushmpc.Enhance, backend "ml": PushFlow (RIFE) through pmml (ONNX Runtime with the best EP for the GPU, or ncnn on
// Vulkan) behind the same Pipeline (schedule.h) as the other backends, in pushcore's output order: for each submitted
// source s, the generated frames of the pair (s - 1, s), then s's real frame.
// Per pair the network runs once ("flow once": k - 1 > 1 timesteps rebuilt from its grids) or per timestep, as Auto
// decided. A provisional cut check (luma difference of 1/8-size pictures) shows the nearer real frame at a hard cut
// until the portable engine's cut guard (T1) is shared: RIFE has no cut awareness of its own.
// HUD Lock (hudLock, portable/hud_planes.h): updated with each pair's real frame B, composed from A into every generated frame after render() (a cut's held frame is a
// copy: the stored real frames are never changed).
// Frame: a VSFrame* in the plugin.
#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "../portable/hud_planes.h"   // HUD Lock (first path to the rule: it sets how the rule compiles)
#include "pmml/pmml.h"
#include "../../logic/picture/cut.h"   // SmallPictureCut
#include "../../routes/vapoursynth/src/backend.h"    // HeldPair (held-pair bypass)
#include "portable_engine.h"   // YuvView / YuvOut
#include "schedule.h"

namespace pmvs::ml {

using portable::YuvOut;
using portable::YuvView;

struct Planes16 { std::vector<uint16_t> p[3]; int w = 0, h = 0; };

inline void ToPlanes16(const YuvView& v, Planes16& o)
{
    o.w = v.width; o.h = v.height;
    for (int i = 0; i < 3; ++i) {
        const int w = i ? v.width / 2 : v.width, h = i ? v.height / 2 : v.height;
        o.p[i].resize(size_t(w) * h);
        for (int y = 0; y < h; ++y) {
            const uint8_t* row = v.data[i] + y * v.stride[i];
            uint16_t* dst = &o.p[i][size_t(y) * w];
            if (v.bits > 8) std::memcpy(dst, row, size_t(w) * 2);
            else for (int x = 0; x < w; ++x) dst[x] = row[x];
        }
    }
}

inline void FromPlanes16(const Planes16& s, int bits, const YuvOut& o)
{
    for (int i = 0; i < 3; ++i) {
        const int w = i ? s.w / 2 : s.w, h = i ? s.h / 2 : s.h;
        for (int y = 0; y < h; ++y) {
            const uint16_t* src = &s.p[i][size_t(y) * w];
            uint8_t* row = o.data[i] + y * o.stride[i];
            if (bits > 8) std::memcpy(row, src, size_t(w) * 2);
            else for (int x = 0; x < w; ++x) row[x] = uint8_t(src[x]);
        }
    }
}

// a held drawing (backend.h HeldPair, source codes: ToPlanes16 keeps them): the pair's frames are the nearer real frame,
// never the generator; planes of different sizes are never held
inline bool LooksHeld(const Planes16& a, const Planes16& b)
{
    const uint16_t* pa[3]; const uint16_t* pb[3]; size_t n[3];
    for (int i = 0; i < 3; ++i) {
        if (a.p[i].size() != b.p[i].size()) return false;
        pa[i] = a.p[i].data(); pb[i] = b.p[i].data(); n[i] = a.p[i].size();
    }
    return HeldPair(pa, pb, n);
}

template <class Frame> class MlBackend : public Backend<Frame> {
public:
    std::function<bool(int64_t s, YuvView& v)> source;
    std::function<bool(YuvOut& o, Frame& f)> alloc;
    std::function<void(Frame f)> release;
    std::function<void(int64_t pts, bool generated, Frame f)> tag;

    std::unique_ptr<pmml::Interpolator> interp;
    const Grid* grid = nullptr;   // the pipeline's numbers (Pipeline::GridOf())
    int bits = 8;
    bool flowOnce = false;
    int most = 1 << 30;         // a late film: at most this many different pictures a pair; the output numbers stay, the rest repeat (step/film.h)
    int hudLock = 2;            // HUD Lock: pushmpc::hud::Mode (set before the first Submit)
    pm::areas::Wish areas;    // "Areas left alone" (set with it)
    bool fullRange = false;     // the planes' range (HUD Lock's scale, the light the cut is judged by)
    const hudlock::Stats& HudStat() const { return m_hud.Stat(); }
    uint64_t generated = 0, cuts = 0, heldPairs = 0;   // heldPairs: pairs within backend.h kHeldPairMaxCodes (LooksHeld)
    double lastMs = 0;
    bool CanSubmit() override { return true; }
    bool Submit(int64_t s, int64_t pts, bool discontinuity, std::string& err) override
    {
        YuvView v;
        if (!source || !source(s, v)) { err = "ml: source frame " + std::to_string(s) + " is not available"; return false; }
        const bool contiguous = !discontinuity && m_last == s - 1 && m_have;
        std::swap(m_prev, m_cur);
        ToPlanes16(v, m_cur);
        HudReal(m_cur, contiguous ? &m_prev : nullptr);
        const int k = contiguous ? grid->K(s - 1) : 1;   // the count of the pair ending here
        if (k > 1) {
            const bool cut = pm::cut::SmallPictureCut(m_prev.p[0].data(), m_cur.p[0].data(), m_prev.w, m_prev.h, bits, fullRange);
            const bool held = !cut && LooksHeld(m_prev, m_cur);   // a held drawing: the cut branch, never the generator
            if (cut) ++cuts;
            if (held) ++heldPairs;
            pmml::Frame A, B;
            for (int i = 0; i < 3; ++i) {
                A.plane[i] = m_prev.p[i].data(); B.plane[i] = m_cur.p[i].data();
                A.stride[i] = B.stride[i] = i ? m_cur.w / 2 : m_cur.w;
            }
            const auto t0 = std::chrono::steady_clock::now();
            const int n = std::max(1, std::min(k, most)); int made = 0;
            if (!cut && !held && n > 1 && !interp->setPair(A, B, flowOnce ? n - 1 : 1, &err)) return false;
            for (int j = 1; j < k; ++j) {
                Frame f{}; YuvOut o;
                if (!alloc(o, f)) { err = "ml: could not allocate an output frame"; return false; }
                const float t = float(j) / float(k);
                const int at = j * n / k;
                if (cut || held) FromPlanes16(HudCompose(t < 0.5f ? m_prev : m_cur, m_prev), bits, o);
                else if (!at) FromPlanes16(m_prev, bits, o);
                else if (at == made) FromPlanes16(m_out, bits, o);
                else {
                    m_out.w = m_cur.w; m_out.h = m_cur.h;
                    for (int i = 0; i < 3; ++i) m_out.p[i].resize(m_cur.p[i].size());
                    pmml::OutFrame O;
                    for (int i = 0; i < 3; ++i) { O.plane[i] = m_out.p[i].data(); O.stride[i] = i ? m_cur.w / 2 : m_cur.w; }
                    if (!interp->render(n == k ? t : float(at) / float(n), O, &err)) { release(f); return false; }
                    made = at;
                    FromPlanes16(HudCompose(m_out, m_prev), bits, o);
                }
                const int64_t p = grid->Pts(s - 1, j);
                if (tag) tag(p, true, f);
                m_queue.push_back({ p, true, f });
                ++generated;
            }
            lastMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        }
        Frame f{}; YuvOut o;
        if (!alloc(o, f)) { err = "ml: could not allocate an output frame"; return false; }
        FromPlanes16(m_cur, bits, o);
        if (tag) tag(pts, false, f);
        m_queue.push_back({ pts, false, f });
        m_last = s;
        m_have = true;
        return true;
    }
    bool Poll(uint32_t, std::vector<Out<Frame>>& out, std::string&) override
    {
        for (auto& q : m_queue) out.push_back(q);
        m_queue.clear();
        return true;
    }
    bool Flush(std::string&) override
    {
        for (auto& q : m_queue) Release(q.frame);
        m_queue.clear();
        m_have = false;
        m_last = -1000000;
        return true;
    }
    void Release(Frame f) override { if (release) release(f); }

private:
    // HUD Lock on the 16-bit planes (chroma w / 2 x h / 2: the lock runs on the even part of an odd size)
    void HudReal(const Planes16& b, const Planes16* a)
    {
        if (!m_hudReady || m_hudFull != fullRange) { m_hud.Configure(hudLock, unsigned(bits), !fullRange, areas.boxes); m_hudReady = true; m_hudFull = fullRange; }
        if (!m_hud.On()) return;
        const int cw = b.w / 2;
        const auto pb = hudlock::Packed(b.p[0].data(), b.p[1].data(), b.p[2].data(), b.w, cw);
        const bool reset = !a || a->w != b.w || a->h != b.h;
        m_hud.Real(pb, reset ? pb : hudlock::Packed(a->p[0].data(), a->p[1].data(), a->p[2].data(), a->w, cw), b.w & ~1, b.h & ~1, reset);
    }
    // the final generated frame `gen` of the pair from A: composed into m_out (render's frame) or into a copy (a held
    // real frame is never changed)
    const Planes16& HudCompose(const Planes16& gen, const Planes16& a)
    {
        if (!m_hud.Composing() || gen.w != a.w || gen.h != a.h) return gen;
        Planes16* d = &m_out;
        if (&gen != &m_out) { m_hudCopy = gen; d = &m_hudCopy; }
        const int cw = d->w / 2;
        m_hud.Compose(hudlock::PackedOut(d->p[0].data(), d->p[1].data(), d->p[2].data(), d->w, cw), hudlock::Packed(a.p[0].data(), a.p[1].data(), a.p[2].data(), a.w, cw));
        return *d;
    }
    hudlock::PlaneLock m_hud;
    bool m_hudReady = false, m_hudFull = false;
    Planes16 m_hudCopy;
    Planes16 m_prev, m_cur, m_out;
    bool m_have = false;
    int64_t m_last = -1000000;
    std::vector<Out<Frame>> m_queue;
};

} // namespace pmvs::ml
