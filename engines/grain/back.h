// engines/grain/back.h: film grain put back by the engines beside the Windows core: what each film picture lost, found by its time, and the grain laid over a finished picture's luma
// in normal memory. Which grain: logic/picture/grain_back.h; the rule for a sample: grain_lay.h, which the Vulkan engine's shader reads too (engine/shaders/grain_back_luma.hlsl).
// A made picture gets the grain of the film picture nearest in time, so real and made ones look alike. The picture is the film's own kind of light, so its codes are those the grain
// was measured in. No device, no store. Contract: tests/contract/grain_back.cpp, grain_stage.cpp.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>
#include "../../base/clock.h"
#include "../../base/rows.h"
#include "../../logic/picture/grain_back.h"
#include "../../logic/picture/grain_plan.h"   // Storage, Shown

namespace pm::grain {

inline constexpr int64_t kNoTime = INT64_MIN;   // of a picture whose time nobody said: it gets nothing back, for its pattern would be another each time
// the time of a picture its player dates in microseconds: 100 ns, as the Windows core has them, so a film has one pattern in every engine
inline constexpr int64_t TimeOf(int64_t us) { constexpr int64_t k100ns = 10; return us * k100ns; }
// the time of a picture made at phase t between two
inline int64_t TimeBetween(int64_t a, int64_t b, double t) { return a == kNoTime || b == kNoTime ? kNoTime : a + std::llround(t * double(b - a)); }

// what one film picture lost, but for how much of it went, which its count says
struct Lost {
    double sD[kBands] = {}, step = 1; Back back;   // sD: what the merge took it out with
    Back with(const ShareWords& s) const { Back b = back; Amounts(sD, s, step, b.amount); return b; }
};

// a stream's film pictures in the order they came, and what is known of each (T)
template <class T> class Films {
public:
    struct Film { int64_t at = kNoTime; T is{}; };
    T& came(int64_t at) { Film& f = films_[count_++ % kKept]; f = { at, {} }; return f.is; }
    Film* of(int64_t at) { for (size_t back = 0; back < has(); ++back) if (Film& f = newest(back); at != kNoTime && f.at == at) return &f; return nullptr; }
    // whose grain a picture shown at that time has: the film picture of that very time, else the nearer of the two that came one after the other around it. None: null
    Film* nearest(int64_t shown)
    {
        if (Film* own = of(shown)) return own;
        for (size_t back = 1; back < has() && shown != kNoTime; ++back) { Film &before = newest(back), &after = newest(back - 1);
            if (before.at != kNoTime && before.at < shown && shown < after.at) return FilmOf(before.at, after.at, shown) == before.at ? &before : &after; }
        return nullptr;
    }
    template <class F> void each(F&& f) { for (size_t back = 0; back < has(); ++back) f(newest(back).is); }
private:
    static constexpr size_t kKept = 64;   // only a bound, as the core's (engine/src/stages/grain.h kTook): more than are ever between a picture's coming and its showing
    size_t has() const { return std::min(count_, kKept); }
    Film& newest(size_t back) { return films_[(count_ - 1 - back) % kKept]; }
    std::array<Film, kKept> films_{}; size_t count_ = 0;
};

struct LumaConsts { LayConsts lay; uint32_t pitch, bytes, shift, top; float toCode, fromCode; };   // cbuffer GL (grain_back_luma.hlsl); pitch: 32-bit words a row
inline LumaConsts MakeLumaConsts(const Back& b, const Grid& g, int64_t film, uint32_t w, uint32_t h, const Storage& st, size_t pitch)
{
    return { MakeLayConsts(b, g, film, b.light, uint32_t(std::lround(lay::RANGE / st.toCode)), w, h), uint32_t(pitch / sizeof(uint32_t)), SampleBytes(st), st.shift, st.top, st.toCode, st.fromCode };
}

// the pattern of a row (grain_lay.h Pattern); within a cell it is a piece of the tile as it lies there
inline void PatternRow(const LayConsts& c, const float* tile, int y, float* to)
{
    const int w = int(c.w), cell = int(c.cell), over = int(c.over), cy = y / cell, qy = y - cy * cell; const auto one = [&](int x) { to[x] = lay::Pattern(tile, cell, over, c.seed, x, y); };
    if (qy < over) { for (int x = 0; x < w; ++x) one(x); return; }
    for (int cx = 0, x = 0; x < w; ++cx) { const int from = x, end = std::min(from + cell, w); for (; x < std::min(from + over, end); ++x) one(x);
        if (x < end) std::copy_n(tile + lay::Place(cell, over, c.seed, cx, cy, x - from, qy), end - x, to + x);
        x = end; }
}

// Lays it in normal memory, rows over threads. One thread calls it
class Layer {
public:
    explicit Layer(int threads) : crew_(RowCrew::Of(threads)) {}
    void lay(Shown luma, uint32_t w, uint32_t h, const Storage& st, const Back& back, int64_t film)
    {
        if (!back.any() || !w || !h) return;
        if (const Grid g = GridOf(back, w, h); tile_.empty() || !(g == grid_)) { grid_ = g; tile_ = GrainTile(g); }
        const LumaConsts c = MakeLumaConsts(back, grid_, film, w, h, st, luma.pitch);
        by_.resize(size_t(c.top) + 1); for (uint32_t v = 0; v <= c.top; ++v) by_[v] = lay::Deviation(c.lay.amount, float(v) * c.toCode);
        constexpr int kLeast = 16;   // rows: fewer are not worth a thread's while
        (*crew_)(int(h), kLeast, [&](int from, int to) { if (c.bytes == sizeof(uint16_t)) rows<uint16_t>(c, luma, from, to); else rows<uint8_t>(c, luma, from, to); });
    }
private:
    template <class S> void rows(const LumaConsts& c, Shown luma, int from, int to) const
    {
        std::vector<float> g(c.lay.w);
        for (int y = from; y < to; ++y) { PatternRow(c.lay, tile_.data(), y, g.data()); S* p = reinterpret_cast<S*>(static_cast<uint8_t*>(luma.data) + size_t(y) * luma.pitch);
            for (uint32_t x = 0; x < c.lay.w; ++x) { const uint32_t v = std::min(uint32_t(p[x]) >> c.shift, c.top); if (const float a = by_[v]; a > 0) p[x] = S(p[x] + ((lay::Laid(v, a * g[x], c.fromCode, c.top) - v) << c.shift)); } }
    }
    std::shared_ptr<RowCrew> crew_; Grid grid_; std::vector<float> tile_, by_;   // by_: the deviation at each code
};

// ... as a stream has it whose finished pictures lie in normal memory: told of each film picture the engine gets, and handed each finished one with its time
class LaysBack {
public:
    LaysBack(int threads, std::function<void(double)> took) : layer_(threads), took_(std::move(took)) {}   // took: what a picture took, ms
    void film(int64_t at, const Back& back) { films_.came(at) = back; }
    void over(Shown luma, uint32_t w, uint32_t h, const Storage& st, int64_t shown)
    {
        const auto* f = films_.nearest(shown); if (!f || !f->is.any()) return;
        const double from = pm::MonoMs(); layer_.lay(luma, w, h, st, f->is, f->at); if (took_) took_(pm::MonoMs() - from);
    }
private:
    Films<Back> films_; Layer layer_; std::function<void(double)> took_;
};

}  // namespace pm::grain
