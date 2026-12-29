#pragma once
// P875 / P876 (graph programme R1a / R1b): the status-box graph DATA MODEL. CPU only and pure (no clock, no Windows calls):
// every time comes in as a parameter so logic_test can drive it. The box's painter draws from it (osd_paint.h).
//  - OsdFrameRing: one entry per output frame handed to the player (and one per drop, at its drop point). Single writer (the
//    deliverer); readers snapshot by index and drop the slots the writer may have overwritten meanwhile.
//  - OsdGraphPoints: ms between consecutive DELIVERED frames; drops = marks without a value; cut at a base index (file change).
//  - OsdGraphBuildFrm: the single pictures' line of the last seconds; OsdSecBuckets, OsdGraphBuildSec: the 90 s line.
#include <atomic>
#include <cstdint>
#include <cmath>
#include <vector>
#include <algorithm>
#include <string>
#include <cwchar>
#include <cstring>

enum : uint8_t { kOsdFrReal = 0, kOsdFrGen = 1, kOsdFrSrc = 2 };                               // frame kind (deliverer it.kind)
enum : uint8_t { kOsdFlDropped = 2 };                                                           // per-frame flags

enum class OsdGraphTime : uint8_t { Handed, Presented };                                 // which one the graph plots

struct OsdFrameSample {
    int64_t qpc = 0;        // q0: Deliver start (QPC ticks) = handed to the renderer; for a drop: the drop point
    int64_t presentQpc = 0; // q1: Deliver returned (MPC-VR presents synchronously on the delivery thread = presented); 0 = none
    uint32_t targetUs = 0;  // ideal output interval at this frame (1e6 / output rate), us
    uint8_t kind = kOsdFrReal, flags = 0;
};
inline int64_t OsdSampleTime(const OsdFrameSample& s, OsdGraphTime t) { return t == OsdGraphTime::Presented ? s.presentQpc : s.qpc; }

// Single writer, many readers. Each slot = three relaxed atomics (q0, q1, packed) (no torn multi-field copy); the count is published with
// release. A reader copies, re-reads the count and keeps only indices the writer cannot have touched (> count2 - N):
// usable depth N - 1 (as today's kFtRing - 1).
template <uint32_t N = 8192>
struct OsdFrameRing {
    static_assert((N & (N - 1)) == 0, "ring size is a power of two");
    static constexpr uint32_t kSize = N;
    std::atomic<int64_t> qpc[N]{}, presentQpc[N]{};
    std::atomic<uint64_t> packed[N]{};   // targetUs | kind << 32 | flags << 40
    std::atomic<uint64_t> count{0};

    void Push(const OsdFrameSample& s) {
        const uint64_t i = count.load(std::memory_order_relaxed);
        qpc[i % N].store(s.qpc, std::memory_order_relaxed);
        presentQpc[i % N].store(s.presentQpc, std::memory_order_relaxed);
        packed[i % N].store(uint64_t(s.targetUs) | uint64_t(s.kind) << 32 | uint64_t(s.flags) << 40,
                            std::memory_order_relaxed);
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
            const uint64_t p = packed[i % N].load(std::memory_order_relaxed);
            s.targetUs = uint32_t(p); s.kind = uint8_t(p >> 32); s.flags = uint8_t(p >> 40);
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
    uint8_t kind = 0, flags = 0;
};

// Points inside [nowQpc - windowSec, nowQpc] from a snapshot (oldest first, already cut at the base index). The first
// delivered frame of the snapshot has no interval (no point); drops never break the delivered-to-delivered chain.
// `which` picks the time plotted (handed = q0, presented = q1 when the renderer presents on our thread); a
// delivered entry without that time is skipped (no point, chain untouched); drops are always placed at their drop point (q0).
// P879: `enter` (optional) receives the last delivered interval BEFORE the window start (t = 0, ms NaN when there is none), so the
// line enters at the left edge; it is never part of the returned points (stats).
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
            p.t = (double(tq) - start) / qpcFreq;
            p.ms = drop ? NAN : double(tq - prev) * 1000.0 / qpcFreq;
            p.targetMs = e.targetUs / 1000.0; p.kind = e.kind; p.flags = e.flags;
            out.push_back(p);
        } else if (enter && !drop && double(tq) < start) {
            enter->t = (double(tq) - start) / qpcFreq;   // P896: its TRUE time (negative), so the left edge slope is right
            enter->ms = double(tq - prev) * 1000.0 / qpcFreq;
            enter->targetMs = e.targetUs / 1000.0; enter->kind = e.kind; enter->flags = e.flags;
        }
        if (!drop) prev = tq;
    }
    return out;
}

