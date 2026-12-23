#pragma once
// P875 / P876 (graph programme R1a / R1b): the status-box graph DATA MODEL. CPU only and pure (no clock, no Windows calls):
// every time comes in as a parameter so logic_test can drive it. The filter draws the graph from it (OsdGraphLive; osd.cpp) and
// the shader mirrors the drawing.
//  - OsdFrameRing: frame ring v2, one entry per output frame handed to the renderer (and one per drop, at its drop point):
//    q0 = handed (Deliver start), q1 = presented (Deliver returned; MPC-VR presents on the delivery thread).
//    Single writer (the deliverer); readers snapshot by index and drop the slots the writer may have overwritten meanwhile.
//  - OsdGraphPoints: ms between consecutive DELIVERED frames for the chosen time source (handed / presented); drops =
//    marks without a value; cut at a base index (file change).
//  - OsdGraphColumns: per pixel column min / max / mean / last + the value held into the column + the exact step position,
//    so a single spike survives when frames outnumber columns, and steps stay exact when they do not.
//  - OsdGraphScaleFor: top = 2.5x the newest target (one missed frame = 2x sits inside with headroom), growing in steps
//    (3, 4, 6, 8x) at once; computed from the visible window, so it shrinks exactly when the tall frame leaves it; a value
//    exactly at a step fits; above 8x the column is clipped and its value kept for the label.
//  - P876: OsdGraphStyles (amber / purple = dropped only / step / busy per column) and the value axis' label.
//  - The ring holds 8191 usable entries: the "30 s" window covers 30 s up to ~273 fps and gets shorter above (8191 / fps s).
#include <atomic>
#include <cstdint>
#include <cmath>
#include <vector>
#include <algorithm>
#include <string>
#include <cwchar>
#include <cstring>

enum : uint8_t { kOsdFrReal = 0, kOsdFrGen = 1, kOsdFrSrc = 2 };                               // frame kind (deliverer it.kind)
enum : uint8_t { kOsdFlLate = 1, kOsdFlDropped = 2, kOsdFlStep = 4, kOsdFlBusy = 8,           // per-frame flags
                 kOsdFlRun = 16 };   // P901: the interval ending at this frame is part of an amber run (OsdGraphFloorLatch)

enum class OsdGraphTime : uint8_t { Handed, Presented };                                 // which one the graph plots

struct OsdFrameSample {
    int64_t qpc = 0;        // q0: Deliver start (QPC ticks) = handed to the renderer; for a drop: the drop point
    int64_t presentQpc = 0; // q1: Deliver returned (MPC-VR presents synchronously on the delivery thread = presented); 0 = none
    int64_t due = 0;        // due time (REFERENCE_TIME, 100 ns)
    uint32_t targetUs = 0;  // ideal output interval at this frame (1e6 / output rate), us
    uint8_t kind = kOsdFrReal, flags = 0, fgLevel = 0;
    float floorMs = NAN;    // P901: amber fill floor latched at feed time (OsdGraphFloorLatch); NaN = not stamped / no interval
};
inline int64_t OsdSampleTime(const OsdFrameSample& s, OsdGraphTime t) { return t == OsdGraphTime::Presented ? s.presentQpc : s.qpc; }

// Single writer, many readers. Each slot = four relaxed atomics (q0, q1, due, packed) (no torn multi-field copy); the count is published with
// release. A reader copies, re-reads the count and keeps only indices the writer cannot have touched (> count2 - N):
// usable depth N - 1 (as today's kFtRing - 1).
template <uint32_t N = 8192>
struct OsdFrameRing {
    static_assert((N & (N - 1)) == 0, "ring size is a power of two");
    static constexpr uint32_t kSize = N;
    std::atomic<int64_t> qpc[N]{}, presentQpc[N]{}, due[N]{};
    std::atomic<uint64_t> packed[N]{};   // targetUs | kind << 32 | flags << 40 | fgLevel << 48
    std::atomic<float> floorMs[N]{};     // P901: the sample's latched fill floor
    std::atomic<uint64_t> count{0};

