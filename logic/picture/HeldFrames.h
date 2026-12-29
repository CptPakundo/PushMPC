// PushMPC: held-frame re-timing for frame generation on the pushcore route (filter / MPC-HC, MPC-BE). Pure C++, no
// GPU: pushmpc/tests/held_frames_test.cpp checks it on CI.
//
// Low-budget animation is drawn "on twos" or "on threes": a 24 fps file shows each drawing for 2 or 3 frames. Frame
// generation between each pair of source frames then moves the picture in one step and holds it in the next, so the
// motion pulses at any multiplier. Here a source frame that repeats the one before it (a held frame, found by the GPU
// difference in PushCoreHeld.h) is not given to the graph: the next distinct frame is, and the graph's frames between
// the two distinct frames are spread over the whole held span (EnhanceGraph::process takes the pair's own timestamps,
// so its in-between frames fall between the two distinct frames, and a per-call multiplier, previewMultiplier).
//
// The output grid stays the one of plain playback: with k outputs per source frame (the multiplier the renderer sees),
// a span of g source frames between two distinct frames gets M generated slots, M the largest divisor of g x k that
// the graph can make in one pair (its built multiplier). Every output then falls on the 1/k grid; when M < g x k the
// renderer shows each output for g x k / M grid steps (an even cadence, a lower rate in that span). The graph is built
// with the multiplier that makes the best M possible for g = 1..3 (BuildMultiplier), so more held frames never need a
// rebuild.
//
// Lookahead: a run of up to `lookahead` held frames (3: twos, threes and fours; TV anime holds slow motion for four
// frames about as often as for three) waits for the next distinct frame. A longer
// run is a still picture (a pause, a held shot): its frames go to the graph as they are (an unchanged picture, plain
// frame generation), and only its last interval moves to the next distinct frame - the one rule of every route (Next;
// HeldPlacement.h places it by output index). The extra wait is latency only, never a timestamp change: the outputs keep their
// true times (A/V sync unchanged); the caller lets the source run further ahead (pushcore's pending queue) to absorb it.
//
// A frame that repeats except for a small region (a mouth, a blinking light, a subtitle that appears) is a distinct
// frame: IsHeld() asks for nearly no changed cell anywhere. So partial changes keep plain frame generation, as before.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include "HeldParams.h"   // kHeld and the named numbers (with <cstdint>)
#include <deque>
#include <map>
#include <vector>

namespace pushmpc::held {

// What the GPU difference pass returns for one frame against the frame before it (PushCoreHeld.h). A cell is a block
// of f x f luma pixels (f by the source width, ~480 cells across); its value is the absolute difference of the two
// frames' cell means, in 1/16 of an 8-bit code value.
struct DiffStats {
    uint32_t cells = 0;          // cells compared
    uint32_t maxQ = 0;           // largest cell difference (1/16 code)
    uint32_t over[4] = {};       // cells above 2, 4, 8, 16 codes
    uint64_t sumQ = 0;           // sum of the cell differences (1/16 code)
    uint64_t sumMean = 0;        // sum of the current frame's cell means (1/16 code): its picture mean (the flash test)
    uint32_t blocks = 0;         // P40: full 8 x 8-cell groups compared
    uint32_t blocksMoved = 0;    // P40: of them, where the local gain / offset fit leaves > 4 codes rms (structure moved)
    bool valid = false;
    double meanCodes() const { return cells ? double(sumQ) / 16.0 / double(cells) : 0.0; }
    double meanLuma() const { return cells ? double(sumMean) / 16.0 / double(cells) : 0.0; }
    double share8() const { return cells ? double(over[2]) / double(cells) : 0.0; }   // cells changed by > 8 codes
    // P40: share of the full groups whose structure moved (brightness removed per group); NaN: none compared
    double movedShare() const { return blocks ? double(blocksMoved) / double(blocks) : std::nan(""); }
};
inline constexpr uint32_t kOverCodes[4] = { 2, 4, 8, 16 };

// Held = the same drawing. Grain, dither and compression noise move a cell mean by a code or two at most (the noise of
// a cell mean falls with its size, as the change a moving line makes does), while a line of the drawing that moves by
// one pixel shifts every cell it crosses by ~150 / f codes (37 at 1080p, 19 at 4K). So a frame is held when
//  - at most kMaxOver8 cells, or 1 in 20000 (a 10x10-pixel spot at 1080p), changed by more than 8 codes, and
//  - the mean change stays below kMaxMean codes (a fade or flicker of the whole picture is a change).
// Calibrated on TV anime and films, and checked on CI (held_test, a synthetic clip on WARP).
inline constexpr uint32_t kMaxOver8 = 3;
inline constexpr double kMaxMean = 3.0;
// tolerant: small parts may change (a mouth, a blink: up to kSmallShare of the cells), for where the per-region span
// stream does not run (the whole frame then waits for the body's next drawing; the small part's change is spread over
// the span). On TV anime this doubles the re-timed frames (Pokémon 21 -> 45 %), live action 2 -> 7 % (near-still shots).
inline constexpr double kSmallShare = 0.003;
inline bool IsHeld(const DiffStats& d, bool tolerant = false)
{
    if (!d.valid || d.cells == 0) return false;
    const uint32_t limit = tolerant ? std::max<uint32_t>(kMaxOver8, uint32_t(d.cells * kSmallShare)) : std::max<uint32_t>(kMaxOver8, d.cells / 20000);
    return d.over[2] <= limit && d.meanCodes() < kMaxMean;
}

// Round 16: a repeated frame that the strict test misses. Video made from 24 fps drawings or film for a 29.97 fps
// stream repeats one frame in five (other rate changes one in N). The encoder codes such a repeat with its own noise,
// which can move hundreds of cell means by more than 8 codes, so IsHeld says "changed" and frame generation stops for
// one whole source frame every few frames. The repeat is told from the content, relative to its neighbours, never by
// an absolute limit. Frame n is a repeat when, for one spacing P (2..6 frames), the frames n, n - P, n - 2P, ... over
// half a second (kLockFrames back, at least four of them)
//  - are all not wholly held (IsHeld) and
//  - each changed by less than half of EVERY other frame between them that is not wholly held (the shot's drawing or
//    film steps), and each gap between them holds at least one such frame (the reference).
// A pulldown repeats on a fixed phase far below the steps around it; a slow-down, an ease-out, the noise of a still shot
// or live-action motion gives no such fixed-phase low for half a second, under half of everything else (the same
// stretch for every spacing: a short spacing needs more lows; measured offline on random changes of a factor 3 from
// frame to frame, 4 frames of 100000 pass). The lock needs that stretch, so the first repeats of a shot keep the old
// result (at 1 in 5: three). A discontinuity starts over.
// What a repeat may change is narrower than a drawing hold (PushCoreGpu.cpp): it is re-timed like a held frame (the
// re-timer, the source repair as a wholly held frame, the route gate), but it is no evidence of drawn animation (the
// live-action gate, the share of held drawings), so pulled-down live action gets no anime-only processing.
class RepeatCadence {
public:
    static constexpr double kLowShare = 0.5;   // a low: under half of every step around it
    static constexpr int kMinPeriod = 2, kMaxPeriod = 6, kOccurrences = 4, kLockFrames = 15;
    static constexpr int Occurrences(int P) { return std::max(kOccurrences, (kLockFrames + P - 1) / P + 1); }
    void Reset() { m_m.clear(); m_held.clear(); }   // the history (a discontinuity); the count stays
    // one frame in source order: compared = it has a valid result against the frame before; strictHeld = IsHeld(d)
    bool Push(bool compared, const DiffStats& d, bool strictHeld)
    {
        if (!compared || !d.valid || d.cells == 0) { Reset(); return false; }
        m_m.push_back(d.meanCodes()); m_held.push_back(strictHeld);
        size_t keep = 0;
        for (int P = kMinPeriod; P <= kMaxPeriod; ++P) keep = std::max(keep, size_t(P * (Occurrences(P) - 1) + 1));
        while (m_m.size() > keep) { m_m.pop_front(); m_held.pop_front(); }
        bool repeat = false;
        if (!strictHeld)
            for (int P = kMinPeriod; P <= kMaxPeriod && !repeat; ++P) repeat = Locked(P);
        m_repeats += repeat;
        return repeat;
    }
    uint64_t Repeats() const { return m_repeats; }   // repeats found (this instance)
private:
    // the newest frame is the last of Occurrences(P) lows at spacing P
    bool Locked(int P) const
    {
        const int span = P * (Occurrences(P) - 1);
        if (int(m_m.size()) < span + 1) return false;
        const size_t last = m_m.size() - 1, first = last - size_t(span);
        double lowMax = 0, otherMin = kNoError;
        for (size_t i = first; i <= last; ++i) {
            const bool cand = (last - i) % size_t(P) == 0;
            if (cand) { if (m_held[i]) return false; lowMax = std::max(lowMax, m_m[i]); continue; }
            if (!m_held[i]) otherMin = std::min(otherMin, m_m[i]);
        }
        for (size_t c = first; c < last; c += size_t(P)) {   // every gap has a reference (a frame not wholly held)
            bool ref = false;
            for (size_t i = c + 1; i < c + size_t(P); ++i) ref = ref || !m_held[i];
            if (!ref) return false;
        }
        return otherMin < kNoError && lowMax < kLowShare * otherMin;
    }
    std::deque<double> m_m;
    std::deque<bool> m_held;
    uint64_t m_repeats = 0;
};

// Round 19: the held-frame and flash tests judge the SOURCE picture, never our own processing of it. The deband pass
// (PushCoreDeband.h) runs before the ingress copy, so with it on the ingress slots hold the debanded picture: random
// offsets and grain seeded per 16 x 16 block from the number of passes since the deband started (a reload or Auto's
// content re-decide starts it at a different source frame from run to run). MEASURED (a 24p-in-29.97 TV anime pan, Auto, deband high):
// the test's numbers moved with it (a pulldown repeat 0.51 codes with deband, 0.41 without), the mover test on the
// repeats gave 5 demotions with deband against 10 without, and in 1 of 9 runs the planner demoted the 12.012 s repeat
// (a mover of its own at the default threshold) that the other 8 laid in: one interval of the pan stopped. So while the
// deband applies, each frame's source is kept in a ring of the last kSize frames (the frame, the one before for the held
// test, the one two before for the flash test) and the tests read it; a frame that was not debanded is its own slot.
class SourceRing {
public:
    static constexpr int kSize = 3;
    int Put(uint64_t seq) { const int i = int(seq % kSize); m_seq[i] = seq; m_have[i] = true; return i; }
    int Find(uint64_t seq) const { const int i = int(seq % kSize); return m_have[i] && m_seq[i] == seq ? i : -1; }
    void Reset() { for (auto& h : m_have) h = false; }
private:
    uint64_t m_seq[kSize] = {};
    bool m_have[kSize] = {};
};

// M: the largest divisor of g x k that is at most cap (>= 1).
inline uint32_t SpanMultiplier(uint32_t g, uint32_t k, uint32_t cap)
{
    const uint32_t n = std::max<uint32_t>(1, g) * std::max<uint32_t>(1, k);
    for (uint32_t m = std::min(n, std::max<uint32_t>(1, cap)); m > 1; --m) if (n % m == 0) return m;
    return 1;
}
// The graph's multiplier for one call: the pair that ends at a frame spanning g source frames, k outputs per source
// frame, a graph built for cap (the Retimer's calls; round 15a: also the calls already queued when k changes live)
inline uint32_t CallMultiplier(uint32_t g, uint32_t k, uint32_t cap)
{
    return g > 1 ? SpanMultiplier(g, k, cap) : std::min(std::max<uint32_t>(1, k), std::max<uint32_t>(1, cap));
}
// The graph's multiplier for k outputs per source frame and a graph limit `cap`: the smallest one that gives the best
// span multiplier for every gap up to lookahead + 1 (no larger than needed: VRAM).
inline constexpr int kLookahead = 3;
inline uint32_t BuildMultiplier(uint32_t k, uint32_t cap, int lookahead = kLookahead)
{
    if (k < 2) return k;
    uint32_t b = std::min(k, cap);
    for (uint32_t g = 2; g <= uint32_t(lookahead) + 1; ++g) b = std::max(b, SpanMultiplier(g, k, cap));
    return std::min(b, cap);
}

// ------------------------------------------------------------------------------------------------ per region
// The cell grid of one frame (cell means in codes, w x h cells of `cell` pixels), read back from the GPU pass. Optional
// (empty when the pass did not give them): per cell the largest change of its four 2 x 2 sub-cell means against the
// frame before (codes; catches a thin line that moves inside a cell, which leaves the cell mean unchanged), and the
// cell's Cb / Cr means (codes; a colour change at the same brightness).
struct CellGrid {
    uint32_t w = 0, h = 0, cell = 0;
    std::vector<float> v;
    std::vector<float> sub, cb, cr;
    bool ok() const { return w && h && v.size() == size_t(w) * h; }
    bool hasSub() const { return sub.size() == v.size(); }
    bool hasChroma() const { return cb.size() == v.size() && cr.size() == v.size(); }
    // the GPU pass packs the extras into one uint per cell: bits 0-9 sub-cell change x 4, 10-20 Cb x 8, 21-31 Cr x 8
    void unpackAux(const uint32_t* aux)
    {
        const size_t n = v.size();
        sub.resize(n); cb.resize(n); cr.resize(n);
        for (size_t i = 0; i < n; ++i) {
            sub[i] = float(aux[i] & 1023u) * (1.f / 4); cb[i] = float((aux[i] >> 10) & 2047u) * (1.f / 8); cr[i] = float(aux[i] >> 21) * (1.f / 8);
        }
    }
    float at(int x, int y) const { x = std::clamp(x, 0, int(w) - 1); y = std::clamp(y, 0, int(h) - 1); return v[size_t(y) * w + x]; }
    float sample(float x, float y) const {   // bilinear, edges clamped
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y)); const float fx = x - x0, fy = y - y0;
        return at(x0, y0) * (1 - fx) * (1 - fy) + at(x0 + 1, y0) * fx * (1 - fy) + at(x0, y0 + 1) * (1 - fx) * fy + at(x0 + 1, y0 + 1) * fx * fy;
    }
};

// One frame against the one before: the dominant (camera) shift and, per cell, whether its content changed. A cell is
// "held-or-slid" when it matches the previous frame unmoved OR moved by the camera shift (a held character drawing over a
// panning background, or slid with it); otherwise it changed (a new drawing, a moving part, a cut). With the GPU pass's
// extras a cell also changed when a 2 x 2 sub-cell mean moved (a thin line inside the cell) or its colour changed.
struct RegionFrame {
    bool valid = false;
    float dx = 0, dy = 0;               // camera shift in cells (content moved by +dx, +dy)
    std::vector<uint8_t> changed;       // per cell
    uint32_t changedCells = 0, cells = 0;
    bool cut = false;                   // most of the picture changed and no shift explains it
    float gain = 0;                     // median signed change of the cells (codes): a fade, a flash, a light change
    bool zoom = false;                  // a zoom faster than kZoomGate per frame (the similarity model below does not hold)
    float scale = 1.f;                  // camera scale against the previous frame about the picture centre (push-ins, pull-outs)
    bool transient = false;             // a flash / impact frame (HoldPlan.h DetectTransient): no span is repaired across it
    // per cell (empty when not measured): unchanged, but inside an object that moved at this frame (MarkMovedInside). A
    // flat area of a moving drawing (a colour band wider than the step) repeats in place, so "unchanged" proves no hold
    // there; PlanRepairs counts these cells as changed for its spans. The gates (cut, fade, share) keep `changed`.
    std::vector<uint8_t> moved;
    uint32_t movedCells = 0;
    std::vector<uint16_t> motion;       // per changed cell of a moving component: its translation (PackMotion), 0 none
    bool repeat = false;                // round 16: a phase-locked repeat (MarkRepeat): repaired as a whole (PlanRepairs)
    uint32_t slidCells = 0;             // round 16: cells that changed in place but match the frame before moved by the camera
    double changedShare() const { return cells ? double(changedCells) / cells : 0.0; }
    bool changedOrMoved(size_t i) const { return changed[i] || (moved.size() == changed.size() && moved[i]); }
};
inline constexpr float kCellChangeCodes = 8.0f;    // the change threshold until NoiseFloor has seen the clip
inline constexpr float kChromaChangeCodes = 6.0f;  // |dCb| + |dCr| of a cell mean
inline constexpr double kCutShare = 0.5;
inline constexpr double kFadeShare = 0.6;          // changed share beyond which no part is repaired across the frame (PlanRepairs)
inline constexpr float kFadeGain = 1.5f;           // codes of median change: the whole picture brightens or darkens
inline constexpr float kZoomGate = 0.02f;          // scale change per frame beyond which a zoom gates the repair

