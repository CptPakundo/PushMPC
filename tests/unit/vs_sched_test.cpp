// Unit tests for pushmpc.Enhance's scheduling, rate, reuse, bandwidth and Auto glue (no VapourSynth, no GPU).
#include <cstdio>
#include <deque>
#include <random>
#include <set>
#include "autopick.h"
#include "schedule.h"
#include "vs_plays.h"
#include "mp_params.h"
#include "../../logic/picture/HeldPlacement.h"   // the GPU backend's order of outputs
#include "../contract/logic_test.h"   // the one runner: one module per test, the verdict line

using namespace pmvs;

// a model of pushcore's output order: on submit s, the generated frames of (s - 1, s), then s's real frame
struct FakeCore : Backend<int> {
    int k = 1; double dur = 417083.3; int skipEvery = 0; int pairs = 0; const Grid* grid = nullptr;   // grid: a count for each pair
    int64_t prevPts = 0; bool havePrev = false;
    std::deque<Out<int>> q; int busyLeft = 0;
    int live = 0, flushes = 0, submits = 0; uint64_t now = 0;
    std::vector<int64_t> submitted;
    bool CanSubmit() override { if (busyLeft > 0) { --busyLeft; return false; } return true; }
    bool Submit(int64_t s, int64_t pts, bool disc, std::string&) override
    {
        submitted.push_back(disc ? -1 - s : s);
        ++submits;
        if (disc) havePrev = false;
        const int k = grid && s > 0 ? grid->K(s - 1) : this->k;
        if (havePrev && k > 1 && !(skipEvery && ++pairs % skipEvery == 0))
            for (int i = 1; i < k; ++i) { q.push_back({ prevPts + int64_t(std::llround(double(pts - prevPts) * i / k)), true, 1 }); ++live; }
        q.push_back({ pts, false, 1 }); ++live;
        prevPts = pts; havePrev = true;
        return true;
    }
    bool Poll(uint32_t timeoutMs, std::vector<Out<int>>& out, std::string&) override
    {
        now += timeoutMs ? timeoutMs : 1;
        while (!q.empty()) { out.push_back(q.front()); q.pop_front(); }
        return true;
    }
    bool Flush(std::string&) override { live -= int(q.size()); q.clear(); havePrev = false; ++flushes; return true; }
    void Release(int) override { --live; }
    uint64_t NowMs() override { return now; }
};

LOGIC_MODULE(rates)
{
    Rational r = OutputRate(24000, 1001, 5);
    CHECK(r.num == 120000 && r.den == 1001);
    r = OutputRate(25, 1, 4); CHECK(r.num == 100 && r.den == 1);
    r = OutputRate(0, 1, 4); CHECK(r.num == 0);
    r = OutputDuration(1001, 24000, 5); CHECK(r.num == 1001 && r.den == 120000);
    r = OutputDuration(1, 24, 2); CHECK(r.num == 1 && r.den == 48);
    r = OutputDuration(2, 48, 4); CHECK(r.num == 1 && r.den == 96);
    CHECK(OutputFrames(100, 8) == 800);
    // a distance rounded to 1 us (mpv's) is its rate's own again; container stamps of 1 ms and anything that is no rate's rounding stay as they are
    const struct { int64_t num, den, n, d; } own[] = { { 41708, 1000000, 1001, 24000 }, { 33367, 1000000, 1001, 30000 }, { 41667, 1000000, 1, 24 }, { 33333, 1000000, 1, 30 },
                                                       { 40000, 1000000, 1, 25 }, { 16683, 1000000, 1001, 60000 }, { 42000, 1000000, 42000, 1000000 }, { 41000, 1000000, 41000, 1000000 },
                                                       { 33000, 1000000, 33000, 1000000 }, { 1001, 24000, 1001, 24000 }, { 0, 1, 0, 1 } };
    for (const auto& x : own) { const Rational e = ExactDuration(x.num, x.den); CHECK_MSG(e.num == x.n && e.den == x.d, "%lld/%lld -> %lld/%lld", (long long)x.num, (long long)x.den, (long long)e.num, (long long)e.den); }
    const Grid four(SrcDur100ns(24000, 1001), 4);
    Pos p = four.Map(17); CHECK(p.src == 4 && p.sub == 1);
    int64_t lo, hi;
    Needs(four.Map(16), 10, lo, hi); CHECK(lo == 4 && hi == 4);
    Needs(four.Map(17), 10, lo, hi); CHECK(lo == 4 && hi == 5);
    Needs(four.Map(39), 10, lo, hi); CHECK(lo == 9 && hi == 9);     // the clip's last generated slots: the last frame only
    CHECK(NearestReal(four.Map(17), 4, 10) == 4 && NearestReal(four.Map(19), 4, 10) == 5 && NearestReal(four.Map(18), 4, 10) == 4);
    CHECK(NearestReal(four.Map(39), 4, 10) == 9);
    const Grid g(SrcDur100ns(24000, 1001), 5);
    for (int64_t s = 0; s < 2000; s += 37) {
        CHECK(g.Index(g.Pts(s)) == s * 5);
        const int64_t a = g.Pts(s), b = g.Pts(s + 1);
        for (int i = 1; i < 5; ++i) CHECK(g.Index(a + int64_t(std::llround(double(b - a) * i / 5))) == s * 5 + i);
    }
}

// a file that switches between 24p and 30p (vs_pace.h): x5, x4 and x5 again, with a pair of 7 and one of 1 inside
static int CountAt(int64_t s) { return s == 70 ? 7 : s == 71 ? 1 : s < 40 || s >= 100 ? 5 : 4; }
LOGIC_MODULE(counts)
{
    constexpr int64_t kFrames = 160;
    Grid g(SrcDur100ns(24000, 1001), 5); g.Open();
    std::vector<Pos> given;   // what each number meant when its own count was known
    int64_t n = 0;
    for (int64_t s = 0; s < kFrames; ++s) {
        CHECK(g.Fixed() == s);
        g.Fix(CountAt(s));
        CHECK(g.K(s) == CountAt(s) && g.First(s) == n);
        for (int j = 0; j < CountAt(s); ++j, ++n) {
            const Pos p = g.Map(n);
            CHECK(p.src == s && p.sub == j && g.Index(g.Pts(s, j)) == n && g.Off(g.Pts(s, j)) < 0.001);
            given.push_back(p);
        }
    }
    for (size_t i = 0; i < given.size(); ++i) { const Pos p = g.Map(int64_t(i)); CHECK(p.src == given[i].src && p.sub == given[i].sub); }
    CHECK(g.First(kFrames) == int64_t(given.size()));
    CHECK(g.Off(g.Pts(50, 1) + int64_t(g.srcDur100ns / 4 * 0.4)) > 0.25);   // between two places
    {   // an end found while playing: the numbers stop at the counts' sum; a stream whose length is not known has no end
        Pipeline<int> pipe; pipe.Init(5, kUnknownLengthFrames, g.srcDur100ns); pipe.Counts().Open();
        CHECK(pipe.End() == INT64_MAX);
        for (int64_t s = 0; s < 60; ++s) pipe.Counts().Fix(CountAt(s));
        pipe.SetEnd(60); CHECK(pipe.End() == 40 * 5 + 20 * 4);
    }
    // the GPU backend's order (Placement): position p's pictures are numbers First(p - 1) + j, its own First(p)
    pushmpc::held::Placement order; order.Configure(5, 3, kFrames);
    std::vector<pushmpc::held::Settled> out;
    for (int64_t s = 0; s < kFrames; ++s) { order.Push(s, s % 2 == 1 && s < 90, s > 0 ? g.K(s - 1) : 0); order.Settle(out); }
    CHECK(int64_t(out.size()) == g.First(kFrames - 1) + 1);
    for (size_t i = 0; i < out.size(); ++i) CHECK(int64_t(i) == (out[i].j ? g.First(out[i].src - 1) + out[i].j : g.First(out[i].src)));
}

