// logic/measure/frame_time.h - the one reader of one source frame's GPU time as the core hands it out (a sample with
// PushCoreGpuTiming's field names: logic includes nothing of the engine). Pure code: no OS, no GPU, no I/O. Today it adds the timed
// stages; when the core publishes its closed time account (m02b, core half) this reads that instead, and every consumer keeps reading it.
#pragma once
#include <algorithm>
#include <initializer_list>

namespace pm::measure {

struct FrameTimes {
    double timedMs = 0;   // the timed stages: frame generation's batch, upscaling, Neural Rendering, RTX Video HDR (a stage < 0 was not timed)
    double gpuMs = 0;     // the timed stages and colour: the GPU time per source frame the status shows
    double restMs = -1;   // the graph span minus the timed stages (colour, conversions, cut guard, deband), never below 0; < 0: no span
};

template <class Timing> FrameTimes FrameTime(const Timing& t)
{
    FrameTimes f;
    for (double x : { t.fgBatchMs, t.srMs, t.nrMs, t.videoHdrMs }) if (x > 0) f.timedMs += x;
    f.gpuMs = f.timedMs + (t.colorMs > 0 ? t.colorMs : 0.0);
    if (t.graphMs > 0) f.restMs = std::max(0.0, t.graphMs - f.timedMs);
    return f;
}

}  // namespace pm::measure