// The clip's noise floor: the 99th percentile of the cell changes on wholly held frames (grain, dither and compression
// noise of a repeated drawing), smoothed. The change threshold follows it: clean digital anime (p99 about 1 code) gets
// 5 codes, so a dark thin line that moves is not taken for a held part; a grainy BD (p99 3 to 4) gets 10 to 12, so
// its grain is not taken for motion.
class NoiseFloor {
public:
    void Push(float p99) { m_v = m_n == 0 ? p99 : m_v + (p99 - m_v) * kHeld.noiseRate; ++m_n; }
    float Threshold() const { return m_n < 8 ? kCellChangeCodes : std::clamp(kHeld.noiseGain * m_v + 2.0f, kHeld.noiseMinCodes, kHeld.noiseMaxCodes); }
    float Value() const { return m_v; }
    void Reset() { m_v = 0; m_n = 0; }
private:
    float m_v = 0;
    uint32_t m_n = 0;
};
// p99 of |cur - prev| over the cells (a histogram of 1/8 codes up to 32 codes)
inline float CellChangeP99(const CellGrid& prev, const CellGrid& cur)
{
    if (!prev.ok() || !cur.ok() || prev.v.size() != cur.v.size()) return 0.f;
    uint32_t hist[257] = {};
    for (size_t i = 0; i < cur.v.size(); ++i) ++hist[std::min<uint32_t>(256u, uint32_t(std::fabs(cur.v[i] - prev.v[i]) * 8.f))];
    const size_t want = cur.v.size() * 99 / 100;
    size_t acc = 0;
    for (uint32_t b = 0; b <= 256; ++b) { acc += hist[b]; if (acc >= want) return float(b) / 8.f; }
    return 32.f;
}

// a cell grid averaged over a x a blocks
struct AggGrid {
    int w = 0, h = 0;
    std::vector<float> v;
    AggGrid(const CellGrid& g, int a) : w(int(g.w) / a), h(int(g.h) / a), v(size_t(w) * h)
    {
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            float s = 0;
            for (int j = 0; j < a; ++j) { const float* row = &g.v[size_t(y * a + j) * g.w + size_t(x * a)]; for (int i = 0; i < a; ++i) s += row[i]; }
            v[size_t(y) * w + x] = s / float(a * a);
        }
    }
};
// best integer shift of `cur` against `prev` (aggregated grids), within +-r around (cx, cy); most: what one cell's error counts at most
inline void SearchShift(const AggGrid& P, const AggGrid& C, int r, int cx, int cy, int& bx, int& by, double most)
{
    const int w = C.w, h = C.h;
    const int m = r + std::max(std::abs(cx), std::abs(cy)) + 1;
    double best = kNoError; bx = cx; by = cy;
    for (int dy = cy - r; dy <= cy + r; ++dy)
        for (int dx = cx - r; dx <= cx + r; ++dx) {
            double e = 0; int n = 0;
            for (int y = m; y < h - m; ++y) for (int x = m; x < w - m; ++x) { e += std::min<double>(std::fabs(C.v[size_t(y) * w + x] - P.v[size_t(y - dy) * w + (x - dx)]), most); ++n; }
            if (n && e / n < best) { best = e / n; bx = dx; by = dy; }
        }
}
inline float SampleOf(const std::vector<float>& v, uint32_t W, uint32_t H, float x, float y)
{
    auto at = [&](int xx, int yy) { xx = std::clamp(xx, 0, int(W) - 1); yy = std::clamp(yy, 0, int(H) - 1); return v[size_t(yy) * W + xx]; };
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y)); const float fx = x - x0, fy = y - y0;
    return at(x0, y0) * (1 - fx) * (1 - fy) + at(x0 + 1, y0) * fx * (1 - fy) + at(x0, y0 + 1) * (1 - fx) * fy + at(x0 + 1, y0 + 1) * fx * fy;
}

// ---- round 13: what moved at a frame, beyond the changed cells ----
// A cell is "unchanged" when the frame before shows the same content there, which a flat area of a MOVING drawing also
// does (a colour band wider than the step repeats in place). By itself the cell grid cannot tell such a cell from a held
// one: "held" and "moved with the object by u" both explain it. The object around it decides, in two places:
//  - MarkMovedInside (every classified frame): the insides of moving objects -> RegionFrame::moved;
//  - KeyedObjectMoved (PlanRepairs at s): a keyed object as a whole against the motion of the changed cells around it.
// The residuals of one frame against the one before under a translation u (cur(x) = prev(x - u), in cells) and under the
// held hypotheses (unmoved, or slid with the camera, as CompareRegions classifies).
struct CellMotion {
    const CellGrid& prev; const CellGrid& cur; const RegionFrame& r;
    int W, H; bool chroma, slid; float cxm, cym;
    CellMotion(const CellGrid& p, const CellGrid& c, const RegionFrame& f)
        : prev(p), cur(c), r(f), W(int(c.w)), H(int(c.h)), chroma(c.hasChroma() && p.hasChroma()),
          slid(std::fabs(f.dx) + std::fabs(f.dy) >= kHeld.slideCells || std::fabs(f.scale - 1.f) > 0.001f), cxm(0.5f * float(int(c.w) - 1)), cym(0.5f * float(int(c.h) - 1)) {}
    float res(int x, int y, int ux, int uy) const   // edges clamped
    {
        const size_t i = size_t(y) * W + x;
        const size_t p = size_t(std::clamp(y - uy, 0, H - 1)) * W + size_t(std::clamp(x - ux, 0, W - 1));
        float e = std::fabs(cur.v[i] - prev.v[p]);
        if (chroma) e += std::fabs(cur.cb[i] - prev.cb[p]) + std::fabs(cur.cr[i] - prev.cr[p]);
        return e;
    }
    float held(int x, int y) const
    {
        float e = res(x, y, 0, 0);
        if (slid) {
            const size_t i = size_t(y) * W + x;
            const float px = cxm + (float(x) - cxm - r.dx) / r.scale, py = cym + (float(y) - cym - r.dy) / r.scale;
            float c = std::fabs(cur.v[i] - prev.sample(px, py));
            if (chroma) c += std::fabs(cur.cb[i] - SampleOf(prev.cb, prev.w, prev.h, px, py)) + std::fabs(cur.cr[i] - SampleOf(prev.cr, prev.w, prev.h, px, py));
            e = std::min(e, c);
            // the camera's shift is known to a cell: the whole offsets around it are held hypotheses too (heldOffset)
            const int fx = int(std::floor(r.dx)), fy = int(std::floor(r.dy));
            for (int j = 0; j <= 1; ++j) for (int q = 0; q <= 1; ++q) if (heldOffset(fx + q, fy + j)) e = std::min(e, res(x, y, fx + q, fy + j));
        }
        return e;
    }
    // the integer offsets that one cell of the grid cannot tell from a held hypothesis (unmoved; the camera's shift)
    bool heldOffset(int ux, int uy) const
    {
        if (ux == 0 && uy == 0) return true;
        return slid && std::fabs(float(ux) - r.dx) < 1.f && std::fabs(float(uy) - r.dy) < 1.f;
    }
    // u matches the cell exactly (its source inside the picture, within CompareRegions' change thresholds)
    bool matches(int x, int y, int ux, int uy, float thr) const
    {
        const int px = x - ux, py = y - uy;
        if (px < 0 || py < 0 || px >= W || py >= H) return false;
        const size_t i = size_t(y) * W + x, p = size_t(py) * W + px;
        if (std::fabs(cur.v[i] - prev.v[p]) > thr) return false;
        return !chroma || std::fabs(cur.cb[i] - prev.cb[p]) + std::fabs(cur.cr[i] - prev.cr[p]) <= kChromaChangeCodes;
    }
    // u explains the cell: some shift within one cell of u (the precision of the integer match: a drawing's step is a
    // fraction of a cell, and a cell that an edge crosses part-way is the mix of its neighbours) matches it within
    // CompareRegions' change thresholds, i.e. its value lies within the range of the 3 x 3 cells around its source
    bool explains(int x, int y, int ux, int uy, float thr) const
    {
        const int px = x - ux, py = y - uy;
        if (px < 0 || py < 0 || px >= W || py >= H) return false;
        const size_t i = size_t(y) * W + x;
        float lo = 1e9f, hi = -1e9f, blo = 1e9f, bhi = -1e9f, rlo = 1e9f, rhi = -1e9f;
        for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
            const size_t p = size_t(std::clamp(py + j, 0, H - 1)) * W + size_t(std::clamp(px + q, 0, W - 1));
            lo = std::min(lo, prev.v[p]); hi = std::max(hi, prev.v[p]);
            if (chroma) { blo = std::min(blo, prev.cb[p]); bhi = std::max(bhi, prev.cb[p]); rlo = std::min(rlo, prev.cr[p]); rhi = std::max(rhi, prev.cr[p]); }
        }
        auto outside = [](float v, float a, float b) { return v < a ? a - v : v > b ? v - b : 0.f; };
        if (outside(cur.v[i], lo, hi) > thr) return false;
        return !chroma || outside(cur.cb[i], blo, bhi) + outside(cur.cr[i], rlo, rhi) <= kChromaChangeCodes;
    }
};
// a mover's translation packed per cell (RegionFrame::motion): 0 = none, else (ux + 64) | (uy + 64) << 7
inline uint16_t PackMotion(int ux, int uy) { return uint16_t((ux + 64) | ((uy + 64) << 7)); }
inline void UnpackMotion(uint16_t m, int& ux, int& uy) { ux = int(m & ((1 << 7) - 1)) - 64; uy = int(m >> 7) - 64; }

// The insides of moving objects (RegionFrame::moved):
//  - each 8-connected component of changed cells gets its translation u: a block match against the frame before over
//    +-16 cells (the search of a repair group's motion), every second offset on a sparse sample, then +-1 around the best
//    on a denser one, each cell's residual capped at the change threshold (a robust fit: cells u cannot explain, an
//    uncovered background or a part redrawn in the move, do not pull u off the cells it does explain). The component
//    moved when u explains it better than holding does (the full residuals; offsets around the held hypotheses are no
//    candidates). Its cells that u explains keep u (RegionFrame::motion);
//  - from each of its cells that u explains, walks along the grid directions within 45 degrees of u cross unchanged cells
//    that u explains as well. A run that reaches another changed cell u explains lies between two moving edges of the
//    same motion: it is inside the moving object, so it moved. A run that meets content u does not explain (held
//    texture: a held body's outline, a held background) or leaves the picture is not: a held part beside a moving one
//    keeps its hold. Within 45 degrees of the motion, an edge that a walk crosses is one the motion moves (it changed),
//    except one nearly parallel to the motion; past such an edge the walk needs held content that u explains all the
//    way to another moving edge.
// A redrawn part (a mouth, a blink) has no translation that explains it, so nothing around it is marked.
// the 8 grid directions, counter-clockwise; kDir8[(k + 4) % 8] is the opposite of kDir8[k]
inline constexpr int kDir8[8][2] = { {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1} };
inline void MarkMovedInside(const CellGrid& prev, const CellGrid& cur, float thr, RegionFrame& r)
{
    const int W = int(cur.w), H = int(cur.h);
    const size_t n = r.changed.size();
    r.moved.assign(n, 0); r.movedCells = 0; r.motion.assign(n, 0);
    if (!r.changedCells) return;
    const CellMotion M(prev, cur, r);
    const float cap = thr + (M.chroma ? kChromaChangeCodes : 0.f);
    std::vector<uint8_t> seen(n, 0);
    std::vector<uint32_t> memo;   // per walk direction: stamp * 4 + (1 dead end, 2 reaches a moving edge); made at the first mover
    std::vector<uint32_t> comp, stack, path, fit;
    uint32_t stamp = 0;
    for (size_t i0 = 0; i0 < n; ++i0) {
        if (!r.changed[i0] || seen[i0]) continue;
        comp.clear(); stack.assign(1, uint32_t(i0)); seen[i0] = 1;
        while (!stack.empty()) {
            const uint32_t c = stack.back(); stack.pop_back(); comp.push_back(c);
            const int x = int(c % W), y = int(c / W);
            for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
                const int xx = x + q, yy = y + j;
                if (xx < 0 || yy < 0 || xx >= W || yy >= H) continue;
                const size_t d = size_t(yy) * W + xx;
                if (r.changed[d] && !seen[d]) { seen[d] = 1; stack.push_back(uint32_t(d)); }
            }
        }
        // the search runs over the component and its border of unchanged cells: where a part is flat along its motion,
        // only its outline tells the step, and a wrong step moves the outline onto the border
        fit.assign(comp.begin(), comp.end());
        for (uint32_t c : comp) {
            const int x = int(c % W), y = int(c / W);
            for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
                const int xx = x + q, yy = y + j;
                if (xx < 0 || yy < 0 || xx >= W || yy >= H) continue;
                const size_t d = size_t(yy) * W + xx;
                if (!r.changed[d] && seen[d] != 2) { seen[d] = 2; fit.push_back(uint32_t(d)); }
            }
        }
        for (size_t k = comp.size(); k < fit.size(); ++k) seen[fit[k]] = 0;
        const size_t sparseStep = std::max<size_t>(1, fit.size() / 512), denseStep = std::max<size_t>(1, fit.size() / 4096);
        // (a sum stops once it reaches the best so far: it cannot become the best, the result is the full search's)
        auto cost = [&](size_t step, int ux, int uy, double bound) {
            double e = 0;
            for (size_t k = 0; k < fit.size() && e < bound; k += step) e += std::min(cap, M.res(int(fit[k] % W), int(fit[k] / W), ux, uy));
            return e;
        };
        double best = kNoError; int ux = 0, uy = 0;
        for (int vy = -16; vy <= 16; vy += 2) for (int vx = -16; vx <= 16; vx += 2) {
            if (M.heldOffset(vx, vy)) continue;
            const double e = cost(sparseStep, vx, vy, best);
            if (e < best) { best = e; ux = vx; uy = vy; }
        }
        const int cx = ux, cy = uy; best = kNoError;
        for (int vy = cy - 1; vy <= cy + 1; ++vy) for (int vx = cx - 1; vx <= cx + 1; ++vx) {
            if (M.heldOffset(vx, vy)) continue;
            const double e = cost(denseStep, vx, vy, best);
            if (e < best) { best = e; ux = vx; uy = vy; }
        }
        double moved = 0, held = 0;
        const size_t compStep = std::max<size_t>(1, comp.size() / 4096);
        for (size_t k = 0; k < comp.size(); k += compStep) {
            const int x = int(comp[k] % W), y = int(comp[k] / W);
            moved += M.res(x, y, ux, uy); held += M.held(x, y);
        }
        if (!(moved < held)) continue;   // holding (or the camera) explains the component as well: no motion of its own
        const uint16_t packed = PackMotion(ux, uy);
        for (uint32_t c : comp) if (M.explains(int(c % W), int(c / W), ux, uy, thr)) r.motion[c] = packed;
        int dirs[8], nd = 0, behind = 0;
        {
            const float ul = std::sqrt(float(ux * ux + uy * uy));
            float most = 1e9f;
            for (int k = 0; k < 8; ++k) {
                const int dx = kDir8[k][0], dy = kDir8[k][1];
                const float cosA = float(dx * ux + dy * uy) / (ul * std::sqrt(float(dx * dx + dy * dy)));
                if (cosA >= kCos45 - kCosSlack) dirs[nd++] = k;
                if (cosA < most) { most = cosA; behind = k; }   // the grid direction nearest to -u
            }
        }
        auto nextToChange = [&](int x, int y) {
            for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
                const int xx = x + q, yy = y + j;
                if ((q || j) && xx >= 0 && yy >= 0 && xx < W && yy < H && r.changed[size_t(yy) * W + xx]) return true;
            }
            return false;
        };
        if (memo.empty()) memo.assign(8 * n, 0);
        ++stamp;
        for (uint32_t c : comp) {
            const int x0 = int(c % W), y0 = int(c / W);
            if (!M.explains(x0, y0, ux, uy, thr)) continue;
            for (int a = 0; a < nd; ++a) for (int back = 0; back < 2; ++back) {
                const int k = back ? (dirs[a] + 4) % 8 : dirs[a];
                const int dx = kDir8[k][0], dy = kDir8[k][1];
                uint32_t* mm = &memo[size_t(k) * n];
                path.clear();
                uint32_t result = 1;
                for (int x = x0 + dx, y = y0 + dy; x >= 0 && y >= 0 && x < W && y < H; x += dx, y += dy) {
                    const size_t i = size_t(y) * W + x;
                    if (mm[i] / 4 == stamp) { result = mm[i] % 4; break; }
                    if (r.changed[i]) { result = k == behind || M.explains(x, y, ux, uy, thr) ? 2u : 1u; break; }
                    if (!(nextToChange(x, y) ? M.explains(x, y, ux, uy, thr) : M.matches(x, y, ux, uy, thr))) break;
                    path.push_back(uint32_t(i));
                }
                for (uint32_t i : path) {
                    mm[i] = stamp * 4 + result;
                    if (result == 2 && !r.moved[i]) { r.moved[i] = 1; ++r.movedCells; }
                }
            }
        }
    }
}