// Nearest rank on a sorted set: rank = ceil(N x num / den), in integers.
inline double OsdGraphNearestRank(const std::vector<double>& sorted, uint64_t num, uint64_t den)
{
    if (sorted.empty()) return NAN;
    const uint64_t n = sorted.size(), rank = (n * num + den - 1) / den;
    return sorted[size_t(std::clamp<uint64_t>(rank, 1, n) - 1)];
}

// Axis numbers: "0", one decimal below 100 ms,
// whole ms from 100 (a stall prints "208").
inline std::wstring OsdGraphAxisLabel(double ms)
{
    if (!(ms > 0)) return L"0";
    wchar_t b[32]; swprintf(b, 32, ms < 99.95 ? L"%.1f" : L"%.0f", ms);
    return b;
}

// One dot of a graph's line. The single pictures' line: v = ms, x = where in the output (px); the 90 s line: v = fps, x = 1 for a red second
struct OsdGraphDot { float v = 0, x = 0; };
constexpr unsigned kOsdGraphDotsMax = 1600;   // of the single pictures' line, and the most pixels a graph is wide
// a = the graph's rect (l, t, r, b output px), scale = { top, target ms (90 s line: 1 = with its 0 line), dots, on }, style = { line width px, y inset px
// (half the line + 0.5, so a value at 0 or at the top is not cut by the rect edge, + 5 % of the height = headroom), px scale (outH / 1080), which: 1 = the
// 90 s line, 2 = the single pictures' }
struct OsdGraphGeom { float a[4] = {}; float scale[4] = {}; float style[4] = {}; };
inline float OsdGraphLineW(unsigned outH) { return 1.5f * float(outH) / 1080.0f; }   // 1.5 px at 1080p, 3 px at 4K
inline OsdGraphGeom OsdGraphGeomFor(const float rectA[4], float topMs, float targetMs, unsigned dots, unsigned outH)
{
    OsdGraphGeom g;
    for (int i = 0; i < 4; ++i) g.a[i] = rectA[i];
    const float w = OsdGraphLineW(outH);
    g.scale[0] = topMs; g.scale[1] = targetMs; g.scale[2] = float(dots); g.scale[3] = (dots && topMs > 0) ? 1.0f : 0.0f;
    g.style[0] = w; g.style[1] = w * 0.5f + 0.5f; g.style[2] = float(outH) / 1080.0f;   // P884: style.z = px scale (dashes, thin lines)
    return g;
}
// G4: headroom of the mode-1 / mode-2 lines: 5 % of A's height added to the y inset at top and bottom (plot = the inner ~90 %)
inline float OsdGraphHeadroom(const float rectA[4]) { return 0.05f * (rectA[3] - rectA[1]); }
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
// G3 (layout A): the 90 s line: a dot per second (oldest first, at most 90), v = outFps clamped to the range top; geom scale = { topFps, 0, n, on }.
// Top 0 (only stall seconds) -> 1: no divide by 0 in OsdGraphY and the red ticks still show.
struct OsdGraphBuiltSec { std::vector<OsdGraphDot> t3; OsdGraphGeom geom; double topFps = 0; unsigned red = 0; };
inline OsdGraphBuiltSec OsdGraphBuildSec(const std::vector<OsdSecBucket>& v, const float rectA[4], unsigned outH, bool baseline = false)
{
    OsdGraphBuiltSec r;
    r.topFps = OsdSecRangeTop(v);
    const float top = r.topFps > 0 ? float(r.topFps) : 1.0f;
    const size_t n = std::min<size_t>(v.size(), OsdSecBuckets::kKeep), first = v.size() - n;
    r.t3.assign(n, OsdGraphDot{});
    for (size_t j = 0; j < n; ++j) {
        const OsdSecBucket& k = v[first + j];
        r.t3[j].v = std::min(k.outFps, top); r.t3[j].x = k.red ? 1.0f : 0.0f;
        r.red += k.red ? 1 : 0;
    }
    r.geom = OsdGraphGeomFor(rectA, top, 0.0f, unsigned(n), outH);
    r.geom.style[3] = 1.0f;
    r.geom.style[1] += OsdGraphHeadroom(rectA);   // G4: the plot uses the inner ~90 % (a steady line does not sit on the top edge)
    r.geom.scale[1] = baseline ? 1.0f : 0.0f;   // G10: the 0 baseline (OsdGraphDrawSec), the stacked box's graph 2 only
    return r;
}
// G4 (layout C): the per-frame OUTPUT frame-time line: one dot per delivered interval whose end lies in the last windowSec (OsdGraphPoints: drop
// marks skipped; the entering interval at x = A.l), oldest first, the newest kept when over kOsdGraphDotsMax: v = min(ms, top), x = the interval's
// end. Fixed scale: top = 5 x the target (the last point's, else the entering one's); no column max (narrow spikes).
struct OsdGraphBuiltFrm { std::vector<OsdGraphDot> t3; OsdGraphGeom geom; double targetMs = 0, topMs = 0, maxMs = 0; unsigned amber = 0, clamped = 0, cut = 0; };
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
    const size_t n = std::min<size_t>(v.size(), kOsdGraphDotsMax), first = v.size() - n;
    r.cut = unsigned(first);
    r.t3.assign(n, OsdGraphDot{});
    const float top = r.topMs > 0 ? float(r.topMs) : 1.0f;
    for (size_t j = 0; j < n; ++j) {
        const double ms = v[first + j].second;
        r.t3[j].v = std::min(float(ms), top);
        r.t3[j].x = float(double(rectA[0]) + v[first + j].first / windowSec * double(rectA[2] - rectA[0]));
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
// The live graphs. The deliverer calls Feed once per delivered (or dropped) output frame; the painter's thread reads. Feed with want = false does nothing
// (zero cost while the graphs are not wanted); the off -> on edge and Reset (file change, seek) move the snapshot base.
template <uint32_t N = 8192>
struct OsdGraphLive {
    OsdFrameRing<N> ring;
    std::atomic<uint64_t> base{0};          // first ring index of this file / since the last seek or off -> on edge
    OsdGraphTime which = OsdGraphTime::Handed;   // set before the first Feed; never changed while feeding
    // deliverer thread only
    bool on = false;
    std::atomic<uint32_t> resets{0};        // P907: bumped by every Reset (the drawing thread's box width latch key, OsdWidthLatch)
    OsdSecBuckets secs;                     // G1: the 90 s line's per-second buckets (fed with the ring, same reset rules)
    std::atomic<uint64_t> secBase{0};       // G1: first bucket index since the last Reset
    void Reset() { base.store(ring.count.load(std::memory_order_relaxed), std::memory_order_release);
                   secs.Restart(); secBase.store(secs.count.load(std::memory_order_relaxed), std::memory_order_release);
                   resets.fetch_add(1, std::memory_order_release); }
    std::vector<OsdSecBucket> Seconds() const { return secs.Snapshot(secBase.load(std::memory_order_acquire)); }
    OsdPaceStats Pace(int64_t nowQpc, double qpcFreq) const { return OsdPaceStatsFor(ring.Snapshot(base.load(std::memory_order_acquire)), nowQpc, qpcFreq, which); }
    void Feed(const OsdFrameSample& s, double qpcFreq, bool want) {
        if (!want) { on = false; return; }
        if (!on) { on = true; Reset(); }
        if ((s.flags & kOsdFlDropped) == 0 && qpcFreq > 0)
            if (const int64_t tq = OsdSampleTime(s, which); tq != 0) secs.Feed(tq, s.kind != kOsdFrGen, qpcFreq, s.targetUs);
        ring.Push(s);
    }
};
// A value's height in a graph: the labels (osd_text.h) and the painter (osd_paint.h, where the graph is drawn) share it.
inline float OsdGraphY(const OsdGraphGeom& g, float ms)
{
    return g.a[3] - g.style[1] - std::min(std::max(ms, 0.0f), g.scale[0]) / g.scale[0] * (g.a[3] - g.a[1] - 2.0f * g.style[1]);
}
