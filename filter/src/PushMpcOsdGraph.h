#pragma once
// P875 (graph programme R1a): the status-box graph DATA MODEL, part 1. CPU only and pure (no clock, no Windows calls):
// every time comes in as a parameter so auto_test can drive it. Not wired into the filter or the shader yet (R2 / R4).
//  - OsdFrameRing: frame ring v2, one entry per output frame handed to the renderer (and one per drop, at its drop point),
//    single writer (the deliverer), readers snapshot by index and drop the slots the writer may have overwritten meanwhile.
//  - OsdGraphPoints: ms between consecutive DELIVERED frames (drops = marks without a value), cut at a base index (file change).
//  - OsdGraphColumns: per pixel column min / max / mean / last + the value held into the column + the exact step position,
//    so a single spike survives when frames outnumber columns, and steps stay exact when they do not.
//  - OsdGraphScaleFor: top = 2x the newest target, growing in steps (3, 4, 6, 8x) at once; computed from the visible window,
//    so it shrinks exactly when the tall frame leaves it; above 8x the column is clipped and its value kept for the label.
//  - OsdGraphTargetRuns: the target line per FG level (it steps where the level changed).
#include <atomic>
#include <cstdint>
#include <cmath>
#include <vector>
#include <algorithm>

enum : uint8_t { kOsdFrReal = 0, kOsdFrGen = 1, kOsdFrSrc = 2 };                               // frame kind (deliverer it.kind)
enum : uint8_t { kOsdFlLate = 1, kOsdFlDropped = 2, kOsdFlStep = 4, kOsdFlBusy = 8 };           // per-frame flags

enum : uint8_t { kOsdTsHanded = 1, kOsdTsPresented = 2, kOsdTsShown = 4 };                   // which times a sample has
enum class OsdGraphTime : uint8_t { Handed, Presented, Shown };                                 // which one the graph plots

struct OsdFrameSample {
    int64_t qpc = 0;        // q0: Deliver start (QPC ticks) = handed to the renderer; for a drop: the drop point
    int64_t presentQpc = 0; // q1: Deliver returned (MPC-VR presents synchronously on the delivery thread = presented); 0 = none
    int64_t shownQpc = 0;   // spare: when the panel showed it (a later display-side source); 0 = none
    int64_t due = 0;        // due time (REFERENCE_TIME, 100 ns)
    uint32_t targetUs = 0;  // ideal output interval at this frame (1e6 / output rate), us
    uint8_t kind = kOsdFrReal, flags = 0, fgLevel = 0, timeSrc = kOsdTsHanded;
};
inline int64_t OsdSampleTime(const OsdFrameSample& s, OsdGraphTime t)
{
    switch (t) {
    case OsdGraphTime::Presented: return (s.timeSrc & kOsdTsPresented) ? s.presentQpc : 0;
    case OsdGraphTime::Shown: return (s.timeSrc & kOsdTsShown) ? s.shownQpc : 0;
    default: return s.qpc;
    }
}

// Single writer, many readers. Each slot = three relaxed atomics (no torn multi-field copy); the count is published with
// release. A reader copies, re-reads the count and keeps only indices the writer cannot have touched (> count2 - N):
// usable depth N - 1 (as today's kFtRing - 1).
template <uint32_t N = 8192>
struct OsdFrameRing {
    static_assert((N & (N - 1)) == 0, "ring size is a power of two");
    static constexpr uint32_t kSize = N;
    std::atomic<int64_t> qpc[N]{}, presentQpc[N]{}, shownQpc[N]{}, due[N]{};
    std::atomic<uint64_t> packed[N]{};   // targetUs | kind << 32 | flags << 40 | fgLevel << 48 | timeSrc << 56
    std::atomic<uint64_t> count{0};

