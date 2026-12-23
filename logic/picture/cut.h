// logic/picture/cut.h: is this pair of real frames a scene cut, so that the nearer real frame is held instead of a generated one?
// One limit row per engine that measures the pair. Pure: no GPU type, no state, no allocation. Contract: tests/contract/cut.cpp.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace pm::cut {
struct Limits { float vetoAgreement, maxAgreement, minChange; };

// The portable engine. 20 junctions and 300 motion pairs of public clips (rippling water, a fast pan, zooms, CG): the forward and backward
// motion of <= 0.014 of the blocks agreed at every junction, of >= 0.818 on every motion pair; the veto: the block rule alone fired on 45 of
// 57 rippling-water pairs. CC-BY film set (279 labelled cuts, 900 other windows): no cut above 0.28, the missed ones <= 0.045.
// Not asked, each measured there: how many blocks move (33 calm pairs were cut while few did) and how many motion leaves unexplained
// (under 10 % at cuts between shots of one palette).
inline constexpr Limits kPortable = { .vetoAgreement = 0.50f, .maxAgreement = 0.15f, .minChange = 8.0f };

enum Verdict { kNone, kBlockRule, kDisagree };   // 0, 1, 2: callers count them by value

// blockRule: PushFPS's rule (motion leaves most blocks unexplained, in either direction), vetoed when the two motion fields agree; then
// fields that disagree on a changed picture. agreement: share of blocks, not a number = not measured (no veto, no cut); change: 0..255.
constexpr Verdict Decide(const Limits& l, bool blockRule, float agreement, float change) {
    if (blockRule && !(agreement >= l.vetoAgreement)) return kBlockRule;
    return agreement < l.maxAgreement && change > l.minChange ? kDisagree : kNone;
}

// The learned engines, which know no motion before the verdict: the mean luma difference of 1/8-size pictures above this share of full
// scale (a pan of a textured picture stays below it). Planes of w x h words, no padding.
inline constexpr double kLearnedMaxChange = 0.12;
inline bool SmallPictureCut(const uint16_t* a, const uint16_t* b, int width, int height, int bits) {
    const int f = 8, w = width / f, h = height / f;
    if (w < 4 || h < 4) return false;
    double sum = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            double sa = 0, sb = 0;
            for (int dy = 0; dy < f; dy += 2)
                for (int dx = 0; dx < f; dx += 2) { const size_t i = size_t(y * f + dy) * width + x * f + dx; sa += a[i]; sb += b[i]; }
            sum += std::fabs(sa - sb) / 16.0;
        }
    return sum / (double(w) * h) / double((1 << bits) - 1) > kLearnedMaxChange;
}
}  // namespace pm::cut