LOGIC_MODULE(plan)
{
    // sequential: submit what is new
    Plan p = PlanSubmit(5, 4, 5, 4, false, false); CHECK(!p.discontinuity && p.from == 5 && p.to == 5);
    // nothing to do when it is cached
    p = PlanSubmit(5, 4, 5, 4, true, false); CHECK(p.to < p.from);
    // a short gap forward is filled in
    p = PlanSubmit(5, 8, 9, 5, false, false); CHECK(!p.discontinuity && p.from == 5 && p.to == 9);
    CHECK(RequestFrom(5, 8, 9) == 5);
    // a long jump forward or a jump back resets
    p = PlanSubmit(5, 100, 101, 100, false, false); CHECK(p.discontinuity && p.from == 100 && p.to == 101);
    CHECK(RequestFrom(5, 100, 101) == 100);
    p = PlanSubmit(50, 10, 11, 10, false, true); CHECK(p.discontinuity && p.from == 10);   // a jump back to dropped outputs
    p = PlanSubmit(50, 10, 11, 10, false, false); CHECK(!p.discontinuity && p.to < p.from);  // skipped, not dropped: the fallback
    // already submitted through hi, frame missing (a skipped generated one): no submit, the fallback handles it
    p = PlanSubmit(6, 4, 5, 4, false, false); CHECK(!p.discontinuity && p.to < p.from);
    // first frame of a fresh pipeline
    p = PlanSubmit(-1000000, 0, 0, 0, false, false); CHECK(p.discontinuity && p.from == 0 && p.to == 0);
}

static int RunOrder(int k, int64_t srcFrames, const std::vector<int64_t>& order, int skipEvery, FakeCore& core, Pipeline<int>& pipe, int& repeats)
{
    core.k = k; core.skipEvery = skipEvery;
    pipe.Init(k, srcFrames, SrcDur100ns(24000, 1001));
    core.dur = SrcDur100ns(24000, 1001);
    pipe.Reset();
    int ok = 0; repeats = 0;
    for (int64_t n : order) {
        int64_t from, to; pipe.Requests(n, from, to);
        auto r = pipe.Produce(n, from, core, 2000);
        if (r.ok) ++ok;
        if (r.repeated) ++repeats;
    }
    return ok;
}

// pushcore with held-frame re-timing: a source frame's outputs come once kPushcoreLookahead later frames are in, and the
// last ones after the core's idle rule (here: three polls without a submit). The Pipeline with SetLookahead must give
// every output without a repeat (but the clip's last k - 1 slots), submit each source once, and ask mpv for no wider
// window than integrations/mpv/pushmpc.lua's buffered-frames (11) allows
struct LagCore : FakeCore {
    int lag = kPushcoreLookahead; int64_t newest = -1; int quiet = 0;
    std::deque<std::pair<int64_t, Out<int>>> held;
    bool Submit(int64_t s, int64_t pts, bool disc, std::string& e) override
    {
        const size_t before = q.size();
        FakeCore::Submit(s, pts, disc, e);
        while (q.size() > before) { held.push_back({ s, q.back() }); q.pop_back(); }
        std::stable_sort(held.begin(), held.end(), [](const auto& a, const auto& b) { return a.second.pts < b.second.pts; });
        newest = s; quiet = 0;
        return true;
    }
    bool Poll(uint32_t timeoutMs, std::vector<Out<int>>& out, std::string&) override
    {
        now += timeoutMs ? timeoutMs : 1;
        ++quiet;
        while (!held.empty() && (held.front().first <= newest - lag || quiet > 3)) { out.push_back(held.front().second); held.pop_front(); }
        return true;
    }
    bool Flush(std::string& e) override { live -= int(held.size()); held.clear(); return FakeCore::Flush(e); }
};
LOGIC_MODULE(pipeline_lookahead)
{
    for (int k : { 2, 4, 8 }) {
        LagCore core; Pipeline<int> pipe; int rep = 0;
        std::vector<int64_t> order; for (int64_t n = 0; n < 60 * k; ++n) order.push_back(n);
        core.k = k; pipe.Init(k, 60, SrcDur100ns(24000, 1001)); core.dur = SrcDur100ns(24000, 1001);
        pipe.SetLookahead(kPushcoreLookahead); pipe.Reset();
        int ok = 0; int64_t widest = 0;
        for (int64_t n : order) {
            int64_t from, to; pipe.Requests(n, from, to);
            widest = std::max(widest, to - pipe.GridOf().Map(n).src + 1);
            auto r = pipe.Produce(n, from, core, 2000);
            ok += r.ok; rep += r.repeated;
        }
        CHECK(ok == 60 * k);
        CHECK(rep == k - 1);
        CHECK(core.submits == 60);
        CHECK(pipe.Count().discontinuities == 1);
        CHECK(widest == kPushcoreLookahead + 2);                 // s .. s + 1 + look-ahead
    }
    // a look-ahead that grows while the file plays (the next graph holds frames back): the requests under way were made for the old one, and no
    // source frame past a request's own last one is submitted for it
    {
        LagCore core; Pipeline<int> pipe; const int k = 2;
        core.k = k; core.lag = 0; pipe.Init(k, 60, SrcDur100ns(24000, 1001)); core.dur = SrcDur100ns(24000, 1001);
        pipe.Reset();
        int ok = 0, past = 0, repeats = 0; int64_t f[2], t[2]; pipe.Requests(0, f[0], t[0]);
        for (int64_t n = 0; n < 59 * k; ++n) {
            pipe.Requests(n + 1, f[(n + 1) % 2], t[(n + 1) % 2]);   // the concurrent next request
            if (n == 20 * k) pipe.SetLookahead(kPushcoreLookahead);
            if (n == 30 * k) core.lag = kPushcoreLookahead;          // the new graph took over
            const auto r = pipe.Produce(n, f[n % 2], core, 2000, t[n % 2]);
            ok += r.ok; repeats += r.repeated; past += core.newest > t[n % 2];
        }
        CHECK(ok == 59 * k); CHECK(past == 0); CHECK(repeats == 0); CHECK(pipe.Count().discontinuities == 1);
    }
    // mpv's buffer (vf_vapoursynth.c, buffered-frames 8 x concurrent-frames 2 = 16): a request at or past the oldest
    // buffered frame + 16 drops the oldest ("too far in the future"), a request before the oldest fails ("Frame N requested,
    // but only have frames starting from M"). Requests of two outputs are issued before the first is produced (concurrent
    // requests), in order and with a forward jump (mpv dropping outputs: a kMaxGap fill): none may fail
    for (int k : { 2, 4, 8 }) for (int jump : { 0, 3 }) {
        LagCore core; Pipeline<int> pipe;
        core.k = k; pipe.Init(k, 80, SrcDur100ns(24000, 1001)); core.dur = SrcDur100ns(24000, 1001);
        pipe.SetLookahead(kPushcoreLookahead); pipe.Reset();
        int64_t oldest = 0; int failed = 0, ok = 0;
        auto ask = [&](int64_t from, int64_t to) {
            for (int64_t f = from; f <= to; ++f) { if (f < oldest) ++failed; while (f >= oldest + kMpvBufferFrames) ++oldest; }
        };
        std::vector<int64_t> order;
        for (int64_t n = 0; n < 80 * k; ++n) { if (jump && n == 30 * k) n += jump * k; order.push_back(n); }
        for (size_t i = 0; i < order.size(); ++i) {
            int64_t from, to; pipe.Requests(order[i], from, to); ask(from, to);
            if (i + 1 < order.size()) { int64_t f2, t2; pipe.Requests(order[i + 1], f2, t2); ask(f2, t2); }   // the concurrent next request
            ok += pipe.Produce(order[i], from, core, 2000).ok;
        }
        CHECK(failed == 0);
        CHECK(ok == int(order.size()));
    }
    // the same buffer (8 for each request at once) while every source frame brings its own count: a request is made with the newest count, and where
    // its number turns out to lie further on it asks for the rest (vs_pace.h). No frame asked for twice too early, every output once, none repeated
    int rests = 0;   // a number that lay further on than its request: met in some of these, not in each
    for (int atOnce : { 1, 2, 8, 16 }) for (int look : { 0, 3, kPushcoreLookahead }) {
        LagCore core; Pipeline<int> pipe; constexpr int64_t kFrames = 160;
        pipe.Init(5, kFrames, SrcDur100ns(24000, 1001)); core.dur = pipe.GridOf().srcDur100ns; core.lag = look;
        pipe.SetLookahead(look); pipe.Reset(); pipe.Counts().Open(); core.grid = &pipe.GridOf();
        int64_t oldest = 0, all = 0; int failed = 0, ok = 0, repeated = 0;
        for (int64_t s = 0; s < kFrames; ++s) all += CountAt(s);
        struct Ask { int64_t n, from, to; };
        std::deque<Ask> asks;
        auto ask = [&](int64_t from, int64_t to) { for (int64_t f = from; f <= to; ++f) { if (f < oldest) ++failed; while (f >= oldest + 8 * atOnce) ++oldest; } };
        for (int64_t next = 0, n = 0; n < all; ++n) {
            while (int(asks.size()) < atOnce && next < all) { Ask a{ next++ }; pipe.Requests(a.n, a.from, a.to); ask(a.from, a.to); asks.push_back(a); }
            Ask a = asks.front(); asks.pop_front();
            for (;;) {
                for (Grid& g = pipe.Counts(); g.Fixed() <= a.to;) { if (g.Fixed() < a.from) ++failed; g.Fix(CountAt(g.Fixed())); }
                int64_t from, to; pipe.Requests(n, from, to);
                if (to <= a.to) break;
                ask(a.to + 1, to); a.to = to; ++rests;
            }
            const auto r = pipe.Produce(n, a.from, core, 2000, a.to);
            ok += r.ok; repeated += r.repeated;
        }
        CHECK(failed == 0); CHECK(ok == int(all)); CHECK(repeated == CountAt(kFrames - 1) - 1);
        CHECK(core.submits == int(kFrames)); CHECK(pipe.Count().discontinuities == 1); CHECK(pipe.Count().offGrid == 0);
    }
    CHECK(rests > 0);
}
LOGIC_MODULE(pipeline)
{
    // the default clock every engine waits by: milliseconds of the one monotonic clock (base/clock.h)
    { FakeCore core; const double from = pm::MonoMs(); const double now = double(core.Backend<int>::NowMs()); CHECK(from - 1.0 < now && now <= pm::MonoMs()); }
    // sequential, k = 1..8: every output, no repeat, each source submitted once, one reset at the start
    for (int k = 1; k <= 8; ++k) {
        FakeCore core; Pipeline<int> pipe; int rep = 0;
        std::vector<int64_t> order; for (int64_t n = 0; n < 50 * k; ++n) order.push_back(n);
        CHECK(RunOrder(k, 50, order, 0, core, pipe, rep) == 50 * k);
        CHECK(rep == k - 1);                     // only the clip's last slots repeat the last frame
        CHECK(core.submits == 50);
        CHECK(pipe.Count().discontinuities == 1);
        CHECK(pipe.Count().offGrid == 0);
        const pm_pacing_run& pace = pipe.Count().pacing;   // one record per output: the request is known, the due time never
        CHECK(pace.pictures == 50ull * k && pace.asked == pace.pictures && pace.waited <= pace.asked && pace.due == 0 && pace.shown == 0);
        CHECK(pipe.Cached() <= size_t(3 * k + 1));
        pipe.ClearWith([&](int) { --core.live; });
        CHECK(core.live == 0);
    }
    // slightly out of order (VapourSynth's parallel requests): still each source once, no reset after the first
    {
        FakeCore core; Pipeline<int> pipe; int rep = 0; const int k = 4;
        std::vector<int64_t> order; for (int64_t n = 0; n < 400; ++n) order.push_back(n);
        std::mt19937 rng(7);
        for (size_t i = 0; i + 3 < order.size(); i += 3) std::shuffle(order.begin() + ptrdiff_t(i), order.begin() + ptrdiff_t(i + 3), rng);
        CHECK(RunOrder(k, 100, order, 0, core, pipe, rep) == 400);
        CHECK(core.submits == 100);
        CHECK(pipe.Count().discontinuities == 1);
        CHECK(rep == 3);
    }
    // a seek (jump forward and back): resets, never a stall
    {
        FakeCore core; Pipeline<int> pipe; int rep = 0; const int k = 5;
        std::vector<int64_t> order;
        for (int64_t n = 0; n < 50; ++n) order.push_back(n);
        for (int64_t n = 500; n < 550; ++n) order.push_back(n);
        for (int64_t n = 100; n < 150; ++n) order.push_back(n);
        CHECK(RunOrder(k, 200, order, 0, core, pipe, rep) == 150);
        CHECK(pipe.Count().discontinuities == 3);
        CHECK(rep == 0);
    }
    // pushcore skips generated frames: the nearest real frame stands in
    {
        FakeCore core; Pipeline<int> pipe; int rep = 0; const int k = 4;
        std::vector<int64_t> order; for (int64_t n = 0; n < 200; ++n) order.push_back(n);
        CHECK(RunOrder(k, 50, order, 5, core, pipe, rep) == 200);
        // 49 pairs, every 5th skipped (9 pairs x 3 frames) + the clip's last 3 slots
        CHECK(rep == 9 * 3 + 3);
        CHECK(core.submits == 50);
    }
    // the core is busy for a while: the pipeline drains and retries
    {
        FakeCore core; core.busyLeft = 3; Pipeline<int> pipe; int rep = 0;
        std::vector<int64_t> order; for (int64_t n = 0; n < 20; ++n) order.push_back(n);
        CHECK(RunOrder(2, 10, order, 0, core, pipe, rep) == 20);
    }
}

