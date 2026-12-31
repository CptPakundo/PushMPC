// pushmpc.Enhance: the frame scheduling, rate and warm-core reuse rules, free of VapourSynth and D3D11 so the unit tests
// (tests/unit/vs_sched_test.cpp) compile them directly.
//
// Pull model: VapourSynth asks for output frame n. Grid says which source frame s and place sub it is: sub 0 is s's real frame,
// sub 1..k-1 are generated between s and s + 1, so they need s + 1 submitted. k may change from picture to picture (vs_pace.h: a
// file that switches between 24p and 30p); a clip with one count has n = s * k + sub. pushcore hands out frames
// in presentation order (for each submitted source s: the generated frames of the pair (s - 1, s), then s's real frame);
// every output lands in a small cache keyed by its output index, which comes from the frame's pts (we submit
// pts(s) = s x source duration, so a generated frame's pts sits on s's k-th grid). A generated frame pushcore did not
// produce (skippedGenerated) is replaced by the nearest real frame instead of stalling.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <numeric>
#include <string>
#include <vector>
#include "../../../base/clock.h"   // the one monotonic clock
#include "eof_text.h"              // kUnknownLengthFrames
#include "../../../logic/measure/pacing.h"   // the one pacing record of every route
#include "../../../logic/picture/out_yuv.h"   // the colours of a film that names none

