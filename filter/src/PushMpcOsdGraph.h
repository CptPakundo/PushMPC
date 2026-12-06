#pragma once
// P875 / P876 (graph programme R1a / R1b): the status-box graph DATA MODEL. CPU only and pure (no clock, no Windows calls):
// every time comes in as a parameter so auto_test can drive it. Not wired into the filter or the shader yet (R2 / R4).
//  - OsdFrameRing: frame ring v2, one entry per output frame handed to the renderer (and one per drop, at its drop point):
//    q0 = handed (Deliver start), q1 = presented (Deliver returned; MPC-VR presents on the delivery thread), a spare shown time,
//    and timeSrc bits saying which times an entry has. Single writer (the deliverer); readers snapshot by index and drop the
//    slots the writer may have overwritten meanwhile.
//  - OsdGraphPoints: ms between consecutive DELIVERED frames for the chosen time source (handed / presented / shown); drops =
//    marks without a value; cut at a base index (file change).
//  - OsdGraphColumns: per pixel column min / max / mean / last + the value held into the column + the exact step position,
//    so a single spike survives when frames outnumber columns, and steps stay exact when they do not.
//  - OsdGraphScaleFor: top = 2.5x the newest target (one missed frame = 2x sits inside with headroom), growing in steps
//    (3, 4, 6, 8x) at once; computed from the visible window, so it shrinks exactly when the tall frame leaves it; a value
//    exactly at a step fits; above 8x the column is clipped and its value kept for the label.
//  - OsdGraphTargetRuns: the target line per FG level (it steps where the level changed).
//  - P876: OsdGraphStatsFor (P878: avg / max over 4 s, 1 % low and 0.1 % low over 30 s), OsdGraphHistogram (30 s, square-root
//    bars), OsdGraphStyles (amber / purple = dropped only / step / busy per column), label strings and the time-source word.
//  - The ring holds 8191 usable entries: the "30 s" window covers 30 s up to ~273 fps and gets shorter above (8191 / fps s).
#include <atomic>
#include <cstdint>
#include <cmath>
#include <vector>
#include <algorithm>
#include <string>
#include <cwchar>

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

// Single writer, many readers. Each slot = five relaxed atomics (q0, q1, shown, due, packed) (no torn multi-field copy); the count is published with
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
    float excessMs = 0;    // P876: max (sample - ITS OWN target) in the column (count 0: the held sample's) -> amber rule
    uint32_t count = 0;   // delivered samples in the column (0 = holds heldMs across the whole column)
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
    std::vector<float> lastEx(columns, 0.0f);
    for (const OsdGraphPoint& p : pts) {
        const double x = p.t * columns / windowSec;   // exact on column boundaries (t = 2.0 of 4 s on 240 columns = 120)
        const unsigned i = unsigned(std::clamp(x, 0.0, double(columns) - 1e-9));
        OsdGraphColumn& k = c[i];
        k.frameFlags |= p.flags; k.kinds |= uint8_t(1u << (p.kind & 7));
        if (std::isnan(p.ms)) continue;
        const float v = float(p.ms), ex = float(p.ms - p.targetMs);
        if (k.count == 0) { k.minMs = k.maxMs = k.heldMs = v; k.stepFrac = float(std::clamp(x - i, 0.0, 1.0)); k.excessMs = ex; }
        else { k.minMs = std::min(k.minMs, v); k.maxMs = std::max(k.maxMs, v); k.excessMs = std::max(k.excessMs, ex); }
        sum[i] += v; k.lastMs = v; k.targetMs = float(p.targetMs); lastEx[i] = ex; ++k.count;
    }
    bool have = false; float held = 0, heldT = 0, heldEx = 0;
    for (unsigned i = 0; i < columns; ++i) {
        OsdGraphColumn& k = c[i];
        if (have) { k.heldMs = held; k.colFlags &= uint8_t(~kOsdColNoData); }
        if (k.count) {
            k.meanMs = float(sum[i] / k.count);
            k.colFlags &= uint8_t(~kOsdColNoData);
            have = true; held = k.lastMs; heldT = k.targetMs; heldEx = lastEx[i];
        } else if (have) {
            k.minMs = k.maxMs = k.meanMs = k.lastMs = held; k.targetMs = heldT; k.excessMs = heldEx;
        }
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

// ---- P876 (R1b-1) ----
// Percentiles (ms, never fps): avg / max over the 4 s points; "1 % low" (99th-percentile interval, nearest rank) and "0.1 % low"
// (99.9th) over the 30 s points (P878: 1 % low moved to 30 s, since 4 s at 24 fps holds only ~95 points). Drop marks (NaN) are not
// samples. 1 % low needs >= 100 samples, 0.1 % low >= 1000; else NaN ("-"); 0.1 % low stays "-" at <= 33 fps (30 s < 1000 points).
// The ring's 8191 entries make "30 s" shorter above ~273 fps.
struct OsdGraphStats {
    unsigned n4 = 0, n30 = 0;
    double avgMs = NAN, low1Ms = NAN, maxMs = NAN, low01Ms = NAN;
};
inline std::vector<double> OsdGraphValues(const std::vector<OsdGraphPoint>& p)
{
    std::vector<double> v; v.reserve(p.size());
    for (const OsdGraphPoint& q : p) if (!std::isnan(q.ms)) v.push_back(q.ms);
    std::sort(v.begin(), v.end());
    return v;
}
// Nearest rank on a sorted set: rank = ceil(N x num / den), in integers.
inline double OsdGraphNearestRank(const std::vector<double>& sorted, uint64_t num, uint64_t den)
{
    if (sorted.empty()) return NAN;
    const uint64_t n = sorted.size(), rank = (n * num + den - 1) / den;
    return sorted[size_t(std::clamp<uint64_t>(rank, 1, n) - 1)];
}
inline OsdGraphStats OsdGraphStatsFor(const std::vector<OsdGraphPoint>& p4, const std::vector<OsdGraphPoint>& p30)
{
    OsdGraphStats s;
    const std::vector<double> a = OsdGraphValues(p4), b = OsdGraphValues(p30);
    s.n4 = unsigned(a.size()); s.n30 = unsigned(b.size());
    if (!a.empty()) {
        double sum = 0; for (double v : a) sum += v;
        s.avgMs = sum / a.size(); s.maxMs = a.back();
    }
    if (b.size() >= 100) s.low1Ms = OsdGraphNearestRank(b, 99, 100);   // P878: over 30 s
    if (b.size() >= 1000) s.low01Ms = OsdGraphNearestRank(b, 999, 1000);
    return s;
}

// Marginal histogram (B): 30 s points on A's y scale [0, topMs], one bin per 2 px of graph height (1..96). Bin k holds
// [k, k + 1) x topMs / bins (a value on an edge goes up); a value at the top goes to the last bin (equal fits), above it too
// (counted in `clipped`). Bar length = sqrt(count / N), 0..1 of B's width, so a 1 % bin still shows at 10 %.
struct OsdGraphHist { std::vector<uint32_t> counts; std::vector<float> len; uint32_t n = 0, clipped = 0; float topMs = 0; };
inline unsigned OsdGraphHistBins(float graphHpx) { return unsigned(std::clamp(int(graphHpx / 2.0f), 1, 96)); }
inline OsdGraphHist OsdGraphHistogram(const std::vector<OsdGraphPoint>& p30, float topMs, unsigned bins)
{
    OsdGraphHist h; h.topMs = topMs;
    if (!bins || topMs <= 0) return h;
    h.counts.assign(bins, 0); h.len.assign(bins, 0.0f);
    for (const OsdGraphPoint& q : p30) {
        if (std::isnan(q.ms)) continue;
        const double x = q.ms / topMs * bins;
        if (q.ms > topMs * (1.0 + 1e-6)) ++h.clipped;
        ++h.counts[size_t(std::clamp(x, 0.0, double(bins) - 1.0))];   // floor; top and above -> last bin
        ++h.n;
    }
    if (h.n) for (unsigned i = 0; i < bins; ++i) h.len[i] = float(std::sqrt(double(h.counts[i]) / h.n));
    return h;
}

// Colour rules (no green). Amber: a sample more than max(1 ms, 25 % of a refresh period) over ITS OWN target (strictly greater;
// refresh unknown -> 1 ms). Purple mark: a DROPPED frame in the column only (P878: a late one is already amber by the excess rule;
// one meaning per colour). Step marker: a FG step-down / up in the column.
// Busy band: a reload / swap in progress; carried across columns without any frame until a frame says otherwise.
inline double OsdGraphAmberOverMs(double refreshHz) { return std::max(1.0, refreshHz > 0 ? 250.0 / refreshHz : 0.0); }
inline bool OsdGraphSampleAmber(double ms, double targetMs, double refreshHz) { return !std::isnan(ms) && ms - targetMs > OsdGraphAmberOverMs(refreshHz); }
struct OsdGraphStyle { bool amber = false, purple = false, step = false, busy = false; };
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
        s.purple = (k.frameFlags & kOsdFlDropped) != 0;   // P878: drops only
        s.step = (k.frameFlags & kOsdFlStep) != 0;
    }
    return st;
}