// a film that falls behind on the core (logic/auto/step/playing.h), through the pipeline itself: the core's work on a source picture takes its time inside Produce, the player asks for an output
// when it is due, or later. Only our own work that is over a picture's time gives something up
struct TimedCore : FakeCore {
    double workMs = 0; int64_t clock = 100 * 10000000ll;
    int64_t Now100ns() override { return clock; }
    uint64_t NowMs() override { return uint64_t(clock / 10000); }
    bool Submit(int64_t s, int64_t pts, bool disc, std::string& e) override { clock += int64_t(workMs * 1e4); return FakeCore::Submit(s, pts, disc, e); }
};
LOGIC_MODULE(late)
{
    const double fps = 24000 / 1001.0, frame = 1000 / fps; const int k = 5;
    // asks: how much later than the picture before it the player asks for a source picture's outputs, of its time; still: every third second the window stands still for two
    const struct { const char* id; double workMs, asks; bool still, gives; } rows[] = {
        { "the work takes 1.4 of a picture's time", 58, 1, false, true }, { "it fits", 20, 1, false, false },
        { "it fits, and the player asks late", 20, 1.4, false, false }, { "it fits, and the window stands still again and again", 20, 1, true, false },
        { "it fits, and a slow source hands its pictures out late", 5, 2, false, false },
    };
    for (const auto& w : rows) {
        TimedCore core; Pipeline<int> pipe; pm::step::PlayingFilm film; std::string why; core.k = k; core.dur = SrcDur100ns(24000, 1001); core.workMs = w.workMs;
        pipe.Init(k, 100000, core.dur); pipe.Reset(); film.Told([&](const std::string& s) { why = s; }); film.Open("1", "visuals", 100); film.Rate(fps); film.Screen(120, false); film.Decided();
        const int64_t start = core.clock; int64_t held = 0; bool gave = false;
        for (int64_t n = 0; n < 40 * 24 * k && !gave; ++n) {
            if (w.still && n && n % (3 * 24 * k) == 0) held += 2 * 10000000ll;
            core.clock = std::max(core.clock, start + held + int64_t(double(n) * frame * w.asks / k * 1e4));
            int64_t from, to; pipe.Requests(n, from, to); const auto r = pipe.Produce(n, from, core, 2000); CHECK(r.ok);
            if (Handed(film, pipe.GridOf(), n, r.pace)) gave = film.Look(double(r.pace.handoff) / 1e7, k) == pm::step::PlayingFilm::Gives::Pictures;
        }
        CHECK_MSG(gave == w.gives && (gave || w.asks == 1 || !why.empty()), "%s: gives way %d (%s)", w.id, int(gave), why.c_str());
        if (gave) CHECK(film.Cap() >= 1 && film.Cap() < k);   // what the next filter takes of it: tests/contract/playing.cpp
    }
}

LOGIC_MODULE(reuse)
{
    CoreKey a; a.width = 1920; a.height = 1080; a.fpsNum = 24000; a.fpsDen = 1001; a.settings = { 1, 2, 3 }; a.graph = { 1, 2 };
    CoreKey b = a;
    CHECK(DecideReuse(false, a, b) == Reuse::Open);
    CHECK(DecideReuse(true, a, b) == Reuse::Flush);            // mpv's reload after a seek: same stream, same settings
    b.settings = { 1, 2, 4 };
    CHECK(DecideReuse(true, a, b) == Reuse::Live);             // HDRC-2d6: only the live-only class (curve, peak, deband) differs: no reload
    b.graph = { 1, 3 };
    CHECK(DecideReuse(true, a, b) == Reuse::Reload);           // settings changed between reloads
    b = a; b.transfer = 16;
    CHECK(DecideReuse(true, a, b) == Reuse::Reopen);           // another file
    b = a; b.displayHdr = 1;
    CHECK(DecideReuse(true, a, b) == Reuse::Reopen);
}

