// core_account.cpp: the core's side of the time account (engine/src/frame_spans.h): what the timers and the engine's command ring have read back goes to
// the frames it belongs to, and the frames with nothing left to come are closed. Out-of-line members of struct PushCore (core.h).
#include "engine/src/core.h"
    // the newest source frame with nothing left to come becomes the span block's: no timer holds a span of it and its outputs are out
    void PushCore::collectSpans() {
        repair.collectRepairTimes(); egress.collectTimes();
        if (const int64_t now = Now100(); now - calibratedAt >= 10000000) {   // each second; what the clocks drift in one is measured (spanClockErrorMs)
            uint64_t tick = 0, hz = 0; int64_t at = 0;
            if (QueueNow(ring.queue(), tick, hz, at)) spans.clock(pushmpc::stagecost::Queue::Graph).calibrated(tick, hz, at);
            calibratedAt = now;
        }
        uint64_t done = 0;
        for (const auto& l : ring.takeListTimes(done)) spans.addList(l.fence, l.begin, l.end, l.frequency);
        spans.listsDone(done);
        spans.publish(std::min({ routeTimer.oldest(), ingressTimer.oldest(), deband.pass().oldest(), repair.oldest(), egress.oldest(), outflow.oldest() }),
                      [&](uint64_t graphId, const pm::measure::FrameAccount& a) { openTimings.closed(graphId, a, [&](const PushCoreGpuTiming& t) { handOut(t); }); });
    }
    // a sample whose account is closed (or that never gets one): what its pair cost goes to the costs the admission decides from, then it is the hosts'
    void PushCore::handOut(const PushCoreGpuTiming& t) {
        const auto of = decisionOf.find(t.sourceFrameId); const auto gi = gapOf.find(t.sourceFrameId);
        const double gap = gi != gapOf.end() ? double(gi->second) : 1.0;   // a re-timed pair spans more than one source frame
        if (of != decisionOf.end() && t.sourceFrameId > liveTimingsUpTo) {   // up to there: made at the multiplier before the live change, no cost of this one's
            if (of->second == 0 && t.fgBatchMs > 0 && routeGraph != pmu::DlssgRoute::None && multiplier >= 2 && routeSamples.size() < 8192) {
                const double px = double(graph->workWidth()) * double(graph->workHeight());
                if (px > 0) routeSamples.push_back(t.fgBatchMs / gap / double(multiplier - 1) * (double(pmvfgfast::kPixels4K) / px));
            }
            pushGroup(of->second, gap, t);
        }
        if (of != decisionOf.end()) decisionOf.erase(of);
        if (gi != gapOf.end()) gapOf.erase(gi);
        if (timings.size() >= 16384) timings.pop_front();
        timings.push_back(t);
    }