// The object test (PlanRepairs at s), for what the walks could not close: a part of a moving drawing between its edges and
// a part of it that moves on its own (a rotating band, a waving sleeve) is an island of keyed cells. A keyed object
// (8-connected cells unchanged at s, after the keys' majority filter) moved with the moving object around it when
//  - it is enclosed by that object: every cell around it changed at s or is inside a moving object (RegionFrame::moved);
//    one held cell beside it (a held background, the rest of a held body) and it is no island, and
//  - the translation of a mover in its ring (RegionFrame::motion; u and its 8 neighbours, the integer match's precision)
//    explains the object and its changed ring better than holding does (summed residuals). A held part inside a moving
//    layer (a character over a parallax plane) is not explained so: its outline and texture hold, they do not move.
inline bool KeyedObjectMoved(const RegionFrame& f, const CellGrid& prev, const CellGrid& cur, const std::vector<uint32_t>& members)
{
    if (f.motion.size() != f.changed.size() || f.moved.size() != f.changed.size() || members.empty()) return false;
    const int W = int(cur.w), H = int(cur.h);
    std::vector<uint32_t> ring, own(members);
    std::sort(own.begin(), own.end());
    std::vector<uint16_t> cand;
    {
        for (uint32_t c : members) {
            const int x = int(c % W), y = int(c / W);
            for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
                const int xx = x + q, yy = y + j;
                if (xx < 0 || yy < 0 || xx >= W || yy >= H) continue;
                const uint32_t d = uint32_t(yy) * uint32_t(W) + uint32_t(xx);
                if (!f.changed[d]) {
                    if (f.moved[d] || std::binary_search(own.begin(), own.end(), d)) continue;
                    return false;   // a held cell beside it: not enclosed by a moving object
                }
                ring.push_back(d);
                if (f.motion[d] && std::find(cand.begin(), cand.end(), f.motion[d]) == cand.end()) cand.push_back(f.motion[d]);
            }
        }
        std::sort(ring.begin(), ring.end()); ring.erase(std::unique(ring.begin(), ring.end()), ring.end());
    }
    if (cand.empty()) return false;
    const CellMotion M(prev, cur, f);
    double held = 0;
    for (uint32_t c : members) held += M.held(int(c % W), int(c / W));
    for (uint32_t c : ring) held += M.held(int(c % W), int(c / W));
    for (uint16_t m : cand) {
        int ux, uy; UnpackMotion(m, ux, uy);
        for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
            if (M.heldOffset(ux + q, uy + j)) continue;
            double e = 0;
            for (uint32_t c : members) e += M.res(int(c % W), int(c / W), ux + q, uy + j);
            for (uint32_t c : ring) e += M.res(int(c % W), int(c / W), ux + q, uy + j);
            if (e < held) return true;
        }
    }
    return false;
}

// thr: the cell change threshold in codes (NoiseFloor::Threshold); most: what one cell's error counts at most in the camera's search
inline RegionFrame CompareByCamera(const CellGrid& prev, const CellGrid& cur, float thr, double most)
{
    RegionFrame r;
    if (!prev.ok() || !cur.ok() || prev.w != cur.w || prev.h != cur.h || cur.w < kMinGridW || cur.h < kMinGridH) return r;
    // camera shift: coarse (4x4 aggregated, +-8 = +-32 cells), then 2x2 (+-2), then the cell grid (+-1) with a parabola
    int bx = 0, by = 0;
    const AggGrid P4(prev, 4), C4(cur, 4), P2(prev, 2), C2(cur, 2);
    SearchShift(P4, C4, 8, 0, 0, bx, by, most);
    SearchShift(P2, C2, 2, bx * 2, by * 2, bx, by, most);
    const int W = int(cur.w), H = int(cur.h);
    // zoom: the left and right thirds move apart in x while the top and bottom thirds move apart in y (both the same way:
    // in or out). A multi-plane pan moves bands at different speeds along one axis only, so it is not a zoom.
    const int mg = std::max(std::abs(bx), std::abs(by)) + 3;
    // the shift over a part of the picture [x0, x1) x [y0, y1) (cells), sub-cell
    auto errIn = [&](float dx, float dy, int x0, int x1, int y0, int y1) {
        double e = 0; int n = 0;
        for (int y = std::max(mg, y0); y < std::min(H - mg, y1); y += kSampleStep) for (int x = std::max(mg, x0); x < std::min(W - mg, x1); x += kSampleStep) { e += std::min<double>(std::fabs(cur.at(x, y) - prev.sample(x - dx, y - dy)), most); ++n; }
        return n ? e / n : kNoError;
    };
    auto err = [&](float dx, float dy) { return errIn(dx, dy, 0, W, 0, H); };
    auto subShift = [&](int x0, int x1, int y0, int y1, float cx, float cy, float& ox, float& oy) {
        double be = kNoError; ox = cx; oy = cy;
        for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) { const double e = errIn(cx + i, cy + j, x0, x1, y0, y1); if (e < be) { be = e; ox = cx + i; oy = cy + j; } }
        const double ex0 = errIn(ox - 1, oy, x0, x1, y0, y1), ex1 = errIn(ox + 1, oy, x0, x1, y0, y1), ey0 = errIn(ox, oy - 1, x0, x1, y0, y1), ey1 = errIn(ox, oy + 1, x0, x1, y0, y1);
        const double dxx = ex0 - 2 * be + ex1, dyy = ey0 - 2 * be + ey1;
        if (dxx > 1e-9) ox += float(std::clamp(0.5 * (ex0 - ex1) / dxx, -0.5, 0.5));
        if (dyy > 1e-9) oy += float(std::clamp(0.5 * (ey0 - ey1) / dyy, -0.5, 0.5));
    };
    float fx = float(bx), fy = float(by);
    {
        double be = err(fx, fy);
        for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) { const double e = err(float(bx + i), float(by + j)); if (e < be) { be = e; fx = float(bx + i); fy = float(by + j); } }
        const double ex0 = err(fx - 1, fy), ex1 = err(fx + 1, fy), ey0 = err(fx, fy - 1), ey1 = err(fx, fy + 1);
        const double dxx = ex0 - 2 * be + ex1, dyy = ey0 - 2 * be + ey1;
        if (dxx > 1e-9) fx += float(std::clamp(0.5 * (ex0 - ex1) / dxx, -0.5, 0.5));
        if (dyy > 1e-9) fy += float(std::clamp(0.5 * (ey0 - ey1) / dyy, -0.5, 0.5));
    }
    // the scale (research P7: a similarity camera, so push-ins get repair instead of a gate): the left and right thirds'
    // x shifts and the top and bottom thirds' y shifts spread apart by (scale - 1) x their distance (2/3 of the picture)
    {
        float lx, ly, rx, ry, tx, ty, ux, uy;
        subShift(0, W / kZoomParts, 0, H, fx, fy, lx, ly); subShift(2 * W / kZoomParts, W, 0, H, fx, fy, rx, ry);
        subShift(0, W, 0, H / kZoomParts, fx, fy, tx, ty); subShift(0, W, 2 * H / kZoomParts, H, fx, fy, ux, uy);
        const float sx = (rx - lx) / (2.f * W / 3.f), sy = (uy - ty) / (2.f * H / 3.f);
        // a zoom moves both spreads the same way; a multi-plane pan moves one axis only (no scale)
        if (sx * sy > 0.f) {
            r.scale = 1.f + 0.5f * (sx + sy);
            fx = 0.5f * (lx + rx); fy = 0.5f * (ty + uy);   // the shift at the centre
        }
        r.zoom = std::fabs(r.scale - 1.f) > kZoomGate;
    }
    const bool scaled = std::fabs(r.scale - 1.f) > 0.001f;
    const bool slid = std::fabs(fx) + std::fabs(fy) >= kHeld.slideCells || scaled;
    const float cxm = 0.5f * float(W - 1), cym = 0.5f * float(H - 1);
    r.dx = fx; r.dy = fy; r.cells = uint32_t(W) * H; r.changed.assign(r.cells, 0);
    // gain: the median signed change (every third cell)
    {
        std::vector<float> d; d.reserve(r.cells / kSampleStep + 1);
        for (size_t i = 0; i < r.cells; i += kSampleStep) d.push_back(cur.v[i] - prev.v[i]);
        std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
        r.gain = d[d.size() / 2];
    }
    const bool sub = cur.hasSub(), chroma = cur.hasChroma() && prev.hasChroma();
    std::vector<uint8_t> raw(r.cells, 0);
    uint32_t rawChanged = 0, rawPlain = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const size_t i = size_t(y) * W + x;
            const float c = cur.v[i];
            const float d0 = std::fabs(c - prev.v[i]);
            rawPlain += d0 > thr;
            // unmoved: the cell mean, its sub-cells and its colour all match the previous frame
            bool unmovedOk = d0 <= thr && (!sub || cur.sub[i] <= thr);
            if (unmovedOk && chroma) unmovedOk = std::fabs(cur.cb[i] - prev.cb[i]) + std::fabs(cur.cr[i] - prev.cr[i]) <= kChromaChangeCodes;
            bool slidOk = false;
            // where this cell was in the previous frame (the camera: scale about the centre, then the shift)
            const float px = cxm + (float(x) - cxm - fx) / r.scale, py = cym + (float(y) - cym - fy) / r.scale;
            // cells the camera brings in from outside the picture cannot be compared: unchanged unless they differ plainly
            const bool inside = px >= 0 && px <= W - 1 && py >= 0 && py <= H - 1;
            if (!unmovedOk && slid && inside) {
                slidOk = std::fabs(c - prev.sample(px, py)) <= thr;
                if (slidOk && chroma)
                    slidOk = std::fabs(cur.cb[i] - SampleOf(prev.cb, prev.w, prev.h, px, py)) + std::fabs(cur.cr[i] - SampleOf(prev.cr, prev.w, prev.h, px, py)) <= kChromaChangeCodes;
            }
            const bool ch = !unmovedOk && !slidOk;
            raw[i] = ch; rawChanged += ch;
            r.slidCells += !unmovedOk && slidOk;
        }
    // an isolated changed cell is noise: a changed cell needs a changed 8-neighbour
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            if (!raw[size_t(y) * W + x]) continue;
            int n = 0;
            for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) {
                if (!i && !j) continue;
                const int xx = x + i, yy = y + j;
                if (xx >= 0 && yy >= 0 && xx < W && yy < H) n += raw[size_t(yy) * W + xx];
            }
            if (n) { r.changed[size_t(y) * W + x] = 1; ++r.changedCells; }
        }
    r.cut = double(rawChanged) / r.cells > kCutShare && double(rawPlain) / r.cells > kCutShare;
    // the insides of moving objects (only where a part can be repaired: PlanRepairs repairs nothing across a cut or a
    // frame that changed over kFadeShare)
    if (!r.cut && r.changedShare() <= kFadeShare) MarkMovedInside(prev, cur, thr, r);
    r.valid = true;
    return r;
}
// A cut is a picture no camera explains. The least mean error finds the camera; a part drawn anew in strong contrast can pull it away, and then nearly
// every cell looks changed. So a frame that would be a cut is asked again for the camera most of the picture agrees with (a cell counts as
// changed, however far off it is): explained by that one, it is no cut
inline RegionFrame CompareRegions(const CellGrid& prev, const CellGrid& cur, float thr = kCellChangeCodes)
{
    RegionFrame r = CompareByCamera(prev, cur, thr, kNoError);
    if (r.cut) if (RegionFrame agreed = CompareByCamera(prev, cur, thr, thr); !agreed.cut) return agreed;
    return r;
}

// Round 16: a phase-locked repeat (RepeatCadence) shows the frame before it: nothing changed and nothing moved. Its
// coding noise left changed cells behind (hundreds of cell means over the threshold), which would split the frame into
// noise-sized parts that keep the repeat's own picture (the stop the repair is there to remove).
// A frame with a mover of its own at s is not a pure repeat: a small layer that moves on every frame (scrolling text, an
// effect) can leave the frame under half of its neighbours' change. Its sign: one translation (RegionFrame::motion, from
// MarkMovedInside) shared by at least a part's worth of cells (kMinGroupShare). A repeat's coding noise leaves blobs
// that some translation or other explains by chance, each with its own (measured: the pulldown repeats of a 24p pan
// lost their whole-frame repair to a test that counted every mover cell); a moving layer moves as one.
// Such a frame keeps its own classification (its held parts are planned per cell).
inline bool RepeatHasMover(const RegionFrame& r, uint32_t minCells)
{
    if (r.motion.size() != r.changed.size()) return false;
    std::vector<uint32_t> count(1u << 14, 0);
    uint32_t best = 0;
    for (uint16_t m : r.motion) if (m) best = std::max(best, ++count[m & 0x3FFF]);
    return best >= minCells;
}
inline void MarkRepeat(RegionFrame& r)
{
    if (!r.valid) return;
    std::fill(r.changed.begin(), r.changed.end(), uint8_t(0));
    r.changedCells = 0;
    r.moved.assign(r.changed.size(), 0); r.movedCells = 0;
    r.motion.assign(r.changed.size(), 0);
    r.repeat = true;
    r.dx = r.dy = 0.f; r.scale = 1.f; r.zoom = false; r.cut = false; r.gain = 0.f; r.slidCells = 0;
}

// The phase a region's output shows inside its span: t = (tau - start) / span length. Linear keeps the animator's
// spacing (drawn intent: ease-in / ease-out between drawings stays as drawn). One function, so a Hermite shaping (from the
// neighbouring spans' displacement) can be switched on.
enum class PhaseShape { Linear = 0, Hermite = 1 };
inline float ShapePhase(float t, PhaseShape shape = PhaseShape::Linear, float v0 = 1.f, float v1 = 1.f)
{
    t = std::clamp(t, 0.f, 1.f);
    if (shape == PhaseShape::Linear) return t;
    // cubic Hermite from 0 to 1 with end slopes v0, v1 (relative velocities at the span boundaries; 1 = linear)
    const float t2 = t * t, t3 = t2 * t;
    return std::clamp((t3 - 2 * t2 + t) * v0 + (-2 * t3 + 3 * t2) + (t3 - t2) * v1, 0.f, 1.f);
}

// Source repair (per-region re-timing): at a source frame s, every part of the picture that is held there between two
// of its drawings d0 < s < d1 gets the span stream's pair d0 -> d1 at its own phase t = (s - d0) / (d1 - d0), laid into
// s inside its mask (PushCoreRegion.h); the graph then interpolates the repaired source as usual.
//
// Nested cadences. The decision is per cell, from both ends: a cell belongs to the group (d0, d1) when it did not change
// at s, changed last at d0 (within the lookahead back) and changes next at d1 (within the lookahead ahead). So every
// layer gets its own span, however the layers nest: a background panning on ones never joins a group (it changes on
// every frame), a body on twos is the group (s-1, s+1), a limb on threes in front of it is the group (s-2, s+1) on the
// frames where it is held (a limb that rides a moving body changes with the body's drawings too: its cadence is the
// union), and two characters on twos out of phase are two groups on alternate frames. "Changed" counts the inside of an
// object that moved at that frame (RegionFrame::moved, round 13). Objects of at least kMinGroupShare of the cells with the
// same (d0, d1) share one span-stream frame however many parts they are.
//
// Per group:
//  - anchor test: each cell must still match its drawing at d0 (camera-compensated), not just the frame before, so a
//    slow fade or drift that stays under the threshold from frame to frame does not pass;
//  - the mask is the sweep of the group's cells along its own motion d0 -> d1 (block match on the cell grids), dilated;
//  - other layers inside the mask: a cell that changes once in (d0, s] and then stays until d1 is a substitution (a
//    mouth, a blink, a hand pose, a subtitle that appears): the pair starts at that frame m instead (pair (m, d1) at the
//    same phase: the held body in m is the body of d0, the new drawing in m is kept and moves with it). A cell that
//    changes in (s, d1), or more than once, belongs to a layer on another cadence (snow, rain, sparkles on ones,
//    another character): it keeps the frame's own picture (carved out of the mask);
//  - a part that moves with the camera gets the camera residual c(s) - lerp(c(d0), c(d1), t) as a shift, so an eased
//    pan or a shake does not make it float against the real background.
// Gates: no cut, fade, flash (median change) or zoom in (d0, d1]; a span longer than the cadence cap is a hold (only its
// last interval moves, as the whole-frame re-timer does); at least kMinGroupShare of the cells.
struct RepairGroup {
    uint64_t d0 = 0, d1 = 0;
    uint64_t pairFrom = 0;                // the pair's first frame: d0, or the substitution frame m (see above)
    float t = 0.5f;
    uint32_t w = 0, h = 0, cells = 0;
    float vx = 0, vy = 0;                 // the group's motion d0 -> d1 in cells (block match on the cell grids)
    float shiftX = 0, shiftY = 0;         // camera residual in cells (a part that moves with the camera), else 0
    float residual = 0;                   // mean |s - d0| of the group's cells (codes): near 0 for a drawing held exactly
    float stepD0 = 0, stepD1 = 0;         // median change of the group's cells at d0 and at d1 (codes): the drawing steps
    float thr = kCellChangeCodes;         // the change threshold the plan used
    uint32_t carved = 0, substituted = 0; // mask cells given back to the frame / carried from pairFrom
    bool redrawn = false;                 // round 16 (PartRedrawn): judged redrawn at this frame; the host decides once per span
    bool whole = false;                   // round 18: the whole-frame plan (a phase-locked repeat, or a wholly held frame in a pan)
    std::vector<uint8_t> mask;            // per cell 0 / 255
};
// TEST ONLY (PUSHMPC_TEST_OFF=vetoes): a wholly held frame as one whole-frame group on its own pair, none of PlanRepairs' vetoes;
// nothing while a frame up to the pair's end is not classified yet
inline std::vector<RepairGroup> WholeOnOwnPair(uint64_t s, const std::map<uint64_t, bool>& wholly, const CellGrid* grid)
{
    auto held = [&](uint64_t q) { const auto it = wholly.find(q); return it != wholly.end() && it->second; };
    if (!held(s) || !grid) return {};
    RepairGroup g; g.d0 = g.d1 = s; g.whole = true; g.w = grid->w; g.h = grid->h; g.cells = uint32_t(grid->v.size()); g.mask.assign(grid->v.size(), 255);
    while (held(g.d0)) --g.d0;
    while (held(g.d1)) ++g.d1;
    if (!wholly.count(g.d0) || !wholly.count(g.d1)) return {};
    g.pairFrom = g.d0; g.t = float(double(s - g.d0) / double(g.d1 - g.d0));
    return { g };
}
inline constexpr double kMinGroupShare = 0.0008;   // about 100 cells: a small part (a hand) is still a part
inline constexpr uint32_t kCadenceCap = 4;   // the longest drawing span that still moves over its whole length
inline constexpr uint32_t kMinSubstitution = 12;  // cells: a redrawn blob (a mouth, an eye) smaller than this stays in the body's span
inline constexpr uint32_t kLayerCells = 300;      // cells: a key this large inside an object is a second layer in contact
// per source frame at most kMaxGroups parts on at most kMaxPairs span-stream pairs, the largest first: each part costs
// one generated frame of the span stream and each pair one pair analysis (the budget; the largest parts carry the motion)
#ifndef PUSHMPC_HELD_MAX_GROUPS
#define PUSHMPC_HELD_MAX_GROUPS 3
#endif
inline constexpr size_t kMaxGroups = PUSHMPC_HELD_MAX_GROUPS, kMaxPairs = 2;
// Cadence history per cell (research P2): its last four change frames, so a part's cadence (ones, twos, threes, an
// irregular 2-2-3) is measured over the last 24 frames, not guessed from one span. Fed with every classified frame.
class CellCadence {
public:
    void Reset() { m_last.clear(); }
    void Push(uint64_t seq, const RegionFrame& r)
    {
        if (!r.valid) return;
        if (m_last.size() != r.changed.size() * 4) m_last.assign(r.changed.size() * 4, 0);
        for (size_t i = 0; i < r.changed.size(); ++i)
            if (r.changed[i]) { uint64_t* l = &m_last[i * 4]; l[3] = l[2]; l[2] = l[1]; l[1] = l[0]; l[0] = seq + 1; }   // 0 = none
    }
    // the cell's cadence around frame s: the median of its last change intervals within 24 frames (0: not known)
    float At(size_t i, uint64_t s) const
    {
        if (i * 4 + 3 >= m_last.size()) return 0.f;
        const uint64_t* l = &m_last[i * 4];
        float iv[3]; int n = 0;
        for (int k = 0; k < 3; ++k) if (l[k] && l[k + 1] && s + 25 > l[k + 1]) iv[n++] = float(l[k] - l[k + 1]);
        if (!n) return 0.f;
        std::sort(iv, iv + n);
        return iv[n / 2];
    }
    // the median cadence of a set of cells (every step-th), 0 when none is known
    template <class Pred> float Median(uint64_t s, size_t n, Pred in, size_t step = 1) const
    {
        std::vector<float> v;
        for (size_t i = 0; i < n; i += step) if (in(i)) { const float c = At(i, s); if (c > 0.f) v.push_back(c); }
        if (v.empty()) return 0.f;
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        return v[v.size() / 2];
    }
private:
    std::vector<uint64_t> m_last;
};