LOGIC_MODULE(chroma)
{
    // 4K HDR 4:4:4 (49.8 MB) at 240 = 11.9 GB/s -> 4:2:0; the measured budget is 1.6 GB/s
    ChromaDecision d = DecideChroma(Chroma::Auto, 3840, 2160, true, 240);
    CHECK(d.use420 && d.gbs444 > 11.8 && d.gbs444 < 12.0 && d.gbs420 < 6.0);
    d = DecideChroma(Chroma::Auto, 3840, 2160, false, 47.952); CHECK(!d.use420);   // 4K RGB24 x2: 1.19 GB/s, played clean
    d = DecideChroma(Chroma::Auto, 3840, 2160, false, 95.904); CHECK(d.use420);    // x4: 2.39 GB/s dropped frames as RGB
    d = DecideChroma(Chroma::Auto, 3840, 2160, true, 120); CHECK(d.use420);
    d = DecideChroma(Chroma::Auto, 1920, 1080, false, 239.76); CHECK(!d.use420);   // 1080p x10: 1.49 GB/s
    d = DecideChroma(Chroma::Auto, 1920, 1080, true, 480); CHECK(d.use420);
    // Auto's multiplier at the budget: 4K 8-bit 23.976 fps 4:2:0 = 0.30 GB/s per x -> x5; 10-bit -> x2; 1080p: no cap
    CHECK(ReadbackMaxK(3840, 2160, false, 23.976) == 5);
    CHECK(ReadbackMaxK(3840, 2160, true, 23.976) == 2);
    CHECK(ReadbackMaxK(1920, 1080, false, 23.976) >= 16);
    CHECK(ReadbackMaxK(7680, 4320, true, 60) == 1);
    d = DecideChroma(Chroma::C444, 3840, 2160, true, 240); CHECK(!d.use420);
    d = DecideChroma(Chroma::C420, 1920, 1080, false, 48); CHECK(d.use420);
}

LOGIC_MODULE(colour)
{
    Colour c = GuessColour(3840, 2160, 10); CHECK(c.transfer == 16 && c.primaries == 9 && c.matrix == 9);
    c = GuessColour(1920, 1080, 10); CHECK(c.transfer == 1 && c.matrix == 1);
    c = GuessColour(720, 480, 8); CHECK(c.matrix == 6);
    Colour f = GuessColour(1920, 1080, 8);
    c = ColourFromProps(f, 9, true, 16, true, 9, true, 1, true); CHECK(c.matrix == 9 && c.transfer == 16 && c.primaries == 9 && c.range == 1);
    c = ColourFromProps(f, 2, true, 2, true, 2, true, 0, true); CHECK(c.matrix == 1 && c.transfer == 1 && c.range == 2);  // unspecified keeps; VS full -> FFmpeg 2
    c = ColourFromProps(f, 0, false, 0, false, 0, false, 0, false); CHECK(c == f);
    CHECK(FfRangeFromVs(1, true) == 1 && FfRangeFromVs(0, true) == 2 && FfRangeFromVs(0, false) == 1);
}

// mpv's struct mp_image prefix as at the tags v0.39.0 .. v0.42.0 (video/mp_image.h) with libplacebo's colour structs
// (v6.338.2 .. master, src/include/libplacebo/colorspace.h): what vf_vapoursynth copies into _MP_IMAGE
namespace mpimg {
struct CieXy { float x, y; };
struct RawPrim { CieXy r, g, b, w; };
struct Bezier { float target, kx, ky; float anchors[15]; uint8_t num; };
struct Hdr { RawPrim prim; float minL, maxL, cll, fall; float sceneMax[3]; float sceneAvg; Bezier ootf; float maxPq, avgPq; };
struct ColorSpace { int primaries, transfer; Hdr hdr; };
struct BitEnc { int sample, color, shift; };
struct ColorRepr { int sys, levels, alpha; BitEnc bits; const void* dovi; };
struct Params { int imgfmt; const char* name; int hwSubfmt; int w, h, pw, ph; bool forceWindow; ColorSpace color; ColorRepr repr; int primOrig, trcOrig, sysOrig; int light, chroma; bool vflip; int rotate, stereo; int crop[4]; bool noDovi, noEl; };
struct Image { int w, h; Params params; int num_planes; void* planes[4]; int stride[4]; void* bufs[8]; double pts; };
}

