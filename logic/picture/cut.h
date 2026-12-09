// logic/picture/cut.h: is this pair of real frames a scene cut, so that the nearer real frame is held instead of a generated one?
// One row of limits per engine that measures the pair, one order of rules (Decide). Pure: no GPU type, no state, no allocation.
// Contract: tests/contract/cut.cpp.
#pragma once
#include <algorithm>

namespace pm::cut {
// What an engine measured on the pair. Shares are 0..1 of the picture's blocks, change is the mean difference at zero motion (0..255).
struct Facts {
    bool blockRule = false;                    // PushFPS's rule: motion leaves most blocks unexplained, in either direction
    float agreement = 0;                       // blocks whose forward and backward motion cancel
    float moving = 0;                          // blocks moving at least 1 px
    float change = 0;
    float unexplainedF = 0, unexplainedB = 0;  // blocks motion does not explain, per direction
};

struct Limits { float vetoAgreement, vetoMoving, maxAgreement, minChange, minUnexplained; };

// The portable engine (Vulkan block matcher or NVIDIA optical flow). Measured on 20 junctions and 300 motion pairs of public clips
// (rippling water, a fast pan, zooms, CG): agreement <= 0.014 at every junction, >= 0.818 on every motion pair. Then on the CC-BY
// film set (Tears of Steel, Sintel: 279 labelled cuts, 900 negative windows):
//  vetoAgreement   the block rule fired on 45 of 57 rippling-water pairs that motion does explain; no labelled cut agreed above 0.28
//  vetoMoving      0 = not asked: 33 of Big Buck Bunny's calm negatives were cut by the block rule while few blocks moved
//  maxAgreement    the missed cuts all had agreement <= 0.045 with a large change
//  minUnexplained  0 = not asked: those same-palette cuts left under 10 % of the blocks unexplained
inline constexpr Limits kPortable = { .vetoAgreement = 0.50f, .vetoMoving = 0.0f, .maxAgreement = 0.15f, .minChange = 8.0f, .minUnexplained = 0.0f };

enum Verdict { kNone, kBlockRule, kDisagree };   // 0, 1, 2: callers count them by value

// The order: the block rule unless the two motion fields agree; then fields that disagree on a changed picture.
constexpr Verdict Decide(const Limits& l, const Facts& f) {
    const bool coherent = f.agreement >= l.vetoAgreement && f.moving >= l.vetoMoving;
    if (f.blockRule && !coherent) return kBlockRule;
    if (f.agreement < l.maxAgreement && f.change > l.minChange && std::max(f.unexplainedF, f.unexplainedB) >= l.minUnexplained) return kDisagree;
    return kNone;
}
}  // namespace pm::cut
