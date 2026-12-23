// logic/measure/frame_time.h - one source frame's GPU time: the closed account of its work (account.h; the core feeds it, engine/src/frame_spans.h) on the sample, and the
// one reader of the sample the core hands out (PushCoreGpuTiming's field names: logic includes nothing of the engine). Pure code: no
// OS, no GPU, no I/O.
#pragma once
#include <algorithm>
#include <cstdint>
#include <utility>
#include "account.h"   // FrameAccount

namespace pm::measure {

// The core's samples that wait for their frame's account, in frame order whatever order they come in. out(sample) hands one on: with its
// account once its frame closed; without one (both < 0, as the core made it) when a newer frame closed first or kMost newer ones wait too: no account, no
// reason to keep the other times in it from their readers.
template <class Timing> class OpenSamples {
public:
    static constexpr size_t kMost = 256;   // only a bound: far more than are ever under way
    template <class Out> void add(const Timing& t, Out&& out)
    {
        if (open_.full()) {   // the oldest goes out, be it this one
            if (t.sourceFrameId < open_.front().sourceFrameId) { out(t); return; }
            out(open_.front()); open_.pop();
        }
        open_.push(t);
        for (size_t i = open_.size() - 1; i && open_[i].sourceFrameId < open_[i - 1].sourceFrameId; --i) std::swap(open_[i], open_[i - 1]);
    }
    template <class Out> void closed(uint64_t id, const FrameAccount& a, Out&& out)
    {
        for (; !open_.empty() && open_.front().sourceFrameId <= id; open_.pop()) {
            Timing& t = open_.front();
            if (t.sourceFrameId == id && a.busy) { t.busyMs = double(a.busy) / 1e4; t.graphBusyMs = double(a.graph) / 1e4; }
            out(t);
        }
    }
    void clear() { open_.clear(); }
private:
    Ring<Timing, kMost> open_;
};

struct FrameTimes {   // < 0: the sample has no account, not measured
    double gpuMs = -1;    // all our GPU work for the source frame: what the status shows
    double graphMs = -1;  // the graph's own work: what its admission decides from (the repair, the compose and the tests are counted beside it)
    double restMs = -1;   // the graph's own work minus the stages timed beside it (frame generation's batch, upscaling, Neural Rendering, RTX Video HDR) and the sign hold
    double fgMs = -1;     // frame generation's batch without the sign hold's passes in it
    double signsMs = -1;  // the sign hold; < 0 also: it was to run and has no time (an older core), then rest holds it
};

// signs: the sign hold is on, a cost of its own in the plan
template <class Timing> FrameTimes FrameTime(const Timing& t, bool signs = false)
{
    FrameTimes f;
    const bool split = signs && t.subtitleMs > 0;
    if (split) f.signsMs = t.subtitleMs;
    if (t.fgBatchMs > 0) f.fgMs = std::max(0.0, t.fgBatchMs - (split ? t.subtitleInFgMs : 0.0));
    if (!(t.busyMs > 0)) return f;
    double timed = split ? t.subtitleMs - t.subtitleInFgMs : 0.0;
    for (double x : { t.fgBatchMs, t.srMs, t.nrMs, t.videoHdrMs }) if (x > 0) timed += x;
    f.gpuMs = t.busyMs;
    f.graphMs = t.graphBusyMs;
    f.restMs = std::max(0.0, t.graphBusyMs - timed);
    return f;
}

}  // namespace pm::measure
