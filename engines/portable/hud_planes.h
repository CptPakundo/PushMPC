// PushMPC HUD Lock on Y'CbCr 4:2:0 planes in host memory: the one adapter every CPU engine calls (the portable engine,
// the pmml RIFE consumers, VideoToolbox's locked CVPixelBuffers). It holds the mode, the rule's Lock and pushcore's
// AutoGate (engine/include/pushmpc/hud_lock.h, called as it is: none of its math is here) and the stats.
//
// Per pair A -> B (the real frames that form the generation pairs, after Dedup, in order):
//   Real(B, A, reset, par)   once, on B, before any generated frame between A and B goes out (reset: no valid A: the
//                            first frame, a seek / discontinuity, a size change; never at a cut, as pushcore)
//   Compose(gen, A)          on every generated frame between A and B, after the engine's own output is final, into
//                            the generated frame only (never into a stored real frame); writes only where weight > 0
// Mode off: nothing runs (no state, no cost, bit-identical). "Areas left alone" (logic/picture/areas.h) go through the same
// compose, with the lock or without: a pixel's weight is the larger of the two. Header-only C++17.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
// The rule's arithmetic is specified without contraction (MSVC x64 / x86-64 gcc emit no FMA by default); clang on arm64
// fuses a * b + c by default (gcc too where the target has FMA), which would change the rule (golden::Hash) on Apple
// silicon. Off for the rule's code only (hud_lock.h is #pragma once: include this header before any other path to it).
#if defined(__clang__)
#pragma float_control(push)
#pragma clang fp contract(off)
#elif defined(__GNUC__) && (defined(__aarch64__) || defined(__FMA__) || defined(__powerpc__))
#pragma GCC push_options
#pragma GCC optimize("fp-contract=off")
#define PMVS_HUD_GCC_OPTIONS 1
#endif
#include "../../engine/include/pushmpc/hud_lock.h"
#include "../../logic/picture/areas.h"
#if defined(__clang__)
#pragma float_control(pop)
#elif defined(PMVS_HUD_GCC_OPTIONS)
#pragma GCC pop_options
#undef PMVS_HUD_GCC_OPTIONS
#endif

namespace pmvs::hudlock {

namespace hud = pushmpc::hud;

inline const char* ModeName(int mode) { return mode == hud::kOn ? "on" : mode == hud::kOff ? "off" : "auto"; }
// PortableSettings.hudLock (-1 Auto, 0 off, 1 on) -> hud::Mode
inline int FromTri(int tri) { return tri < 0 ? int(hud::kAuto) : tri ? int(hud::kOn) : int(hud::kOff); }
// what every route's log says when it opens: "HUD Lock: auto" / "on" / "off", and the areas left alone where there are some
inline std::string Line(int mode, const pm::areas::Wish& areas)
{
    const std::string left = pm::areas::Words(areas);
    return std::string("HUD Lock: ") + ModeName(mode) + (left.empty() ? "" : "; " + left);
}
// sets obj.hudLock = mode where that member exists (another engine's settings struct that may not have it yet in a
// given tree); true when it was set
template <class T, class = void> struct HasHudLock : std::false_type {};
template <class T> struct HasHudLock<T, std::void_t<decltype(std::declval<T&>().hudLock = 0)>> : std::true_type {};
template <class T> bool SetHudLock(T& obj, int mode)
{
    if constexpr (HasHudLock<T>::value) { obj.hudLock = mode; return true; }
    else { (void)obj; (void)mode; return false; }
}

struct Stats {
    unsigned state = 0;       // 0 off, 1 composing, 4 Auto: counting, not composing (pushcore's numbers)
    unsigned locked = 0;      // pixels locked (weight > 1/2) at the last count, one sample late as the GPU's
    unsigned moving = 0;      // pixels that changed at the last count
    unsigned maxLocked = 0;   // the largest `locked` seen
    uint64_t updates = 0, composed = 0, resets = 0;
    double updateMs = 0, composeMs = 0;   // running means: per real frame, per composed generated frame
};

// one picture's 4:2:0 planes. cstep 2: interleaved CbCr (NV12 / P010 / '420v' / 'x420': u = the plane, v = plane + 1)
template <class T> struct Planes {
    const T* y = nullptr; const T* u = nullptr; const T* v = nullptr;
    size_t ys = 0, cs = 0, cstep = 1;   // samples per row (luma, chroma), samples between chroma values in a row
};
template <class T> struct OutPlanes {
    T* y = nullptr; T* u = nullptr; T* v = nullptr;
    size_t ys = 0, cs = 0, cstep = 1;
};

class PlaneLock {
public:
    // mode: hud::Mode. bits: the samples' bits (8 in uint8_t; 9..16 in uint16_t; 16 for high-aligned 'x420' words).
    // limited: limited (video) range. A new stream: the Auto gate starts over too.
    // areas: the boxes added pictures leave alone
    void Configure(int mode, unsigned bits, bool limited = true, const pm::areas::List& areas = {})
    {
        m_mode = mode == hud::kOn || mode == hud::kOff ? mode : int(hud::kAuto);
        m_bits = bits; m_limited = limited;
        m_lock = std::make_unique<hud::Lock>(0u);
        m_gate = hud::AutoGate(m_mode);
        m_stats = {};
        m_stats.state = m_gate.State();
        if (m_mode == hud::kOff) m_lock.reset();
        m_areas = areas; m_boxes.clear(); m_both.clear(); m_w = m_h = 0;
    }
    // the stream turns out to have another range than it was set up for: a new start, with the mode, the bits and the areas it has
    void Range(bool limited) { const pm::areas::List areas = m_areas; Configure(m_mode, m_bits, limited, areas); }
    int Mode() const { return m_mode; }
    bool On() const { return m_lock || pm::areas::Any(m_areas); }   // Real is wanted
    // something is locked and the gate is open, or an area is left alone: the next Compose changes pixels
    bool Composing() const { return !m_boxes.empty() || Locking(); }
    const Stats& Stat() const { return m_stats; }
    const hud::Lock* Rule() const { return m_lock.get(); }
    const hud::AutoGate& Gate() const { return m_gate; }