// Ownership (research P3 / P8): every cell belongs to at most one part. Parts on the shorter span come first (a limb on
// threes over a body on twos: the nested, faster-changing part wins where they overlap), so the masks are disjoint and
// one composite pass lays them all in, order-independent.
inline void AssignOwners(std::vector<RepairGroup>& groups)
{
    if (groups.size() < 2) return;
    std::vector<size_t> order(groups.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const uint64_t la = groups[a].d1 - groups[a].d0, lb = groups[b].d1 - groups[b].d0;
        return la != lb ? la < lb : groups[a].cells < groups[b].cells;
    });
    std::vector<uint8_t> taken(groups[0].mask.size(), 0);
    for (size_t o : order) {
        auto& m = groups[o].mask;
        if (m.size() != taken.size()) continue;
        for (size_t i = 0; i < m.size(); ++i) { if (!m[i]) continue; if (taken[i]) m[i] = 0; else taken[i] = 1; }
    }
}

// Round 16 (the user's report "smearing"; the drawn in-between of a part laid into its held frames): the span stream makes a
// good in-between only of a part that MOVES between its drawings; a part that is REDRAWN (a mouth that opens or closes,
// a blink, legs that swap in a walk, a turn, an effect that changes shape) has no in-between: the stream blends or snaps
// the two shapes (doubled legs, a smeared character, the next mouth drawing shown early). Such a part keeps its held
// drawing until its next one (the frame as it is: "a real frame shown as it is beats a repaired one that is wrong").
// The test, on the cell grids of the part's drawings d0 and d1: its own move vx / vy (the block match of its cells) must
// explain its drawing at d1: every interior cell of the part (all 8 neighbours in the part; the border meets content the
// move uncovers or covers) must find its d0 value within the change threshold of the 3 x 3 cells around its moved place
// at d1 (CellMotion::explains' sub-cell tolerance); cells flat at both ends are no evidence (any move explains a flat
// area). A cell another layer covers at d1 (explained there by that layer's own translation, RegionFrame::motion /
// moved) is an occlusion, not a redraw. The part is redrawn when its unexplained cells would make a part of their own
// (kMinGroupShare of the picture, the smallest part the plan repairs, and at least kMinSubstitution): a blended or
// doubled region that large is visible, a smaller one is under what the plan treats as a part at all. Measured on TV
// anime (a walk on twos/threes, x6): the walking body's parts had 90-1240 unexplained cells of 1800-8200 (a share of
// 5-16 %, so a share rule let them through) and the laid-in frames showed doubled legs on 21 of 63 real frames.
// mixedLayers (the whole-frame plan of a pan, where layers held on screen meet layers that move with the camera): a cell
// (a layer held on screen is the other held hypothesis there; a part's own test keeps its move only, measured: with the
// unmoved hypothesis added for parts, walking bodies dropped from 500-740 to 70-80 unexplained cells and were laid in
// again with doubled legs), a cell on such a boundary is a mix of both, so its value may lie anywhere in the range of
// both of its places at d1, and a cell whose moved place a held layer covers at d1 is an occlusion
inline uint32_t RedrawnAtEnd(const std::vector<uint8_t>& cells, const CellGrid& g0, const CellGrid& g1, int vx, int vy, float thr, uint32_t* interiorOut = nullptr,
                             const RegionFrame* f1 = nullptr, bool mixedLayers = false)
{
    const bool movers = f1 && f1->motion.size() == cells.size() && f1->moved.size() == cells.size();
    if (interiorOut) *interiorOut = 0;
    const int W = int(g0.w), H = int(g0.h);
    if (!g0.ok() || !g1.ok() || g1.w != g0.w || g1.h != g0.h || cells.size() != g0.v.size()) return 0;
    uint32_t bad = 0;
    for (int y = 1; y + 1 < H; ++y)
        for (int x = 1; x + 1 < W; ++x) {
            const size_t c = size_t(y) * W + x;
            if (!cells[c]) continue;
            bool interior = true;
            for (int j = -1; j <= 1 && interior; ++j) for (int q = -1; q <= 1 && interior; ++q) interior = cells[size_t(y + j) * W + size_t(x + q)] != 0;
            if (!interior) continue;
            const int tx = x + vx, ty = y + vy;
            if (tx < 0 || ty < 0 || tx >= W || ty >= H) continue;   // moved out of the picture: nothing to judge there
            float lo = 1e9f, hi = -1e9f, slo = 1e9f, shi = -1e9f;
            for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
                const float v = g1.at(tx + q, ty + j); lo = std::min(lo, v); hi = std::max(hi, v);
                const float u = g0.at(x + q, y + j); slo = std::min(slo, u); shi = std::max(shi, u);
            }
            // flat at both ends (one colour around the cell at d0 and at its moved place at d1): any move explains it, so
            // it says nothing either way (a flat face where a mouth opens would otherwise "move" by a whole mouth width)
            if (hi - lo <= thr && shi - slo <= thr) continue;
            if (interiorOut) ++*interiorOut;
            const float v0 = g0.v[c];
            if (v0 >= lo - thr && v0 <= hi + thr) continue;   // the part's own move explains it
            if (mixedLayers) {   // in a pan's whole frame: or it stayed where it was (a layer held on screen while the camera moves)
                float zl = 1e9f, zh = -1e9f;
                for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) { const float v = g1.at(x + q, y + j); zl = std::min(zl, v); zh = std::max(zh, v); }
                if (v0 >= zl - thr && v0 <= zh + thr) continue;
                if (v0 >= std::min(lo, zl) - thr && v0 <= std::max(hi, zh) + thr) continue;
            }
            // another layer that moved over it at d1 (its own translation explains its cells there): an occlusion, no redraw
            const size_t d = size_t(ty) * W + tx;
            if (movers && (f1->motion[d] || f1->moved[d])) continue;
            // ... or, in a pan's whole-frame plan, a layer held on screen that covers its moved place (that place shows at d1
            // what it showed at d0)
            if (mixedLayers && std::fabs(g1.v[d] - g0.v[d]) <= thr) continue;
            ++bad;
        }
    return bad;
}
inline bool PartRedrawn(uint32_t redrawn, uint32_t minPartCells) { return redrawn >= std::max<uint32_t>(kMinSubstitution, minPartCells); }
// parts judged redrawn (round 16), for the log; with `trace` every judged part (s, d0, d1, cells, interior, redrawn, held)
struct PlanStats { uint64_t redrawn = 0; bool trace = false; std::vector<std::array<uint64_t, 7>> parts; };

