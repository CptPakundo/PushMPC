// logic/measure/frame_time.h - one source frame's GPU time: the closed account of its work (the core makes it, engine/src/frame_spans.h) and the
// one reader of the sample the core hands out (PushCoreGpuTiming's field names: logic includes nothing of the engine). Pure code: no
// OS, no GPU, no I/O.
#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <vector>

namespace pm::measure {

// one piece of our GPU work on a source frame, in one time (100 ns) whichever queue it ran on; graph = the frame graph's own work (the hosts
// count the passes beside it, the held-frame tests, the hold compose and the repair, at their own cost)
struct WorkSpan { int64_t begin = 0, end = 0; bool graph = false; };

// The closed account of one frame: busy = the union of its spans (a part inside its stage, or two queues at once, counts once), graph =
// the same over the graph's own; span = first begin to last end; what is left of it is waiting. beside: a stage of the graph that ran on another
// device and was timed there (Intel's upscaler and frame generation): no begin and end in our time, so it counts whole. No span at all: all 0 (not measured), whatever ran beside.
struct FrameAccount { int64_t span = 0, busy = 0, graph = 0; };

inline FrameAccount CloseAccount(std::vector<WorkSpan> spans, int64_t beside = 0)
{
    std::erase_if(spans, [](const WorkSpan& s) { return s.end < s.begin; });   // not an interval: the mark was never written
    std::sort(spans.begin(), spans.end(), [](const WorkSpan& a, const WorkSpan& b) { return a.begin < b.begin; });
    FrameAccount a;
    if (spans.empty()) return a;
    a.busy = a.graph = beside;
    int64_t all = spans.front().begin, graph = all;   // counted up to here
    const auto add = [](int64_t& sum, int64_t& upTo, const WorkSpan& s) { if (s.end > upTo) { sum += s.end - std::max(s.begin, upTo); upTo = s.end; } };
    for (const WorkSpan& s : spans) { add(a.busy, all, s); if (s.graph) add(a.graph, graph, s); }
    a.span = all - spans.front().begin;
    return a;
}

// The core's samples that wait for their frame's account, in frame order whatever order they come in. out(sample) hands one on: with its
// account once its frame closed; without one (both < 0, as the core made it) when a newer frame closed first or kMost newer ones wait too: no account, no
// reason to keep the other times in it from their readers.
template <class Timing> class OpenSamples {
public:
    static constexpr size_t kMost = 256;   // only a bound (frame_spans.h holds as many frames): far more than are ever under way
    template <class Out> void add(const Timing& t, Out&& out)
    {
        open_.insert(std::upper_bound(open_.begin(), open_.end(), t, [](const Timing& a, const Timing& b) { return a.sourceFrameId < b.sourceFrameId; }), t);
        for (; open_.size() > kMost; open_.pop_front()) out(open_.front());
    }
    template <class Out> void closed(uint64_t id, const FrameAccount& a, Out&& out)
    {
        for (; !open_.empty() && open_.front().sourceFrameId <= id; open_.pop_front()) {
            Timing& t = open_.front();
            if (t.sourceFrameId == id && a.busy) { t.busyMs = double(a.busy) / 1e4; t.graphBusyMs = double(a.graph) / 1e4; }
            out(t);
        }
    }
    void clear() { open_.clear(); }
private:
    std::deque<Timing> open_;
};

struct FrameTimes {   // < 0: the sample has no account, not measured
    double gpuMs = -1;    // all our GPU work for the source frame: what the status shows
    double graphMs = -1;  // the graph's own work: what its admission decides from (the repair, the compose and the tests are counted beside it)
    double restMs = -1;   // the graph's own work minus the stages timed beside it (frame generation's batch, upscaling, Neural Rendering, RTX Video HDR)
};

template <class Timing> FrameTimes FrameTime(const Timing& t)
{
    FrameTimes f;
    if (!(t.busyMs > 0)) return f;
    double timed = 0;
    for (double x : { t.fgBatchMs, t.srMs, t.nrMs, t.videoHdrMs }) if (x > 0) timed += x;
    f.gpuMs = t.busyMs;
    f.graphMs = t.graphBusyMs;
    f.restMs = std::max(0.0, t.graphBusyMs - timed);
    return f;
}

}  // namespace pm::measure