    // real frame B (cur) of the pair A (prev) -> B; w, h: the luma size (4:2:0: chroma (w + 1) / 2 x (h + 1) / 2)
    template <class T, class Par = hud::Lock::Serial>
    void Real(const Planes<T>& cur, const Planes<T>& prev, int w, int h, bool reset, const Par& par = Par())
    {
        if (!On()) return;
        if (w != m_w || h != m_h) { m_w = w; m_h = h; Boxes(); }
        if (!m_lock) return;
        const auto t0 = std::chrono::steady_clock::now();
        const hud::YuvView<T> c = View(cur), p = reset ? c : View(prev);
        m_lock->Update(c, p, w, h, reset, par);
        m_gate.Poll(*m_lock, reset);
        if (!m_boxes.empty()) Merge();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        Stats& s = m_stats;
        ++s.updates; if (reset) ++s.resets;
        s.updateMs = s.updates == 1 ? ms : s.updateMs * 0.95 + ms * 0.05;
        s.state = m_gate.State();
        s.locked = m_lock->LockedPixels(); s.moving = m_lock->MovingPixels();
        s.maxLocked = std::max(s.maxLocked, s.locked);
    }
    // a generated frame of the current pair from A, the pair's older real frame; true when it changed pixels
    template <class T>
    bool Compose(const OutPlanes<T>& gen, const Planes<T>& held)
    {
        if (!Composing()) return false;
        const bool locking = Locking();
        const auto t0 = std::chrono::steady_clock::now();
        if (m_boxes.empty()) m_lock->ComposeYuv(gen.y, gen.u, gen.v, gen.ys, gen.cs, held.y, held.u, held.v, held.ys, held.cs, 1u, 1u, gen.cstep, held.cstep);
        else hud::Lock::ComposeYuv(locking ? m_both : m_boxes, Row(), m_w, m_h, m_chroma, gen.y, gen.u, gen.v, gen.ys, gen.cs, held.y, held.u, held.v, held.ys, held.cs, 1u, 1u, gen.cstep, held.cstep);
        if (!locking) return true;   // the areas alone are none of the lock's numbers
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ++m_stats.composed;
        m_stats.composeMs = m_stats.composed == 1 ? ms : m_stats.composeMs * 0.95 + ms * 0.05;
        return true;
    }

private:
    template <class T> hud::YuvView<T> View(const Planes<T>& p) const
    {
        hud::YuvView<T> v;
        v.y = p.y; v.u = p.u; v.v = p.v; v.ys = p.ys; v.cs = p.cs; v.cstep = p.cstep;
        v.bits = m_bits; v.cx = 1; v.cy = 1; v.limited = m_limited;
        return v;
    }
    bool Locking() const { return m_lock && m_gate.Composing() && !m_lock->Weights().empty(); }
    int Row() const { return m_w + (m_w & 1); }   // the areas' lists reach past an odd picture: its last chroma samples are a corner box's too
    // the areas' own weights at this size, in raster order
    void Boxes()
    {
        m_boxes.clear();
        const uint32_t row = uint32_t(Row()), rows = uint32_t(m_h + (m_h & 1)), w = uint32_t(m_w), h = uint32_t(m_h);
        pm::areas::Cells at{ row, rows, 0, 0 };   // what the boxes touch together
        for (const pm::areas::Area& a : m_areas) if (a.Valid()) {
            const pm::areas::Cells c = pm::areas::Touched(a, w, h);
            at = { std::min(at.x0, c.x0), std::min(at.y0, c.y0), std::max(at.x1, c.x1 == w ? row : c.x1), std::max(at.y1, c.y1 == h ? rows : c.y1) };
        }
        const float feather = pm::areas::Feather(h);
        for (uint32_t y = at.y0; y < at.y1; ++y)
            for (uint32_t x = at.x0; x < at.x1; ++x)
                if (const float k = pm::areas::Weight(float(x) + 0.5f, float(y) + 0.5f, w, h, feather, m_areas); k > 0.f) m_boxes.push_back({ y * row + x, k });
    }
    // the lock's weights and the areas', the larger one where both have the pixel
    void Merge()
    {
        m_both.clear();
        const uint32_t w = uint32_t(m_w), row = uint32_t(Row());
        auto b = m_boxes.begin();
        for (hud::Lock::Entry e : m_lock->Weights()) {
            e.index = e.index / w * row + e.index % w;
            for (; b != m_boxes.end() && b->index < e.index; ++b) m_both.push_back(*b);
            if (b != m_boxes.end() && b->index == e.index) { e.weight = std::max(e.weight, b->weight); ++b; }
            m_both.push_back(e);
        }
        m_both.insert(m_both.end(), b, m_boxes.end());
    }
    int m_mode = hud::kOff;
    unsigned m_bits = 8;
    bool m_limited = true;
    std::unique_ptr<hud::Lock> m_lock;
    hud::AutoGate m_gate{ hud::kOff };
    pm::areas::List m_areas{};
    int m_w = 0, m_h = 0;                              // the size the areas' weights are for
    std::vector<hud::Lock::Entry> m_boxes, m_both;     // the areas' weights; with the lock's
    std::vector<float> m_chroma;
    Stats m_stats;
};

// 16-bit planes packed row by row (luma w x h, chroma cw x ch), as the portable engine and pmml hold them
inline Planes<uint16_t> Packed(const uint16_t* y, const uint16_t* u, const uint16_t* v, int w, int cw)
{
    Planes<uint16_t> p; p.y = y; p.u = u; p.v = v; p.ys = size_t(w); p.cs = size_t(cw); return p;
}
inline OutPlanes<uint16_t> PackedOut(uint16_t* y, uint16_t* u, uint16_t* v, int w, int cw)
{
    OutPlanes<uint16_t> p; p.y = y; p.u = u; p.v = v; p.ys = size_t(w); p.cs = size_t(cw); return p;
}
// high-aligned 16-bit words ('x420' / 'xf20' / P010: `shift` low bits are zero): composed samples back on that grid
inline void QuantizeHigh(uint16_t* row0, size_t stride, int w, int h, unsigned shift)
{
    if (!shift) return;
    const uint32_t half = 1u << (shift - 1), mask = ~((1u << shift) - 1u), top = 0xFFFFu & mask;
    for (int y = 0; y < h; ++y) {
        uint16_t* r = row0 + size_t(y) * stride;
        for (int x = 0; x < w; ++x) r[x] = uint16_t(std::min<uint32_t>(top, (uint32_t(r[x]) + half) & mask));
    }
}

} // namespace pmvs::hudlock