template <class FrameAt, class GridAt>
inline std::vector<RepairGroup> PlanRepairs(uint64_t s, FrameAt frameAt, GridAt gridAt, int lookahead, PhaseShape shape = PhaseShape::Linear,
                                            float thr = kCellChangeCodes, const CellCadence* hist = nullptr, PlanStats* stats = nullptr)
{
    std::vector<RepairGroup> out;
    const RegionFrame* fs = frameAt(s);
    if (!fs || !fs->valid || fs->cut) return out;
    const size_t n = fs->changed.size();
    const CellGrid* gs = gridAt(s);
    if (!gs || !gs->ok() || gs->v.size() != n) return out;
    const uint32_t W = gs->w, H = gs->h;
    const CellGrid* gPrev = s > 0 ? gridAt(s - 1) : nullptr;   // the object test (round 13)
    const uint32_t objMin = uint32_t(kMinGroupShare * double(n)) + 1;   // the smallest part (round 13: per object)
    if (gPrev && (!gPrev->ok() || gPrev->w != W || gPrev->h != H)) gPrev = nullptr;
    // the frames around s: back[k] = the change AT frame s - 1 - k, ahead[k] = AT frame s + 1 + k
    std::vector<const RegionFrame*> back, ahead;
    for (int k = 1; k <= lookahead; ++k) { if (s < uint64_t(k)) break; const RegionFrame* f = frameAt(s - uint64_t(k)); if (!f || !f->valid || f->changed.size() != n) break; back.push_back(f); }
    for (int k = 1; k <= lookahead; ++k) { const RegionFrame* f = frameAt(s + uint64_t(k)); if (!f || !f->valid || f->changed.size() != n) break; ahead.push_back(f); }
    if (back.empty() || ahead.empty()) return out;
    auto bad = [](const RegionFrame* f) { return f->cut || f->changedShare() > kFadeShare || std::fabs(f->gain) >= kFadeGain || f->zoom || f->transient; };
    if (bad(fs)) return out;
    // the change AT frame j, for j in [s - back.size(), s + ahead.size()] (j = s - back.size() is the oldest change known)
    auto rfAt = [&](uint64_t j) -> const RegionFrame* {
        if (j == s) return fs;
        if (j < s) { const uint64_t k = s - j; return k <= back.size() ? back[size_t(k - 1)] : nullptr; }
        const uint64_t k = j - s; return k <= ahead.size() ? ahead[size_t(k - 1)] : nullptr;
    };
    // Round 16: a phase-locked repeat (RepeatCadence, MarkRepeat) is a copy of the picture before it, not a held part of
    // it: the WHOLE frame is the in-between of the steps around it, at its phase, with no camera residual and nothing
    // carved (the per-cell keys below cannot see it: content that slides with a pan is "unchanged" at every step, so
    // they kept the repeat's own picture there, the stop). A step: a frame that is no repeat and either moved (the
    // camera) or changed by at least a part; d0 the last step at or before s - 1, d1 the first after s. Nested cadences
    // inside the repeat are not split (one frame in five); a span longer than kCadenceCap, a cut, fade, flash or zoom in
    // (d0, d1], or a missing frame: no repair (the repeat is shown as it is, as before).
    // Round 16 (measured on a synthetic 24p pan with clean repeats: the stop stayed): the same holds for a frame where
    // nothing changed at all (wholly held) inside a CAMERA move (the camera shifted or scaled at the step before or after
    // it): the per-cell keys are blind to slid content there too. Such a frame is laid in whole as well, but it is a real
    // held drawing: a part of it redrawn at d1 (RedrawnAtEnd under the camera's move) keeps it as it is. With a still
    // camera the per-cell plan below stays (it gives nested cadences their own spans).
    const uint32_t minC = uint32_t(kMinGroupShare * double(n)) + 1;
    const bool stillAtS = fs->changedCells < minC && fs->movedCells == 0 && std::fabs(fs->dx) + std::fabs(fs->dy) < kHeld.slideCells &&std::fabs(fs->scale - 1.f) <= 0.001f;
    if (fs->repeat || stillAtS) {
        auto camMoved = [](const RegionFrame* f) { return std::fabs(f->dx) + std::fabs(f->dy) >= kHeld.slideCells ||std::fabs(f->scale - 1.f) > 0.001f; };
        // a pan: the camera moved AND its move explains more of the step than what is left changed (a large moving drawing
        // can pull the camera estimate off zero, but then the camera explains little)
        auto panStep = [&](const RegionFrame* f) { return camMoved(f) && f->slidCells > f->changedCells; };
        auto step = [&](const RegionFrame* f) { return !f->repeat && (f->changedCells >= minC || camMoved(f)); };
        uint64_t d0 = 0, d1 = 0; bool h0 = false, h1 = false;
        for (size_t k = 0; k < back.size(); ++k) if (step(back[k])) { d0 = s - 1 - uint64_t(k); h0 = true; break; }
        for (size_t k = 0; k < ahead.size(); ++k) if (step(ahead[k])) { d1 = s + 1 + uint64_t(k); h1 = true; break; }
        // d0 is the frame whose picture s repeats: it is the step itself (its change made the picture), so the pair starts there
        const bool pan = h0 && h1 && (panStep(rfAt(d0)) || panStep(rfAt(d1)));
        if (fs->repeat || pan) {
            if (!h0 || !h1 || d1 - d0 > kCadenceCap) return out;
            for (uint64_t j = d0 + 1; j <= d1; ++j) { const RegionFrame* f = rfAt(j); if (!f || bad(f)) return out; }
            const CellGrid* g0 = gridAt(d0); const CellGrid* g1 = gridAt(d1);
            if (!g0 || !g1 || !g0->ok() || !g1->ok() || g0->v.size() != n || g1->v.size() != n) return out;
            RepairGroup r;
            r.d0 = r.pairFrom = d0; r.d1 = d1; r.w = W; r.h = H; r.cells = uint32_t(n); r.thr = thr; r.whole = true;
            r.t = ShapePhase(float(double(s - d0) / double(d1 - d0)), shape);
            for (uint64_t j = d0 + 1; j <= d1; ++j) { const RegionFrame* f = rfAt(j); r.vx += f->dx; r.vy += f->dy; }
            r.mask.assign(n, 255);
            // the redraw rule for the whole frame, against the camera's move d0 -> d1. Round 18: for a phase-locked repeat too. A
            // repeat is a copy (nothing real is lost), but its slot shows the span stream's in-between, and an in-between of
            // what the camera does not explain is a blend: MEASURED (vgate quick, TV anime, Animation On) a repeat inside a fast
            // turn of a plane (25-29 codes of change a frame) was laid in with ghosted clouds and a doubled wing edge. Held, the
            // slot shows the repeated drawing, as with the route off.
            {
                std::vector<uint8_t> all(n, 1);
                uint32_t interior = 0;
                const uint32_t redrawn = RedrawnAtEnd(all, *g0, *g1, int(std::lround(r.vx)), int(std::lround(r.vy)), thr, &interior, rfAt(d1), true);
                r.redrawn = PartRedrawn(redrawn, minC);
                if (stats && stats->trace && stats->parts.size() < 4096) stats->parts.push_back({ s, r.d0, r.d1, r.cells, interior, redrawn, r.redrawn ? 1u : 0u });
                if (r.redrawn && stats) ++stats->redrawn;
            }
            out.push_back(std::move(r));
            return out;
        }
    }
    // the keys count a cell inside a moving object as changed (RegionFrame::moved, round 13): unchanged there is no hold,
    // so the flat inside of a drawing that moves at s is not keyed as held, and at its held frames it joins its own span
    std::vector<std::pair<int, int>> key(n, {0, 0});
    for (size_t i = 0; i < n; ++i) {
        if (fs->changedOrMoved(i)) continue;
        int k0 = 0;
        for (size_t k = 0; k < back.size(); ++k) if (back[k]->changedOrMoved(i)) { k0 = int(k) + 1; break; }
        if (!k0) continue;
        int k1 = 0;
        for (size_t k = 0; k < ahead.size(); ++k) if (ahead[k]->changedOrMoved(i)) { k1 = int(k) + 1; break; }
        if (!k1) continue;
        key[i] = {k0, k1};
    }
    // Objects, not cells (the research critique C1: per-cell keys split one drawing into several spans at different
    // phases, because edge and shading cells cross the threshold at different frames). 1. a 3x3 majority filter on the
    // key map; 2. 8-connected objects of keyed cells, each taking its cells' majority key, unless another key holds
    // kLayerCells cells and a quarter of the object (a second layer in contact, kept apart). Objects with the same key
    // share one span-stream frame.
    {
        std::vector<std::pair<int, int>> k2 = key;
        for (int y = 0; y < int(H); ++y)
            for (int x = 0; x < int(W); ++x) {
                const size_t i = size_t(y) * W + x;
                if (!key[i].first) continue;
                std::pair<int, int> cand[9]; int cnt[9] = {}, nk = 0;
                for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
                    const int xx = x + q, yy = y + j;
                    if (xx < 0 || yy < 0 || xx >= int(W) || yy >= int(H)) continue;
                    const auto& kk = key[size_t(yy) * W + xx];
                    if (!kk.first) continue;
                    int f = 0; while (f < nk && cand[f] != kk) ++f;
                    if (f == nk) cand[nk++] = kk;
                    ++cnt[f];
                }
                int best = 0; for (int f = 1; f < nk; ++f) if (cnt[f] > cnt[best]) best = f;
                if (cnt[best] > 4) k2[i] = cand[best];
            }
        std::vector<int> label(n, -1);
        std::vector<uint32_t> stack, members;
        for (size_t i0 = 0; i0 < n; ++i0) {
            if (!k2[i0].first || label[i0] >= 0) continue;
            members.clear(); stack.assign(1, uint32_t(i0)); label[i0] = 1;
            while (!stack.empty()) {
                const uint32_t c = stack.back(); stack.pop_back(); members.push_back(c);
                const int x = int(c % W), y = int(c / W);
                for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
                    const int xx = x + q, yy = y + j;
                    if (xx < 0 || yy < 0 || xx >= int(W) || yy >= int(H)) continue;
                    const size_t d = size_t(yy) * W + xx;
                    if (k2[d].first && label[d] < 0) { label[d] = 1; stack.push_back(uint32_t(d)); }
                }
            }
            // round 13, the object test: an object that moved at s with a moving neighbour is no hold
            if (gPrev && KeyedObjectMoved(*fs, *gPrev, *gs, members)) { for (uint32_t c : members) key[c] = {0, 0}; continue; }
            // a part is an object of at least kMinGroupShare of the cells (round 13: per object, not per key summed over
            // objects: an edge parallel to a motion, a sliver of a moving drawing, threshold flicker are no part however
            // many of them share a key)
            if (members.size() < objMin) { for (uint32_t c : members) key[c] = {0, 0}; continue; }
            std::vector<std::pair<std::pair<int, int>, uint32_t>> votes;
            for (uint32_t c : members) { bool f = false; for (auto& v : votes) if (v.first == k2[c]) { ++v.second; f = true; break; } if (!f) votes.push_back({k2[c], 1u}); }
            auto major = std::max_element(votes.begin(), votes.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
            // the object's span must be one the group loop below can plan (its cadence cap, the gates over (d0, d1], the
            // phase): measured on the engine test's held disc, the majority key's span crossed a cut frame and the whole
            // drawing was lost while a key with a later d0 passed. When the majority's span fails and another voted key's
            // passes, the best-voted passing key leads and the failing keys get no vote (else the cells holding them keep
            // their dead key); when none passes nothing changes.
            {
                auto spanOk = [&](std::pair<int, int> kk) {
                    const int a0 = kk.first, a1 = kk.second;
                    if (uint64_t(a0) > s) return false;
                    uint64_t d0 = s - uint64_t(a0); const uint64_t d1 = s + uint64_t(a1);
                    uint32_t cap = kCadenceCap;
                    if (hist) {
                        // the object's own cells only (every third index, as the group loop's Median samples): the same
                        // value as a scan over all n cells, without a full-grid pass per tried key
                        std::vector<float> cv;
                        for (uint32_t c : members) if (c % kSampleStep == 0 && k2[c] == kk) { const float x = hist->At(c, s); if (x > 0.f) cv.push_back(x); }
                        if (!cv.empty()) {
                            std::nth_element(cv.begin(), cv.begin() + cv.size() / 2, cv.end());
                            const float cc = cv[cv.size() / 2];
                            if (cc >= kHeld.cadenceMin) cap = std::clamp<uint32_t>(uint32_t(std::lround(cc)) + 1, 2u, kCadenceCap);
                        }
                    }
                    if (uint32_t(a0 + a1) > cap) { if (uint64_t(a1) >= cap) return false; d0 = d1 - cap; }
                    for (uint64_t j = d0 + 1; j <= d1; ++j) { const RegionFrame* f = rfAt(j); if (!f || bad(f)) return false; }
                    const float t = float(double(s - d0) / double(d1 - d0));
                    return t > 0.f && t < 1.f;
                };
                if (!spanOk(major)) {
                    std::vector<uint8_t> pass(votes.size(), 0);
                    int bestPass = -1;
                    for (size_t q = 0; q < votes.size(); ++q) {
                        pass[q] = (votes[q].first != major && spanOk(votes[q].first)) ? 1 : 0;   // the majority already failed
                        if (pass[q] && (bestPass < 0 || votes[q].second > votes[size_t(bestPass)].second)) bestPass = int(q);
                    }
                    if (bestPass >= 0) {
                        major = votes[size_t(bestPass)].first;
                        for (size_t q = 0; q < votes.size(); ++q) if (!pass[q]) votes[q].second = 0;
                    }
                }
            }
            const uint32_t keepApart = std::max<uint32_t>(kLayerCells, uint32_t(members.size() / 4));
            // with the cadence history a second layer is kept apart only when its own cadence differs (two characters in
            // contact on twos and threes); the same cadence is the same object split by threshold flicker
            float majorCad = 0.f;
            if (hist) {
                std::vector<float> v;
                for (size_t q = 0; q < members.size(); q += std::max<size_t>(1, members.size() / kHeld.cadenceSamples)) if (k2[members[q]] == major) { const float c = hist->At(members[q], s); if (c > 0) v.push_back(c); }
                if (!v.empty()) { std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end()); majorCad = v[v.size() / 2]; }
            }
            for (auto& v : votes) {
                if (v.first == major || v.second < keepApart) continue;
                if (hist && majorCad > 0.f) {
                    std::vector<float> c;
                    for (size_t q = 0; q < members.size(); q += std::max<size_t>(1, members.size() / kHeld.cadenceSamples)) if (k2[members[q]] == v.first) { const float cc = hist->At(members[q], s); if (cc > 0) c.push_back(cc); }
                    if (!c.empty()) { std::nth_element(c.begin(), c.begin() + c.size() / 2, c.end()); if (std::fabs(c[c.size() / 2] - majorCad) < kHeld.cadenceMatch) v.second = 0; }
                }
            }
            for (uint32_t c : members) {
                uint32_t mine = 0; for (auto& v : votes) if (v.first == k2[c]) mine = v.second;
                key[c] = mine >= keepApart ? k2[c] : major;
            }
        }
    }
    std::vector<std::pair<std::pair<int, int>, uint32_t>> groups;
    for (size_t i = 0; i < n; ++i) {
        if (!key[i].first) continue;
        bool found = false;
        for (auto& g : groups) if (g.first == key[i]) { ++g.second; found = true; break; }
        if (!found) groups.push_back({key[i], 1u});
    }
    const uint32_t minCells = uint32_t(kMinGroupShare * double(n)) + 1;
    std::sort(groups.begin(), groups.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    size_t pairsUsed = 0;
    std::vector<std::pair<uint64_t, uint64_t>> pairList;
    std::vector<std::pair<size_t, RepairGroup>> subs;   // substitution sub-parts (parent index), placed after the whole parts
    for (const auto& g : groups) {
        if (out.size() >= kMaxGroups) break;
        const int k0 = g.first.first, k1 = g.first.second;
        if (g.second < minCells) continue;
        RepairGroup r;
        r.d0 = s - uint64_t(k0); r.d1 = s + uint64_t(k1);
        const uint32_t span = uint32_t(k0 + k1);
        // a span longer than the part's cadence (measured, research P2: its median interval + 1 for 2-2-3 timing; else
        // kCadenceCap) is a hold: only its last `cap` frames move (d0 moves to d1 - cap)
        uint32_t cap = kCadenceCap;
        if (hist) {
            const auto gk = g.first;
            const float c = hist->Median(s, n, [&](size_t i) { return key[i] == gk; }, 3);
            if (c >= kHeld.cadenceMin) cap = std::clamp<uint32_t>(uint32_t(std::lround(c)) + 1, 2u, kCadenceCap);
        }
        if (span > cap) { if (uint64_t(k1) >= cap) continue; r.d0 = r.d1 - cap; }
        // gates over (d0, d1]
        bool ok = true;
        for (uint64_t j = r.d0 + 1; j <= r.d1 && ok; ++j) { const RegionFrame* f = rfAt(j); ok = f && !bad(f); }
        if (!ok) continue;
        r.t = ShapePhase(float(double(s - r.d0) / double(r.d1 - r.d0)), shape);
        if (!(r.t > 0.f && r.t < 1.f)) continue;
        r.w = W; r.h = H;
        // the camera from d0: c(s) and c(d1) (sums of the per-frame shifts)
        float csx = 0, csy = 0, c1x = 0, c1y = 0, cS = 1.f;   // cS: the camera's scale from d0 to s (push-ins)
        for (uint64_t j = r.d0 + 1; j <= r.d1; ++j) { const RegionFrame* f = rfAt(j); if (j <= s) { csx += f->dx; csy += f->dy; cS *= f->scale; } c1x += f->dx; c1y += f->dy; }
        const float cxm = 0.5f * float(W - 1), cym = 0.5f * float(H - 1);
        const CellGrid* g0 = gridAt(r.d0); const CellGrid* g1 = gridAt(r.d1);
        if (!g0 || !g1 || !g0->ok() || !g1->ok() || g0->w != W || g1->w != W || g0->h != H || g1->h != H) continue;
        // the group's cells, with the anchor test against d0 (unmoved or with the camera since d0)
        const bool camMoved = std::fabs(csx) + std::fabs(csy) >= 0.25f || std::fabs(cS - 1.f) > 0.001f;
        std::vector<uint8_t> cells(n, 0);
        int x0 = int(W), y0 = int(H), x1 = -1, y1 = -1;
        double resSum = 0;
        for (size_t i = 0; i < n; ++i) {
            if (key[i] != g.first) continue;
            const int x = int(i % W), y = int(i / W);
            float e = std::fabs(gs->v[i] - g0->v[i]);
            if (camMoved) e = std::min(e, std::fabs(gs->v[i] - g0->sample(cxm + (float(x) - cxm - csx) / cS, cym + (float(y) - cym - csy) / cS)));
            if (e > thr) continue;
            cells[i] = 1; ++r.cells; resSum += e;
            x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
        }
        if (r.cells < minCells) continue;
        r.residual = float(resSum / r.cells);
        // the group's motion d0 -> d1: block match of its cells on the two cell grids (+-16 cells): every second offset on
        // a sparse sample of the cells, then +-1 around the best on a denser one (about 1/30 of a full search)
        {
            std::vector<uint32_t> sparse, dense;
            const int area = (x1 - x0 + 1) * (y1 - y0 + 1);
            const int st = std::max(2, int(std::sqrt(double(area) / 1500.0))), sd = std::max(1, st / 2);
            for (int y = y0; y <= y1; y += sd) for (int x = x0; x <= x1; x += sd) {
                const uint32_t c = uint32_t(y) * W + uint32_t(x);
                if (!cells[c]) continue;
                dense.push_back(c);
                if ((y - y0) % st == 0 && (x - x0) % st == 0) sparse.push_back(c);
            }
            if (sparse.size() < 16) sparse = dense;
            auto cost = [&](const std::vector<uint32_t>& set, int dx, int dy) {
                double e = 0;
                for (uint32_t c : set) e += std::fabs(g1->at(int(c % W) + dx, int(c / W) + dy) - g0->v[c]);
                return set.empty() ? kNoError : e / double(set.size());
            };
            double best = kNoError; int bx = 0, by = 0;
            for (int dy = -16; dy <= 16; dy += 2) for (int dx = -16; dx <= 16; dx += 2) { const double e = cost(sparse, dx, dy); if (e < best) { best = e; bx = dx; by = dy; } }
            const int cx = bx, cy = by; best = kNoError;
            for (int dy = cy - 1; dy <= cy + 1; ++dy) for (int dx = cx - 1; dx <= cx + 1; ++dx) { const double e = cost(dense, dx, dy); if (e < best) { best = e; bx = dx; by = dy; } }
            r.vx = float(bx); r.vy = float(by);
        }
        // round 16: a redrawn part (no coherent move d0 -> d1) is not laid in: it holds its drawing until the next one
        {
            uint32_t interior = 0;
            const uint32_t redrawn = RedrawnAtEnd(cells, *g0, *g1, int(r.vx), int(r.vy), thr, &interior, rfAt(r.d1));
            const bool held = PartRedrawn(redrawn, minCells);
            if (stats && stats->trace && stats->parts.size() < 4096) stats->parts.push_back({ s, r.d0, r.d1, r.cells, interior, redrawn, held ? 1u : 0u });
            // the verdict is kept with the part, not applied here: the parts differ a little from frame to frame (the keys),
            // so a span could be laid in at one held frame and held at the next (a step forward and back); the host decides
            // once per span, at its first frame (source_repair.cpp repairWith, spanDecision)
            r.redrawn = held;
            if (held && stats) ++stats->redrawn;
        }
        // a part that moves with the camera: the camera residual (the span stream places it at lerp(c(d0), c(d1), t))
        if (std::fabs(c1x) + std::fabs(c1y) >= 0.5f && std::fabs(r.vx - c1x) + std::fabs(r.vy - c1y) <= kHeld.followCells) {
            r.shiftX = csx - r.t * c1x; r.shiftY = csy - r.t * c1y;
        }
        // the sweep: every group cell along +-(v) (the footprints at d0 and d1 and the positions between), then a dilation
        // of 2 cells (the feather plus the camera's sub-cell error stay outside the part); only around the group's box
        const int steps = int(std::ceil(std::max(std::fabs(r.vx), std::fabs(r.vy)))) + 1;
        const int reach = steps + 3;
        const int bx0 = std::max(0, x0 - reach), by0 = std::max(0, y0 - reach), bx1 = std::min(int(W) - 1, x1 + reach), by1 = std::min(int(H) - 1, y1 + reach);
        std::vector<uint8_t> sweep(n, 0);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                if (!cells[size_t(y) * W + x]) continue;
                for (int k = -steps; k <= steps; ++k) {
                    const int xx = x + int(std::lround(r.vx * k / float(steps))), yy = y + int(std::lround(r.vy * k / float(steps)));
                    if (xx >= 0 && yy >= 0 && xx < int(W) && yy < int(H)) sweep[size_t(yy) * W + xx] = 1;
                }
            }
        r.mask.assign(n, 0);
        const int dil = 2;
        // where the part itself is at s: its footprint (held since d0) and its footprint at its phase (t v plus the camera
        // residual), each with the dilation. Round 13: anywhere else a cell that moved at s (RegionFrame::moved, or a
        // changed cell its mover's translation explains: RegionFrame::motion) belongs to a moving object and keeps the
        // frame's own picture, the real drawing, sweep or not; where the part is, the part is laid in as before (a held
        // part over a layer that moves on its own stays whole).
        std::vector<uint8_t> partAt;
        const bool knowsMotion = fs->moved.size() == n && fs->motion.size() == n;
        if (knowsMotion) {
            partAt.assign(n, 0);
            const int tx = int(std::lround(r.t * r.vx + r.shiftX)), ty = int(std::lround(r.t * r.vy + r.shiftY));
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    if (!cells[size_t(y) * W + x]) continue;
                    for (int j = -dil; j <= dil; ++j) for (int q = -dil; q <= dil; ++q) {
                        const int xa = x + q, ya = y + j, xb = xa + tx, yb = ya + ty;
                        if (xa >= 0 && ya >= 0 && xa < int(W) && ya < int(H)) partAt[size_t(ya) * W + xa] = 1;
                        if (xb >= 0 && yb >= 0 && xb < int(W) && yb < int(H)) partAt[size_t(yb) * W + xb] = 1;
                    }
                }
        }
        // Ownership-aware carving (critique C5): inside the sweep (the part's old and new footprints and the way between)
        // nothing else is carved; in the dilation band only changes that motion does not explain are (sparkles, flashes, a
        // light pulse): a cell that matches d0 moved by the camera is a background scrolling on ones, which the span
        // stream interpolates correctly (carving it would leave the part's d0 outline behind: a ghost edge).
        std::vector<uint32_t> subCand; std::vector<uint64_t> subM;
        for (int y = by0; y <= by1; ++y)
            for (int x = bx0; x <= bx1; ++x) {
                bool on = false;
                for (int j = -dil; j <= dil && !on; ++j) for (int i = -dil; i <= dil && !on; ++i) {
                    const int xx = x + i, yy = y + j;
                    on = xx >= 0 && yy >= 0 && xx < int(W) && yy < int(H) && sweep[size_t(yy) * W + xx];
                }
                if (!on) continue;
                const size_t c = size_t(y) * W + x;
                if (cells[c]) { r.mask[c] = 255; continue; }
                if (knowsMotion && !partAt[c] && (fs->moved[c] || fs->motion[c])) { ++r.carved; continue; }
                uint32_t nc = 0; uint64_t m = 0;
                for (uint64_t j = r.d0 + 1; j < r.d1; ++j) if (rfAt(j)->changed[c]) { ++nc; m = j; }
                if (nc == 0) { r.mask[c] = 255; continue; }
                if (sweep[c]) {
                    r.mask[c] = 255;
                    if (nc == 1 && m <= s) { subCand.push_back(uint32_t(c)); subM.push_back(m); }   // a redraw inside the part (decided below)
                    continue;
                }
                const float moved = std::fabs(gs->v[c] - g0->sample(cxm + (float(x) - cxm - csx) / cS, cym + (float(y) - cym - csy) / cS));
                if (moved <= thr) { r.mask[c] = 255; continue; }
                ++r.carved;
            }
        r.pairFrom = r.d0;
        // Substitution (critique C6): only a compact blob inside the part that was redrawn once at m and then held (a
        // mouth, an eye, a hand pose) takes the pair (m, d1), as its own sub-part at the same phase; the body keeps (d0, d1)
        RepairGroup sub;
        if (subCand.size() >= kMinSubstitution) {
            std::vector<uint8_t> isCand(n, 0);
            for (uint32_t c : subCand) isCand[c] = 1;
            std::vector<uint32_t> best, cur, st;
            for (uint32_t c0 : subCand) {
                if (isCand[c0] != 1) continue;
                cur.clear(); st.assign(1, c0); isCand[c0] = 2;
                while (!st.empty()) {
                    const uint32_t c = st.back(); st.pop_back(); cur.push_back(c);
                    const int x = int(c % W), y = int(c / W);
                    for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
                        const int xx = x + q, yy = y + j;
                        if (xx < 0 || yy < 0 || xx >= int(W) || yy >= int(H)) continue;
                        const size_t d = size_t(yy) * W + xx;
                        if (isCand[d] == 1) { isCand[d] = 2; st.push_back(uint32_t(d)); }
                    }
                }
                if (cur.size() > best.size()) best = cur;
            }
            if (best.size() >= kMinSubstitution && best.size() * 2 <= r.cells) {
                uint64_t m = 0;
                for (size_t q = 0; q < subCand.size(); ++q) for (uint32_t c : best) if (subCand[q] == c) m = std::max(m, subM[q]);
                sub = r; sub.pairFrom = m; sub.mask.assign(n, 0); sub.cells = uint32_t(best.size()); sub.carved = 0;
                for (uint32_t c : best) {
                    const int x = int(c % W), y = int(c / W);
                    for (int j = -1; j <= 1; ++j) for (int q = -1; q <= 1; ++q) {
                        const int xx = x + q, yy = y + j;
                        if (xx >= 0 && yy >= 0 && xx < int(W) && yy < int(H)) { sub.mask[size_t(yy) * W + xx] = 255; r.mask[size_t(yy) * W + xx] = 0; }
                    }
                }
                r.substituted = sub.substituted = uint32_t(best.size());
            }
        }
        // the step signature (critique C4): the part's cells change by a drawing step at d0 and at d1
        {
            const CellGrid* gp0 = r.d0 > 0 ? gridAt(r.d0 - 1) : nullptr; const CellGrid* gp1 = gridAt(r.d1 - 1);
            std::vector<float> a0, a1;
            const size_t stride = std::max<size_t>(1, r.cells / 2000);
            size_t q = 0;
            for (size_t i = 0; i < n; ++i) if (cells[i] && (q++ % stride) == 0) {
                if (gp0 && gp0->ok() && gp0->v.size() == n) a0.push_back(std::fabs(g0->v[i] - gp0->v[i]));
                if (gp1 && gp1->ok() && gp1->v.size() == n) a1.push_back(std::fabs(g1->v[i] - gp1->v[i]));
            }
            auto med = [](std::vector<float>& v) { if (v.empty()) return 0.f; std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end()); return v[v.size() / 2]; };
            r.stepD0 = med(a0); r.stepD1 = med(a1); r.thr = thr;
            if (sub.cells) { sub.stepD0 = r.stepD0; sub.stepD1 = r.stepD1; sub.thr = thr; sub.residual = r.residual; }
        }        const std::pair<uint64_t, uint64_t> pr{r.pairFrom, r.d1};
        if (std::find(pairList.begin(), pairList.end(), pr) == pairList.end()) {
            if (pairsUsed >= kMaxPairs) continue;
            pairList.push_back(pr); ++pairsUsed;
        }
        out.push_back(std::move(r));
        // a substitution sub-part waits until every whole part has its place (a blob inside one character must not
        // take the pair of another character: two characters on twos out of phase, a mouth redrawn in one of them)
        if (sub.cells) subs.push_back({out.size() - 1, std::move(sub)});
    }
    for (auto& [parent, sp] : subs) {
        const std::pair<uint64_t, uint64_t> ps{sp.pairFrom, sp.d1};
        const bool havePair = std::find(pairList.begin(), pairList.end(), ps) != pairList.end();
        if (out.size() < kMaxGroups && (havePair || pairsUsed < kMaxPairs)) {
            if (!havePair) { pairList.push_back(ps); ++pairsUsed; }
            out.push_back(std::move(sp));
        } else {   // no room: the blob stays in its body's span (as before the substitution rule)
            auto& pm = out[parent].mask;
            for (size_t i = 0; i < pm.size() && i < sp.mask.size(); ++i) if (sp.mask[i]) pm[i] = 255;
            out[parent].substituted = 0;
        }
    }
    AssignOwners(out);
    return out;
}

