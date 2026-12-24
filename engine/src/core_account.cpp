// core_account.cpp: the core's side of the time account (engine/src/frame_spans.h): what the timers and the engine's command ring have read back goes to
// the frames it belongs to, and the frames with nothing left to come are closed. Out-of-line members of struct PushCore (core.h).
#include "engine/src/core.h"
#include "platform/os/power.h"
    // a source frame comes in: over the account's budget one in four is timed, whole
    void PushCore::frameArrived(uint64_t seq, int64_t at) {
        const bool timed = stage.timed(seq);
        if (timed) spans.arrived(seq, at);
        routeTimer.timed(timed); ingressTimer.timed(timed); grain.timer.timed(timed); deband.pass().timed(timed);
    }
    // the newest source frame with nothing left to come becomes the span block's: no timer holds a span of it and its outputs are out. began: when this
    // round of reading times back did; what it took goes to the account as its own time
    void PushCore::collectSpans(int64_t began) {
        repair.collectRepairTimes(); egress.collectTimes();
        stage.interval(sourceIntervalMs());
        stage.untimed(routeTimer.takeMissed() + ingressTimer.takeMissed() + grain.timer.takeMissed() + deband.pass().takeMissed());
        if (const int64_t now = Now100(); now - calibratedAt >= 10000000) {   // each second; what the clocks drift in one is measured (spanClockErrorMs)
            uint64_t tick = 0, hz = 0; int64_t at = 0;
            if (QueueNow(ring.queue(), tick, hz, at)) spans.clock(pushmpc::stagecost::Queue::Graph).calibrated(tick, hz, at);
            if (pm::platform::OnBattery()) stage.during(pm::measure::kBattery, calibratedAt, now + 10000000);   // until the next look
            calibratedAt = now;
        }
        uint64_t done = 0;
        for (const auto& l : ring.takeListTimes(done)) spans.addList(l.fence, l.begin, l.end, l.frequency);
        spans.listsDone(done);
        const size_t closed = spans.publish(std::min({ routeTimer.oldest(), ingressTimer.oldest(), grain.timer.oldest(), deband.pass().oldest(), repair.oldest(), egress.oldest(), outflow.oldest() }), stage,
                      [&](uint64_t graphId, const pm::measure::FrameAccount& a) { openTimings.closed(graphId, a, [&](const PushCoreGpuTiming& t) { handOut(t); }); });
        const int64_t ended = Now100();
        ownTime += ended - began;
        if (closed) stage.time(pushmpc::stagecost::Account, double(std::exchange(ownTime, 0)) / 1e4 / double(closed), ended, pm::measure::Side::Processor);
    }
    // a sample whose account is closed (or that never gets one): what its pair cost goes to the costs the admission decides from, then it is the hosts'
    void PushCore::handOut(const PushCoreGpuTiming& t) {
        const Given* of = givenOf(t.sourceFrameId);
        if (of && t.sourceFrameId > liveTimingsUpTo) {   // up to there: made at the multiplier before the live change, no cost of this one's
            const double gap = of->gap;
            if (of->decision == 0 && t.fgBatchMs > 0 && routeGraph != pmu::DlssgRoute::None && multiplier >= 2 && routeSamples.size() < 8192) {
                const double px = double(graph->workWidth()) * double(graph->workHeight());
                if (px > 0) routeSamples.push_back(t.fgBatchMs / gap / double(multiplier - 1) * (double(pmvfgfast::kPixels4K) / px));
            }
            pushGroup(of->decision, gap, t, Now100());
        }
        timings.push(t);
    }
