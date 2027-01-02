// logic/picture/cut.h: is this pair of real frames a scene cut, so that the nearer real frame is held instead of a generated one?
// One limit row per engine that measures the pair. Pure: no GPU type, no state, no allocation. Contract: tests/contract/cut.cpp.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace pm::cut {
struct Limits { float vetoAgreement, maxAgreement, minChange; };

// The portable engine. 20 junctions and 300 motion pairs of public clips (rippling water, a fast pan, zooms, CG): the forward and backward
// motion of <= 0.014 of the blocks agreed at every junction, of >= 0.818 on every motion pair; the veto: the block rule alone fired on 45 of
// 57 rippling-water pairs. CC-BY film set (279 labelled cuts, 900 other windows): no cut above 0.28, the missed ones <= 0.045.
// Not asked, each measured there: how many blocks move (33 calm pairs were cut while few did) and how many motion leaves unexplained
// (under 10 % at cuts between shots of one palette).
// The processor's engine, on its own fields (7 public 720p clips, 42 junctions, 288 motion pairs at 1, 2 and 4 pictures apart, both qualities): the same row fits. Agreement <= 0.021 at
// every junction, >= 0.256 on motion; the block rule alone held 19 (balanced) and 30 (fast) of the motion pairs, most of them water, and 12 and 18 of the 42 junctions.
inline constexpr Limits kPortable = { .vetoAgreement = 0.50f, .maxAgreement = 0.15f, .minChange = 8.0f };

enum Verdict { kNone, kBlockRule, kDisagree };   // 0, 1, 2: callers count them by value

// blockRule: PushFPS's rule (motion leaves most blocks unexplained, in either direction), vetoed when the two motion fields agree; then
// fields that disagree on a changed picture. agreement: share of blocks, not a number = not measured (no veto, no cut); change: 0..255.
constexpr Verdict Decide(const Limits& l, bool blockRule, float agreement, float change) {
    if (blockRule && !(agreement >= l.vetoAgreement)) return kBlockRule;
    return agreement < l.maxAgreement && change > l.minChange ? kDisagree : kNone;
}

// ---- A pair seen small, for an engine that knows no motion before the verdict (the learned ones, Apple's) and for NVIDIA's guard on Linux
// (engines/nvidia-linux/nvl_cutguard.h, which adds rules of its own): single samples of the light at 64 x 36 places, 0..255 at full range.
inline constexpr int kGridX = 64, kGridY = 36, kGridN = kGridX * kGridY;
using Grid = std::array<uint8_t, kGridN>;
inline uint32_t GuardLuma(uint32_t code, int bits, bool full) {   // from a source's code: limited range is expanded, as the light of R'G'B' in the GPU's pair test
    float v = float(code) / float(1u << (bits - 8));
    if (!full) v = (v - 16.f) * (255.f / 219.f);
    v += 0.5f;
    return v <= 0.f ? 0u : v >= 255.f ? 255u : uint32_t(v);
}
template <class Luma> Grid GridOf(Luma&& luma, int x0, int y0, int x1, int y1) {   // luma(x, y): GuardLuma's
    Grid g;
    for (int i = 0; i < kGridN; ++i)
        g[size_t(i)] = uint8_t(luma(x0 + int(((int64_t(i % kGridX) * 2 + 1) * (x1 - x0)) / (2 * kGridX)), y0 + int(((int64_t(i / kGridX) * 2 + 1) * (y1 - y0)) / (2 * kGridY))));
    return g;
}