// ---- the full cascade (research P8, critique C7) ----
// A part's pair ends at its next drawing d1 > s. Where d1 itself has held parts (a limb on threes on a body on twos: at
// the body's drawing d1 the limb is held), the pair's end shows those parts at their held place, not at their own phase,
// and the repaired s inherits that stale end. So d1 is repaired first (its own plan), and s's parts take the REPAIRED d1
// (d0 and the substitution frame are behind s and already repaired in place). d1 <= s + kLookahead and d1's plan needs
// kLookahead more frames classified: the planner, the queue and the ingress ring look kCascadeLookahead ahead. The span
// search itself (PlanRepairs) and the whole-frame re-timer keep kLookahead (BuildMultiplier, so no larger graph).
// One level only: d1's own parts use d1's unrepaired future ends (a second level would need 9 frames of lookahead).
inline constexpr int kCascadeLookahead = 2 * kLookahead;
// the frames to repair before s (its parts' future ends), in order
inline std::vector<uint64_t> CascadeEnds(const std::vector<RepairGroup>& groups, uint64_t s)
{
    std::vector<uint64_t> e;
    for (const auto& g : groups) if (g.d1 > s && std::find(e.begin(), e.end(), g.d1) == e.end()) e.push_back(g.d1);
    std::sort(e.begin(), e.end());
    return e;
}

// ---- span streams that only make the midpoint of a pair (AMD AMF FRC, FSR 3.1 frame generation: 2x black boxes) ----
// Phase t is reached by halving: call 1 makes M = mid(A, B) (t 0.5), call 2 mid(A, M) (0.25) or mid(M, B) (0.75), ...
// Twos (t 0.5) and fours (0.25, 0.5, 0.75) are exact; threes (1/3, 2/3) get 0.25 / 0.75 at depth 2: an error of 1/12 of
// the span (0.25 source frames), steps 0.25 / 0.5 / 0.25 of the span instead of 1/3 each, so the part still moves on
// every frame (stall ratio 0.5 instead of 0 with the drawing held). Depth 3 would give 0.375 / 0.625 (error 1/24 of the
// span) for a third call on a third-generation picture: not worth its softness.
struct MidpointPlan {
    int calls = 0;           // midpoint calls (1..depth)
    float t = 0.5f;          // the phase reached
    uint8_t side[4] = {};    // per call after the first: 0 = (lo, previous mid), 1 = (previous mid, hi)
};
inline MidpointPlan PlanMidpoints(float t, int depth = 2)
{
    MidpointPlan p;
    float lo = 0.f, hi = 1.f;
    depth = std::clamp(depth, 1, 4);
    for (int i = 0; i < depth; ++i) {
        const float m = 0.5f * (lo + hi);
        p.calls = i + 1; p.t = m;
        if (std::fabs(t - m) < 1e-3f || i + 1 == depth) break;
        if (t < m) { hi = m; p.side[i + 1] = 0; } else { lo = m; p.side[i + 1] = 1; }
    }
    return p;
}

// Animation evidence for the live-action gate. Anime repeats a drawing to the noise floor: a frame is evidence when it
// is wholly held, or when a repair group's cells match their drawing at d0 almost exactly (residual under
// kExactResidual over kExactShare of the picture). Live action has neither: its "held" regions are near-still, not
// repeated (measured offline: 0.1 % of the partly changed frames of a live-action episode, 10 to 20 % on TV anime and
// films, plus their wholly held frames: 1.6 % live action, 11 to 44 % anime). The gate
// opens partial repairs (a wholly held frame is always repaired, as the whole-frame re-timer always re-times it).
inline constexpr float kExactResidual = 1.0f;
inline constexpr double kExactShare = 0.005;   // of the cells (650 at 1080p): a part, not a few quiet cells
// a drawing held exactly between two drawing steps (the step signature): live action moves continuously, with no
// exact hold between two large steps; near-still live-action regions are exact but have no steps
inline bool IsExactRepeat(const RepairGroup& g)
{
    return g.residual < kExactResidual && double(g.cells) >= kExactShare * double(g.w) * double(g.h) && std::min(g.stepD0, g.stepD1) >= kHeld.exactStepRatio * g.thr;
}
// Round 17: drawn animation is proven by exact PARTIAL holds, not by wholly held frames alone. The live-action gate
// (CadenceEvidence over wholly held frames and exact partial holds) opens only while exact partial holds make at least
// kPartialShare of the frames of their own window (at least 48 frames seen): a game capture or a camera recording with
// dropped frames holds whole frames only (MEASURED: 0 exact partial holds in 518 frames of a game capture, 289 of them
// wholly held), drawn animation holds its layers (TV anime: 20 in 230, 8.7 %). Round 19, with a part's cells counted as
// they are (the per-object rules gone): the game 3 in 515 (0.6 %), that anime 52 in 314 (17 %), the gate open and closed
// on the same windows of every clip checked (TV anime, the game, SD and 2160p library segments). CHOSEN: 2 % (a quarter of that anime's
// share; the game's 0 % is the case it must reject).
inline constexpr double kPartialShare = 0.02;
inline bool DrawnEvidence(bool gateOpen, size_t partialFrames, double partialRatio)
{
    return gateOpen && partialFrames >= kHeld.evidenceMinFrames &&partialRatio >= kPartialShare;
}
// Round 18: the content gate of everything the armed route may change in a frame (the source repair's lay-ins, the
// re-timer's drops where no span stream runs, the hold compose's drawn treatment: line art, held objects). Animation On
// (heldFrames 2) forces the route's ARMING only (RouteArmed); what it changes is decided by the content exactly as in Auto:
// the drawn evidence. MEASURED (round 17, Animation On with every span admitted): with the setting as the gate, partly held
// lay-ins changed real frames of a game capture (69 damaged slots) and of TV anime (176-197 new-drawing slots, a band along
// the top edge) where Auto's gate, closed on the same frames, changed none. The setting is a parameter only so a test can
// show that it opens nothing.
inline bool ContentGate(uint32_t heldFrames, bool evidenceOpen, size_t partialFrames, double partialRatio)
{
    (void)heldFrames;
    return DrawnEvidence(evidenceOpen, partialFrames, partialRatio);
}
// What one planned frame pushes into the two evidence windows (pushcore pushDrawnEvidence): a wholly held frame or an
// exact partial hold is drawn evidence, an exact partial hold alone the partial evidence; round 16: a phase-locked repeat
// (a pulldown) says nothing about drawings
struct DrawnPush { bool evidence = false, partial = false; };
inline DrawnPush DrawnEvidencePush(bool repeat, bool wholly, bool exact) { return { !repeat && (wholly || exact), !repeat && !wholly && exact }; }
// Round 18: which REAL frames the source repair may lay anything into: a wholly held frame (nothing in it changed since
// its drawing) and a phase-locked repeat (a copy of the frame before). A PARTLY held frame (a new drawing in one place, a
// held part in another) steps aside: nothing is laid in, so its held parts show their source drawing until their next
// one, as with the route off. MEASURED (Animation On, every span admitted, the gate opened by the setting): the partly
// held lay-ins changed 132-155 of 347 new-drawing slots of drawn TV anime and 43-45 of 158 of a game capture, and were
// the whole of that damage (0 and 1 left with them off); the damaged frames' changed share ran from 14 to 90 % of the
// picture, so no share rule separates them. With the drawn evidence as the only gate (Auto with every span admitted) a
// partly held lay-in still doubled a face's lines on an SD cartoon and changed a TV anime's real frames where the evidence
// opened for a moment: the evidence says whether the content is drawn, not whether a partly held frame's lay-in is safe.
inline bool LayInAllowed(bool wholly, bool repeat) { return wholly || repeat; }
// Round 18: which PARTS of such a frame may be laid in: only the whole-frame plan (a phase-locked repeat: a copy of the
// frame before, laid in as the in-between of the steps around it; a wholly held frame in a camera pan: the whole picture
// moved by the camera). A part of the per-cell plan (a character drawn on twos over a still background) steps aside: its
// in-between comes from the span stream, which blends what moved and what was redrawn, and the redraw test cannot prove
// a drawn part rigid (it allows up to a part's worth of unexplained cells). MEASURED (Auto, the content gate open, the
// partly held frames already stepping aside): doubled legs of a walking girl on held real frames of TV anime (vgate quick,
// 30.064 / 30.230 s) and a doubled arm on another (27.995 s, 1 of 2 reps), each laid in with 86-124 unexplained cells
// of 1700-1950 judged. Without it these held frames show their source drawing, as with the route off.
inline bool LayInPart(const RepairGroup& g) { return g.whole; }
// Round 17: may the source repair start a span of this frame (source_repair.cpp repairWith)? With the drawn evidence (or
// Animation On) any part; without it only a phase-locked repeat (RepeatCadence: a copy of the frame before, by
// measurement) and a wholly held frame inside a locked cadence (CadenceLock: a regular held / distinct pattern, a clean
// pulldown repeat or a steady frame rate; irregular dropped frames of a game or a recording do not lock).
enum class RepairGateWhy : uint8_t { Closed = 0, Drawn = 1, Repeat = 2, LockedCadence = 3 };
inline RepairGateWhy RepairGate(bool drawn, bool wholly, bool repeat, bool cadenceLocked)
{
    if (drawn) return RepairGateWhy::Drawn;
    if (repeat) return RepairGateWhy::Repeat;
    if (wholly && cadenceLocked) return RepairGateWhy::LockedCadence;
    return RepairGateWhy::Closed;
}
class CadenceEvidence {
public:
    explicit CadenceEvidence(size_t window = kHeld.evidenceWindow) : m_window(window) {}
    void Push(bool evidence) { m_v.push_back(evidence); m_n += evidence; if (m_v.size() > m_window) { m_n -= m_v.front(); m_v.pop_front(); } }
    void Reset() { m_v.clear(); m_n = 0; }
    size_t Size() const { return m_v.size(); }
    double Ratio() const { return m_v.empty() ? 0.0 : double(m_n) / double(m_v.size()); }
    // open once 48 frames (2 s) were seen with at least kOpen evidence; closes below kClose (hysteresis)
    static constexpr double kOpen = 0.10, kClose = 0.06;
    bool Animation()
    {
        if (m_v.size() < kHeld.evidenceMinFrames) return m_open = false;
        const double r = Ratio();
        m_open = m_open ? r >= kClose : r >= kOpen;
        return m_open;
    }
    bool Open() const { return m_open; }   // as the last Animation() decided
    // round 16 (RouteGate, CadenceLock): the window counts as open from here; its close rule (kClose) applies as usual
    void ForceOpen() { m_open = true; }
    // round 8b (pushcore_routeState / routeAdopt): the window as it is, oldest first, and back
    size_t Window() const { return m_window; }
    const std::deque<bool>& Values() const { return m_v; }
    void Restore(const std::deque<bool>& v, bool open)
    {
        m_v = v;
        while (m_v.size() > m_window) m_v.pop_front();
        m_n = size_t(std::count(m_v.begin(), m_v.end(), true));
        m_open = open;
    }
private:
    size_t m_window;
    std::deque<bool> m_v;
    size_t m_n = 0;
    bool m_open = false;
};

// One decision for a source frame (in source order).
struct Action {
    enum Kind { Submit, Drop } kind = Submit;
    uint64_t frame = 0;          // the caller's sequence number of the source frame
    uint32_t multiplier = 0;     // Submit: the graph's per-call multiplier for the pair that ends at this frame
    uint32_t gap = 1;            // Submit: source frames since the frame given to the graph before (1 = plain)
};

class Retimer {
public:
    void Configure(uint32_t k, uint32_t graphMultiplier, int lookahead = kLookahead)
    {
        m_k = std::max<uint32_t>(1, k); m_cap = std::max<uint32_t>(1, graphMultiplier); m_look = std::max(0, lookahead);
        Reset();
    }
    bool Reset() { const bool s = m_still; m_held.clear(); m_last = -1; m_newest = -1; m_still = false; return s; }   // true: a still was on
    // Round 15a: a new multiplier on the running graph (no higher than the graph's own, the cap): the frames waiting for
    // their next drawing keep waiting (no Reset); every later call uses k (pushcore re-asks the calls already queued)
    void SetK(uint32_t k) { m_k = std::max<uint32_t>(1, std::min(k, m_cap)); }
    uint32_t K() const { return m_k; }
    uint32_t Cap() const { return m_cap; }
    // frames waiting for the next distinct one (their pictures must stay alive)
    size_t Waiting() const { return m_held.size(); }
    bool Waits(uint64_t frame) const { return std::find(m_held.begin(), m_held.end(), frame) != m_held.end(); }