namespace pmvs {

// ------------------------------------------------------------------------------------------------ rates
struct Rational { int64_t num = 0, den = 1; };
inline Rational Reduce(int64_t num, int64_t den)
{
    if (den < 0) { num = -num; den = -den; }
    if (den == 0) return { 0, 1 };
    const int64_t g = std::gcd(num < 0 ? -num : num, den);
    return g ? Rational{ num / g, den / g } : Rational{ num, den };
}
// output rate = source rate x k (0/x stays 0: variable rate, the frame durations carry the timing)
inline Rational OutputRate(int64_t fpsNum, int64_t fpsDen, int k) { return fpsNum <= 0 || fpsDen <= 0 ? Rational{ 0, 1 } : Reduce(fpsNum * k, fpsDen); }
// _DurationNum / _DurationDen of an output frame: the source frame's duration / k
inline Rational OutputDuration(int64_t durNum, int64_t durDen, int k) { return durNum <= 0 || durDen <= 0 ? Rational{ 0, 1 } : Reduce(durNum, durDen * k); }

// a picture's distance as the player hands it over, rounded to 1 us: one that is the rounding of a whole rate or of its NTSC form is that rate's own, so
// the sum of a long film's pictures does not run away from its clock (24000/1001: 0.33 us a picture)
inline Rational ExactDuration(int64_t num, int64_t den)
{
    constexpr int64_t kNtsc = 1001;   // a whole rate x 1000 / 1001
    if (num <= 0 || den <= 0) return { 0, 1 };
    if (den == 1000000) for (const int64_t unit : { int64_t(1000), kNtsc }) {
        const int64_t rate = std::llround(double(unit) * 1000.0 / double(num));
        if (rate > 0 && std::llround(double(unit) * 1000.0 / double(rate)) == num) return Reduce(unit, rate * 1000);
    }
    return { num, den };
}

inline int64_t OutputFrames(int64_t srcFrames, int k) { return srcFrames * k; }
struct Pos { int64_t src = 0; int sub = 0; };
// the source range an output needs: s alone for the real frame, s .. s + 1 for a generated one (s alone at the clip's end)
// lookahead: a backend that settles a source frame's outputs only once `lookahead` later frames are in (the GPU engine's
// Dedup) needs them submitted too
inline void Needs(const Pos& p, int64_t srcFrames, int64_t& lo, int64_t& hi, int lookahead = 0)
{
    lo = p.src;
    hi = std::min((p.sub == 0 ? p.src : p.src + 1) + lookahead, srcFrames - 1);
}
// the nearest real frame for a generated one that is missing (k: the count of its pair)
inline int64_t NearestReal(const Pos& p, int k, int64_t srcFrames) { return std::min(p.sub * 2 <= k ? p.src : p.src + 1, srcFrames - 1); }

// ------------------------------------------------------------------------------------------------ submission plan
inline constexpr int64_t kMaxGap = 4; // a forward jump of at most this many source frames is submitted through, else reset
// pushcore with held-frame re-timing (PushCoreSettings.heldFrames): a source frame's outputs come once the frames up to
// 6 after it are in (logic/picture/HeldFrames.h kCascadeLookahead: the source repair's plans of its parts' future ends;
// the re-timer alone waits 3, the live flash test 2). mpv's vapoursynth buffer (vf_vapoursynth.c: buffered-frames x
// concurrent-frames frames, 8 x 2 = 16; a request at or past its oldest frame + 16 drops the oldest, one before its oldest
// fails) must hold the request window: s .. s + 1 + this, with the concurrent next output reaching one further, needs 8
// (sched_test's mpv buffer model fails at 7, passes at 8; mpv has 16).
// buffered-frames stays 8: mpv reads that far ahead whatever is asked and drops those frames when the filter is removed
// or added again (integrations/mpv/pushmpc.lua)
inline constexpr int kPushcoreLookahead = 6;
inline constexpr int kMpvBufferFrames = 8 * 2;   // pushmpc.lua: buffered 8, concurrent 2

struct Plan { bool discontinuity = false; int64_t from = 0, to = -1; };
// the source frames to request in arInitial: from what is already submitted (a short gap is filled in) up to hi
inline int64_t RequestFrom(int64_t nextSubmit, int64_t s, int64_t hi)
{
    return nextSubmit >= s - kMaxGap && nextSubmit <= hi ? std::min(nextSubmit, s) : s;
}
// what to submit for output n: nothing (already submitted), the frames from nextSubmit (in order), or a reset at s.
// requestedFrom = what arInitial requested (only those source frames are available now).
// evicted = the output was cached once and dropped (a jump back): it has to be made again. Not evicted and already
// submitted = pushcore skipped it (or it is still on its way): no submit, the wait and the fallback handle it.
inline Plan PlanSubmit(int64_t nextSubmit, int64_t s, int64_t hi, int64_t requestedFrom, bool cached, bool evicted)
{
    Plan p;
    if (cached) return p;
    if (nextSubmit > hi) {
        if (evicted) { p.discontinuity = true; p.from = s; p.to = hi; }
        return p;
    }
    if (nextSubmit >= requestedFrom && nextSubmit >= s - kMaxGap) { p.from = nextSubmit; p.to = hi; return p; }
    p.discontinuity = true; p.from = s; p.to = hi;
    return p;
}

// ------------------------------------------------------------------------------------------------ the output numbers
// Which output number is which picture, and its pts. Source frame s has K(s) outputs: its own and those up to the next one. The frames of one count are
// a run; a count is fixed once (Fix, in order), so a number handed out keeps its meaning. A pipeline's backend reads the pipeline's own.
class Grid {
public:
    explicit Grid(double dur100ns = 417083.3, int k = 1) : srcDur100ns(dur100ns), m_runs{ { 0, 0, std::max(1, k) } } {}
    double srcDur100ns;          // one source frame, 100 ns
    int K(int64_t s) const { return Of(s, &Run::s).k; }
    int64_t First(int64_t s) const { const Run& r = Of(s, &Run::s); return r.n + (s - r.s) * r.k; }   // s's own output number
    Pos Map(int64_t n) const { const Run& r = Of(n, &Run::n); return { r.s + (n - r.n) / r.k, int((n - r.n) % r.k) }; }
    int64_t Pts(int64_t s) const { return int64_t(std::llround(double(s) * srcDur100ns)); }
    int64_t Pts(int64_t s, int sub) const { return Pts(s) + int64_t(std::llround(double(sub) * srcDur100ns / K(s))); }
    int64_t Index(int64_t pts) const
    {
        const double at = double(pts) / srcDur100ns;
        const int64_t s = int64_t(std::floor(at + 1e-3));   // a pts is rounded to 100 ns: a thousandth of a frame is far more, and far less than a count's step
        return First(s) + int64_t(std::llround((at - double(s)) * K(s)));
    }
    // how far a pts lies from its number's place, in outputs
    double Off(int64_t pts) const { const Pos p = Map(Index(pts)); return std::fabs(double(pts - Pts(p.src, p.sub))) * K(p.src) / srcDur100ns; }
    // the counts come one by one: every frame below Fixed() has its own, the rest the newest until theirs is known. One count for all: nothing is open
    void Open() { m_fixed = 0; }
    int64_t Fixed() const { return m_fixed; }
    void Fix(int k)
    {
        const int64_t s = m_fixed++;
        k = std::max(1, k);
        if (k == m_runs.back().k) return;
        if (m_runs.back().s == s) m_runs.back().k = k;
        else { const int64_t n = First(s); m_runs.push_back({ s, n, k }); }
    }
private:
    struct Run { int64_t s, n; int k; };   // from source frame s = output n on: k outputs a frame
    const Run& Of(int64_t v, int64_t Run::* from) const { size_t i = m_runs.size() - 1; while (i && m_runs[i].*from > v) --i; return m_runs[i]; }   // asked near the newest
    std::vector<Run> m_runs;
    int64_t m_fixed = INT64_MAX;
};
inline double SrcDur100ns(int64_t fpsNum, int64_t fpsDen) { return fpsNum > 0 && fpsDen > 0 ? 1e7 * double(fpsDen) / double(fpsNum) : 1e7 / 23.976; }

// ------------------------------------------------------------------------------------------------ the pipeline
// Frame: what the cache holds (a VSFrame* in the plugin, an int in the tests). The backend submits source frames and
// polls finished outputs; the pipeline owns the order, the cache and the fallback.
template <class Frame> struct Out { int64_t pts = 0; bool generated = false; Frame frame{}; };
template <class Frame> struct Backend {
    virtual ~Backend() = default;
    virtual bool CanSubmit() = 0;
    virtual bool Submit(int64_t s, int64_t pts, bool discontinuity, std::string& err) = 0;
    virtual bool Full() const { return false; }   // the last Submit was refused only because what is finished waits to be fetched, whatever CanSubmit had said: Poll, then the same picture again
    virtual bool Poll(uint32_t timeoutMs, std::vector<Out<Frame>>& out, std::string& err) = 0; // appends
    virtual bool Flush(std::string& err) = 0;
    virtual void Release(Frame f) = 0;
    virtual int64_t Now100ns() { return pm::Mono100ns(); }   // a test may bring its own clock
    virtual uint64_t NowMs() { return uint64_t(Now100ns() / 10000); }
};

template <class Frame> class Pipeline {
public:
    struct Result { bool ok = false; Frame frame{}; bool repeated = false; int64_t repeatOf = -1; std::string err; pm_pacing pace{}; };
    struct Counters { uint64_t submitted = 0, outputs = 0, generated = 0, repeats = 0, discontinuities = 0, offGrid = 0, evicted = 0; pm_pacing_run pacing{}; };

    void Init(int k, int64_t srcFrames, double srcDur100ns) { m_grid = Grid(srcDur100ns, k); m_srcFrames = srcFrames; }
    void SetLookahead(int lookahead) { m_look = std::max(0, lookahead); }
    int Lookahead() const { return m_look; }
    // the stream ends before source frame e (learnt while playing: an unknown-length source, eof_guard.h); from here on
    // the requests and the outputs are those of a clip of e frames
    void SetEnd(int64_t e) { if (e > 0 && e < m_srcFrames) m_srcFrames = e; }
    int64_t SrcFrames() const { return m_srcFrames; }
    int64_t End() const { return m_srcFrames >= kUnknownLengthFrames ? INT64_MAX : m_grid.First(m_srcFrames); }   // the first output past the clip
    const Grid& GridOf() const { return m_grid; }
    Grid& Counts() { return m_grid; }   // vs_pace.h fixes them
    int64_t NextSubmit() const { return m_nextSubmit; }
    const Counters& Count() const { return m_count; }
    size_t Cached() const { return m_cache.size(); }
    bool Has(int64_t n) const { return m_cache.count(n) != 0; }   // output n is made already

    void Requests(int64_t n, int64_t& from, int64_t& to) const
    {
        int64_t lo, hi; Needs(m_grid.Map(n), m_srcFrames, lo, hi, m_look);
        from = std::min(Has(n) ? lo : RequestFrom(m_nextSubmit, lo, hi), m_grid.Fixed());   // a frame without its count yet is asked for too: it says its own
        to = hi;
    }
    // produce output n; the frame stays owned by the cache (the caller adds its own reference). Its pacing record: a request for a frame
    // number says no time, so only the request, the end of its wait (not known for a frame the cache already held) and the hand-off are known
    // requestedTo: the last source frame the request holds (a look-ahead that grew since then must not submit past it)
    Result Produce(int64_t n, int64_t requestedFrom, Backend<Frame>& b, uint32_t waitMs, int64_t requestedTo = INT64_MAX)
    {
        const bool had = Has(n);
        const int64_t asked = b.Now100ns();
        Result r = Make(n, requestedFrom, requestedTo, b, waitMs, true);
        const int64_t now = b.Now100ns();
        if (r.ok) pm_pacing_note(&m_count.pacing, r.pace = { .asked = asked, .ready = had ? 0 : now, .handoff = now });
        return r;
    }
    void Clear(Backend<Frame>& b)
    {
        for (auto& [i, f] : m_cache) b.Release(f);
        m_cache.clear();
        m_nextSubmit = -1000000; m_realSeen = -1; m_evictedBelow = 0;
    }
    template <class F> void ClearWith(F releaseFn)
    {
        for (auto& [i, f] : m_cache) releaseFn(f);
        m_cache.clear();
        m_nextSubmit = -1000000; m_realSeen = -1; m_evictedBelow = 0;
    }
    // the pipeline is new after a reopen or reuse: the next submit must be a discontinuity
    void Reset() { m_nextSubmit = -1000000; m_realSeen = -1; m_evictedBelow = 0; }

private:
    Result Make(int64_t n, int64_t requestedFrom, int64_t requestedTo, Backend<Frame>& b, uint32_t waitMs, bool retry)
    {
        Result r;
        const Pos pos = m_grid.Map(n);
        int64_t lo, hi; Needs(pos, m_srcFrames, lo, hi, m_look);
        hi = std::min(hi, requestedTo);
        const Plan plan = PlanSubmit(m_nextSubmit, pos.src, hi, requestedFrom, Has(n), n < m_evictedBelow);
        if (plan.discontinuity) {
            if (!b.Flush(r.err)) return r;
            m_count.discontinuities++;
            m_realSeen = pos.src - 1;
            m_evictedBelow = std::min(m_evictedBelow, m_grid.First(pos.src));
        }
        for (int64_t i = plan.from; i <= plan.to; ++i) {
            const uint64_t until = b.NowMs() + waitMs;
            for (;;) {   // a graph may open in a poll
                const bool room = b.CanSubmit();
                if (room && b.Submit(i, m_grid.Pts(i), plan.discontinuity && i == plan.from, r.err)) break;
                if (room && !b.Full()) return r;
                if (b.NowMs() > until) { r.err = "pushcore stays busy"; return r; }
                r.err.clear();
                if (!Drain(b, 5, r.err)) return r;
            }
            m_count.submitted++;
            m_nextSubmit = i + 1;
            if (!Drain(b, 0, r.err)) return r;
        }
        // wait until n is there, or until what it needs has come out without it
        const int64_t needReal = pos.sub == 0 ? pos.src : std::min(pos.src + 1, m_srcFrames - 1);
        const uint64_t deadline = b.NowMs() + waitMs;
        while (!Has(n) && m_realSeen < needReal) {
            if (!Drain(b, 10, r.err)) return r;
            if (b.NowMs() > deadline) break;
        }
        if (Has(n)) { r.ok = true; r.frame = m_cache[n]; }
        else {
            const int64_t real = m_grid.First(NearestReal(pos, m_grid.K(pos.src), m_srcFrames));
            const int64_t other = m_grid.First(pos.src);
            const int64_t pick = Has(real) ? real : Has(other) ? other : -1;
            if (pick < 0 && retry && !plan.discontinuity) { m_evictedBelow = std::max(m_evictedBelow, n + 1); return Make(n, requestedFrom, requestedTo, b, waitMs, false); }
            if (pick < 0) { r.err = "pushcore delivered neither the frame nor a real neighbour"; Evict(b, pos.src); return r; }
            r.ok = true; r.frame = m_cache[pick]; r.repeated = true; r.repeatOf = pick;
            m_count.repeats++;
        }
        Evict(b, pos.src);
        return r;
    }
    bool Drain(Backend<Frame>& b, uint32_t timeoutMs, std::string& err)
    {
        std::vector<Out<Frame>> out;
        if (!b.Poll(timeoutMs, out, err)) return false;
        for (auto& o : out) {
            const int64_t idx = m_grid.Index(o.pts);
            if (m_grid.Off(o.pts) > 0.25) m_count.offGrid++;
            m_count.outputs++;
            if (o.generated) m_count.generated++;
            else m_realSeen = std::max(m_realSeen, m_grid.Map(idx).src);
            auto it = m_cache.find(idx);
            if (it != m_cache.end()) { b.Release(it->second); it->second = o.frame; }
            else m_cache.emplace(idx, o.frame);
        }
        return true;
    }
    // keep the previous source's outputs (a fallback and a short step back), drop older ones; cap the size
    // (never s's own outputs: the frame just handed out is among them). Frames ahead of s stay unless the cache is full.
    void Evict(Backend<Frame>& b, int64_t s)
    {
        const int64_t keepFrom = s > 0 ? m_grid.First(s - 1) : 0, current = m_grid.First(s), next = m_grid.First(s + 1);
        while (!m_cache.empty()) {
            auto it = m_cache.begin();
            if (it->first >= current || (it->first >= keepFrom && m_cache.size() <= kMaxCache)) break;
            m_evictedBelow = std::max(m_evictedBelow, it->first + 1); b.Release(it->second); m_cache.erase(it); m_count.evicted++;
        }
        while (m_cache.size() > kMaxCache) { // far ahead of s (a jump back): drop the newest
            auto it = std::prev(m_cache.end());
            if (it->first < next) break;
            b.Release(it->second); m_cache.erase(it); m_count.evicted++;
        }
    }
    static constexpr size_t kMaxCache = 96;
    Grid m_grid;
    int m_look = 0;
    int64_t m_srcFrames = 0;
    int64_t m_nextSubmit = -1000000;
    int64_t m_realSeen = -1;
    int64_t m_evictedBelow = 0;   // outputs below this were cached once and dropped
    std::map<int64_t, Frame> m_cache;
    Counters m_count;
};

// ------------------------------------------------------------------------------------------------ warm core reuse
// mpv reloads the script on every seek: the next instance reuses the process's open core when the stream matches.
struct CoreKey {
    uint32_t width = 0, height = 0, format = 0;
    int32_t fpsNum = 0, fpsDen = 0, range = 0, matrix = 0, primaries = 0, transfer = 0;
    uint32_t displayHdr = 0;
    std::array<float, 3> meta{};   // HDR10 static metadata (mastering peak, MaxCLL, MaxFALL) in the stream info; 0 = absent
    uint64_t adapterLuid = 0;
    std::vector<uint8_t> settings; // the PushCoreSettings bytes (zero-initialised before filling)
    std::vector<uint8_t> graph;    // HDRC-2d6: the bytes of pm::GraphPart(settings): the settings minus the live-only class
    bool SameStream(const CoreKey& o) const
    {
        return width == o.width && height == o.height && format == o.format && fpsNum == o.fpsNum && fpsDen == o.fpsDen && range == o.range
            && matrix == o.matrix && primaries == o.primaries && transfer == o.transfer && displayHdr == o.displayHdr && meta == o.meta && adapterLuid == o.adapterLuid;
    }
};
enum class Reuse { Open, Flush, Live, Reload, Reopen };
inline const char* ReuseName(Reuse r) { return r == Reuse::Flush ? "flush (warm core reused)" : r == Reuse::Live ? "flush + setSettings (warm core, live-only settings: no rebuild)" : r == Reuse::Reload ? "setSettings + reload (warm core, new settings)" : r == Reuse::Reopen ? "reopen (stream changed)" : "open (cold)"; }
inline Reuse DecideReuse(bool haveCore, const CoreKey& cur, const CoreKey& next)
{
    if (!haveCore) return Reuse::Open;
    if (!cur.SameStream(next)) return Reuse::Reopen;
    // HDRC-2d6: only the live-only class differs (Veyra's HDR curve, its peak, deband, grain: pm::GraphPart) = setSettings, no reload
    return cur.settings == next.settings ? Reuse::Flush : cur.graph == next.graph ? Reuse::Live : Reuse::Reload;
}

// ------------------------------------------------------------------------------------------------ readback bandwidth
// What the route sustains (GB/s read back, one direction; mpv's re-upload costs the same again), measured on an RTX 5090
// in mpv (test pass 2026-11-26): 4K RGB24 x2 = 1.15 GB/s played clean, x4 = 2.30 GB/s dropped 2328 of 4000 frames.
// Above it Auto converts to 4:2:0 on the GPU first, and Auto's multiplier stops where even 4:2:0 would exceed it
// (ReadbackMaxK). Faster routes (vf_pushmpc, zero copy) have no such limit.
inline constexpr double kReadbackLimitGBs = 1.6;
enum class Chroma { Auto = 0, C444 = 1, C420 = 2 };
inline double ReadbackGBs(uint32_t w, uint32_t h, bool tenBit, bool c444, double outFps)
{
    const double bytesPerSample = tenBit ? 2.0 : 1.0;
    const double samples = double(w) * h * (c444 ? 3.0 : 1.5);
    return samples * bytesPerSample * outFps / 1e9;
}
// the largest multiplier whose 4:2:0 readback fits kReadbackLimitGBs (at least 1)
inline int ReadbackMaxK(uint32_t w, uint32_t h, bool tenBit, double srcFps)
{
    const double one = ReadbackGBs(w, h, tenBit, false, srcFps > 0 ? srcFps : 23.976);
    return one <= 0 ? 16 : std::max(1, int(kReadbackLimitGBs / one + 1e-9));
}
struct ChromaDecision { bool use420 = false; double gbs444 = 0, gbs420 = 0; std::string why; };
inline ChromaDecision DecideChroma(Chroma mode, uint32_t w, uint32_t h, bool tenBit, double outFps)
{
    ChromaDecision d;
    d.gbs444 = ReadbackGBs(w, h, tenBit, true, outFps);
    d.gbs420 = ReadbackGBs(w, h, tenBit, false, outFps);
    char b[200];
    if (mode == Chroma::C444) { d.use420 = false; snprintf(b, sizeof(b), "4:4:4 (your setting; %.2f GB/s readback)", d.gbs444); }
    else if (mode == Chroma::C420) { d.use420 = true; snprintf(b, sizeof(b), "4:2:0 (your setting; %.2f GB/s readback)", d.gbs420); }
    else if (d.gbs444 > kReadbackLimitGBs) { d.use420 = true; snprintf(b, sizeof(b), "Auto: 4:2:0 on the GPU before readback (4:4:4 would be %.2f GB/s > %.1f; 4:2:0 %.2f GB/s)", d.gbs444, kReadbackLimitGBs, d.gbs420); }
    else { d.use420 = false; snprintf(b, sizeof(b), "Auto: 4:4:4 (%.2f GB/s readback <= %.1f)", d.gbs444, kReadbackLimitGBs); }
    d.why = b;
    return d;
}

// ------------------------------------------------------------------------------------------------ colour props
// VapourSynth's _Matrix/_Primaries/_Transfer are ITU-T H.273 codes, the same numbers as FFmpeg's enums that
// PushCoreStreamInfo uses; only the range differs (VS: 0 full, 1 limited; FFmpeg: 1 limited, 2 full, 0 unspecified).
inline int32_t FfRangeFromVs(int64_t vsRange, bool present) { return !present ? 1 : vsRange == 0 ? 2 : 1; }
inline bool IsHdrTransfer(int32_t t) { return t == 16 || t == 18; }
// mpv hands out no frame while the script loads ("Frame requested during init" gives a dummy), so the core opens with a
// guess and is reopened at the first real frame when its colour differs; the guess comes from the previous instance
// of the same stream (mpv's reload on a seek) or from the format (out_yuv.h Expected).
struct Colour {
    int32_t matrix = 1, transfer = 1, primaries = 1, range = 1;   // FFmpeg / H.273 codes, range 1 limited 2 full
    bool operator==(const Colour&) const = default;
};
inline Colour GuessColour(uint32_t w, uint32_t h, int bits)
{
    const pm::FilmColour c = pm::Expected({}, pm::kMpvTakes, int(w), int(h), bits);
    return { c.matrix, c.transfer, c.primaries, c.range };
}
// the colour of a frame from its properties; absent or unspecified (2) values keep the fallback's
inline Colour ColourFromProps(const Colour& fallback, int64_t matrix, bool hasMatrix, int64_t transfer, bool hasTransfer, int64_t primaries, bool hasPrimaries, int64_t vsRange, bool hasRange)
{
    Colour c = fallback;
    if (hasMatrix && matrix != 2) c.matrix = int32_t(matrix);
    if (hasTransfer && transfer != 2) c.transfer = int32_t(transfer);
    if (hasPrimaries && primaries != 2) c.primaries = int32_t(primaries);
    if (hasRange) c.range = FfRangeFromVs(vsRange, true);
    return c;
}

} // namespace pmvs