LOGIC_MODULE(mp_image)
{
    static_assert(sizeof(mpimg::Hdr) == 148, "pl_hdr_metadata is 148 bytes");
    // a 1080p PQ BT.2020 frame (libplacebo: BT_2020 6, PQ 12, BT_2020_NC 4, LIMITED 1); _ColorSpace 9, _ColorRange 1
    mpimg::Image img{};
    img.w = 1920; img.h = 1080;
    img.params.imgfmt = 1000; img.params.w = 1920; img.params.h = 1080; img.params.pw = 1; img.params.ph = 1;
    img.params.color.primaries = 6; img.params.color.transfer = 12; img.params.repr.sys = 4; img.params.repr.levels = 1;
    img.params.color.hdr.maxL = 1000; img.params.color.hdr.minL = 0.005f;
    auto blob = [](const mpimg::Image& i) { std::vector<uint8_t> b(sizeof i); std::memcpy(b.data(), &i, sizeof i); return b; };
    std::vector<uint8_t> b = blob(img);
    MpFrameColour r = ParseMpImage(b.data(), b.size(), 1920, 1080, 1, 1, 9, 1);
    CHECK(r.ok && r.transfer == 16 && r.primaries == 9 && r.matrix == 9 && r.range == 1);
    CHECK(r.anchor == offsetof(mpimg::Image, params) + offsetof(mpimg::Params, w));
    CHECK(offsetof(mpimg::Image, params) + offsetof(mpimg::Params, repr) == (r.anchor + 176 + sizeof(void*) - 1) / sizeof(void*) * sizeof(void*));
    // HLG (13 -> 18), full range (FULL 2, _ColorRange 0 -> range argument 0)
    img.params.color.transfer = 13; img.params.repr.levels = 2; b = blob(img);
    r = ParseMpImage(b.data(), b.size(), 1920, 1080, 1, 1, 9, 0); CHECK(r.ok && r.transfer == 18 && r.range == 0);
    // UHD 10-bit SDR: BT_1886 1 -> 1, BT_709 3 -> 1, BT_709 system 2 -> _ColorSpace 1
    img.w = img.params.w = 3840; img.h = img.params.h = 2160; img.params.color.transfer = 1; img.params.color.primaries = 3; img.params.repr.sys = 2; img.params.repr.levels = 1; b = blob(img);
    r = ParseMpImage(b.data(), b.size(), 3840, 2160, 1, 1, 1, 1); CHECK(r.ok && r.transfer == 1 && r.primaries == 1 && r.matrix == 1);
    // an SDR curve H.273 has no code for (GAMMA24 7): SDR (1), never the format's PQ guess
    img.params.color.transfer = 7; b = blob(img);
    r = ParseMpImage(b.data(), b.size(), 3840, 2160, 1, 1, 1, 1); CHECK(r.ok && r.transfer == 1);
    img.params.color.transfer = 1; b = blob(img);
    // refused: _ColorSpace disagrees, _ColorRange disagrees, levels set without _ColorRange, no _ColorSpace
    CHECK(!ParseMpImage(b.data(), b.size(), 3840, 2160, 1, 1, 9, 1).ok);
    CHECK(!ParseMpImage(b.data(), b.size(), 3840, 2160, 1, 1, 1, 0).ok);
    CHECK(!ParseMpImage(b.data(), b.size(), 3840, 2160, 1, 1, 1, -1).ok);
    CHECK(!ParseMpImage(b.data(), b.size(), 3840, 2160, 1, 1, -1, 1).ok);
    // refused: another size or aspect (no anchor), a truncated blob, none
    CHECK(!ParseMpImage(b.data(), b.size(), 1920, 1080, 1, 1, 1, 1).ok);
    CHECK(!ParseMpImage(b.data(), b.size(), 3840, 2160, 4, 3, 1, 1).ok);
    CHECK(!ParseMpImage(b.data(), r.anchor + 100, 3840, 2160, 1, 1, 1, 1).ok);
    CHECK(!ParseMpImage(nullptr, 0, 3840, 2160, 1, 1, 1, 1).ok);
    // refused: the anchor twice (crop = [w, h, 1, 1] by chance)
    img.params.crop[0] = 3840; img.params.crop[1] = 2160; img.params.crop[2] = 1; img.params.crop[3] = 1; b = blob(img);
    r = ParseMpImage(b.data(), b.size(), 3840, 2160, 1, 1, 1, 1); CHECK(!r.ok && r.why.find("not unique") != std::string::npos);
    img.params.crop[0] = img.params.crop[1] = img.params.crop[2] = img.params.crop[3] = 0;
    // refused: a layout shifted by 4 bytes (another struct before color): repr no longer agrees
    {
        std::vector<uint8_t> s(sizeof img + 8, 0);
        const size_t a = offsetof(mpimg::Image, params) + offsetof(mpimg::Params, w);
        std::memcpy(s.data(), &img, a + 20);   // up to color
        std::memcpy(s.data() + a + 24, reinterpret_cast<const uint8_t*>(&img) + a + 20, sizeof img - a - 20);
        CHECK(!ParseMpImage(s.data(), s.size(), 3840, 2160, 1, 1, 1, 1).ok);
    }
    // a 32-bit process: pointers of 4 bytes, repr right after hdr (anchor + 176)
    {
        std::vector<uint8_t> s(400, 0);
        auto put = [&](size_t o, int32_t v) { std::memcpy(s.data() + o, &v, 4); };
        put(0, 1280); put(4, 720);                       // mp_image w, h
        put(8, 1000); put(12, 0); put(16, 0);            // imgfmt, imgfmt_name, hw_subfmt
        const size_t a = 20;
        put(a, 1280); put(a + 4, 720); put(a + 8, 1); put(a + 12, 1);
        put(a + 20, 6); put(a + 24, 12);                 // BT_2020, PQ
        put(a + 176, 4); put(a + 180, 1);                // BT_2020_NC, LIMITED
        r = ParseMpImage(s.data(), s.size(), 1280, 720, 1, 1, 9, 1, 4); CHECK(r.ok && r.transfer == 16 && r.anchor == a);
        CHECK(!ParseMpImage(s.data(), s.size(), 1280, 720, 1, 1, 9, 1, 8).ok);   // read as a 64-bit layout: refused
    }
    // libplacebo's system numbering before and after v7.360 (RGB 10 / 12)
    CHECK(MpSystemMatchesAv(10, 0) && MpSystemMatchesAv(12, 0) && !MpSystemMatchesAv(4, 1) && MpSystemMatchesAv(6, 14));
    int ma = 0, mi = 0;
    CHECK(MpVersion("0.42.0", ma, mi) && ma == 0 && mi == 42);
    CHECK(MpVersion("mpv v0.39.0-dev-g1234", ma, mi) && mi == 39);
    CHECK(!MpVersion("", ma, mi) && !MpVersion("mpv git", ma, mi));

    // the output's colour written back (PatchMpImage): a 1080p HLG source tone-mapped to SDR, as mpv would read it
    {
        mpimg::Image s{};
        s.w = s.params.w = 1920; s.h = s.params.h = 1080; s.params.pw = s.params.ph = 1; s.params.imgfmt = 1000;
        s.params.color.primaries = 6; s.params.color.transfer = 13; s.params.color.hdr.maxL = 1000; s.params.color.hdr.maxPq = 0.75f;
        s.params.repr.sys = 4; s.params.repr.levels = 1; s.params.repr.dovi = &s;
        s.params.primOrig = 6; s.params.trcOrig = 13; s.params.sysOrig = 4; s.params.light = 2; s.params.chroma = 1; s.params.rotate = 90; s.params.crop[2] = 1920;
        s.num_planes = 3; s.pts = 1.5;
        std::vector<uint8_t> b = blob(s);
        MpOutColour o; o.plPrimaries = 3; o.plTransfer = 2; o.plSystem = 2; o.plLevels = 1;
        std::string why;
        CHECK(PatchMpImage(b, 1, 1, 9, 1, o, &why));
        mpimg::Image t{}; std::memcpy(&t, b.data(), sizeof t);
        CHECK(t.params.color.primaries == 3 && t.params.color.transfer == 2 && t.params.repr.sys == 2 && t.params.repr.levels == 1);
        CHECK(t.params.primOrig == 3 && t.params.trcOrig == 2 && t.params.sysOrig == 2 && t.params.light == 0 && t.params.repr.dovi == nullptr);
        mpimg::Hdr zero{}; CHECK(std::memcmp(&t.params.color.hdr, &zero, sizeof zero) == 0);
        CHECK(t.w == 1920 && t.params.chroma == 1 && t.params.rotate == 90 && t.params.crop[2] == 1920 && t.num_planes == 3 && t.pts == 1.5 && t.params.repr.alpha == s.params.repr.alpha);
        // read back as mpv's next filter would see it (_ColorSpace 1 for BT.709 now): SDR sRGB BT.709
        r = ParseMpImage(b.data(), b.size(), 1920, 1080, 1, 1, 1, 1); CHECK(r.ok && r.transfer == 13 && r.primaries == 1 && r.matrix == 1);
        // SDR to HDR10 with a peak (RTX Video HDR on Linux): PQ BT.2020, max_luma set
        b = blob(t); MpHdr10 pk; pk.maxLuma = 1000; MpOutColour h; h.plPrimaries = 6; h.plTransfer = 12; h.plSystem = 4; h.plLevels = 1; h.hdr10 = &pk;
        CHECK(PatchMpImage(b, 1, 1, 1, 1, h, &why));
        std::memcpy(&t, b.data(), sizeof t); CHECK(t.params.color.transfer == 12 && t.params.color.hdr.maxL == 1000 && t.params.color.hdr.minL == 0 && t.params.trcOrig == 12);
        // refused: the source's props disagree (validated before the backend writes its own), an out-of-range light,
        // no libplacebo value for the output
        b = blob(s); CHECK(!PatchMpImage(b, 1, 1, 1, 1, o, &why));
        s.params.light = 9; b = blob(s); CHECK(!PatchMpImage(b, 1, 1, 9, 1, o, &why) && why.find("light") != std::string::npos); s.params.light = 2;
        MpOutColour bad = o; bad.plTransfer = -1; b = blob(s); CHECK(!PatchMpImage(b, 1, 1, 9, 1, bad, &why));
        // keep the transfer (SDR in, SDR out): only the matrix and the levels, sys_orig with them; a BT.601 full-range
        // source made BT.709 limited; the HDR metadata, light, dovi and *_orig transfer untouched
        {
            mpimg::Image f = s; f.params.color.primaries = 3; f.params.color.transfer = 1; f.params.repr.sys = 1; f.params.repr.levels = 2;
            f.params.primOrig = 3; f.params.trcOrig = 1; f.params.sysOrig = 1; f.params.light = 1;
            b = blob(f); MpOutColour k; k.plSystem = 2; k.plLevels = 1;
            CHECK(PatchMpImage(b, 1, 1, 6, 0, k, &why));
            mpimg::Image g{}; std::memcpy(&g, b.data(), sizeof g);
            CHECK(g.params.repr.sys == 2 && g.params.repr.levels == 1 && g.params.sysOrig == 2 && g.params.color.transfer == 1 && g.params.color.primaries == 3);
            CHECK(g.params.light == 1 && g.params.repr.dovi == f.params.repr.dovi && g.params.color.hdr.maxL == 1000 && g.params.trcOrig == 1);
            // the core rewrote the HDR10 block (PQ in, PQ out, HDR curve on): the whole block is the core's, HDR10+ / OOTF /
            // CIE-y and Dolby Vision gone; transfer, primaries and light stay the source's (never a mix)
            mpimg::Image q = s; q.params.color.transfer = 12; q.params.trcOrig = 12; q.params.color.hdr.sceneAvg = 300; q.params.color.hdr.cll = 1000;
            b = blob(q); MpHdr10 blk; blk.prim[0] = 0.708f; blk.prim[7] = 0.329f; blk.minLuma = 0.005f; blk.maxLuma = 360; blk.cll = 420; blk.fall = 180;
            k.hdr10 = &blk; CHECK(PatchMpImage(b, 1, 1, 9, 1, k, &why)); k.hdr10 = nullptr;
            std::memcpy(&g, b.data(), sizeof g); mpimg::Hdr want{}; want.prim.r.x = 0.708f; want.prim.w.y = 0.329f; want.minL = 0.005f; want.maxL = 360; want.cll = 420; want.fall = 180;
            CHECK(std::memcmp(&g.params.color.hdr, &want, sizeof want) == 0 && g.params.repr.dovi == nullptr && g.params.color.transfer == 12 && g.params.color.primaries == 6 && g.params.light == 2);
            // Colour vision assist: what is told of each picture goes, the film's static block stays, to the bit
            b = blob(q); k.perPicture = false; CHECK(PatchMpImage(b, 1, 1, 9, 1, k, &why)); k.perPicture = true; std::memcpy(&g, b.data(), sizeof g);
            want = q.params.color.hdr; { mpimg::Hdr none{}; std::memcpy(reinterpret_cast<char*>(&want) + sizeof(MpHdr10), reinterpret_cast<const char*>(&none) + sizeof(MpHdr10), sizeof want - sizeof(MpHdr10)); }
            CHECK(q.params.color.hdr.sceneAvg == 300 && std::memcmp(&g.params.color.hdr, &want, sizeof want) == 0 && g.params.color.hdr.cll == 1000);
            // Dolby Vision (system 8): kept as it is in this mode
            f.params.repr.sys = 8; f.params.repr.levels = 1; b = blob(f); const std::vector<uint8_t> before = b;
            CHECK(PatchMpImage(b, 1, 1, 2, 1, k, &why) && b == before);
            // one of transfer / primaries alone: refused
            MpOutColour half = k; half.plTransfer = 2; b = blob(s); CHECK(!PatchMpImage(b, 1, 1, 9, 1, half, &why));
        }        CHECK(H273TransferToPl(16) == 12 && H273TransferToPl(13) == 2 && H273TransferToPl(1) == 1 && H273PrimariesToPl(9) == 6 && H273MatrixToPlSystem(9) == 4 && PlSystemToAv(2) == 1);
        CHECK(VpyRgbMatrix(3840, 2160, 10) == 9 && VpyRgbMatrix(3840, 2160, 8) == 1 && VpyRgbMatrix(720, 480, 8) == 6);
        // the replica's offsets equal the ones PatchMpImage writes (64-bit here)
        const size_t a = offsetof(mpimg::Image, params) + offsetof(mpimg::Params, w), ss = (a + 176 + 7) / 8 * 8;
        CHECK(offsetof(mpimg::Image, params) + offsetof(mpimg::Params, primOrig) == ss + 32);
        CHECK(offsetof(mpimg::Image, params) + offsetof(mpimg::Params, light) == ss + 32 + 12);
        CHECK(offsetof(mpimg::Image, params) + offsetof(mpimg::Params, chroma) == ss + 32 + 16);
        // the chroma location (centre, libplacebo 2) in both modes; out of range refused; -1 leaves it
        {
            b = blob(s); MpOutColour c = o; c.plChroma = 2;
            CHECK(PatchMpImage(b, 1, 1, 9, 1, c, &why)); mpimg::Image g{}; std::memcpy(&g, b.data(), sizeof g); CHECK(g.params.chroma == 2 && g.params.color.transfer == 2);
            b = blob(s); MpOutColour k2; k2.plSystem = 4; k2.plLevels = 1; k2.plChroma = 2;
            CHECK(PatchMpImage(b, 1, 1, 9, 1, k2, &why)); std::memcpy(&g, b.data(), sizeof g); CHECK(g.params.chroma == 2 && g.params.color.transfer == 13 && g.params.light == 2);
            b = blob(s); k2.plChroma = 7; CHECK(!PatchMpImage(b, 1, 1, 9, 1, k2, &why));
            mpimg::Image u = s; u.params.chroma = 9; b = blob(u); k2.plChroma = -1; CHECK(!PatchMpImage(b, 1, 1, 9, 1, k2, &why));
            b = blob(s); CHECK(PatchMpImage(b, 1, 1, 9, 1, k2, &why)); std::memcpy(&g, b.data(), sizeof g); CHECK(g.params.chroma == 1);
            CHECK(H273TransferToPl(4) == 6);   // gamma 2.2: the tone-mapped SDR output
        }
        CHECK(offsetof(mpimg::Image, params) + offsetof(mpimg::Params, repr) + offsetof(mpimg::ColorRepr, dovi) == ss + 24);
    }
}