    // the next source frame (consecutive sequence numbers; discontinuity: a seek, a gap, the first frame); everyK: the rule at any k (Next), else k < 2 passes frames through
    void Push(uint64_t frame, bool held, bool discontinuity, std::vector<Action>& out, bool everyK = false)
    {
        if (m_k < 2 && !everyK) { out.push_back({ Action::Submit, frame, m_k, 1 }); m_last = int64_t(frame); return; }
        if (discontinuity || m_last < 0 || int64_t(frame) != m_newest + 1) {
            Flush(out);
            m_still = false;
            submit(frame, 1, out);
            m_newest = int64_t(frame);
            return;
        }
        m_newest = int64_t(frame);
        if (!held) {
            const uint32_t g = uint32_t(int64_t(frame) - m_last);
            if (!m_held.empty() && g == m_held.size() + 1) {
                for (uint64_t h : m_held) out.push_back({ Action::Drop, h, 0, 0 });
                m_held.clear();
                ++m_spans;
                submit(frame, g, out);
            } else {
                Flush(out);
                submit(frame, 1, out);
            }
            m_still = false;
            return;
        }
        if (m_still) { submit(frame, 1, out); return; }
        m_held.push_back(frame);
        if (m_held.size() > size_t(m_look)) {
            // longer than the lookahead: a still picture, shown as it is
            m_still = true;
            Flush(out);
        }
    }
    // the frames that wait go to the graph as they are (a still, the end of the stream, a seek)
    void Flush(std::vector<Action>& out)
    {
        for (uint64_t h : m_held) submit(h, 1, out);
        m_held.clear();
    }
    uint64_t Spans() const { return m_spans; }
    // a route that drops repeats itself (VLC): a new frame's span (StillEnd: only the still's last interval moves), or the intervals a repeat shows the last picture for now (0: waits)
    struct Step { enum Kind { New = 0, Repeat = 1, StillEnd = 2, StillStart = 3 } kind = New; int span = 1, shown = 0; };
    Step Next(uint64_t frame, bool repeat, bool gap)
    {
        const bool was = m_still; std::vector<Action> acts; Push(frame, repeat, gap, acts, true);
        Step r{ !was && m_still ? Step::StillStart : Step::Repeat };
        for (const auto& a : acts)
            if (a.kind == Action::Submit && (repeat || a.frame == frame)) { if (repeat) ++r.shown; else r = { was && !gap ? Step::StillEnd : Step::New, int(a.gap) }; }
        return r;
    }

private:
    void submit(uint64_t frame, uint32_t g, std::vector<Action>& out)
    {
        out.push_back({ Action::Submit, frame, CallMultiplier(g, m_k, m_cap), g });
        m_last = int64_t(frame);
    }
    uint32_t m_k = 1, m_cap = 1;
    int m_look = kLookahead;
    std::deque<uint64_t> m_held;
    int64_t m_last = -1, m_newest = -1;
    bool m_still = false;
    uint64_t m_spans = 0;
};

// ---- a lazy VFG Low span stream for the parts the budget would drop ----
// Over the budget the repair admits one new span per frame (the largest part first) and drops the rest. A VFG Low call
// costs about 0.84-1.09 ms at 1080p against 2.2-2.8 ms for Medium (5090 priors), so such a part can often still be
// repaired, a little softer. The Low stream is a third VFG effect (~265 MB at 1080p): it is made only after the budget
// has dropped spans several times recently, only with at least 1 GB of video memory free, and released again once it
// has had nothing to do for a while. Decisions stay per span (a span never switches stream half way).
inline constexpr uint64_t kLowMinFreeBytes = 1ull << 30;   // free local video memory (budget - usage) to make it
inline constexpr double kLowCostShare = 0.4;                // prior: Low call / main call (until measured)
inline constexpr uint32_t kLowWindow = 240;                 // source frames: the drop history
inline constexpr uint32_t kLowWantDrops = 3;                // budget drops in that window before it is made
inline constexpr uint32_t kLowIdleFrames = 600;             // source frames without a Low span: released
enum class SpanRoute : uint8_t { Drop = 0, Main = 1, Low = 2 };
class LowSpanPolicy {
public:
    // once per source frame that goes through the repair
    void Frame()
    {
        m_drops.push_back(0);
        if (m_drops.size() > kLowWindow) { m_dropSum -= m_drops.front(); m_drops.pop_front(); }
        ++m_idle;
    }
    // A new span the budget would drop (one new span was admitted this frame already and graph + repair is over the
    // budget): Low when the Low stream runs, none went to it this frame yet, and the graph leaves room for one Low call
    // (lowMs measured, else the prior share of the main stream's p95). Otherwise it is dropped and counted.
    SpanRoute RouteOverBudget(bool lowReady, double graphP95, double mainRepP95, double lowMs, double budgetMs, bool lowAdmittedThisFrame)
    {
        const double est = lowMs > 0 ? lowMs : (mainRepP95 > 0 ? kLowCostShare * mainRepP95 : 1.0);
        if (lowReady && !lowAdmittedThisFrame && graphP95 + est <= budgetMs) { m_idle = 0; ++m_lowSpans; return SpanRoute::Low; }
        if (!m_drops.empty()) { ++m_drops.back(); ++m_dropSum; }
        ++m_dropped;
        return SpanRoute::Drop;
    }
    // make it now? (the main stream above Low, enough recent drops, enough free memory, not made, not failed before)
    bool WantCreate(bool mainAboveLow, bool exists, bool failed, uint64_t freeBytes) const
    {
        return mainAboveLow && !exists && !failed && m_dropSum >= kLowWantDrops && freeBytes >= kLowMinFreeBytes;
    }
    // Round 12b: make it with the full graph instead (pushcore_open, right after the main span stream, before the first
    // frame), when that graph arms from its first frame (willArm: RouteArmed with the quick-start graph's gate as the
    // handover will carry it; EagerLowWanted below). In the first armed animated clip of a session the lazy make
    // (+0.65-1.0 s after the arm, 180-311 ms) fell inside a cluster of drops while the filter's output queue was down to
    // 1 (windows 4-10); the open runs while the quick graph still plays with a full queue. A graph that will not arm
    // (live action: the gate is not armed) gets none (no idle work); otherwise the lazy make's own conditions (the main
    // stream above Low, enough free memory, not made yet).
    static bool WantEager(bool mainAboveLow, bool willArm, bool exists, uint64_t freeBytes)
    {
        return mainAboveLow && willArm && !exists && freeBytes >= kLowMinFreeBytes;
    }
    void Created() { m_idle = 0; }
    // release it now? (made, and no Low span for kLowIdleFrames frames: the budget has room again, or the graph alone
    // leaves no room even for Low)
    bool WantRelease(bool exists) const { return exists && m_idle >= kLowIdleFrames; }
    void Reset() { m_drops.clear(); m_dropSum = 0; m_idle = 0; }
    uint32_t RecentDrops() const { return m_dropSum; }
    uint64_t LowSpans() const { return m_lowSpans; }
    uint64_t Dropped() const { return m_dropped; }
private:
    std::deque<uint32_t> m_drops;
    uint32_t m_dropSum = 0, m_idle = 0;
    uint64_t m_lowSpans = 0, m_dropped = 0;
};

// Share of held frames over the last `window` source frames (animation detection: TV anime on twos holds 30-60 %,
// live action and 3D CG at 24 distinct ~0).
class HeldRatio {
public:
    explicit HeldRatio(size_t window = kHeld.evidenceWindow) : m_window(window) {}
    void Push(bool held) { m_v.push_back(held); m_n += held; if (m_v.size() > m_window) { m_n -= m_v.front(); m_v.pop_front(); } }
    void Reset() { m_v.clear(); m_n = 0; }
    size_t Size() const { return m_v.size(); }
    double Ratio() const { return m_v.empty() ? 0.0 : double(m_n) / double(m_v.size()); }
private:
    size_t m_window;
    std::deque<bool> m_v;
    size_t m_n = 0;
};

// ---- the held-frame route's arming (Animation Auto: PushCoreSettings.heldFrames 1) ----
// The route (the re-timing queue and its lookahead, the planner, the hold compose, the source repair) adds latency and
// work to every frame, so in Auto it runs only once held drawings are found: until then frames go to the graph as with
// Animation Off and only the held-frame test (PushCoreHeld.h, one small GPU pass and 32 bytes read back) runs.
// The measurement is the Retimer's own span rule on the strict whole-frame test (IsHeld): a run of 1..kLookahead held
// frames closed by a distinct frame is held drawings (twos, threes, fours); a longer run is a still (a pause, a held shot)
// and is not counted at all, as the Retimer shows it as it is. The share of such frames over the last frames goes through
// CadenceEvidence (its window, its 48-frame minimum and its open / close hysteresis, 10 % / 6 %): on twos half the frames
// are evidence, on threes two thirds; live action has next to none (HeldFrames.h: 1.6 % wholly held frames on a
// live-action episode, mostly near-still shots, whose runs are longer than the lookahead).
// heldFrames 2 (Animation On) is armed from the first frame and never disarmed, except on the quick-start graph (RouteArmed
// below): there it starts once the full setup takes over (round 8, the user's decision).
//
// Round 16 (arming latency): the window above dilutes new evidence with what came before (240 frames; measured on TV
// anime: 7.3 s from twos on screen to the arm after a stretch of motion). A cadence that is LOCKED is evidence on its own:
// the held / distinct pattern of the frames repeats exactly with a period P of 2..6 frames for half a second and at least five periods (the
// stretch RepeatCadence locks on), every period has a distinct frame and no held run is longer than the lookahead (twos
// 2, threes 3, twos or ones of 24 fps drawings in 29.97 5). Live action has no such pattern (single near-still frames at
// random spacings; stills are runs longer than the lookahead); a regular burst of single held frames further apart than
// six frames is no animation cadence. A lock arms at once and opens the window (from there the window's close rule
// decides, so a short lock does not flip the route on and off).
class CadenceLock {
public:
    static constexpr int kMinPeriod = 2, kMaxPeriod = 6, kLockFrames = 15;
    static constexpr int Frames(int P) { return std::max(kLockFrames, kHeld.lockPeriods * P); }   // at least five periods (four let random single held frames at 8-10 % lock 9-11 times in 40000, five never: notes)
    void Reset() { m_f.clear(); }
    // one frame in source order (compared = false: a discontinuity, the pattern starts over)
    bool Push(bool compared, bool held)
    {
        if (!compared) { Reset(); return false; }
        m_f.push_back(held ? 1 : 0);
        while (m_f.size() > size_t(Frames(kMaxPeriod))) m_f.pop_front();
        for (int P = kMinPeriod; P <= kMaxPeriod; ++P) if (Locked(P)) return true;
        return false;
    }
private:
    bool Locked(int P) const
    {
        const size_t W = size_t(Frames(P));
        if (m_f.size() < W) return false;
        const size_t a = m_f.size() - W;
        for (size_t i = a + size_t(P); i < m_f.size(); ++i) if (m_f[i] != m_f[i - size_t(P)]) return false;
        int held = 0, run = 0, maxRun = 0;
        for (size_t i = a; i < a + size_t(P); ++i) held += m_f[i];
        if (held == 0 || held == P) return false;          // a distinct and a held frame in every period
        for (size_t i = a; i < m_f.size(); ++i) { run = m_f[i] ? run + 1 : 0; maxRun = std::max(maxRun, run); }
        return maxRun <= kLookahead;                        // no still inside
    }
    std::deque<uint8_t> m_f;
};

class RouteGate {
public:
    explicit RouteGate(size_t window = kHeld.evidenceWindow) : m_ev(window) {}
    void Reset() { m_ev.Reset(); m_lock.Reset(); m_locked = false; m_run = 0; m_still = false; m_armed = false; m_frames = 0; m_armedFrames = 0; m_arms = 0; m_disarms = 0; m_maxRatio = 0; }
    // one source frame's test result in source order; compared = false: a discontinuity or no result (the run breaks).
    // Returns true when the decision changed with this frame.
    bool Push(bool compared, bool held)
    {
        ++m_frames;
        m_locked = m_lock.Push(compared, held);
        if (!compared) { flush(false); m_still = false; push(false); }
        else if (held) {
            // longer than the lookahead: a still (a pause, a held shot), which says nothing about drawings either way:
            // not counted (inside animation it does not dilute the evidence, in live action it adds none)
            if (!m_still && ++m_run > uint32_t(kLookahead)) { m_still = true; m_run = 0; }
        } else { flush(true); m_still = false; push(false); }
        const bool was = m_armed;
        if (m_locked) m_ev.ForceOpen();   // round 16: a locked cadence arms at once (see CadenceLock)
        m_armed = m_ev.Animation() || m_locked;
        if (m_ev.Size() >= kHeld.evidenceMinFrames) m_maxRatio = std::max(m_maxRatio, m_ev.Ratio());
        if (m_armed) ++m_armedFrames;
        if (m_armed != was) { if (m_armed) ++m_arms; else ++m_disarms; return true; }
        return false;
    }
    bool Armed() const { return m_armed; }
    bool Locked() const { return m_locked; }   // round 16: the last frame's cadence lock
    double Ratio() const { return m_ev.Ratio(); }
    size_t Size() const { return m_ev.Size(); }
    double MaxRatio() const { return m_maxRatio; }
    uint64_t Frames() const { return m_frames; }
    uint64_t ArmedFrames() const { return m_armedFrames; }
    uint32_t Arms() const { return m_arms; }
    uint32_t Disarms() const { return m_disarms; }
    // Round 8 (the user's decision "Wait for the full setup."): the full graph takes the quick graph's gate at the handover
    // (pushcore_routeHandover). The evidence (the window, the open run, a still in progress, the open / closed hysteresis
    // state) is the quick graph's; the per-instance counts start again, with one arm counted when it comes in armed (the
    // full graph's summary then says "armed 1 time(s)" for an arm at its first frame). The source frame at the handover
    // goes to both graphs: the full graph's first one is a discontinuity, so it breaks the open run as a seek does (one
    // frame of the window, the gate's rule for any discontinuity).
    void CarryFrom(const RouteGate& q)
    {
        m_ev = q.m_ev; m_lock = q.m_lock; m_locked = q.m_locked; m_run = q.m_run; m_still = q.m_still; m_armed = q.m_armed;
        m_frames = 0; m_armedFrames = 0; m_arms = m_armed ? 1u : 0u; m_disarms = 0;
        m_maxRatio = m_ev.Size() >= kHeld.evidenceMinFrames ? m_ev.Ratio() : 0.0;
    }
    // Round 8b: the same carry with one instance alive at a time (mpv's content re-decide closes the quick graph before it
    // opens the next one): the state CarryFrom copies, as a versioned blob in the host's buffer (pushcore_routeState) and
    // back (pushcore_routeAdopt). Layout, little-endian: u32 magic 'PMG1', u32 version 1, u32 bytes (the whole blob),
    // u32 window, u32 count, u32 open run, u8 still, u8 evidence open, u8 armed, u8 0, then count bits oldest first (bit
    // i % 8 of byte i / 8). Adopt refuses, and changes nothing, on a wrong magic, version, size, window or field value.
    static constexpr uint32_t kStateMagic = 0x31474D50u, kStateVersion = 1u, kStateHeader = 28u;
    static constexpr size_t StateBytes(size_t count) { return kStateHeader + (count + 8 - 1) / 8; }
    std::vector<uint8_t> Export() const
    {
        const auto& v = m_ev.Values();
        const uint32_t count = uint32_t(v.size()), bytes = uint32_t(StateBytes(count));
        std::vector<uint8_t> b(bytes, 0);
        auto put = [&](size_t at, uint32_t x) { for (int i = 0; i < 4; ++i) b[at + size_t(i)] = uint8_t(x >> (8 * i)); };
        put(0, kStateMagic); put(4, kStateVersion); put(8, bytes); put(12, uint32_t(m_ev.Window())); put(16, count); put(20, m_run);
        b[24] = m_still ? 1 : 0; b[25] = m_ev.Open() ? 1 : 0; b[26] = m_armed ? 1 : 0; b[27] = 0;
        for (uint32_t i = 0; i < count; ++i) if (v[i]) b[kStateHeader + i / 8] |= uint8_t(1u << (i % 8));
        return b;
    }
    bool Adopt(const uint8_t* p, size_t size)
    {
        if (!p || size < kStateHeader) return false;
        auto get = [&](size_t at) { uint32_t x = 0; for (int i = 0; i < 4; ++i) x |= uint32_t(p[at + size_t(i)]) << (8 * i); return x; };
        const uint32_t magic = get(0), version = get(4), bytes = get(8), window = get(12), count = get(16), run = get(20);
        if (magic != kStateMagic || version != kStateVersion || bytes > size || window != uint32_t(m_ev.Window()) || count > window ||
            bytes != StateBytes(count) || run > uint32_t(kLookahead) || p[24] > 1 || p[25] > 1 || p[26] > 1 || p[27] != 0) return false;
        std::deque<bool> v;
        for (uint32_t i = 0; i < count; ++i) v.push_back(((p[kStateHeader + i / 8] >> (i % 8)) & 1u) != 0);
        m_ev.Restore(v, p[25] != 0);
        m_run = run; m_still = p[24] != 0; m_armed = p[26] != 0;
        m_frames = 0; m_armedFrames = 0; m_arms = m_armed ? 1u : 0u; m_disarms = 0;
        m_maxRatio = m_ev.Size() >= kHeld.evidenceMinFrames ? m_ev.Ratio() : 0.0;
        return true;
    }
private:
    void push(bool e) { m_ev.Push(e); }
    void flush(bool evidence) { for (uint32_t i = 0; i < m_run; ++i) push(evidence); m_run = 0; }
    CadenceEvidence m_ev;
    CadenceLock m_lock;            // round 16: the pattern of the last frames (not in the state blob: it locks again in half a second)
    bool m_locked = false;
    uint32_t m_run = 0;            // held frames since the last distinct one, not yet pushed (their span is not closed)
    bool m_still = false;
    bool m_armed = false;
    uint64_t m_frames = 0, m_armedFrames = 0;
    uint32_t m_arms = 0, m_disarms = 0;
    double m_maxRatio = 0;
};

