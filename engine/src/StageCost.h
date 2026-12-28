// pushcore: its GPU work on the one account (logic/measure/account.h): which times its stages give, the costs its admission decides from, and the
// "stage cost" log line. Header only, no D3D: logic_test's module stage_cost checks it. Every number is a measured GPU time (D3D12 / D3D11
// timestamps) per event: per source frame for the graph's stages, per tested frame for the held-frame and flash tests, per composed pair for the
// hold compose, per repaired frame for the source repair. The decisions stay with the callers (the core's admission; Auto in the filter through
// PushCoreStats); ParkByK keeps the costs per multiplier. Times: 100 ns (gpu_timers.h Now100).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <initializer_list>
#include <map>
#include <string>
#include <utility>
#include "logic/measure/account.h"
#include "logic/measure/frame_time.h"

namespace pushmpc::stagecost {

using namespace pm::measure::element;   // a stage is an element of the account; its row number is the one the hosts get
using Stage = Element;
using pm::measure::Times;
inline constexpr const Row (&kStages)[Count] = kRows;
inline const char* Name(int s) { return s >= 0 && s < Count ? kStages[s].name : "?"; }

// the part of a stage's span [b, e] that another measured span [gb, ge] covers, in ms (ticks of one clock at hz); 0 when apart
inline double InsideMs(uint64_t b, uint64_t e, uint64_t gb, uint64_t ge, uint64_t hz)
{
    const uint64_t lo = std::max(b, gb), hi = std::min(e, ge);
    return hz && hi > lo ? double(hi - lo) * 1000.0 / double(hz) : 0.0;
}
// the cut guard's span of one source frame (EnhanceGraph::cutGuardSpan: ticks at hz; have false = no guard, or not there yet): one row
// (CutGuard) in both views, the span block (graph_spans.h AddGraphSpans) and the cost account (Set::pushGraph), whether FG was measured or not
struct GuardSpan {
    bool have = false;
    uint64_t b = 0, e = 0, hz = 0;
    double ms() const { return have ? InsideMs(b, e, b, e, hz) : -1.0; }
};

// The passes that hold a logo, a subtitle or a sign still, of one source frame (the engine's HoldTimes): one before frame generation and one for each made
// picture, most of them inside its spans. Each element's own time, and what comes off another stage's
struct HoldSpans {
    struct One { Stage stage; uint64_t b, e, hz; };
    pm::Ring<One, 32> at;   // two holds, each over the real picture and up to 7 made ones, twice over
    double ms(Stage s) const { double x = 0; for (const One& o : at) if (o.stage == s) x += InsideMs(o.b, o.e, o.b, o.e, o.hz); return x; }
    double inside(uint64_t b, uint64_t e, uint64_t hz) const { double x = 0; for (const One& o : at) if (o.hz == hz) x += InsideMs(o.b, o.e, b, e, hz); return x; }
    double inside(Stage s, uint64_t b, uint64_t e, uint64_t hz) const { double x = 0; for (const One& o : at) if (o.stage == s && o.hz == hz) x += InsideMs(o.b, o.e, b, e, hz); return x; }
};

// What the graph costs per source frame by what was made of the pair: the admission, the deadline lead, the room of the repair and the compose, and the
// hosts' late-group test decide from it: the last 64 of the last 20 s, never fewer than the last few (the last known cost stays usable). costFull /
// costReduced / costFast: the graph's own work of a full, a reduced and a fast-model group (P477: never in costFull), from the frame's closed time
// account; costFirst, costFirstBatch: a full group's FG1 and FG batch.
struct GroupCosts {
    using Window = Times<64>;
    Window costFull{ 8 }, costReduced{ 4 }, costFirst{ 8 }, costFirstBatch{ 8 }, costFast{ 8 };
    template <class F> void eachCost(F&& f) { for (Window* w : { &costFull, &costReduced, &costFirst, &costFirstBatch, &costFast }) f(*w); }
    // a closed sample (PushCoreGpuTiming) of a pair: its decision (AdmissionState::Given), gap = the source frames it spans (a re-timed pair: more than
    // one), so its cost per source frame counts. No account: the graph's work was not measured, and a window leaves that out
    template <class Timing> void pushGroup(int decision, double gap, const Timing& t, int64_t now)
    {
        if (!(t.fgBatchMs > 0)) return;
        const double ms = pm::measure::FrameTime(t).graphMs / gap;
        if (decision == 0) { costFull.add(ms, now); costFirst.add(t.fg1Ms, now); costFirstBatch.add(t.fgBatchMs / gap, now); }
        else if (decision == 1) costReduced.add(ms, now);
        else if (decision == 5) costFast.add(ms, now);
    }
};

// What a composed pair carried (the ComposeLine / ComposeFlash / ComposeMask elements; a pair may count in several)
constexpr uint8_t kLine = 1, kWhole = 2, kMask = 4;

// the stream's account as the core's stages fill it
struct Set : pm::measure::Account {
    // a composed pair's span: the whole compose, and each class it carried
    void pushCompose(double ms, uint8_t cls, int64_t now)
    {
        time(Compose, ms, now);
        if (cls & kLine) time(ComposeLine, ms, now);
        if (cls & kWhole) time(ComposeFlash, ms, now);
        if (cls & kMask) time(ComposeMask, ms, now);
    }
    // a tested frame: total = both compares; first = the held-frame compare alone (< 0: no flash test on this frame, the
    // total is the held-frame test's)
    void pushTest(double total, double first, int64_t now)
    {
        if (first >= 0 && first <= total) { time(HeldTest, first, now); time(FlashTest, total - first, now); }
        else time(HeldTest, total, now);
    }
    // the graph's per-source-frame sample: its stages (< 0 = not measured; fgBatch and fg1 without the cut guard's part), the cut guard's
    // span (its own row whenever it is there, as the span block shows it) and the execution span
    // holds: their own rows; fgBatch and fg1 come without them, the span is theirs too
    void pushGraph(double color, double sr, double flow, double fgBatch, double fg1, double videoHdr, double nr, const GuardSpan& guard, double graphMs, int64_t now, const HoldSpans& holds = {})
    {
        const double logo = holds.ms(Logo), subtitle = holds.ms(Subtitle); time(Logo, logo, now); time(Subtitle, subtitle, now);
        const double g = guard.ms();
        time(Color, color, now); time(Sr, sr, now); time(Flow, flow, now); time(FgBatch, fgBatch, now); time(Fg1, fg1, now);
        time(VideoHdr, videoHdr, now); time(Nr, nr, now); time(CutGuard, g, now);
        const double u = UnstagedMs(graphMs, { color, sr, flow, fgBatch, nr, videoHdr, g, logo, subtitle });
        if (u >= 0) time(Unstaged, std::max(u, 1e-6), now);   // 0 is a measurement here (the stages fill the span)
        frames_.add(1, now);
    }
    // the group's further generated frames (Fg2..Fg7 as measured; < 0 = not measured, e.g. past the 7 timed subframes)
    void pushNext(std::initializer_list<double> spans, int64_t now) { for (double x : spans) time(FgNext, x, now); }
    uint32_t graphFrames(int64_t now) const { return frames_.count(now); }   // source frames with a graph sample (PushCoreStats.stageSamples)
    // the span minus the measured stages (Fg1 lies inside FgBatch, so it is not subtracted); < 0 = no span
    static double UnstagedMs(double graphMs, std::initializer_list<double> stages)
    {
        if (!(graphMs > 0)) return -1.0;
        double s = 0;
        for (double x : stages) if (x > 0) s += x;
        return std::max(0.0, graphMs - s);
    }
    void clear() { Account::clear(); frames_.clear(); }
    void shift(int64_t by) { Account::shift(by); frames_.shift(by); }
    // the log line: "stage cost (<why>; GPU ms per event over the last 20 s, p50/p95/n): color 0.120/0.140/480, ..., deband ..."
    // A stage without a sample is "-/-/0". deband: the deband pass's own window (its last 64 passes), passed in.
    std::string line(const char* why, double debandP50, double debandP95, uint32_t debandN, int64_t now) const
    {
        std::string s = std::string("stage cost (") + (why ? why : "") + "; GPU ms per event over the last 20 s, p50/p95/n):";
        char b[96];
        for (int i = 0; i < Count; ++i) {
            if (!kStages[i].inLine) continue;
            const auto& w = of(Stage(i));
            const double p50 = i == Deband ? debandP50 : w.pct(0.5, now), p95 = i == Deband ? debandP95 : w.pct(0.95, now);
            const uint32_t n = i == Deband ? debandN : w.count(now);
            if (n && p50 > 0) std::snprintf(b, sizeof(b), " %s %.3f/%.3f/%u,", Name(i), p50, p95, n);
            else std::snprintf(b, sizeof(b), " %s -/-/0,", Name(i));
            s += b;
        }
        s.pop_back();
        return s;
    }
private:
    Window frames_;
};

// The reverse of Set::line (module stage_cost checks the round trip; the harness's regex reads the same text): name -> {p50, p95, n};
// a stage without a sample is absent
struct Parsed { double p50 = -1, p95 = -1; uint32_t n = 0; };
inline std::map<std::string, Parsed> ParseLine(const std::string& line)
{
    std::map<std::string, Parsed> out;
    const size_t colon = line.find("):");
    if (line.rfind("stage cost (", 0) != 0 || colon == std::string::npos) return out;
    size_t i = colon + 2;
    while (i < line.size()) {
        size_t e = line.find(',', i);
        if (e == std::string::npos) e = line.size();
        const std::string item = line.substr(i, e - i);
        i = e + 1;
        const size_t sp = item.find_first_not_of(' ');
        if (sp == std::string::npos) continue;
        const size_t gap = item.find(' ', sp);
        if (gap == std::string::npos) continue;
        const std::string name = item.substr(sp, gap - sp), val = item.substr(gap + 1);
        Parsed p; unsigned n = 0;
        if (std::sscanf(val.c_str(), "%lf/%lf/%u", &p.p50, &p.p95, &n) == 3 && n) { p.n = n; out[name] = p; }
    }
    return out;
}

// CAD-4a: the measured costs are kept per frame generation multiplier: a live k change parks the running k's samples and
// takes back the new k's, their clock frozen while parked (they age only while their k runs: 20 s of running at that k),
// so a mixed-cadence file's k flips keep each k's measured cost (Auto's learned costs never restart at a flip). Parked: the
// core's graph cost windows, the stage block and the P361 hand-off history (per batch; a batch is k frames).
struct Parked { GroupCosts costs; Set stage; std::deque<double> handout; int64_t at = 0; };
struct ParkByK {
    std::map<uint32_t, Parked> m;
    // swapRunning(Parked&) swaps the running costs with the given ones (the owner's members)
    template <class Swap> void Flip(uint32_t was, uint32_t k, int64_t now, Swap&& swapRunning)
    {
        Parked out;
        swapRunning(out);   // the running k's samples out, the windows empty
        out.at = now;
        if (auto in = m.find(k); in != m.end()) {
            const int64_t by = now - in->second.at;   // the parked time does not count as age
            in->second.costs.eachCost([&](auto& w) { w.shift(by); });
            in->second.stage.shift(by);
            swapRunning(in->second);
            m.erase(in);
        }
        m[was] = std::move(out);
    }
    void clear() { m.clear(); }
};

}  // namespace pushmpc::stagecost