// Label strings (ASCII; the shader's label array has 8 labels / 64 glyph slots). Axis numbers: "0", one decimal below 100 ms,
// whole ms from 100 (a clipped stall prints "208"). Stats numbers: two decimals, "-" when missing.
inline std::wstring OsdGraphAxisLabel(double ms)
{
    if (!(ms > 0)) return L"0";
    wchar_t b[32]; swprintf(b, 32, ms < 99.95 ? L"%.1f" : L"%.0f", ms);
    return b;
}
inline std::vector<std::wstring> OsdGraphAxisLabels(const OsdGraphScale& s)   // top, target, 0 (+ the clipped value)
{
    std::vector<std::wstring> v = { OsdGraphAxisLabel(s.topMs), OsdGraphAxisLabel(s.targetMs), L"0" };
    if (s.clipped) v.push_back(OsdGraphAxisLabel(s.clipMaxMs));
    return v;
}
inline std::wstring OsdGraphMsText(double ms)
{
    if (std::isnan(ms)) return L"-";
    wchar_t b[32]; swprintf(b, 32, L"%.2f", ms);
    return b;
}
inline std::wstring OsdGraphStatsText(const OsdGraphStats& s)
{
    return L"avg " + OsdGraphMsText(s.avgMs) + L"  max " + OsdGraphMsText(s.maxMs) + L" ms  30 s: 1 % low " + OsdGraphMsText(s.low1Ms)
         + L"  0.1 % low " + OsdGraphMsText(s.low01Ms);   // P878: avg / max over 4 s, both lows over 30 s
}
// Which time the graph plots and the word for it: MPC Video Renderer presents on the delivery thread, so q1 = "presented";
// any other renderer: q0 = "handed to the renderer".
inline OsdGraphTime OsdGraphTimeFor(bool rendererPresentsOnDeliveryThread) { return rendererPresentsOnDeliveryThread ? OsdGraphTime::Presented : OsdGraphTime::Handed; }
inline const wchar_t* OsdGraphTimeWord(OsdGraphTime t)
{
    switch (t) {
    case OsdGraphTime::Presented: return L"presented";
    case OsdGraphTime::Shown: return L"shown";
    default: return L"handed to the renderer";
    }
}
