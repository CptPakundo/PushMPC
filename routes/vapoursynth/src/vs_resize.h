// vs_resize.h: a picture made as large as the clip was declared, on the processor: where the anime upscaler gave way (ml_vs.cpp), and where the engine does not answer (vs_film.h).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
#include "VapourSynth4.h"
#include "../../../base/rows.h"

namespace pmvs {

// a plane resized with a separable bicubic (Catmull-Rom), 16-bit samples in and out, clamped to maxV. leftSited: the
// 4:2:0 chroma of MPEG-2 / H.264 / HEVC (horizontally co-sited with the left luma sample, vertically centred), else
// centre-aligned (luma). rows: the intermediate buffer, reused across calls; crew: whose threads do it
inline void Resize16(const uint16_t* src, ptrdiff_t sstride, int sw, int sh, uint16_t* dst, int dw, int dh, bool leftSited, int maxV, std::vector<float>& rows, pm::RowCrew& crew)
{
    struct Tap { int i[4]; float w[4]; };
    auto taps = [](int sn, int dn, bool left) {
        std::vector<Tap> t(static_cast<size_t>(dn));
        for (int x = 0; x < dn; ++x) {
            const double f = left ? ((2.0 * x + 0.5) * sn / dn - 0.5) / 2.0 : (x + 0.5) * sn / dn - 0.5;
            const int b = int(std::floor(f));
            const double u = f - b;
            const double w[4] = {((-0.5 * u + 1.0) * u - 0.5) * u, (1.5 * u - 2.5) * u * u + 1.0, ((-1.5 * u + 2.0) * u + 0.5) * u, (0.5 * u - 0.5) * u * u};
            for (int k = 0; k < 4; ++k) { t[size_t(x)].i[k] = std::clamp(b - 1 + k, 0, sn - 1); t[size_t(x)].w[k] = float(w[k]); }
        }
        return t;
    };
    const std::vector<Tap> tx = taps(sw, dw, leftSited), ty = taps(sh, dh, false);
    if (rows.size() < size_t(sh) * dw) rows.resize(size_t(sh) * dw);
    float* const R = rows.data();
    constexpr int kLeast = 262144; const int least = std::max(1, kLeast / dw);   // fewer samples than kLeast are not worth a share
    crew(sh, least, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const uint16_t* r = src + y * sstride;
            float* o = R + size_t(y) * dw;
            for (int x = 0; x < dw; ++x) { const Tap& t = tx[size_t(x)]; o[x] = t.w[0] * r[t.i[0]] + t.w[1] * r[t.i[1]] + t.w[2] * r[t.i[2]] + t.w[3] * r[t.i[3]]; }
        }
    });
    crew(dh, least, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const Tap& t = ty[size_t(y)];
            const float* r0 = R + size_t(t.i[0]) * dw; const float* r1 = R + size_t(t.i[1]) * dw;
            const float* r2 = R + size_t(t.i[2]) * dw; const float* r3 = R + size_t(t.i[3]) * dw;
            uint16_t* o = dst + size_t(y) * dw;
            for (int x = 0; x < dw; ++x) {
                const float v = t.w[0] * r0[x] + t.w[1] * r1[x] + t.w[2] * r2[x] + t.w[3] * r3[x];
                o[x] = uint16_t(std::clamp(int(std::lround(v)), 0, maxV));
            }
        }
    });
}

// a copy of source picture src with its properties, in vi's size and bits (YUV 4:2:0, as every clip here). Null: no memory
inline VSFrame* AsLarge(const VSFrame* src, const VSVideoInfo& vi, VSCore* core, const VSAPI* a)
{
    const int from = a->getVideoFrameFormat(src)->bitsPerSample, to = vi.format.bitsPerSample;
    if (from == to && a->getFrameWidth(src, 0) == vi.width && a->getFrameHeight(src, 0) == vi.height) return a->copyFrame(src, core);
    VSFrame* const out = a->newVideoFrame(&vi.format, vi.width, vi.height, src, core); if (!out) return nullptr;
    std::vector<uint16_t> in, large; std::vector<float> rows; const auto crew = pm::RowCrew::Of(0);
    for (int p = 0; p < vi.format.numPlanes; ++p) {
        const int w = a->getFrameWidth(src, p), h = a->getFrameHeight(src, p), ow = a->getFrameWidth(out, p), oh = a->getFrameHeight(out, p);
        in.resize(size_t(w) * size_t(h)); large.resize(size_t(ow) * size_t(oh));
        for (int y = 0; y < h; ++y) {
            const uint8_t* const row = a->getReadPtr(src, p) + y * a->getStride(src, p); uint16_t* const o = &in[size_t(y) * size_t(w)];
            for (int x = 0; x < w; ++x) { const int v = from > 8 ? reinterpret_cast<const uint16_t*>(row)[x] : row[x]; o[x] = uint16_t(to >= from ? v << (to - from) : std::min((v + (1 << (from - to - 1))) >> (from - to), (1 << to) - 1)); }
        }
        if (ow == w && oh == h) large.swap(in); else Resize16(in.data(), w, w, h, large.data(), ow, oh, p > 0, (1 << to) - 1, rows, *crew);
        for (int y = 0; y < oh; ++y) {
            uint8_t* const row = a->getWritePtr(out, p) + y * a->getStride(out, p); const uint16_t* const o = &large[size_t(y) * size_t(ow)];
            if (to > 8) std::copy_n(o, ow, reinterpret_cast<uint16_t*>(row)); else for (int x = 0; x < ow; ++x) row[x] = uint8_t(o[x]);
        }
    }
    return out;
}

} // namespace pmvs