    void Push(const OsdFrameSample& s) {
        const uint64_t i = count.load(std::memory_order_relaxed);
        qpc[i % N].store(s.qpc, std::memory_order_relaxed);
        presentQpc[i % N].store(s.presentQpc, std::memory_order_relaxed);
        due[i % N].store(s.due, std::memory_order_relaxed);
        packed[i % N].store(uint64_t(s.targetUs) | uint64_t(s.kind) << 32 | uint64_t(s.flags) << 40 | uint64_t(s.fgLevel) << 48,
                            std::memory_order_relaxed);
        floorMs[i % N].store(s.floorMs, std::memory_order_relaxed);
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
            s.due = due[i % N].load(std::memory_order_relaxed);
            const uint64_t p = packed[i % N].load(std::memory_order_relaxed);
            s.targetUs = uint32_t(p); s.kind = uint8_t(p >> 32); s.flags = uint8_t(p >> 40); s.fgLevel = uint8_t(p >> 48);
            s.floorMs = floorMs[i % N].load(std::memory_order_relaxed);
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
    int64_t q = 0;         // P897: the plotted time as absolute QPC (OsdGraphPoints sets it; OsdGraphColumns reads it only with a grid)
    float floorMs = NAN;   // P901: the sample's latched fill floor (copied from OsdFrameSample; flags & kOsdFlRun = part of a run)
};

// Points inside [nowQpc - windowSec, nowQpc] from a snapshot (oldest first, already cut at the base index). The first
// delivered frame of the snapshot has no interval (no point); drops never break the delivered-to-delivered chain.
// `which` picks the time plotted (handed = q0, presented = q1 when the renderer presents on our thread); a
// delivered entry without that time is skipped (no point, chain untouched); drops are always placed at their drop point (q0).
// P879: `enter` (optional) receives the last delivered interval BEFORE the window start (t = 0, ms NaN when there is none), so
// OsdGraphColumns can hold it into the columns before the first in-window sample; it is never part of the returned points (stats).
inline std::vector<OsdGraphPoint> OsdGraphPoints(const std::vector<OsdFrameSample>& s, int64_t nowQpc, double qpcFreq, double windowSec,
                                                 OsdGraphTime which = OsdGraphTime::Handed, OsdGraphPoint* enter = nullptr)
{
    std::vector<OsdGraphPoint> out;
    if (enter) *enter = OsdGraphPoint{};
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
            p.t = (double(tq) - start) / qpcFreq; p.q = tq;
            p.ms = drop ? NAN : double(tq - prev) * 1000.0 / qpcFreq;
            p.targetMs = e.targetUs / 1000.0; p.kind = e.kind; p.flags = e.flags; p.fgLevel = e.fgLevel; p.floorMs = e.floorMs;
            out.push_back(p);
        } else if (enter && !drop && double(tq) < start) {
            enter->t = (double(tq) - start) / qpcFreq; enter->q = tq;   // P896: its TRUE time (negative), so the left edge slope is right
            enter->ms = double(tq - prev) * 1000.0 / qpcFreq;
            enter->targetMs = e.targetUs / 1000.0; enter->kind = e.kind; enter->flags = e.flags; enter->fgLevel = e.fgLevel;
            enter->floorMs = e.floorMs;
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
    float excessMs = 0;    // P876: max (sample - ITS OWN target) in the column (count 0: the held sample's) -> amber rule
    float heldExcessMs = 0;   // P884: the held sample's own excess (held run / riser colour: no white edge after an amber spike)
    uint32_t count = 0;   // delivered samples in the column (0 = holds heldMs across the whole column)
    uint8_t colFlags = 0, frameFlags = 0, kinds = 0;   // kinds: bit (1 << kind) for every frame in the column, drops included
    float endMs = NAN;    // P894 (route 2): the value at the column's right edge, linear between the samples around it (NaN = none)
    float startMs = NAN;  // P896: the value at the column's LEFT edge (same rule); the packer uses it when no data column is before
    float floorMs = NAN;  // P901: amber fill floor = min latched floor of the run samples in the column (+ the held one if it is a
                          // run sample); no run sample: the floor of the last / held sample (= the line); NaN = unstamped
};

// P896 fixed grid: columns are tied to absolute time (QPC 0 + n x column width), so the picture scrolls by WHOLE columns and the
// pattern translates instead of crawling as `now` moves inside a column. Returns the shift in columns (0..1) to subtract from a
// sample's window x: ceil(u) - u, u = now in column units (computed as now x cols / (W x F), exact for whole-second windows).
inline double OsdGraphGridShift(int64_t nowQpc, double qpcFreq, double windowSec, unsigned columns)
{
    if (qpcFreq <= 0 || windowSec <= 0 || !columns) return 0.0;
    const double u = double(nowQpc) * double(columns) / (windowSec * qpcFreq);
    const double s = std::ceil(u) - u;
    return (s >= 0.0 && s < 1.0) ? s : 0.0;
}
// P897: the fixed grid in ABSOLUTE column units, one expression for samples and now: a(q) = q x cols / (W x F). A sample's column is
// floor(a(q)) - (ceil(a(now)) - cols), an integer subtraction, so the same sample lands in the same grid column in every frame (no hop
// at a rounding edge). OsdGraphColumns uses it when given a grid (else the window-relative x, unchanged).
struct OsdGraphGrid { int64_t nowQpc = 0; double qpcFreq = 0; };
inline double OsdGraphAbsCol(int64_t q, double qpcFreq, double windowSec, unsigned columns)
{
    return double(q) * double(columns) / (windowSec * qpcFreq);
}

// One column per pixel over [0, windowSec]. Count 0 holds the entering value (a flat step), count 1 is a step at stepFrac,
// count >= 2 keeps min / max / mean / last (the band), so one spike is never lost to decimation. Columns before the first
// sample are kOsdColNoData.
// P879: `enter` (from OsdGraphPoints) seeds the held value, so the left edge holds the pre-window interval instead of NoData.
inline std::vector<OsdGraphColumn> OsdGraphColumns(const std::vector<OsdGraphPoint>& pts, double windowSec, unsigned columns,
                                                   const OsdGraphPoint* enter = nullptr, const OsdGraphGrid* grid = nullptr)
{
    std::vector<OsdGraphColumn> c(columns);
    if (!columns || windowSec <= 0) return c;
    for (auto& k : c) k.colFlags = kOsdColNoData;
    std::vector<double> sum(columns, 0.0);
    std::vector<float> lastEx(columns, 0.0f);
    std::vector<float> runFl(columns, NAN), lastFl(columns, NAN);   // P901: min run floor / last sample's floor per column
    std::vector<uint8_t> lastRun(columns, 0);
    // P897: with a grid, x = a(q) - org (org = ceil(a(now)) - cols, an integer: the subtraction is exact) and the column index is
    // floor(a(q)) - org; without one, the window-relative x as before (exact on column boundaries: t = 2.0 of 4 s on 240 cols = 120)
    const bool g = grid && grid->qpcFreq > 0;
    const int64_t org = g ? int64_t(std::ceil(OsdGraphAbsCol(grid->nowQpc, grid->qpcFreq, windowSec, columns))) - int64_t(columns) : 0;
    auto X = [&](const OsdGraphPoint& p) { return g ? OsdGraphAbsCol(p.q, grid->qpcFreq, windowSec, columns) - double(org) : p.t * columns / windowSec; };
    // P896: a sample left of the fixed grid (x' < 0) is not binned; the last delivered one seeds the held value like `enter`
    OsdGraphPoint seed = enter ? *enter : OsdGraphPoint{};
    if (!enter) seed.ms = NAN;
    for (const OsdGraphPoint& p : pts) {
        const double x = X(p);
        const int64_t ix = g ? int64_t(std::floor(OsdGraphAbsCol(p.q, grid->qpcFreq, windowSec, columns))) - org : int64_t(std::floor(x));
        if (ix < 0) { if (!std::isnan(p.ms)) seed = p; continue; }
        const unsigned i = unsigned(std::min<int64_t>(ix, int64_t(columns) - 1));
        OsdGraphColumn& k = c[i];
        k.frameFlags |= p.flags; k.kinds |= uint8_t(1u << (p.kind & 7));
        if (std::isnan(p.ms)) continue;
        const float v = float(p.ms), ex = float(p.ms - p.targetMs);
        if (k.count == 0) { k.minMs = k.maxMs = k.heldMs = v; k.stepFrac = float(std::clamp(x - i, 0.0, 1.0)); k.excessMs = ex; }
        else { k.minMs = std::min(k.minMs, v); k.maxMs = std::max(k.maxMs, v); k.excessMs = std::max(k.excessMs, ex); }
        sum[i] += v; k.lastMs = v; k.targetMs = float(p.targetMs); lastEx[i] = ex; ++k.count;
        const bool run = (p.flags & kOsdFlRun) != 0;
        if (run && !std::isnan(p.floorMs)) runFl[i] = std::isnan(runFl[i]) ? p.floorMs : std::min(runFl[i], p.floorMs);
        lastFl[i] = p.floorMs; lastRun[i] = run ? 1 : 0;
    }
    bool have = false; float held = 0, heldT = 0, heldEx = 0, heldFl = NAN; bool heldRun = false;
    if (!std::isnan(seed.ms)) { have = true; held = float(seed.ms); heldT = float(seed.targetMs); heldEx = float(seed.ms - seed.targetMs);
                                heldFl = seed.floorMs; heldRun = (seed.flags & kOsdFlRun) != 0; }
    for (unsigned i = 0; i < columns; ++i) {
        OsdGraphColumn& k = c[i];
        if (have) { k.heldMs = held; k.heldExcessMs = heldEx; k.colFlags &= uint8_t(~kOsdColNoData); }
        // P901: the floor (held run sample + run samples in the column; else the last / held sample's own floor)
        float fl = runFl[i];
        if (have && heldRun && !std::isnan(heldFl)) fl = std::isnan(fl) ? heldFl : std::min(fl, heldFl);
        if (std::isnan(fl)) fl = k.count ? lastFl[i] : (have ? heldFl : NAN);
        k.floorMs = fl;
        if (k.count) {
            k.meanMs = float(sum[i] / k.count);
            k.colFlags &= uint8_t(~kOsdColNoData);
            have = true; held = k.lastMs; heldT = k.targetMs; heldEx = lastEx[i]; heldFl = lastFl[i]; heldRun = lastRun[i] != 0;
        } else if (have) {
            k.minMs = k.maxMs = k.meanMs = k.lastMs = held; k.targetMs = heldT; k.excessMs = heldEx;
        }
    }
    // P894 (route 2): endMs = the value at the right edge x = k + 1, linear between the last delivered sample at / before it and the
    // first after it (none after: the last one held; none at / before: the entering value, pinned at x = 0). Drops are skipped.
    // P896: the entering sample sits at its TRUE x (was pinned at 0); pre-grid samples join at their x' (< 0).
    std::vector<std::pair<double, double>> dv;   // (x, ms) of the delivered samples, in order
    if (enter && !std::isnan(enter->ms)) dv.emplace_back(X(*enter), enter->ms);
    for (const OsdGraphPoint& p : pts) if (!std::isnan(p.ms)) dv.emplace_back(X(p), p.ms);
    auto valueAt = [&](double b, size_t& j, float fallback) {
        while (j < dv.size() && dv[j].first <= b) ++j;
        if (j == 0) return dv.empty() ? fallback : float(dv[0].second);
        if (j == dv.size()) return float(dv[j - 1].second);
        const double xa = dv[j - 1].first, xb = dv[j].first, f = xb > xa ? (b - xa) / (xb - xa) : 1.0;
        return float(dv[j - 1].second + (dv[j].second - dv[j - 1].second) * f);
    };
    size_t j = 0, js = 0;
    for (unsigned i = 0; i < columns; ++i) {
        OsdGraphColumn& k = c[i];
        const float s = valueAt(double(i), js, k.lastMs), e = valueAt(double(i) + 1.0, j, k.lastMs);
        if (k.colFlags & kOsdColNoData) continue;
        k.startMs = s; k.endMs = e;
    }
    return c;
}

struct OsdGraphScale {
    float topMs = 0;       // the graph's top edge
    float mult = 2.5f;     // top = mult x target, mult in {2.5, 3, 4, 6, 8}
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
    static const float steps[] = { 2.5f, 3.0f, 4.0f, 6.0f, 8.0f };
    s.mult = 8.0f;
    for (float m : steps) if (mx <= m * newestTargetMs * (1.0 + 1e-6)) { s.mult = m; break; }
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

// Nearest rank on a sorted set: rank = ceil(N x num / den), in integers.
inline double OsdGraphNearestRank(const std::vector<double>& sorted, uint64_t num, uint64_t den)
{
    if (sorted.empty()) return NAN;
    const uint64_t n = sorted.size(), rank = (n * num + den - 1) / den;
    return sorted[size_t(std::clamp<uint64_t>(rank, 1, n) - 1)];
}

// Colour rules (no green). Amber: a sample more than max(1 ms, 25 % of a refresh period) over ITS OWN target (strictly greater;
// refresh unknown -> 1 ms). Purple mark: a DROPPED frame in the column only (P878: a late one is already amber by the excess rule;
// one meaning per colour). Step marker: a FG step-down / up in the column.
// Busy band: a reload / swap in progress; carried across columns without any frame until a frame says otherwise.
inline double OsdGraphAmberOverMs(double refreshHz) { return std::max(1.0, refreshHz > 0 ? 250.0 / refreshHz : 0.0); }
// P901: the amber fill floor is DATA latched at feed time: the first sample of an amber run (own excess over the amber margin, the
// same float expression OsdGraphStyles applies) latches the last non-run interval (float, = that column's lastMs); none since the
// latch started (opened mid-run) = the sample's own target; every run sample holds it; a non-run sample's floor = its own value and
// ends the run. The floor travels with the sample, so window size, run length, scroll position and ring depth do not change it.
struct OsdGraphFloorLatch {
    bool inRun = false; float floor = NAN, lastLine = NAN;
    float Next(double ms, double targetMs, double refreshHz, bool& run) {
        run = double(float(ms - targetMs)) > OsdGraphAmberOverMs(refreshHz);
        if (run) { if (!inRun) { inRun = true; floor = std::isnan(lastLine) ? float(targetMs) : lastLine; } return floor; }
        inRun = false; lastLine = float(ms);
        return lastLine;
    }
};
// Stamps floorMs + kOsdFlRun on samples in feed order with OsdGraphPoints' chain rules (time 0 skipped, drops leave the chain and the
// latch alone, the first delivered frame has no interval). The live feeder calls OsdGraphFloorLatch::Next at Push instead.
inline void OsdGraphStampFloors(std::vector<OsdFrameSample>& s, double qpcFreq, double refreshHz, OsdGraphTime which = OsdGraphTime::Handed,
                                OsdGraphFloorLatch* latch = nullptr)
{
    OsdGraphFloorLatch own; OsdGraphFloorLatch& L = latch ? *latch : own;
    int64_t prev = 0; bool havePrev = false;
    for (OsdFrameSample& e : s) {
        e.flags = uint8_t(e.flags & ~kOsdFlRun); e.floorMs = NAN;
        if ((e.flags & kOsdFlDropped) != 0 || qpcFreq <= 0) continue;
        const int64_t tq = OsdSampleTime(e, which);
        if (tq == 0) continue;
        if (!havePrev) { prev = tq; havePrev = true; continue; }
        bool run = false;
        e.floorMs = L.Next(double(tq - prev) * 1000.0 / qpcFreq, e.targetUs / 1000.0, refreshHz, run);
        if (run) e.flags = uint8_t(e.flags | kOsdFlRun);
        prev = tq;
    }
}
struct OsdGraphStyle { bool amber = false, purple = false, step = false, busy = false, heldAmber = false; };
inline std::vector<OsdGraphStyle> OsdGraphStyles(const std::vector<OsdGraphColumn>& cols, double refreshHz)
{
    std::vector<OsdGraphStyle> st(cols.size());
    const double over = OsdGraphAmberOverMs(refreshHz);
    bool busy = false;
    for (size_t i = 0; i < cols.size(); ++i) {
        const OsdGraphColumn& k = cols[i];
        if (k.kinds) busy = (k.frameFlags & kOsdFlBusy) != 0;
        OsdGraphStyle& s = st[i];
        s.busy = busy;
        if (k.colFlags & kOsdColNoData) continue;
        s.amber = double(k.excessMs) > over;
        s.heldAmber = double(k.heldExcessMs) > over;   // P884: the held sample by its own excess
        s.purple = (k.frameFlags & kOsdFlDropped) != 0;   // P878: drops only
        s.step = (k.frameFlags & kOsdFlStep) != 0;
    }
    return st;
}

// Label strings (ASCII; the shader's label array has 8 labels / 64 glyph slots). Axis numbers: "0", one decimal below 100 ms,
// whole ms from 100 (a stall prints "208").
inline std::wstring OsdGraphAxisLabel(double ms)
{
    if (!(ms > 0)) return L"0";
    wchar_t b[32]; swprintf(b, 32, ms < 99.95 ? L"%.1f" : L"%.0f", ms);
    return b;
}

// ---- P879 (R2a-1): the GPU column table (t3) and the CPU mirror of the shader's graph line (kHlsl OsdGraphLine) ----
// t3 = Buffer<float4>, THREE float4 per A column since P901 (element 3i, 3i + 1, 3i + 2), every value at full float precision:
//   c0 = { heldMs, minMs, maxMs, lastMs }   c1 = { stepFrac 0..1, targetMs, meanMs, bits }   (bits = a small exact integer)
//   P894: with route 2 (endMs set) the held slot carries the segment START, the last slot the END, and a dense non-amber column's
//   mean slot the END too (no longer its mean); see OsdGraphGpuCols.
// bits: 1 data (else NoData: nothing drawn), 2 count >= 1, 4 count >= 2, 8 amber, 16 purple, 32 step, 64 busy, 128 clipped.
// P901: THREE float4 per column (element 3i, 3i + 1, 3i + 2): c2 = { floorMs (amber fill floor, always finite), 0, 0, 0 }.
// Capacity: kOsdGraphGpuColsMax columns (4K A is 1166 px; R3a's histogram bins go after the columns) -> 3 x 1600 elements.
struct OsdGraphGpuCol { float c0[4], c1[4], c2[4]; };
static_assert(sizeof(OsdGraphGpuCol) == 48, "t3: three float4 per column (kHlsl osdGraphCols[3 k], [3 k + 1], [3 k + 2])");
constexpr unsigned kOsdGraphGpuColsMax = 1600;
enum : unsigned { kOsdGpuData = 1, kOsdGpuOne = 2, kOsdGpuTwo = 4, kOsdGpuAmber = 8, kOsdGpuPurple = 16, kOsdGpuStep = 32, kOsdGpuBusy = 64,
                  kOsdGpuClip = 128, kOsdGpuHeldAmber = 256 };   // P884: 256 = the held value is amber (its own excess)
inline std::vector<OsdGraphGpuCol> OsdGraphGpuCols(const std::vector<OsdGraphColumn>& cols, const std::vector<OsdGraphStyle>& st)
{
    std::vector<OsdGraphGpuCol> g(std::min<size_t>(cols.size(), kOsdGraphGpuColsMax));
    for (size_t i = 0; i < g.size(); ++i) {
        const OsdGraphColumn& k = cols[i];
        const OsdGraphStyle s = i < st.size() ? st[i] : OsdGraphStyle{};
        unsigned b = (k.colFlags & kOsdColNoData) ? 0u : kOsdGpuData;
        if (b) b |= (k.count >= 1 ? kOsdGpuOne : 0u) | (k.count >= 2 ? kOsdGpuTwo : 0u) | (s.amber ? kOsdGpuAmber : 0u) | (s.purple ? kOsdGpuPurple : 0u)
                  | (s.step ? kOsdGpuStep : 0u) | ((k.colFlags & kOsdColClip) ? kOsdGpuClip : 0u);
        if (b && s.heldAmber) b |= kOsdGpuHeldAmber;
        if (s.busy) b |= kOsdGpuBusy;
        g[i] = { { k.heldMs, k.minMs, k.maxMs, k.lastMs }, { k.count ? k.stepFrac : 0.0f, k.targetMs, k.meanMs, float(b) },
                 { std::isnan(k.floorMs) ? k.targetMs : k.floorMs, 0.0f, 0.0f, 0.0f } };   // P901: unstamped = the target
    }
    // P894 (route 2): the line runs through the column-edge values. Per data column with endMs, the end E = endMs, except in the amber
    // zone (the column is amber, its held sample is amber, or the next column holding a sample is amber): E = lastMs (P890 step /
    // apex unchanged). Packed so the unchanged shader reads it: last slot = E, mean slot = E when dense non-amber (OsdGraphSegY's
    // end), held slot = START = the previous data column's E (its start; the riser extent uses it too). endMs NaN: P890 packing.
    bool nextAmber = false;
    std::vector<uint8_t> na(g.size(), 0);
    for (size_t i = g.size(); i-- > 0;) {
        na[i] = nextAmber ? 1 : 0;
        if (cols[i].count) nextAmber = (unsigned(g[i].c1[3]) & kOsdGpuAmber) != 0u;
    }
    bool prevE = false; float pe = 0.0f;
    for (size_t i = 0; i < g.size(); ++i) {
        const OsdGraphColumn& k = cols[i];
        const unsigned b = unsigned(g[i].c1[3]);
        if ((b & kOsdGpuData) == 0u || std::isnan(k.endMs)) { prevE = false; continue; }
        const bool amberZone = (b & (kOsdGpuAmber | kOsdGpuHeldAmber)) != 0u || na[i];
        const float e = amberZone ? k.lastMs : k.endMs;
        if (prevE) g[i].c0[0] = pe;
        else if (!amberZone && !std::isnan(k.startMs)) g[i].c0[0] = k.startMs;   // P896: first data column starts on the line (no x = 0 pin)
        g[i].c0[3] = e;
        if ((b & kOsdGpuTwo) != 0u && (b & kOsdGpuAmber) == 0u) g[i].c1[2] = e;
        prevE = true; pe = e;
    }
    return g;
}
// The graph params (cbuffer O after osdStyle): osdGraphA = A rect (l, t, r, b output px), osdGraphScale = { topMs, targetMs, cols, on },
// osdGraphStyle = { line width px, y inset px (half the line + 0.5, so a value at 0 or at the top is not cut by the rect edge; G4: modes
// 1 / 2 add 5 % of A's height = headroom), px scale (outH / 1080), mode (0 column graph, 1 = 90 s fps line, 2 = per-frame frame time) }.
struct OsdGraphGeom { float a[4] = {}; float scale[4] = {}; float style[4] = {}; };
inline float OsdGraphLineW(unsigned outH) { return 1.5f * float(outH) / 1080.0f; }   // 1.5 px at 1080p, 3 px at 4K
inline OsdGraphGeom OsdGraphGeomFor(const float rectA[4], float topMs, float targetMs, unsigned cols, unsigned outH)
{
    OsdGraphGeom g;
    for (int i = 0; i < 4; ++i) g.a[i] = rectA[i];
    const float w = OsdGraphLineW(outH);
    g.scale[0] = topMs; g.scale[1] = targetMs; g.scale[2] = float(cols); g.scale[3] = (cols && topMs > 0) ? 1.0f : 0.0f;
    g.style[0] = w; g.style[1] = w * 0.5f + 0.5f; g.style[2] = float(outH) / 1080.0f;   // P884: style.z = px scale (dashes, thin lines)
    return g;
}
// G4: headroom of the mode-1 / mode-2 lines: 5 % of A's height added to the y inset at top and bottom (plot = the inner ~90 %)
inline float OsdGraphHeadroom(const float rectA[4]) { return 0.05f * (rectA[3] - rectA[1]); }
// P899: graph A for drawing, one call (the filter's live path must use this; osd_picture draws through it): samples (an OsdFrameRing
// Snapshot) -> points -> columns on the FIXED absolute grid (now + QPC frequency, absolute integer column index; always on) ->
// scale (newest target = the last point's, else the entering one's) -> styles -> t3 + cbuffer geometry.
struct OsdGraphBuiltA {
    std::vector<OsdGraphGpuCol> t3; OsdGraphGeom geom; OsdGraphScale scale;
    size_t points = 0; double enterMs = NAN; unsigned amber = 0, noData = 0, dense = 0;
};
inline OsdGraphBuiltA OsdGraphBuildA(const std::vector<OsdFrameSample>& s, int64_t nowQpc, double qpcFreq, double windowSec,
                                     const float rectA[4], unsigned cols, unsigned outH, double refreshHz,
                                     OsdGraphTime which = OsdGraphTime::Handed)
{
    OsdGraphBuiltA r;
    OsdGraphPoint enter;
    const auto pts = OsdGraphPoints(s, nowQpc, qpcFreq, windowSec, which, &enter);
    OsdGraphGrid grid; grid.nowQpc = nowQpc; grid.qpcFreq = qpcFreq;
    auto c = OsdGraphColumns(pts, windowSec, cols, &enter, &grid);
    const double newestT = !pts.empty() ? pts.back().targetMs : enter.targetMs;
    r.scale = OsdGraphScaleFor(c, newestT);
    r.t3 = OsdGraphGpuCols(c, OsdGraphStyles(c, refreshHz));
    r.geom = OsdGraphGeomFor(rectA, r.scale.topMs, r.scale.targetMs, unsigned(r.t3.size()), outH);
    r.points = pts.size(); r.enterMs = enter.ms;
    for (const auto& g : r.t3) {
        const unsigned b = unsigned(g.c1[3]);
        r.amber += (b & kOsdGpuAmber) ? 1 : 0; r.noData += (b & kOsdGpuData) ? 0 : 1; r.dense += (b & kOsdGpuTwo) ? 1 : 0;
    }
    return r;
}
// P903: the deliverer's graph restart keys: a new file (status-box file serial), a seek (the copier's generation) or a resume after a
// pause (the filter's Run serial: no huge pause interval plotted). Any change = true and the new keys are kept; the first call is true.
struct OsdGraphResetKeys {
    uint32_t file = ~0u, gen = ~0u, run = ~0u;
    bool Changed(uint32_t f, uint32_t g, uint32_t r) { const bool c = f != file || g != gen || r != run; file = f; gen = g; run = r; return c; }
    // a frame handed over BEFORE the resume (a renderer holds Deliver across a pause) is not fed: its pre-pause time would seed the
    // restarted ring and plot the whole pause as one interval (resumeQpc 0 = no resume yet)
    static bool BeforeResume(int64_t q0, int64_t resumeQpc) { return resumeQpc != 0 && q0 < resumeQpc; }
};
// G1 (graph redesign, layout A): per-second buckets for the 90 s line, built incrementally (90 s x 240 fps > the frame ring).
// Second k = [origin + k s, origin + (k + 1) s) in integer QPC ticks, origin = the first fed frame after a reset; a frame exactly on a
// boundary goes to the later second. Every delivered frame's interval to the previous delivered frame belongs to the second its END
// lies in: outFps = intervals x f / sum (NOT frames per wall second: those flip 70 / 69 / 68 with boundary jitter). Real (source)
// chain = frames whose kind is not generated. red = no real interval in the second while the source nominal is >= 1.5 fps (G2),
// or real min fps < real average fps / 2 (one
// missed source frame sits right at that edge and stays green because the average drops with it; two in a row are red). Empty
// seconds between two frames close as 0 fps, red (a stall > 1 s). Single writer (the deliverer); readers copy by index like OsdFrameRing.
struct OsdSecBucket {
    float outFps = 0, realFps = 0, realMinFps = 0, realMaxFps = 0, nominalFps = 0;
    uint16_t outN = 0, realN = 0; bool red = false;
};
struct OsdSecBuckets {
    static constexpr uint32_t kSlots = 128, kKeep = 90;   // 128 slots: the copy drops the slot being written; 90 read back
    std::atomic<uint64_t> a[kSlots]{}, b[kSlots]{}, c[kSlots]{};
    std::atomic<uint64_t> count{0};
    // writer state (deliverer thread only)
    int64_t origin = 0, prevOut = 0, prevReal = 0, sec = 0;
    uint32_t oN = 0, rN = 0; int64_t oSum = 0, rSum = 0, rMax = 0, rMin = 0; float nominal = 0;
    // G2: the SOURCE nominal for the empty-second red rule: last known output nominal x real / out intervals since the reset
    float lastNominal = 0; double rTot = 0, oTot = 0;
    float SrcNominal() const { return oTot > 0 ? float(double(lastNominal) * rTot / oTot) : lastNominal; }
    static uint64_t Pack2(float x, float y) { uint32_t u, v; std::memcpy(&u, &x, 4); std::memcpy(&v, &y, 4); return uint64_t(u) | uint64_t(v) << 32; }
    static void Unpack2(uint64_t p, float& x, float& y) { const uint32_t u = uint32_t(p), v = uint32_t(p >> 32); std::memcpy(&x, &u, 4); std::memcpy(&y, &v, 4); }
    void Restart() { origin = prevOut = prevReal = 0; sec = 0; oN = rN = 0; oSum = rSum = rMax = rMin = 0; nominal = 0; lastNominal = 0; rTot = oTot = 0; }
    void Write(const OsdSecBucket& k) {
        const uint64_t i = count.load(std::memory_order_relaxed);
        a[i % kSlots].store(Pack2(k.outFps, k.realFps), std::memory_order_relaxed);
        b[i % kSlots].store(Pack2(k.realMinFps, k.realMaxFps), std::memory_order_relaxed);
        uint32_t nb; std::memcpy(&nb, &k.nominalFps, 4);
        c[i % kSlots].store(uint64_t(k.outN) | uint64_t(k.realN) << 16 | uint64_t(k.red ? 1 : 0) << 31 | uint64_t(nb) << 32, std::memory_order_relaxed);
        count.store(i + 1, std::memory_order_release);
    }
    void Close(double f) {
        OsdSecBucket k;
        k.outN = uint16_t(std::min<uint32_t>(oN, 65535)); k.realN = uint16_t(std::min<uint32_t>(rN, 32767)); k.nominalFps = nominal;
        if (oN && oSum > 0) k.outFps = float(double(oN) * f / double(oSum));
        if (rN && rSum > 0) {
            k.realFps = float(double(rN) * f / double(rSum));
            k.realMinFps = float(f / double(rMax)); k.realMaxFps = float(f / double(rMin));
        }
        rTot += rN; oTot += oN;
        // G2: no real interval = red only when the source's nominal rate predicted one (>= 1.5 fps): a still / slow source stays green
        k.red = rN == 0 ? SrcNominal() >= 1.5f : k.realMinFps < k.realFps / 2.0f;
        Write(k);
        oN = rN = 0; oSum = rSum = rMax = rMin = 0;
    }
    // t = the plotted time of a delivered frame (0 or dropped: the caller does not call); real = kind is not generated
    void Feed(int64_t t, bool real, double qpcFreq, uint32_t targetUs) {
        const int64_t f = std::llround(qpcFreq);
        if (t == 0 || f <= 0) return;
        if (origin == 0) { origin = prevOut = t; prevReal = real ? t : 0; sec = 0; if (targetUs) nominal = lastNominal = float(1e6 / targetUs); return; }
        if (t <= prevOut) return;                               // not monotonic: ignored
        const int64_t s = (t - origin) / f;
        if (s > sec) {
            Close(double(f));
            const int64_t empty = std::min<int64_t>(s - sec - 1, kKeep);
            for (int64_t e = 0; e < empty; ++e) { nominal = 0; Close(double(f)); }
            sec = s;
        }
        if (targetUs) nominal = lastNominal = float(1e6 / targetUs);
        ++oN; oSum += t - prevOut; prevOut = t;
        if (real) {
            if (prevReal != 0) { const int64_t d = t - prevReal; ++rN; rSum += d; rMax = std::max(rMax, d); rMin = rMin ? std::min(rMin, d) : d; }
            prevReal = t;
        }
    }
    // the closed buckets with index >= fromIndex, oldest first, at most kKeep (reader side)
    std::vector<OsdSecBucket> Snapshot(uint64_t fromIndex = 0) const {
        const uint64_t n1 = count.load(std::memory_order_acquire);
        uint64_t first = std::max<uint64_t>({ fromIndex, n1 > kKeep ? n1 - kKeep : 0 });
        std::vector<OsdSecBucket> out;
        for (uint64_t i = first; i < n1; ++i) {
            OsdSecBucket k;
            Unpack2(a[i % kSlots].load(std::memory_order_relaxed), k.outFps, k.realFps);
            Unpack2(b[i % kSlots].load(std::memory_order_relaxed), k.realMinFps, k.realMaxFps);
            const uint64_t p = c[i % kSlots].load(std::memory_order_relaxed);
            k.outN = uint16_t(p); k.realN = uint16_t((p >> 16) & 0x7FFF); k.red = ((p >> 31) & 1) != 0;
            const uint32_t nb = uint32_t(p >> 32); std::memcpy(&k.nominalFps, &nb, 4);
            out.push_back(k);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t n2 = count.load(std::memory_order_relaxed);
        const uint64_t safe = n2 > kSlots - 1 ? n2 - (kSlots - 1) : 0;
        if (safe > first) out.erase(out.begin(), out.begin() + ptrdiff_t(std::min<uint64_t>(safe - first, out.size())));
        return out;
    }
};
// G1: the 90 s line's range top (bottom 0): the max bucket's own nominal rounded when that max is within 2 % of it (no 73 at 72 fps),
// else ceil(max). Empty -> 0.
inline double OsdSecRangeTop(const std::vector<OsdSecBucket>& v)
{
    const OsdSecBucket* m = nullptr;
    for (const OsdSecBucket& k : v) if (!m || k.outFps > m->outFps) m = &k;
    if (!m || m->outFps <= 0) return 0;
    if (m->nominalFps > 0 && std::fabs(m->outFps - m->nominalFps) <= 0.02 * m->nominalFps) return std::round(double(m->nominalFps));
    return std::ceil(double(m->outFps) - 1e-4);
}
// G3 (layout A): the 90 s line for the GPU (mode osdGraphStyle.w = 1): t3 element per second (oldest first, at most 90), c0 = { outFps
// clamped to the range top, red ? 1 : 0, 0, 0 }, c1 = c2 = 0 (upload / SRV as the column graph); geom scale = { topFps, 0, n, on }.
// Top 0 (only stall seconds) -> 1: no divide by 0 in OsdGraphY and the red ticks still show.
static_assert(OsdSecBuckets::kKeep <= kOsdGraphGpuColsMax, "t3 holds every second of the 90 s line");
// G5 (stacked Stats box): t3 holds graph 1 (at most kOsdGraphGpuColsMax points) followed by graph 2 (the 90 s line, at most kKeep)
constexpr unsigned kOsdGraphGpuT3Max = kOsdGraphGpuColsMax + unsigned(OsdSecBuckets::kKeep);
struct OsdGraphBuiltSec { std::vector<OsdGraphGpuCol> t3; OsdGraphGeom geom; double topFps = 0; unsigned red = 0; };
inline OsdGraphBuiltSec OsdGraphBuildSec(const std::vector<OsdSecBucket>& v, const float rectA[4], unsigned outH, bool baseline = false)
{
    OsdGraphBuiltSec r;
    r.topFps = OsdSecRangeTop(v);
    const float top = r.topFps > 0 ? float(r.topFps) : 1.0f;
    const size_t n = std::min<size_t>(v.size(), OsdSecBuckets::kKeep), first = v.size() - n;
    r.t3.assign(n, OsdGraphGpuCol{});
    for (size_t j = 0; j < n; ++j) {
        const OsdSecBucket& k = v[first + j];
        r.t3[j].c0[0] = std::min(k.outFps, top); r.t3[j].c0[1] = k.red ? 1.0f : 0.0f;
        r.red += k.red ? 1 : 0;
    }
    r.geom = OsdGraphGeomFor(rectA, top, 0.0f, unsigned(n), outH);
    r.geom.style[3] = 1.0f;
    r.geom.style[1] += OsdGraphHeadroom(rectA);   // G4: the plot uses the inner ~90 % (a steady line does not sit on the top edge)
    r.geom.scale[1] = baseline ? 1.0f : 0.0f;   // G10: the 0 baseline (OsdGraphDrawSec), the stacked box's graph 2 only
    return r;
}
// G4 (layout C): the per-frame OUTPUT frame-time line for the GPU (mode osdGraphStyle.w = 2): one t3 element per delivered interval
// whose end lies in the last windowSec (OsdGraphPoints: drop marks skipped; the entering interval at x = A.l), oldest first, the newest
// kept when over kOsdGraphGpuColsMax: c0 = { min(ms, top), x px of the interval end, 0, 0 }, c1 = c2 = 0. Fixed scale: top = 5 x the
// target (the last point's, else the entering one's), geom scale { top, target, n, on (target > 0) }; no column max (narrow spikes).
struct OsdGraphBuiltFrm { std::vector<OsdGraphGpuCol> t3; OsdGraphGeom geom; double targetMs = 0, topMs = 0, maxMs = 0; unsigned amber = 0, clamped = 0, cut = 0; };
inline OsdGraphBuiltFrm OsdGraphBuildFrm(const std::vector<OsdFrameSample>& s, int64_t nowQpc, double qpcFreq, const float rectA[4], unsigned outH,
                                         double windowSec = 4.0, OsdGraphTime which = OsdGraphTime::Handed)
{
    OsdGraphBuiltFrm r;
    OsdGraphPoint enter;
    const auto pts = OsdGraphPoints(s, nowQpc, qpcFreq, windowSec, which, &enter);
    std::vector<std::pair<double, double>> v;   // (t s from the window start, ms)
    if (!std::isnan(enter.ms) && enter.ms > 0) v.emplace_back(0.0, enter.ms);
    for (const OsdGraphPoint& p : pts) if (!std::isnan(p.ms) && p.ms > 0) v.emplace_back(p.t, p.ms);
    r.targetMs = !pts.empty() ? pts.back().targetMs : enter.targetMs;
    r.topMs = 5.0 * r.targetMs;
    const size_t n = std::min<size_t>(v.size(), kOsdGraphGpuColsMax), first = v.size() - n;
    r.cut = unsigned(first);
    r.t3.assign(n, OsdGraphGpuCol{});
    const float top = r.topMs > 0 ? float(r.topMs) : 1.0f;
    for (size_t j = 0; j < n; ++j) {
        const double ms = v[first + j].second;
        r.t3[j].c0[0] = std::min(float(ms), top);
        r.t3[j].c0[1] = float(double(rectA[0]) + v[first + j].first / windowSec * double(rectA[2] - rectA[0]));
        r.maxMs = std::max(r.maxMs, ms); r.amber += ms > 1.5 * r.targetMs ? 1 : 0; r.clamped += float(ms) > top ? 1 : 0;
    }
    r.geom = OsdGraphGeomFor(rectA, r.topMs > 0 ? float(r.topMs) : 0.0f, float(r.targetMs), unsigned(n), outH);
    r.geom.style[3] = 2.0f;
    r.geom.style[1] += OsdGraphHeadroom(rectA);
    return r;
}
// G1 (layout C): per-frame pacing stats over a 5 s window from a ring snapshot (delivered frames only, plotted time `which`).
// fps = intervals x 1000 / sum ms over the last 1 s; frameMs = mean interval (5 s); low1 / low01 = 1000 / nearest-rank 99th / 99.9th
// percentile interval; jitter = mean |d_i - d_(i-1)| / mean d (pairs inside the window): level 0 green < 8 %, 1 amber < 16 %, 2 red.
// Hitch rule (stated, osd contract rows): an interval d ending at t is a SPIKE if d > 1.5 x Mprev and d > 1.5 x Mnext, Mprev = lower
// median of the intervals ending in [s - 1 s, s] (s = the interval's start) and Mnext of those ending in (t, t + 0.5 s] (each needs >= 3; a spike whose next
// 0.5 s is not there yet is PENDING, not counted). Adjacent spikes = one hitch; counted when its first interval ends in the window.
// A sustained rate change (FG 3x -> 1x or 3x -> 2x for seconds) is no spike: the following median moves with it.
struct OsdPaceStats {
    unsigned n = 0, n1s = 0, hitches = 0, pending = 0;
    double fps = NAN, frameMs = NAN, low1Fps = NAN, low01Fps = NAN, jitter = NAN;
    int jitterLevel = -1;   // 0 fine, 1 / 2 over the first / second limit (the OSD marks both with "!"), -1 no data
};
inline double OsdLowerMedian(std::vector<double>& v)
{
    if (v.empty()) return NAN;
    const size_t m = (v.size() - 1) / 2;
    std::nth_element(v.begin(), v.begin() + ptrdiff_t(m), v.end());
    return v[m];
}
inline constexpr double kOsdPaceSecs = 5.0;   // how far back the figures of the single pictures look
inline OsdPaceStats OsdPaceStatsFor(const std::vector<OsdFrameSample>& s, int64_t nowQpc, double qpcFreq, OsdGraphTime which = OsdGraphTime::Handed,
                                    double windowSec = kOsdPaceSecs)
{
    OsdPaceStats r;
    if (qpcFreq <= 0) return r;
    std::vector<int64_t> te; std::vector<double> d;   // end time (ticks) and interval (ms) of every delivered interval
    int64_t prev = 0;
    for (const OsdFrameSample& e : s) {
        if (e.flags & kOsdFlDropped) continue;
        const int64_t t = OsdSampleTime(e, which);
        if (t == 0) continue;
        if (prev != 0 && t > prev && t <= nowQpc) { te.push_back(t); d.push_back(double(t - prev) * 1000.0 / qpcFreq); }
        if (t > prev) prev = t;
    }
    const int64_t w0 = nowQpc - std::llround(windowSec * qpcFreq), w1 = nowQpc - std::llround(qpcFreq);
    const int64_t back = std::llround(qpcFreq), fwd = std::llround(0.5 * qpcFreq);
    size_t i0 = 0; while (i0 < te.size() && te[i0] <= w0) ++i0;
    if (i0 >= te.size()) return r;
    double sum = 0, sum1 = 0, dsum = 0, dmin = 1e300; unsigned pairs = 0;
    std::vector<double> win;
    for (size_t i = i0; i < te.size(); ++i) {
        sum += d[i]; win.push_back(d[i]); dmin = std::min(dmin, d[i]);
        if (te[i] > w1) { sum1 += d[i]; ++r.n1s; }
        if (i > i0) { dsum += std::fabs(d[i] - d[i - 1]); ++pairs; }
    }
    r.n = unsigned(win.size());
    r.frameMs = sum / r.n;
    if (r.n1s && sum1 > 0) r.fps = r.n1s * 1000.0 / sum1;
    std::sort(win.begin(), win.end());
    r.low1Fps = 1000.0 / OsdGraphNearestRank(win, 99, 100);
    r.low01Fps = 1000.0 / OsdGraphNearestRank(win, 999, 1000);
    if (pairs) { r.jitter = dsum / pairs / r.frameMs; r.jitterLevel = r.jitter < 0.08 ? 0 : r.jitter < 0.16 ? 1 : 2; }
    // hitches: medians only for candidates (> 1.5 x the window's shortest interval)
    const int64_t newest = te.back();
    bool inHitch = false; std::vector<double> m;
    for (size_t i = i0; i < te.size(); ++i) {
        bool spike = false, pend = false;
        if (d[i] > 1.5 * dmin) {
            const int64_t st = i ? te[i - 1] : te[i];   // the interval's START: a long stall must not eat its own 1 s lookback
            m.clear(); for (size_t j = i; j-- > 0 && te[j] >= st - back;) m.push_back(d[j]);
            const double mp = m.size() >= 3 ? OsdLowerMedian(m) : NAN;
            if (!std::isnan(mp) && d[i] > 1.5 * mp) {
                if (newest < te[i] + fwd) pend = true;
                else {
                    m.clear(); for (size_t j = i + 1; j < te.size() && te[j] <= te[i] + fwd; ++j) m.push_back(d[j]);
                    const double mn = m.size() >= 3 ? OsdLowerMedian(m) : NAN;
                    spike = !std::isnan(mn) && d[i] > 1.5 * mn;
                }
            }
        }
        if (pend) { ++r.pending; inHitch = false; continue; }
        if (spike && !inHitch) ++r.hitches;
        inHitch = spike;
    }
    return r;
}
// Whether the pictures go out one by one. A player that takes them ahead gets the K made of a source frame at once: then at least every second interval is next
// to nothing and the hand-outs say nothing of the film's pace. Every second one or more against none: the line lies between, at a third of the last `windowSec`'s
// intervals shorter than half the time aimed for
inline constexpr unsigned kOsdBurstOneIn = 3;
inline bool OsdPaced(const std::vector<OsdFrameSample>& s, int64_t nowQpc, double qpcFreq, OsdGraphTime which = OsdGraphTime::Handed, double windowSec = kOsdPaceSecs)
{
    unsigned n = 0, brief = 0;
    for (const OsdGraphPoint& p : OsdGraphPoints(s, nowQpc, qpcFreq, windowSec, which)) if (!std::isnan(p.ms) && p.targetMs > 0) { ++n; brief += p.ms < 0.5 * p.targetMs; }
    return brief * kOsdBurstOneIn <= n;
}
// P902 (R4b): the filter's live graph A. The deliverer calls Feed once per delivered (or dropped) output frame; the drawing thread
// calls Build. Feed with want = false does nothing (zero cost while the graph is not wanted); the off -> on edge and Reset (file change,
// seek) clear the latch and move the snapshot base, so a graph opened mid-run fills down to the target. The latch runs per delivered
// interval of the plotted time (`which`) with OsdGraphStampFloors' chain rules (time 0 skipped, drops pushed unstamped and leave the
// chain alone), and Build uses the refresh rate the latch last used, so an amber column always holds its run samples' floors.
template <uint32_t N = 8192>
struct OsdGraphLive {
    OsdFrameRing<N> ring;
    std::atomic<uint64_t> base{0};          // first ring index of this file / since the last seek or off -> on edge
    std::atomic<double> refreshHz{0.0};     // the refresh rate the latch used (Build uses the same)
    OsdGraphTime which = OsdGraphTime::Handed;   // set before the first Feed; never changed while feeding
    // deliverer thread only
    OsdGraphFloorLatch latch; int64_t prev = 0; bool on = false;
    std::atomic<uint32_t> resets{0};        // P907: bumped by every Reset (the drawing thread's box width latch key, OsdWidthLatch)
    OsdSecBuckets secs;                     // G1: the 90 s line's per-second buckets (fed with the ring, same reset rules)
    std::atomic<uint64_t> secBase{0};       // G1: first bucket index since the last Reset
    void Reset() { latch = OsdGraphFloorLatch{}; prev = 0; base.store(ring.count.load(std::memory_order_relaxed), std::memory_order_release);
                   secs.Restart(); secBase.store(secs.count.load(std::memory_order_relaxed), std::memory_order_release);
                   resets.fetch_add(1, std::memory_order_release); }
    std::vector<OsdSecBucket> Seconds() const { return secs.Snapshot(secBase.load(std::memory_order_acquire)); }
    OsdPaceStats Pace(int64_t nowQpc, double qpcFreq) const { return OsdPaceStatsFor(ring.Snapshot(base.load(std::memory_order_acquire)), nowQpc, qpcFreq, which); }
    void Feed(OsdFrameSample s, double qpcFreq, double hz, bool want) {
        if (!want) { on = false; return; }
        if (!on) { on = true; Reset(); }
        refreshHz.store(hz, std::memory_order_relaxed);
        s.flags = uint8_t(s.flags & ~kOsdFlRun); s.floorMs = NAN;
        if ((s.flags & kOsdFlDropped) == 0 && qpcFreq > 0) {
            if (const int64_t tq = OsdSampleTime(s, which); tq != 0) {
                if (prev != 0) {
                    bool run = false;
                    s.floorMs = latch.Next(double(tq - prev) * 1000.0 / qpcFreq, s.targetUs / 1000.0, hz, run);
                    if (run) s.flags = uint8_t(s.flags | kOsdFlRun);
                }
                prev = tq;
                secs.Feed(tq, s.kind != kOsdFrGen, qpcFreq, s.targetUs);
            }
        }
        ring.Push(s);
    }
    OsdGraphBuiltA Build(int64_t nowQpc, double qpcFreq, const float rectA[4], unsigned cols, unsigned outH) const {
        return OsdGraphBuildA(ring.Snapshot(base.load(std::memory_order_acquire)), nowQpc, qpcFreq, 4.0, rectA, cols, outH,
                              refreshHz.load(std::memory_order_relaxed), which);
    }
};
// A value's height in a graph, as the shader's OsdGraphY: the labels (osd_text.h) and the painter (osd_paint.h, where the graph is drawn) share it.
inline float OsdGraphY(const OsdGraphGeom& g, float ms)
{
    return g.a[3] - g.style[1] - std::min(std::max(ms, 0.0f), g.scale[0]) / g.scale[0] * (g.a[3] - g.a[1] - 2.0f * g.style[1]);
}