// sad: the mean change, 0..1; histogram, histogram16: half the distance of the histograms, 256 and 16 steps; histogramN16: 16 steps of each picture's own span; mrSad: the
// change without that of the mean light; mrSadN: that against the pictures' contrast (sig: the light's deviation, 0..1); mean: 0..255
struct Measures { float sad = 0, histogram = 0, histogram16 = 0, histogramN16 = 0, mrSad = 0, mrSadN = 0, meanA = 0, meanB = 0, sigA = 0, sigB = 0; };
inline Measures Measure(const Grid& a, const Grid& b, int count = kGridN) {   // of their first `count` samples
    Measures m;
    std::array<int, 256> ha{}, hb{};
    uint64_t sad = 0, sa = 0, sb = 0, qa = 0, qb = 0;
    for (int i = 0; i < count; ++i) {
        const int x = a[size_t(i)], y = b[size_t(i)];
        ++ha[size_t(x)]; ++hb[size_t(y)];
        sad += uint64_t(std::abs(x - y)); sa += uint64_t(x); sb += uint64_t(y); qa += uint64_t(x * x); qb += uint64_t(y * y);
    }
    int l1 = 0, l16 = 0;
    for (int k = 0; k < 256; ++k) l1 += std::abs(ha[size_t(k)] - hb[size_t(k)]);
    for (int k = 0; k < 16; ++k) {
        int p16 = 0, c16 = 0;
        for (int j = 0; j < 16; ++j) { p16 += ha[size_t(k * 16 + j)]; c16 += hb[size_t(k * 16 + j)]; }
        l16 += std::abs(p16 - c16);
    }
    const float n = float(count);
    m.sad = float(sad) / (255.f * n);
    m.histogram = float(l1) / (2.f * n);
    m.histogram16 = float(l16) / (2.f * n);
    const float meanA = float(sa) / n, meanB = float(sb) / n;
    const float sigA = std::sqrt(std::max(0.f, float(qa) / n - meanA * meanA)), sigB = std::sqrt(std::max(0.f, float(qb) / n - meanB * meanB));
    auto range = [&](const std::array<int, 256>& h, float& lo, float& hi) {
        const int loCount = count / 50, hiCount = count - count / 50;
        int acc = 0; bool lf = false, hf = false; lo = 0; hi = 255;
        for (int k = 0; k < 256; ++k) {
            acc += h[size_t(k)];
            if (!lf && acc > loCount) { lo = float(k); lf = true; }
            if (!hf && acc >= hiCount) { hi = float(k); hf = true; }
        }
    };
    float loA, hiA, loB, hiB; range(ha, loA, hiA); range(hb, loB, hiB);
    const float shift = meanB - meanA, spanA = std::max(hiA - loA, 8.f), spanB = std::max(hiB - loB, 8.f);
    uint64_t centred = 0;
    std::array<int, 16> na{}, nb{};
    for (int i = 0; i < count; ++i) {
        const float x = float(a[size_t(i)]), y = float(b[size_t(i)]);
        centred += uint64_t(std::fabs(y - x - shift) * 16.f + 0.5f);
        ++na[size_t(std::clamp((x - loA) * 16.f / spanA, 0.f, 15.f))];
        ++nb[size_t(std::clamp((y - loB) * 16.f / spanB, 0.f, 15.f))];
    }
    int ln = 0;
    for (int k = 0; k < 16; ++k) ln += std::abs(na[size_t(k)] - nb[size_t(k)]);
    m.histogramN16 = float(ln) / (2.f * n);
    m.mrSad = float(centred) / (16.f * 255.f * n);
    m.mrSadN = m.mrSad / std::max(0.02f, 0.5f * (sigA + sigB) / 255.f);
    m.meanA = meanA; m.meanB = meanB; m.sigA = sigA / 255.f; m.sigB = sigB / 255.f;
    return m;
}
// the same without black bars, which would thin out every measure: the edge rows and columns black in both pictures, where they lie alike on both sides and
// leave more than half. A small thing on black is no picture between bars
inline Measures MeasurePicture(const Grid& a, const Grid& b) {
    constexpr int kBlack = 8;   // of 255: a bar with a compressed film's noise
    const auto black = [&](int from, int step, int n) { for (int i = 0; i < n; ++i) if (std::max(a[size_t(from + i * step)], b[size_t(from + i * step)]) > kBlack) return false; return true; };
    const auto bars = [](int n, auto&& is) { int lo = 0, hi = 0; while (lo < n && is(lo)) ++lo; while (hi < n - lo && is(n - 1 - hi)) ++hi; return std::abs(lo - hi) > 2 || lo + hi >= n / 2 ? std::array{ 0, n } : std::array{ lo, n - hi }; };
    const auto [y0, y1] = bars(kGridY, [&](int y) { return black(y * kGridX, 1, kGridX); });
    const auto [x0, x1] = bars(kGridX, [&](int x) { return black(x, kGridX, kGridY); });
    Grid c{}, d{}; int n = 0;
    for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x, ++n) { const size_t i = size_t(y * kGridX + x); c[size_t(n)] = a[i]; d[size_t(n)] = b[i]; }
    return Measure(c, d, n);
}

// Without motion: the picture changed; what is left of the change without its light and contrast is as large as between two shots, not as in a movement; the histogram
// moved; and not nearly all of it went one way, which is a light, not another shot ("the guard never cuts on brightness alone while something moves"). Or one of the two is a
// plain card, black or white. Measured on the scene guard's traces of 73 stretches (41 of them chose the limits by a rule written before; cuts and lights judged by eye), against
// the mean change over 12 % alone, which was here before: cuts held 5071 -> 5528 of 7595, pairs that are none 288 -> 137, lights 172 -> 47, pairs nobody
// ever named a cut 4062 -> 662. It is no better than that: a bright shot after a dark one looks like a light
struct SmallLimits { float minChange, minUnlike, minHistogram, maxOneWay, plain; };
inline constexpr SmallLimits kSmall = { .minChange = 0.07f, .minUnlike = 0.9f, .minHistogram = 0.1f, .maxOneWay = 0.97f, .plain = 0.008f };
inline bool Decide(const SmallLimits& l, const Measures& m) {
    if (m.sad < l.minChange) return false;
    if (std::min(m.sigA, m.sigB) < l.plain) return std::max(m.sigA, m.sigB) >= l.plain;
    return m.mrSadN >= l.minUnlike && m.histogram16 >= l.minHistogram && std::fabs(m.meanB - m.meanA) <= l.maxOneWay * m.sad * 255.f;
}
inline bool SmallPictureCut(const Grid& a, const Grid& b) { return Decide(kSmall, MeasurePicture(a, b)); }
inline bool SmallPictureCut(const uint16_t* a, const uint16_t* b, int width, int height, int bits, bool full) {   // planes of width x height words, no padding
    const auto of = [&](const uint16_t* p) { return GridOf([&](int x, int y) { return GuardLuma(p[size_t(y) * size_t(width) + size_t(x)], bits, full); }, 0, 0, width, height); };
    return SmallPictureCut(of(a), of(b));
}
}  // namespace pm::cut