LOGIC_MODULE(auto_glue)
{
    pm::Settings s;   // all Auto
    pm::Source src; src.w = 1920; src.h = 1080; src.fps = 24000.0 / 1001;
    pm::Costs costs; pm::Gpu g;   // RTX 50, everything available
    // the user's 240 Hz display, no window known (embedded mpv): fixed refresh
    pm::Display q; q.refreshHz = 60; q.width = 3840; q.height = 2160; q.vrr = true; q.vrrKnown = true;
    pm::Display d = ResolveDisplay(q, false, pm::VrrMode::Auto, 239.96, -1);
    CHECK(d.refreshHz > 239.9 && !d.vrr && !d.vrrKnown);
    pm::Choice c = pm::Decide(s, src, d, costs, g);
    CHECK(c.multiplier >= 2 && src.fps * c.multiplier <= d.refreshHz * pm::kRefreshSlack);
    std::printf("  Auto 1080p23.976 on 240 Hz fixed: x%d %ls, SR %d level %d -> %ux%u (%.1f of %.1f ms)\n", c.multiplier, pm::FgMethodLabel(c.fgMethod), c.sr, c.srLevel, c.outW, c.outH, c.predictedMs, c.budgetMs);
    // a 60 Hz display: 2x at most
    d = ResolveDisplay(q, false, pm::VrrMode::Auto, 60.0, -1);
    c = pm::Decide(s, src, d, costs, g);
    CHECK(c.multiplier == 2);
    // the user's VRR override is kept without a window
    d = ResolveDisplay(q, false, pm::VrrMode::On, 240, -1);
    CHECK(d.vrr);
    // with mpv's window known the probed state stays
    d = ResolveDisplay(q, true, pm::VrrMode::Auto, 240, -1);
    CHECK(d.vrr);
    // mpv started with --fs: its window is not full screen yet when the filter starts; G-SYNC fullscreen-only covers it
    CHECK(MpvStartsFullscreen(L"mpv.exe --fs clip.mkv") && MpvStartsFullscreen(L"mpv --fullscreen=yes x") && !MpvStartsFullscreen(L"mpv --fs=no x")
          && !MpvStartsFullscreen(L"mpv --fs-screen=1 x") && !MpvStartsFullscreen(L"mpv clip.mkv"));
    {
        pm::Display w = q; w.vrr = false; w.vrrCapable = true; w.vrrReach = 1;
        w.vrrHow = L"G-SYNC is fullscreen-only and the player is windowed (NVIDIA profile: application mode 1, global mode 1)";
        pm::Display f = ResolveDisplay(w, true, pm::VrrMode::Auto, 240, -1, 1);
        CHECK(f.vrr && f.vrrHow.find(L"mpv started full screen") != std::wstring::npos);
        f = ResolveDisplay(w, true, pm::VrrMode::Auto, 240, -1, 0);
        CHECK(!f.vrr && f.vrrHow.find(L"not full screen when PushMPC started") != std::wstring::npos);
    }
    {   // full screen for the renderer's share per shown frame: display_fs / --fs with a window; none known = a window
        pm::Display w = q; w.fullscreen = false;
        CHECK(ResolveDisplay(w, true, pm::VrrMode::Auto, 240, -1, 1).fullscreen && !ResolveDisplay(w, true, pm::VrrMode::Auto, 240, -1, 0).fullscreen);
        CHECK(!ResolveDisplay(w, false, pm::VrrMode::Auto, 240, -1).fullscreen && ResolveDisplay(w, false, pm::VrrMode::Auto, 240, -1, 1).fullscreen);
        // who tone-maps is the route's: pushcore (mpv routes) or the player (VLC); the player's map costs per shown frame
        CHECK(pm::ForRoute(s, pm::kRoutePcVs).hdrToSdr == pm::HdrToSdr::PushMpc && pm::ForRoute(s, pm::kRoutePcBridgeSr).hdrToSdr == pm::HdrToSdr::Player);
        pm::Source hdrSrc; hdrSrc.w = 3840; hdrSrc.h = 2160; hdrSrc.fps = 24000.0 / 1001; hdrSrc.hdr = true; hdrSrc.tenBit = true;
        pm::Display sdr = ResolveDisplay(w, true, pm::VrrMode::Auto, 239.96, 0, 0);
        const pm::Choice core = pm::Decide(pm::ForRoute(s, pm::kRoutePcVs), hdrSrc, sdr, costs, g), player = pm::Decide(pm::ForRoute(s, pm::kRoutePcBridgeSr), hdrSrc, sdr, costs, g);
        CHECK(core.coreToneMap && !player.coreToneMap && player.multiplier <= core.multiplier);
        std::printf("  4K HDR on an SDR 240 Hz window: pushcore tone map x%d, the player's x%d\n", core.multiplier, player.multiplier);
    }
    // display_hdr forces the HDR flag
    d = ResolveDisplay(q, false, pm::VrrMode::Auto, 0, 1); CHECK(d.hdr && d.refreshHz == 60);
    // the user's Smoother setting caps it
    pm::Settings s3 = s; CHECK(ApplyOverride(s3, L"smoother", L"3"));
    d = ResolveDisplay(q, false, pm::VrrMode::Auto, 240, -1);
    c = pm::Decide(s3, src, d, costs, g); CHECK(c.multiplier == 3);
    // ToCore carries the choice
    const PushCoreSettings ps = ToCore(s3, c, d, src.w, src.h, false, false);
    CHECK(ps.structSize == sizeof(PushCoreSettings) && ps.multiplier == 3 && ps.fgBackend == PUSHCORE_FG_VFG && ps.cutGuard >= 1);
    {   // the settings -> core wire: Auto sends nothing; a pinned word reaches its field + bit (Decide's Resolve, ToCore's Fill) and rebuilds
        uint32_t wireBits = 0;
        for (const pm::wire::Row& r : pm::wire::kRows) for (int k = 0; k < r.nTargets; ++k) wireBits |= r.targets[k].bit;
        pm::Settings sp = s3; sp.fgBorderGuard = 1;
        const PushCoreSettings pp = ToCore(sp, pm::Decide(sp, src, d, costs, g), d, src.w, src.h, false, false);
        CHECK((ps.extMask & wireBits) == 0 && (pp.extMask & wireBits) == PUSHCORE_EXT_FG_GUARDS && pp.fgGuards == 2u && !pm::wire::SameGraph(ps, pp));
        // the hosts' one option list (ApplyOptions: VapourSynth by the exact name, mpv's D3D11 engine by the lower-cased key):
        // every row's option with each of its words lands what wire::Parse gives
        bool all = true;
        for (int i = 0; i < pm::wire::kRowCount; ++i) {
            const pm::settings::Desc& dd = pm::settings::kTable[pm::wire::kRows[i].desc];
            const std::wstring key = pm::stored::Wide(dd.option); std::wstring low = key; for (wchar_t& c : low) c = wchar_t(towlower(c));
            for (int j = 0; j < dd.nWords; ++j) {
                const std::string wd = dd.words[j].word; const std::wstring ww(wd.begin(), wd.end());
                pm::Settings vs = s3, mpv = s3; vs.*pm::wire::kMembers<pm::Settings>[i] = mpv.*pm::wire::kMembers<pm::Settings>[i] = 99; int want = 0;
                ApplyOptions(vs, [&](const std::wstring& k) { return k == key ? ww : std::wstring(); });
                ApplyOptions(mpv, [&](std::wstring k) { for (wchar_t& c : k) c = wchar_t(towlower(c)); return k == low ? ww : std::wstring(); });
                all = all && pm::wire::Parse(pm::wire::kRows[i], std::wstring_view(ww), want)
                      && vs.*pm::wire::kMembers<pm::Settings>[i] == (ww.empty() ? 99 : want) && mpv.*pm::wire::kMembers<pm::Settings>[i] == (ww.empty() ? 99 : want);   // an empty option = not given
            }
        }
        CHECK(all);
    }
    // held-frame re-timing as the filter: Animation Auto = 1 (pushcore's gated route), On = 2, Off = 3 (P40: the live
    // flash / impact test alone, still shots only, with Flash protection On); none
    // without frame generation; the animation mode and the holds with it (Off: the live flash hold's two bits only)
    {
        CHECK(s3.animation == pm::kAuto && ps.heldFrames == 1 && ps.animationMode == c.animMode && ps.holdFlags == c.holdFlags);
        pm::Settings on = s3; on.animation = 1; CHECK(ToCore(on, c, d, src.w, src.h, false, false).heldFrames == 2);
        // P51 (the user's decision 2026-12-03): Flash protection (HoldTransients) is off in Auto: no flash bits, and
        // Animation Off runs nothing of the held-frame test; On restores P40 exactly (both bits, heldFrames 3 for Off)
        constexpr uint32_t live = PUSHCORE_HOLD_TRANSIENTS | PUSHCORE_HOLD_LIVE_TRANSIENTS;
        pm::Settings an = s3; an.animation = pm::kOff;
        CHECK((c.holdFlags & live) == 0 && ToCore(an, c, d, src.w, src.h, false, false).heldFrames == 0);
        pm::Settings fp = s3; CHECK(ApplyOverride(fp, L"flash_protection", L"on") && fp.holdTransients == 1);
        const pm::Choice cf = pm::Decide(fp, src, d, costs, g);
        CHECK((cf.holdFlags & live) == live && (cf.holdFlags & ~live) == c.holdFlags);
        // P55: Pop-in protection (HoldUnexplained, PUSHCORE_HOLD_UNEXPLAINED) is its own switch, on in Auto on animation (this
        // source is not animation: no bit; Animation On: the bit), kept with Flash protection On; popin_protection=off drops it alone
        pm::Settings a1 = s3; a1.animation = 1; const pm::Choice ca = pm::Decide(a1, src, d, costs, g);
        pm::Settings a1f = a1; a1f.holdTransients = 1;
        CHECK(!(c.holdFlags & PUSHCORE_HOLD_UNEXPLAINED) && (ca.holdFlags & PUSHCORE_HOLD_UNEXPLAINED) && (pm::Decide(a1f, src, d, costs, g).holdFlags & PUSHCORE_HOLD_UNEXPLAINED));
        pm::Settings pp = a1; CHECK(ApplyOverride(pp, L"popin_protection", L"off") && pp.holdUnexplained == pm::kOff);
        CHECK(pm::Decide(pp, src, d, costs, g).holdFlags == (ca.holdFlags & ~PUSHCORE_HOLD_UNEXPLAINED));
        CHECK(ToCore(pp, pm::Decide(pp, src, d, costs, g), d, src.w, src.h, false, false).holdFlags == (ca.holdFlags & ~PUSHCORE_HOLD_UNEXPLAINED));
        pm::Settings fo = an; fo.holdTransients = 1; const PushCoreSettings po = ToCore(fo, cf, d, src.w, src.h, false, false);
        CHECK(po.heldFrames == PUSHCORE_HELD_FLASH_ONLY && po.animationMode == 0 && po.holdFlags == live);
        pm::Settings nt = an; nt.holdTransients = pm::kOff; const pm::Choice cn = pm::Decide(nt, src, d, costs, g);
        CHECK(ToCore(nt, cn, d, src.w, src.h, false, false).heldFrames == 0);
        pm::Choice c1 = c; c1.multiplier = 1; CHECK(ToCore(s3, c1, d, src.w, src.h, false, false).heldFrames == 0);
    }
    // overrides use the registry words
    pm::Settings o;
    CHECK(ApplyOverride(o, L"smoother", L"off") && o.smoother == pm::kOff);
    CHECK(ApplyOverride(o, L"smoother", L"1") && o.smoother == pm::kOff);
    CHECK(ApplyOverride(o, L"sharper", L"4") && o.sharper == 4);
    CHECK(ApplyOverride(o, L"fg_method", L"PushFlow") && o.fgMethod == pm::FgMethod::PushFlow);
    CHECK(ApplyOverride(o, L"fg_quality", L"high") && o.fgQuality == pm::FgQuality::High);
    CHECK(ApplyOverride(o, L"auto_preset", L"visuals") && o.preset == "visuals");
    CHECK(ApplyOverride(o, L"auto_preset", L"Performance") && o.preset == "smoothness");
    CHECK(ApplyOverride(o, L"auto_preset", L"nonsense") && pm::policy::IdOf(pm::policy::Resolve(o.preset)) == "visuals");   // S12: an id no policy has -> Prefer visuals
    CHECK(ApplyOverride(o, L"auto_preset", L"smoothness") && o.preset == "smoothness");
    CHECK(ApplyOverride(o, L"auto_preset", L"PreferPerformance") && o.preset == "smoothness");
    CHECK(ApplyOverride(o, L"auto_preset", L"balanced") && o.preset == "visuals");   // the former third preset
    CHECK(pm::Settings{}.preset.empty() && pm::policy::IdOf(pm::policy::Resolve("")) == "visuals");
    CHECK(ApplyOverride(o, L"vrr", L"Off") && o.vrr == pm::VrrMode::Off);
    CHECK(ApplyOverride(o, L"target", L"1440p") && o.target == pm::UpscaleTarget::P1440);
    CHECK(ApplyOverride(o, L"enable", L"0") && !o.enable);
    CHECK(!ApplyOverride(o, L"nonsense", L"1"));
    // Neural Rendering: off by default; the legacy cleanup on and off, a legacy cleanup=auto is off (even over an on);
    // neural_rendering is the drop-down: off | auto (NR's own Auto) | custom (on = custom)
    {
        pm::Settings n;
        CHECK(n.cleanUp == pm::kOff);
        CHECK(ApplyOverride(n, L"cleanup", L"on") && n.cleanUp == pm::kNrCustom);
        CHECK(ApplyOverride(n, L"cleanup", L"auto") && n.cleanUp == pm::kOff);
        CHECK(ApplyOverride(n, L"neural_rendering", L"On") && n.cleanUp == pm::kNrCustom);
        CHECK(ApplyOverride(n, L"neural_rendering", L"Auto") && n.cleanUp == pm::kNrAuto);
        CHECK(ApplyOverride(n, L"cleanup", L"auto") && n.cleanUp == pm::kOff);
        CHECK(ApplyOverride(n, L"neural_rendering", L"custom") && n.cleanUp == pm::kNrCustom);
        CHECK(ApplyOverride(n, L"neural_rendering", L"1") && n.cleanUp == pm::kNrCustom);
        CHECK(ApplyOverride(n, L"neural_rendering_tone", L"0.3") && n.nrTone == 0.3f && ApplyOverride(n, L"neural_rendering_structure", L"2") && n.nrStructure < 0);
        CHECK(ApplyOverride(n, L"cleanup", L"off") && n.cleanUp == pm::kOff);
        CHECK(ApplyOverride(n, L"neural_rendering_strength", L"Subtle") && n.strength == pm::CleanStrength::Subtle);
        CHECK(ApplyOverride(n, L"cleanup_strength", L"Balanced") && n.strength == pm::CleanStrength::Balanced);
        // W4a: Custom's strength shown as Light / Medium / Strong: those words are taken too (the old words still are)
        CHECK(ApplyOverride(n, L"neural_rendering_strength", L"light") && n.strength == pm::CleanStrength::Subtle);
        CHECK(ApplyOverride(n, L"neural_rendering_strength", L"Medium") && n.strength == pm::CleanStrength::Balanced);
        CHECK(ApplyOverride(n, L"neural_rendering_strength", L"strong") && n.strength == pm::CleanStrength::Strong);
        // NR Auto presets (W1): neural_rendering takes a preset word (bare or auto-<preset>); neural_rendering_preset sets
        // only the preset; unknown words keep the values; auto and a preset in either order give the same result
        {
            pm::Settings q;
            CHECK(q.nrPreset == pm::NrPreset::Balanced);
            CHECK(ApplyOverride(q, L"neural_rendering", L"maximum") && q.cleanUp == pm::kNrAuto && q.nrPreset == pm::NrPreset::Maximum);
            CHECK(ApplyOverride(q, L"neural_rendering", L"off") && q.cleanUp == pm::kOff && q.nrPreset == pm::NrPreset::Maximum);
            CHECK(ApplyOverride(q, L"neural_rendering", L"auto-subtle") && q.cleanUp == pm::kNrAuto && q.nrPreset == pm::NrPreset::Subtle);
            CHECK(ApplyOverride(q, L"neural_rendering", L"custom") && ApplyOverride(q, L"neural_rendering_preset", L"transformative") &&
                  q.cleanUp == pm::kNrCustom && q.nrPreset == pm::NrPreset::Transformative);
            CHECK(ApplyOverride(q, L"neural_rendering_preset", L"nonsense") && q.nrPreset == pm::NrPreset::Transformative && q.cleanUp == pm::kNrCustom);
            CHECK(ApplyOverride(q, L"neural_rendering", L"auto-nonsense") && q.cleanUp == pm::kNrCustom && q.nrPreset == pm::NrPreset::Transformative);
            pm::Settings a1, a2;
            CHECK(ApplyOverride(a1, L"neural_rendering", L"auto") && ApplyOverride(a1, L"neural_rendering_preset", L"maximum"));
            CHECK(ApplyOverride(a2, L"neural_rendering_preset", L"maximum") && ApplyOverride(a2, L"neural_rendering", L"auto"));
            CHECK(a1.cleanUp == pm::kNrAuto && a1.nrPreset == pm::NrPreset::Maximum && a1 == a2);
        }
        // the plan: a legacy auto never sets nr; on does where the GPU has an NR runtime (the test GPU has every cap)
        pm::Settings la; CHECK(ApplyOverride(la, L"cleanup", L"auto"));
        pm::Source lowSrc = src; lowSrc.bppEq = 0.10;
        pm::Display dn = d; dn.battery = false;   // the battery rule turns it off; not what this checks
        CHECK(!pm::Decide(la, lowSrc, dn, costs, g).nr);
        pm::Settings lo; CHECK(ApplyOverride(lo, L"neural_rendering", L"on"));
        CHECK(pm::Decide(lo, lowSrc, dn, costs, g).nr && g.has(pm::kCapNr));
        // W3b: NR's own Auto runs its preset while the content is still measuring (class 0); the VS ToCore fills every dial
        // per preset; hand-drawn animation (class 1, not CG) runs only for Maximum
        pm::Settings na; CHECK(ApplyOverride(na, L"neural_rendering", L"auto"));
        { const pm::Choice ca = pm::Decide(na, lowSrc, dn, costs, g); CHECK(ca.nr && ca.nrAuto && ca.nrDials == pm::NrPresetDials(pm::NrPreset::Balanced)); }
        for (const wchar_t* w : { L"subtle", L"balanced", L"transformative", L"maximum" }) {
            pm::Settings sp; CHECK(ApplyOverride(sp, L"neural_rendering", w));
            pm::Source live = lowSrc; live.contentClass = 3;
            const pm::Choice cl = pm::Decide(sp, live, dn, costs, g);
            const PushCoreSettings pl = ToCore(sp, cl, dn, src.w, src.h, false, false);
            const pm::NrDials dd = pm::NrPresetDials(sp.nrPreset);
            CHECK(pl.nr == 1 && (pl.extMask & PUSHCORE_EXT_NR_DIALS) && pl.nrIntensity == dd.intensity && pl.nrTone == dd.tone && pl.nrStructure == dd.structure &&
                  pl.nrSkin == dd.skin && pl.nrResidualTotal == dd.residual && pl.nrStyle == uint32_t(dd.style) && pl.nrAutoMask == uint32_t(dd.autoMask) &&
                  pl.nrTemporal == (dd.temporal ? 1u : 0u) && pl.nrSize == uint32_t(dd.size) && pl.nrModel == (dd.modelB ? 0u : 1u));
            pm::Source drawn = lowSrc; drawn.contentClass = 1; drawn.contentCg = false;
            const pm::Choice cd = pm::Decide(sp, drawn, dn, costs, g);
            const PushCoreSettings pd = ToCore(sp, cd, dn, src.w, src.h, false, false);
            CHECK(cd.nr == (sp.nrPreset == pm::NrPreset::Maximum) && pd.nr == (cd.nr ? 1u : 0u) && ((pd.extMask & PUSHCORE_EXT_NR_DIALS) != 0) == cd.nr);
        }
        // Custom keeps its own look: no preset dials, no extension bit
        { const PushCoreSettings pc = ToCore(lo, pm::Decide(lo, lowSrc, dn, costs, g), dn, src.w, src.h, false, false); CHECK(pc.nr == 1 && !(pc.extMask & PUSHCORE_EXT_NR_DIALS)); }
        // W3d: an older core (no PUSHCORE_FEATURE2_NR_DIALS): an Auto preset runs the engine's default look (no bit, tone /
        // structure 1 / 1, not Custom's) and the note says so; Custom is unchanged there
        {
            pm::Gpu go = g; go.nrDials = false;
            pm::Settings sm; CHECK(ApplyOverride(sm, L"neural_rendering", L"maximum"));
            sm.strength = pm::CleanStrength::Subtle;   // Custom's look must not leak into Auto
            pm::Source live = lowSrc; live.contentClass = 3;
            const pm::Choice co = pm::Decide(sm, live, dn, costs, go);
            const PushCoreSettings po = ToCore(sm, co, dn, src.w, src.h, false, false);
            CHECK(co.nr && co.nrAuto && !co.nrCoreDials && co.cleanNote.rfind(L"on, engine default look (this engine cannot take preset settings; ", 0) == 0);
            CHECK(po.nr == 1 && !(po.extMask & PUSHCORE_EXT_NR_DIALS) && po.nrTone == 1.0f && po.nrStructure == 1.0f && po.nrIntensity == 0.0f);
            pm::Settings lc = lo; lc.strength = pm::CleanStrength::Subtle;
            const PushCoreSettings pco = ToCore(lc, pm::Decide(lc, lowSrc, dn, costs, go), dn, src.w, src.h, false, false);
            CHECK(pco.nr == 1 && !(pco.extMask & PUSHCORE_EXT_NR_DIALS) && pco.nrTone == 0.4f && pco.nrStructure == 0.5f);
        }
    }
    // disabled: pass-through settings
    const PushCoreSettings off = ToCore(o, c, d, src.w, src.h, false, false);
    CHECK(off.multiplier == 1 && off.sr == 0);
}