    void Push(const OsdFrameSample& s) {
        const uint64_t i = count.load(std::memory_order_relaxed);
        qpc[i % N].store(s.qpc, std::memory_order_relaxed);
        presentQpc[i % N].store(s.presentQpc, std::memory_order_relaxed);
        shownQpc[i % N].store(s.shownQpc, std::memory_order_relaxed);
        due[i % N].store(s.due, std::memory_order_relaxed);
        packed[i % N].store(uint64_t(s.targetUs) | uint64_t(s.kind) << 32 | uint64_t(s.flags) << 40 | uint64_t(s.fgLevel) << 48
                            | uint64_t(s.timeSrc) << 56, std::memory_order_relaxed);
        count.store(i + 1, std::memory_order_release);
    }
    // The entries with index >= fromIndex (e.g. the file-change base), oldest first; at most N - 1.
    std::vector<OsdFrameSample> Snapshot(uint64_t fromIndex = 0) const {
        const uint64_t n1 = count.load(std::memory_order_acquire);
        uint64_t first = std::max<uint64_t>(fromIndex, n1 > N - 1 ? n1 - (N - 1) : 0);
        std::vector<OsdFrameSample> out;
        if (first >= n1) return out;
        out.reserve(size_t(n1 - first));
        for (uint64_t i = first; i < n1; ++i) {
            OsdFrameSample s;
            s.qpc = qpc[i % N].load(std::memory_order_relaxed);
            s.presentQpc = presentQpc[i % N].load(std::memory_order_relaxed);
            s.shownQpc = shownQpc[i % N].load(std::memory_order_relaxed);
            s.due = due[i % N].load(std::memory_order_relaxed);
            const uint64_t p = packed[i % N].load(std::memory_order_relaxed);
            s.targetUs = uint32_t(p); s.kind = uint8_t(p >> 32); s.flags = uint8_t(p >> 40); s.fgLevel = uint8_t(p >> 48);
            s.timeSrc = uint8_t(p >> 56);
            out.push_back(s);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t n2 = count.load(std::memory_order_relaxed);
        const uint64_t safe = n2 > N - 1 ? n2 - (N - 1) : 0;   // slots below this may have been rewritten during the copy
        if (safe > first) out.erase(out.begin(), out.begin() + ptrdiff_t(std::min<uint64_t>(safe - first, out.size())));
        return out;
    }
};

struct OsdGraphPoint {
    double t = 0;          // seconds from the window start (0 .. windowSec)
    double ms = NAN;       // interval to the previous delivered frame; NaN for a drop mark
    double targetMs = 0;   // the later frame's target
    uint8_t kind = 0, flags = 0, fgLevel = 0;
};

// Points inside [nowQpc - windowSec, nowQpc] from a snapshot (oldest first, already cut at the base index). The first
// delivered frame of the snapshot has no interval (no point); drops never break the delivered-to-delivered chain.
// `which` picks the time plotted (handed = q0, presented = q1 when the renderer presents on our thread, shown = later); a
// delivered entry without that time is skipped (no point, chain untouched); drops are always placed at their drop point (q0).
inline std::vector<OsdGraphPoint> OsdGraphPoints(const std::vector<OsdFrameSample>& s, int64_t nowQpc, double qpcFreq, double windowSec,
                                                 OsdGraphTime which = OsdGraphTime::Handed)
{
    std::vector<OsdGraphPoint> out;
    if (qpcFreq <= 0 || windowSec <= 0) return out;
    const double start = double(nowQpc) - windowSec * qpcFreq;
    int64_t prev = 0; bool havePrev = false;
    for (const OsdFrameSample& e : s) {
        const bool drop = (e.flags & kOsdFlDropped) != 0;
        const int64_t tq = drop ? e.qpc : OsdSampleTime(e, which);
        if (!drop && tq == 0) continue;
        if (!drop && !havePrev) { prev = tq; havePrev = true; continue; }
        if (double(tq) >= start && tq <= nowQpc) {
            OsdGraphPoint p;
            p.t = (double(tq) - start) / qpcFreq;
            p.ms = drop ? NAN : double(tq - prev) * 1000.0 / qpcFreq;
            p.targetMs = e.targetUs / 1000.0; p.kind = e.kind; p.flags = e.flags; p.fgLevel = e.fgLevel;
            out.push_back(p);
        }
        if (!drop) prev = tq;
    }
    return out;
}

enum : uint8_t { kOsdColNoData = 1, kOsdColClip = 2 };   // column flags (frame flags are OR'd in a separate byte)
struct OsdGraphColumn {
    float minMs = 0, maxMs = 0, meanMs = 0, lastMs = 0;   // over the samples landing in the column (count >= 1)
    float heldMs = 0;      // the value held into the column from the left (the previous sample)
    float stepFrac = 0;    // where the first sample of the column starts its step, 0..1 across the column (count >= 1)
    float targetMs = 0;    // target of the last sample in the column (or the held one)
    uint32_t count = 0;    // delivered samples in the column (0 = holds heldMs across the whole column)
    uint8_t colFlags = 0, frameFlags = 0, kinds = 0;   // kinds: bit (1 << kind) for every frame in the column, drops included
};

// One column per pixel over [0, windowSec]. Count 0 holds the entering value (a flat step), count 1 is a step at stepFrac,
// count >= 2 keeps min / max / mean / last (the band), so one spike is never lost to decimation. Columns before the first
// sample are kOsdColNoData.
inline std::vector<OsdGraphColumn> OsdGraphColumns(const std::vector<OsdGraphPoint>& pts, double windowSec, unsigned columns)
{
    std::vector<OsdGraphColumn> c(columns);
    if (!columns || windowSec <= 0) return c;
    for (auto& k : c) k.colFlags = kOsdColNoData;
    std::vector<double> sum(columns, 0.0);
    for (const OsdGraphPoint& p : pts) {
        const double x = p.t * columns / windowSec;   // exact on column boundaries (t = 2.0 of 4 s on 240 columns = 120)
        const unsigned i = unsigned(std::clamp(x, 0.0, double(columns) - 1e-9));
        OsdGraphColumn& k = c[i];
        k.frameFlags |= p.flags; k.kinds |= uint8_t(1u << (p.kind & 7));
        if (std::isnan(p.ms)) continue;
        const float v = float(p.ms);
        if (k.count == 0) { k.minMs = k.maxMs = k.heldMs = v; k.stepFrac = float(std::clamp(x - i, 0.0, 1.0)); }
        else { k.minMs = std::min(k.minMs, v); k.maxMs = std::max(k.maxMs, v); }
        sum[i] += v; k.lastMs = v; k.targetMs = float(p.targetMs); ++k.count;
    }
    bool have = false; float held = 0, heldT = 0;
    for (unsigned i = 0; i < columns; ++i) {
        OsdGraphColumn& k = c[i];
        if (have) { k.heldMs = held; k.colFlags &= uint8_t(~kOsdColNoData); }
        if (k.count) {
            k.meanMs = float(sum[i] / k.count);
            k.colFlags &= uint8_t(~kOsdColNoData);
            have = true; held = k.lastMs; heldT = k.targetMs;
        } else if (have) {
            k.minMs = k.maxMs = k.meanMs = k.lastMs = held; k.targetMs = heldT;
        }
    }
    return c;
}

struct OsdGraphScale {
    float topMs = 0;       // the graph's top edge
    int mult = 2;          // top = mult x target
    float targetMs = 0;    // the target the scale multiplies (the newest sample's)
    bool clipped = false;  // some visible value is above 8x target
    float clipMaxMs = 0;   // the tallest clipped value (printed at the top edge)
    int clipColumn = -1;   // its column
};

// Stateless over the visible columns (samples AND the values held into them), so the top grows the moment a frame needs it and
// shrinks exactly when that frame has left the window: no pumping, no timers. A value equal to a step fits (tiny epsilon).
// Clipped columns get kOsdColClip.
inline OsdGraphScale OsdGraphScaleFor(std::vector<OsdGraphColumn>& cols, double newestTargetMs)
{
    OsdGraphScale s; s.targetMs = float(newestTargetMs);
    if (newestTargetMs <= 0) return s;
    float mx = 0;
    for (const auto& k : cols) if (!(k.colFlags & kOsdColNoData)) mx = std::max(mx, std::max(k.maxMs, k.heldMs));
    static const int steps[] = { 2, 3, 4, 6, 8 };
    s.mult = 8;
    for (int m : steps) if (mx <= m * newestTargetMs * (1.0 + 1e-6)) { s.mult = m; break; }
    s.topMs = float(s.mult * newestTargetMs);
    for (size_t i = 0; i < cols.size(); ++i) {
        OsdGraphColumn& k = cols[i];
        if (k.colFlags & kOsdColNoData) continue;
        if (std::max(k.maxMs, k.heldMs) > s.topMs * (1.0f + 1e-6f)) {
            k.colFlags |= kOsdColClip; s.clipped = true;
            const float v = std::max(k.maxMs, k.heldMs);
            if (v > s.clipMaxMs) { s.clipMaxMs = v; s.clipColumn = int(i); }
        }
    }
    return s;
}

// The target line as runs of equal target, in columns [from, to); it steps where the FG level (target) changed.
struct OsdGraphTargetRun { unsigned from = 0, to = 0; float targetMs = 0; };
inline std::vector<OsdGraphTargetRun> OsdGraphTargetRuns(const std::vector<OsdGraphColumn>& cols)
{
    std::vector<OsdGraphTargetRun> r;
    for (unsigned i = 0; i < cols.size(); ++i) {
        if ((cols[i].colFlags & kOsdColNoData) || cols[i].targetMs <= 0) continue;
        if (!r.empty() && r.back().to == i && r.back().targetMs == cols[i].targetMs) { r.back().to = i + 1; continue; }
        r.push_back({ i, i + 1, cols[i].targetMs });
    }
    return r;
}
