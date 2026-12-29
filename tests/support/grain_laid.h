// tests/support/grain_laid.h: grain put back, looked at by itself: a finished picture less the same one without it is what was laid there. How strong it is, that it moves no light, how alike
// its samples are, and whether two pictures have one pattern. Luma as it is stored, rows without a gap.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
#include "../../logic/picture/grain_plan.h"   // Storage

namespace grain_laid {

struct Laid {
    int w = 0, h = 0; std::vector<float> codes;   // 10-bit codes
    Laid() = default;
    Laid(const uint8_t* with, const uint8_t* without, int W, int H, const pm::grain::Storage& st) : w(W), h(H), codes(size_t(W) * H)
    {
        const size_t bytes = pm::grain::SampleBytes(st); const auto at = [&](const uint8_t* p, size_t k) { uint16_t v = 0; std::memcpy(&v, p + k * bytes, bytes); return float(v >> st.shift) * st.toCode; };
        for (size_t k = 0; k < codes.size(); ++k) codes[k] = at(with, k) - at(without, k);
    }
    bool none() const { for (float v : codes) if (v != 0) return false; return true; }
    double mean() const { double s = 0; for (float v : codes) s += v; return s / double(codes.size()); }
    double spread() const { const double m = mean(); double s = 0; for (float v : codes) s += (v - m) * (v - m); return std::sqrt(s / double(codes.size())); }
    double alike(int dy, int dx) const { double s = 0, all = 0; for (int y = 0; y + dy < h; ++y) for (int x = 0; x + dx < w; ++x) { const double v = codes[size_t(y) * w + x]; s += v * codes[size_t(y + dy) * w + x + dx]; all += v * v; } return all > 0 ? s / all : 0; }
};
// 1: one pattern; 0: two that have nothing to do with each other
inline double Pattern(const Laid& a, const Laid& b)
{
    double ab = 0, aa = 0, bb = 0; for (size_t k = 0; k < a.codes.size() && k < b.codes.size(); ++k) { ab += double(a.codes[k]) * b.codes[k]; aa += double(a.codes[k]) * a.codes[k]; bb += double(b.codes[k]) * b.codes[k]; }
    return aa > 0 && bb > 0 ? ab / std::sqrt(aa * bb) : 0;
}

}  // namespace grain_laid
