// pushcore: GPU time per stage, for the cost study (PushCoreStats stage block, the "stage cost" log line). Header only, no
// D3D: logic_test's module stage_cost checks it. Every number is a measured GPU time (D3D12 / D3D11 timestamps) per event: per source frame
// for the graph's stages, per tested frame for the held-frame and flash tests, per composed pair for the hold compose, per
// repaired frame for the source repair. Window is the one measured-cost window: the stage block's and the core's admission,
// queue and route cost windows (PushCoreGpu.cpp). The decisions stay with the callers (the core's admission; Auto in the filter
// through PushCoreStats); the rank rules (Quantile, UpperMedian) live here, and ParkByK keeps the costs per multiplier.
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <initializer_list>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "logic/measure/frame_time.h"

namespace pushmpc::stagecost {

using Clock = std::chrono::steady_clock;

enum Stage : int {
    Color, Sr, Flow, FgBatch, Fg1, VideoHdr,  // the graph's own stage timestamps (D3D12, per source frame)
    Unstaged,                                 // the graph's execution span minus its measured stages: queue waits and unmarked passes
    HeldTest, FlashTest,                      // the held-frame test and the flash (transient) test, per tested frame (D3D11)
    Compose, ComposeLine, ComposeFlash, ComposeMask,   // the hold compose per composed pair, and by what the pair carried
    Repair,                                   // the source repair's span-stream work per repaired frame (D3D12)
    FgNext,                                   // each further generated frame of a group (the graph's Fg2..Fg7 spans; Fg1 holds the hand-off wait)
    Curve,                                    // the HDR output curve pass per curved output (D3D12: its egress list's span / passes)
    Deband,                                   // the deband pass on the source (D3D11); the stage keeps its own last 64 passes
    Nr,                                       // Neural Rendering, all layers (the graph's); its cost is the hosts' (PushCoreGpuTiming.nrMs)
    Grain,                                    // grain removal on the source (D3D11): no timer of its own yet, so no span
    CutGuard,                                 // the cut guard's pair test (the graph's): inside the first generated frame (VFG) or before frame generation (PushFlow, FSR FG)
    Ingress,                                  // the source's copy (or the driver VSR's blit) into the graph's slot (D3D11): the account's, no cost of its own
    Count
};
// The one stage table: a row per stage, in the order of the log line. name: the log line's (the harness parses it: keep it stable);
// queue: where the stage's commands run, so which clock its timestamps are on. A stage moved into a unit of its own names its row
// (engine/src/stages/stage.h kStage). parent: the stage whose span holds this one's (-1 = none). inLine: the log line names it. Hosts get
// the row numbers (PushCoreStageSpan.stage): a new row goes to the end, none is taken out.
enum class Queue : uint8_t { Graph, Host };   // the graph's D3D12 direct queue; the host's D3D11 immediate context
struct Row { const char* name; Queue queue; int parent = -1; bool inLine = true; };
inline constexpr Row kStages[] = {
    { "color", Queue::Graph }, { "sr", Queue::Graph }, { "flow", Queue::Graph }, { "fgBatch", Queue::Graph }, { "fg1", Queue::Graph, FgBatch },
    { "videoHdr", Queue::Graph }, { "unstaged", Queue::Graph }, { "heldTest", Queue::Host }, { "flashTest", Queue::Host },
    { "compose", Queue::Host }, { "composeLine", Queue::Host }, { "composeFlash", Queue::Host }, { "composeMask", Queue::Host },
    { "repair", Queue::Graph }, { "fgNext", Queue::Graph, FgBatch }, { "curve", Queue::Graph }, { "deband", Queue::Host },
    { "nr", Queue::Graph, -1, false }, { "grain", Queue::Host, -1, false }, { "cutGuard", Queue::Graph, Fg1 }, { "ingress", Queue::Host, -1, false },
};
static_assert(std::size(kStages) == Count, "a row per stage");
inline const char* Name(int s) { return s >= 0 && s < Count ? kStages[s].name : "?"; }

// the q quantile of x (nearest rank: the smallest value with at least q of the samples at or below it); -1 when empty
inline double Quantile(std::vector<double> x, double q)
{
    if (x.empty()) return -1.0;
    const size_t k = std::min(x.size() - 1, size_t(std::max(1.0, std::ceil(q * double(x.size())))) - 1);
    std::nth_element(x.begin(), x.begin() + std::ptrdiff_t(k), x.end());
    return x[k];
}

// the upper median of x (x[n/2] after a partial sort; the rule the cost windows' recent median and the late/route medians
// use, not Quantile(x, 0.5)); -1 when empty
inline double UpperMedian(std::vector<double> x)
{
    if (x.empty()) return -1.0;
    std::nth_element(x.begin(), x.begin() + std::ptrdiff_t(x.size() / 2), x.end());
    return x[x.size() / 2];
}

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

// measured ms of the last `span` (older samples describe another load), at most `cap` samples, never aged below `keep` (the
// last known cost stays usable); a sample <= 0 or not finite is not a measurement
struct Window {
    std::deque<std::pair<Clock::time_point, double>> v;
    size_t cap = 2048;
    std::chrono::milliseconds span{20000};
    size_t keep = 0;
    void push(double ms, Clock::time_point now = Clock::now())
    {
        if (!(ms > 0) || !std::isfinite(ms)) return;
        v.emplace_back(now, ms);
        while (v.size() > cap) v.pop_front();
    }
    void age(Clock::time_point now)
    {
        const auto cut = now - span;
        while (v.size() > keep && v.front().first < cut) v.pop_front();
    }
    // the samples at or after `cut`, not aged (a recent span's reads)
    std::vector<double> since(Clock::time_point cut) const
    {
        std::vector<double> x;
        for (auto& e : v)
            if (e.first >= cut) x.push_back(e.second);
        return x;
    }
    std::vector<double> values(Clock::time_point now)
    {
        age(now);
        return since(Clock::time_point::min());
    }
    // the q quantile (nearest rank) of the window; -1 when empty
    double pct(double q, Clock::time_point now = Clock::now()) { return Quantile(values(now), q); }
    uint32_t count(Clock::time_point now = Clock::now())
    {
        age(now);
        return uint32_t(v.size());
    }
    void clear() { v.clear(); }
    void shift(Clock::duration d) { for (auto& e : v) e.first += d; }   // CAD-4a: a parked k's samples keep their age
};

// What the graph costs per source frame by what was made of the pair: the admission, the deadline lead, the room of the repair and the compose, and the
// hosts' late-group test decide from it. costFull / costReduced / costFast: the graph's own work of a full, a reduced and a fast-model group (P477: never
// in costFull), from the frame's closed time account; costFirst, costFirstBatch: a full group's FG1 and FG batch.
struct GroupCosts {
    Window costFull{.cap = 64, .keep = 8}, costReduced{.cap = 64, .keep = 4}, costFirst{.cap = 64, .keep = 8}, costFirstBatch{.cap = 64, .keep = 8}, costFast{.cap = 64, .keep = 8};
    auto costWindows() { return std::array{ &costFull, &costReduced, &costFirst, &costFirstBatch, &costFast }; }
    // a closed sample (PushCoreGpuTiming) of a pair: its decision (AdmissionState.decisionOf), gap = the source frames it spans (a re-timed pair: more than
    // one), so its cost per source frame counts. No account: the graph's work was not measured, and a window leaves that out
    template <class Timing> void pushGroup(int decision, double gap, const Timing& t)
    {
        if (!(t.fgBatchMs > 0)) return;
        const double ms = pm::measure::FrameTime(t).graphMs / gap;
        if (decision == 0) { costFull.push(ms); costFirst.push(t.fg1Ms); costFirstBatch.push(t.fgBatchMs / gap); }
        else if (decision == 1) costReduced.push(ms);
        else if (decision == 5) costFast.push(ms);
    }
};

// What a composed pair carried (the ComposeLine / ComposeFlash / ComposeMask windows; a pair may count in several)
constexpr uint8_t kLine = 1, kWhole = 2, kMask = 4;

struct Set {
    std::array<Window, Count> w{};
    void push(int s, double ms, Clock::time_point now = Clock::now()) { if (s >= 0 && s < Count) w[size_t(s)].push(ms, now); }
    // a composed pair's span: the whole compose, and each class it carried
    void pushCompose(double ms, uint8_t cls, Clock::time_point now = Clock::now())
    {
        push(Compose, ms, now);
        if (cls & kLine) push(ComposeLine, ms, now);
        if (cls & kWhole) push(ComposeFlash, ms, now);
        if (cls & kMask) push(ComposeMask, ms, now);
    }
    // a tested frame: total = both compares; first = the held-frame compare alone (< 0: no flash test on this frame, the
    // total is the held-frame test's)
    void pushTest(double total, double first, Clock::time_point now = Clock::now())
    {
        if (first >= 0 && first <= total) { push(HeldTest, first, now); push(FlashTest, total - first, now); }
        else push(HeldTest, total, now);
    }
    // the graph's per-source-frame sample: its stages (< 0 = not measured; fgBatch and fg1 without the cut guard's part), the cut guard's
    // span (its own row whenever it is there, as the span block shows it) and the execution span
    void pushGraph(double color, double sr, double flow, double fgBatch, double fg1, double videoHdr, double nr, const GuardSpan& guard, double graphMs,
                   Clock::time_point now = Clock::now())
    {
        const double g = guard.ms();
        push(Color, color, now); push(Sr, sr, now); push(Flow, flow, now); push(FgBatch, fgBatch, now); push(Fg1, fg1, now);
        push(VideoHdr, videoHdr, now); push(CutGuard, g, now);
        const double u = UnstagedMs(graphMs, { color, sr, flow, fgBatch, nr, videoHdr, g });
        if (u >= 0) push(Unstaged, std::max(u, 1e-6), now);   // 0 is a measurement here (the stages fill the span)
        frames.push_back(now);
        const auto cut = now - std::chrono::milliseconds(20000);
        while (!frames.empty() && (frames.front() < cut || frames.size() > 4096)) frames.pop_front();
    }
    // the group's further generated frames (Fg2..Fg7 as measured; < 0 = not measured, e.g. past the 7 timed subframes)
    void pushNext(std::initializer_list<double> spans, Clock::time_point now = Clock::now()) { for (double x : spans) push(FgNext, x, now); }
    std::deque<Clock::time_point> frames;   // source frames with a graph sample (PushCoreStats.stageSamples)
    uint32_t graphFrames(Clock::time_point now = Clock::now())
    {
        const auto cut = now - std::chrono::milliseconds(20000);
        while (!frames.empty() && frames.front() < cut) frames.pop_front();
        return uint32_t(frames.size());
    }
    // the span minus the measured stages (Fg1 lies inside FgBatch, so it is not subtracted); < 0 = no span
    static double UnstagedMs(double graphMs, std::initializer_list<double> stages)
    {
        if (!(graphMs > 0)) return -1.0;
        double s = 0;
        for (double x : stages) if (x > 0) s += x;
        return std::max(0.0, graphMs - s);
    }
    void clear() { for (auto& x : w) x.clear(); frames.clear(); }
    void shift(Clock::duration d) { for (auto& x : w) x.shift(d); for (auto& t : frames) t += d; }
    // the log line: "stage cost (<why>; GPU ms per event over the last 20 s, p50/p95/n): color 0.120/0.140/480, ..., deband ..."
    // A stage without a sample is "-/-/0". deband: the deband pass's own window (its last 64 passes), passed in.
    std::string line(const char* why, double debandP50 = -1, double debandP95 = -1, uint32_t debandN = 0, Clock::time_point now = Clock::now())
    {
        std::string s = std::string("stage cost (") + (why ? why : "") + "; GPU ms per event over the last 20 s, p50/p95/n):";
        char b[96];
        auto add = [&](const char* name, double p50, double p95, uint32_t n) {
            if (n && p50 > 0) std::snprintf(b, sizeof(b), " %s %.3f/%.3f/%u,", name, p50, p95, n);
            else std::snprintf(b, sizeof(b), " %s -/-/0,", name);
            s += b;
        };
        for (int i = 0; i < Count; ++i) {
            if (!kStages[i].inLine) continue;
            const auto x = w[size_t(i)].values(now);
            if (i == Deband) add(Name(i), debandP50, debandP95, debandN);
            else add(Name(i), Quantile(x, 0.5), Quantile(x, 0.95), uint32_t(x.size()));
        }
        if (!s.empty() && s.back() == ',') s.pop_back();
        return s;
    }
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
// core's five graph cost windows' samples, the stage block and the P361 hand-off history (per batch; a batch is k frames).
struct Parked {
    std::deque<std::pair<Clock::time_point, double>> w[5];
    Set stage;
    std::deque<double> handout;
    Clock::time_point at{};
};
struct ParkByK {
    std::map<uint32_t, Parked> m;
    // swapRunning(Parked&) swaps the running costs with the given ones (the owner's members)
    template <class Swap> void Flip(uint32_t was, uint32_t k, Swap&& swapRunning)
    {
        const auto now = Clock::now();
        Parked out;
        swapRunning(out);   // the running k's samples out, the windows empty
        out.at = now;
        if (auto in = m.find(k); in != m.end()) {
            const auto d = now - in->second.at;   // the parked time does not count as age
            for (auto& w : in->second.w) for (auto& e : w) e.first += d;
            in->second.stage.shift(d);
            swapRunning(in->second);
            m.erase(in);
        }
        m[was] = std::move(out);
    }
    void clear() { m.clear(); }
};

}  // namespace pushmpc::stagecost