// Is the route armed on this instance? Animation On (heldFrames 2) always, Animation Auto (1) by the gate; never on the
// quick-start graph (PUSHCORE_FLAG_QUICK_GRAPH, round 8, the user's decision "Wait for the full setup."): arming there
// grew the look-ahead 3 -> 7 on a graph already at its presentation deadline while the full graph was being built (run
// 20261130-003008: F3's 62.5 ms gap at 4.671 s, F2's 91 ms at 4.33 s). Its gate keeps measuring (RouteGate::CarryFrom
// hands the evidence to the full graph); the live flash / impact hold (transientsWanted) is not part of this rule.
// P40: heldFrames 3 (PUSHCORE_HELD_FLASH_ONLY, Animation Off) never arms: only the live flash / impact test runs.
inline constexpr uint32_t kHeldFlashOnly = 3;
inline bool RouteArmed(bool haveSettings, uint32_t heldFrames, bool gateArmed, bool quickGraph)
{
    return haveSettings && !quickGraph && heldFrames != kHeldFlashOnly && (heldFrames >= 2 || gateArmed);
}

// Round 12b: the gate a full graph's open can see before its handover. pushcore keeps the live quick-start graphs
// (opened with PUSHCORE_FLAG_QUICK_GRAPH, until their handover or close) with their device, stream and whether their gate
// is armed now; the full graph opened on the same device for the same stream will take that gate at the handover
// (pushcore_routeHandover). Exactly one such quick graph: its gate; none, or several that cannot be told apart: not armed.
struct QuickGateSeen { const void* device = nullptr; uint32_t width = 0, height = 0, format = 0; bool armed = false; };
inline bool QuickGateArmedFor(const std::vector<QuickGateSeen>& live, const void* device, uint32_t width, uint32_t height, uint32_t format)
{
    int n = 0; bool armed = false;
    for (const auto& q : live)
        if (q.device == device && q.width == width && q.height == height && q.format == format) { ++n; armed = q.armed; }
    return n == 1 && armed;
}
// ... and whether that full graph makes the Low span stream with its open (LowSpanPolicy::WantEager): the route runs on
// it (heldFrames != 0), the quick graph's gate found held drawings (the content, also with Animation On: a forced route
// over live action gets no eager stream), so the graph arms from its first frame (RouteArmed), and it is not a quick graph
inline bool EagerLowWanted(bool haveSettings, uint32_t heldFrames, bool quickGateArmed, bool quickGraph, bool mainAboveLow, bool exists, uint64_t freeBytes)
{
    const bool willArm = heldFrames != 0 && quickGateArmed && RouteArmed(haveSettings, heldFrames, quickGateArmed, quickGraph);
    return !quickGraph && LowSpanPolicy::WantEager(mainAboveLow, willArm, exists, freeBytes);
}

// ---- the planner hand-off: may source frame seq go to the graph? ----
// The submit thread's view of the planner (taken under its lock). The rule never waits: a frame waits in the queue only
// while a plan it needs is still being made. Before this rule the submit thread waited up to 100 ms (in poll, under the
// caller's lock) for a plan that could not come: the cascade (CascadeEnds) takes the plans of a frame's future ends ahead
// of time, so when such a frame reached the graph its own plan was gone and it waited for the 250 ms idle flush, then
// 100 ms per frame (measured: 13-16 fps delivered instead of 216 on live action, whose every frame is a future end).
struct PlanView {
    bool havePlan = false;       // its plan is there (not taken yet)
    bool repairedAhead = false;  // repaired already as a future end of a frame before it (its plan was used then)
    bool anyQueued = false;      // a frame was classified (queued to the planner) in this epoch
    uint64_t lastQueued = 0;     // the newest such frame
    bool anyDone = false;        // the planner finished a plan in this epoch
    uint64_t lastDone = 0;       // the newest finished plan (plans are made in source order)
};
// final: the stream paused or ended, or the route went off (nothing new will be classified for a while).
// cascade: the frame's parts' future ends (<= seq + kLookahead) are repaired first, from their own plans: those must be
// finished too, or the cascade would have to wait for them.
// The route disarmed with the live flash / impact hold on (Animation Auto, live action): the pair (s-1, s) needs the marks
// of s, which need the picture means of s+1 and s+2 (a two-frame flash); so frame s goes to the graph once the test results
// up to s + kTransientLookahead are read, or at the end (final). No planner, no re-timing: two frames of latency.
inline constexpr int kTransientLookahead = 2;
inline bool TransientReady(uint64_t seq, bool final, bool anyStat, uint64_t lastStat)
{
    return final || (anyStat && lastStat >= seq + uint64_t(kTransientLookahead));
}
// The presentation deadline of what waits in the queue (the caller's stream clock, extrapolated from its submits): the
// next outputs due are those of the pair after the last frame the graph was given (or, before any, the head frame's own);
// when the clock plus the graph's measured cost reaches it, the waiting frames go now, as they are (the end of a stream,
// the quick graph after the handover, a decoder that stalls: nothing waits past its own deadline for frames that do not
// come). Without a clock (callers that pass none) only the idle rule applies.
// P343 (P342: on the running 8x graph the zero-margin rule released the waiting frames just in time for the graph's p95,
// with nothing left for the hand-off to the deliverer: every generated frame then came 3-7 ms late for 0.75-1.9 s): the
// release comes a margin earlier, one generated-frame output interval (source interval / multiplier) + 2 ms; at 8x on a
// 240 Hz display (30 fps source) 1000/240 + 2 = 6.17 ms. Without generated frames (multiplier 1) the margin is the 2 ms
// only, never a whole source interval. Costs latency only (the look-ahead frames go a little sooner), no picture change.
inline constexpr double kReleaseMarginExtraMs = 2.0;
inline double ReleaseMarginMs(double sourceIntervalMs, uint32_t multiplier)
{
    const double out = multiplier >= 2 && sourceIntervalMs > 0 ? sourceIntervalMs / double(multiplier) : 0.0;
    return out + kReleaseMarginExtraMs;
}
// <= 0: past it
inline double DeadlineLeftMs(double nowStreamMs, double graphCostMs, bool anySent, double lastSentPtsMs, double headPtsMs, double marginMs = 0.0)
{
    const double target = anySent ? lastSentPtsMs : headPtsMs;
    return target - (nowStreamMs + std::max(0.0, graphCostMs) + std::max(0.0, marginMs));
}
// Round 6 (c): the flash test's reads while the route is not armed (the quick graph, and every stream until held drawings
// are found). pushcore reads a queued frame's test results on the host's submit thread, and a read that waits for the GPU
// holds that thread (and the host's lock round pushcore, so its output polls) while the GPU is busy, e.g. with the full
// graph being built at start-up. So a result is read without a wait, and the frame stays at the head of the queue until
// it is in; a read waits only when it has to:
//  - final: the pump releases the waiting frames as they are (the deadline, the idle rule, the route switching): the
//    frame would otherwise go without its numbers;
//  - nearDeadline: the deadline rule one source interval ahead (the result has to be in by the time the deadline would
//    release the frames, which it does with the numbers read so far);
//  - more than half of the detector's result ring unread (a later run would overwrite an unread result; detectorRead's rule).
// The numbers, and the order they reach the transient test in, are those of a read that always waits, so the hold
// decision is unchanged (rows queue/reads-* of tests/data/held.txt); only when the CPU waits for them changes.
inline bool TransientReadMustWait(bool final, bool nearDeadline, size_t unread, size_t ringSize)
{
    return final || nearDeadline || unread > ringSize / 2;
}
// Round 12 (mpcfix, the held-frame route's arm at 10x): the ARMED queue's reads. Before, an armed read waited for the
// GPU whenever a second frame was queued behind it, on the host's submit thread and under the host's lock round
// pushcore, so the host's output polls (of both graphs at a quick-start handover) waited too. Measured on ad198e5
// (window 8, run 20261130-191749, mpcfix): those waits came only on the graphs that took over at the handover (F2 23
// waits / 107.6 ms in all, longest 11.7 ms; F2L 10 / 74.4 / 12.0; F3 15 / 147.0 / 24.7), none on the graphs after a
// reload and none at 5x (F2x5); the generated frames dropped late at the arm came on those graphs only (F2L: all 24 in
// the first 0.72 s), while the next graph at the same 10x with the route armed lost none in its steady seconds. The lock
// is the inferred link (the same one round 6 (c) took out of the flash test's reads). Now a read waits only at the
// release (final: the deadline, the idle rule, the route switching) or with more than half the result ring unread: a
// subset of the old waits (no wait ahead of the deadline: that rule stays the flash test's). Same reads, same numbers,
// same order: only when the CPU waits for them changes, so the re-timing decisions are those of a read that always waits.
inline bool ArmedReadMustWait(bool final, size_t unread, size_t ringSize)
{
    return final || unread > ringSize / 2;
}
// P351 (P349 (3a): on the running graph's arm the queue stayed in the presentation-deadline state, where final was true,
// so every armed read waited for the GPU on the host's submit thread under the host's lock round pushcore; the core lock
// stayed busy from the arm to the swap and the frames went at the deadline): in the DEADLINE state (final only because
// the deadline is reached: not the end of stream / idle rule, not the queue switching off, not a drain) an armed read
// never waits, not even for the result ring. A result already in is used. One not in yet: the frame stays at the head
// (read later) while older frames are still queued ahead of it (they feed the graph first); once it is itself the oldest
// queued frame it goes now, answered "not comparable" (as a result that is not there). The other finals wait as before.
// Wait = a waiting read; Later = no wait, the frame stays while its result is not in; NotKnown = no wait, the frame goes
// as not comparable when its result is not in.
enum class ArmedReadMode : uint8_t { Wait, Later, NotKnown };
inline ArmedReadMode ArmedReadModeOf(bool final, bool deadlineOnly, bool oldestQueued, size_t unread, size_t ringSize)
{
    if (final && deadlineOnly) return oldestQueued ? ArmedReadMode::NotKnown : ArmedReadMode::Later;
    return ArmedReadMustWait(final, unread, ringSize) ? ArmedReadMode::Wait : ArmedReadMode::Later;
}
// One queued frame's two compares (s against s - 1, then s against s - 2), read in order. A result is consumed when it is
// read, so the first one is kept here while the second is not in yet (a retry must not lose it).
struct TransientRead {
    bool have1 = false;
    DiffStats d1;
};
// read1 / read2: bool(DiffStats& out, bool wait), true = answered (HeldDetector::read). Returns false when a result is not
// in yet and !wait (ask again later), true when the frame's numbers are complete: d (the first compare; invalid when not
// compared or not answered after a wait), d2 / have2 (the second, read only for a valid first compare, as the transient
// test uses it).
template <class R1, class R2>
inline bool ReadTransientPair(TransientRead& st, bool compared, bool compared2, bool wait, R1&& read1, R2&& read2, DiffStats& d, DiffStats& d2, bool& have2)
{
    if (compared && !st.have1) {
        DiffStats x;
        if (!read1(x, wait)) { if (!wait) return false; x = {}; }
        st.have1 = true; st.d1 = x;
    }
    d = compared ? st.d1 : DiffStats{};
    have2 = false; d2 = {};
    if (compared && d.valid && compared2) {
        DiffStats y;
        if (read2(y, wait)) { have2 = true; d2 = y; }
        else if (!wait) return false;
    }
    return true;
}
// The drain before a reload (PushCoreApi.drain; round 5). A reload drops what pushcore still holds:
// the queue's source frames (the held-frame route's look-ahead, up to a dozen; the flash test's two) and the outputs not
// handed out yet; measured at the 9bf476f retest: 10-18 source frames never shown at every Auto reload in MPC-HC, 6 at
// mpv's content re-decide. A host that wants nothing lost drains first: the queued frames go to the graph as they are
// (the pump's final), no new source frame is taken while the drain is on (canSubmit 0, submit BUSY), and the answer is
// Done once nothing is left to hand out. It stays on after that (a submit between the answer and the reload would be
// dropped again) until the reload, a flush, a close, or drain(core, 0) when the host goes on without a reload.
class DrainGate {
public:
    enum class Answer { Done, Busy, Off };
    void Start() { m_on = true; }
    void End() { m_on = false; }
    bool On() const { return m_on; }
    bool HoldsSubmits() const { return m_on; }
    // pending: source frames still queued + outputs not handed out yet (PushCoreStats.pendingFrames)
    Answer Step(uint64_t pending) const { return !m_on ? Answer::Off : pending == 0 ? Answer::Done : Answer::Busy; }
private:
    bool m_on = false;
};
// Round 16 (the user's decision 8: "Allow the multiplier to drop"; line-art protection and the sign hold stay): the core's
// hold budget sheds the two extras only when the multiplier cannot drop any more (2x, the lowest frame generation), never
// before it: above 2x, a graph over its budget is the host's Auto's to answer (it lowers the multiplier on the running
// graph, round 15a) or, with a fixed multiplier, the frame generation admission's (it reduces or skips generated frames).
// Shed while the graph's p95 + the extras' reserve is over the share (the preset's) of a source frame at 2x, back under kHeld.shedBack of it or above 2x.
inline bool HoldShed(bool shed, double graphP95Ms, double reserveMs, double intervalMs, uint32_t multiplier, double share)
{
    if (multiplier > 2 || graphP95Ms <= 0 || intervalMs <= 0) return false;
    if (!shed) return graphP95Ms + reserveMs > share * intervalMs;
    return !(graphP95Ms + reserveMs < share * kHeld.shedBack * intervalMs);
}
// P361 (P358): deadline = the presentation deadline state (pushcore pumpHeld's final && deadlineOnly). A frame whose plan
// is not made yet then goes without it (no repair / hold compose for that frame) instead of waiting past its deadline;
// after a locked-cadence arm the planner starts about 12 frames behind (12-05 13:29 on-screen check). End of stream,
// pause and the route going off (final without the deadline) keep the frame until its plan is made, as before.
inline bool PlanReady(uint64_t seq, bool final, bool cascade, const PlanView& v, bool deadline = false)
{
    if (v.repairedAhead) return true;
    if (!v.anyQueued || seq > v.lastQueued) return true;               // never classified: no plan will come
    if (v.havePlan) return final || !cascade || (v.anyDone && v.lastDone >= seq + uint64_t(kLookahead));
    if (v.anyDone && v.lastDone >= seq) return true;                   // made and gone (taken, or dropped): go on without it
    return deadline;                                                   // P361: past the deadline the frame goes without it
}
// P437 (r10-04 swap 2: 12 frames queued at the hand-over, the planner 9 frames behind, 132 ms without an output): a drain
// pumps final but not deadline-only, so a frame without its plan waited for the planner past its presentation deadline.
// The plan gate's deadline flag (PlanReady's deadline): the presentation deadline state as before (final && deadlineOnly),
// or a drain whose head is past its presentation deadline (pastDeadline: pushcore's pastDeadline(), the same rule as
// P361's). The armed reads keep their drain mode (deadlineOnly is not changed); end of stream, pause and the route going
// off without a drain keep the frame until its plan is made, as before.
inline bool PlanGateDeadline(bool final, bool deadlineOnly, bool draining, bool pastDeadline)
{
    return (final && deadlineOnly) || (draining && pastDeadline);
}
// P361 (P358, the late generated frames for ~1 s after the 8x locked-cadence arm on the ~21 ms graph): the deadline rule's
// lead (DeadlineLeftMs's graphCostMs) was the graph's GPU p95 only (23.5 ms there), while the measured graph hand-off ->
// handed-out time was 27-30 ms median: frames released at the deadline left nothing for the deliverer. The lead is now
// the larger of the graph p95 and the p95 of the measured hand-off -> first generated output handed out (this graph's
// recent batches); the measured part is capped at capMs (a stall is not a lead; capped is set when it bites). With fewer
// than kLeadMinSamples samples (a new graph) the graph p95 alone, as before.
inline constexpr size_t kLeadMinSamples = 8;
inline double DeadlineLeadMs(double graphP95Ms, double handoutP95Ms, size_t samples, double capMs, bool* capped = nullptr)
{
    const double g = std::max(0.0, graphP95Ms);
    if (capped) *capped = false;
    if (samples < kLeadMinSamples || !(handoutP95Ms > 0)) return g;
    double h = handoutP95Ms;
    if (capMs > 0 && h > capMs) { h = capMs; if (capped) *capped = true; }
    return std::max(g, h);
}

} // namespace pushmpc::held
