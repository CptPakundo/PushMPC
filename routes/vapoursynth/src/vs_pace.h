// One steady on-screen rate for a file that changes its own (24p and 30p in one file), for every host of pushmpc.Enhance: the count of each pair of
// source pictures, fixed once and in order. VapourSynth asks for output numbers, so a number must mean one picture for good: the count is decided
// before the number is. Each picture of a player's stream carries its distance to the next one, so the counts are known from the pictures a request
// holds, and the pipeline's Grid keeps them (schedule.h). A clip of known length is asked for in any order: it keeps one count.
#pragma once
#include <functional>
#include <string>
#include "../../../logic/auto/portable_k.h"   // FilePace: the rule, and what it has seen of this file
#include "vs_host.h"

namespace pmvs {

struct VsPace {
    pm::FilePace plan;
    bool on = false;
    std::function<int(long long pts, bool first)> count;   // the count of the pair ending at a time (100 ns, 0 = the first picture); a host with a plan of its own sets its own

    // at the host's creation, before it plans: the clip it was given and the player's file
    void Begin(const VSMap* in, const VSAPI* a, const VSVideoInfo& vi, const char* who)
    {
        on = vi.numFrames == kUnknownLengthFrames;   // the player's own stream (one multiplied before has another length)
        if (!on) return;
        const int64_t file = FileArg(in, a);
        plan.Of(file >= 0 ? std::to_string(file) : std::string());
        count = [this, who = std::string(who)](long long pts, bool first) {
            const auto c = plan.Pair(pts, first);
            if (c.moved) Log(who + ": " + plan.plan.why);
            return c.k;
        };
    }
    // a host whose engine was opened for k pictures a pair and no more: the file's other distances get the count that keeps the rate, within those
    void Within(int k, double fps, bool autoCount)
    {
        count = [this, k, fps, autoCount](long long pts, bool first) { plan.source.Feed(pts, first, fps); return autoCount ? plan.source.Held(fps, k, k) : k; };
    }
    // the most outputs a source picture may get: what the clip declares room for (16 x mpv's own number still fits an int)
    int Most(int k) const { return on ? pm::kPortableMaxK : k; }
    // the pipeline and the content meters are set up: from here on each picture brings its own count
    template <class D> void Start(D* d)
    {
        if (!on) return;
        d->pipe.Counts().Open();
        if constexpr (requires { d->content.HostPaces(); }) d->content.HostPaces();
    }

    // arAllFramesReady, under the host's lock, before the end is looked for: the counts of the pictures this request holds. false: output n turns out to
    // lie further on than the request was made for; the rest is asked for, and the host is called again with all of it. from, to: the pictures held
    template <class D> bool Ready(D* d, int n, void** frameData, VSFrameContext* fc, const VSAPI* a, int64_t& from, int64_t& to)
    {
        UnpackRange(frameData[0], from, to);
        if (!on) return true;
        Grid& grid = d->pipe.Counts();
        for (int64_t s; (s = grid.Fixed()) <= to && s < d->pipe.SrcFrames();) {
            const VSFrame* f = a->getFrameFilter(int(s), d->node, fc);
            if (!f) return true;
            const Rational own = DistanceOf(f, a);
            const bool end = IsEnd(f, a);
            a->freeFrame(f);
            if (end) return true;   // ScanEnd takes it from here
            if (s == 0) count(0, true);
            m_at += own.num > 0 ? 1e7 * double(own.num) / double(own.den) : grid.srcDur100ns;
            grid.Fix(count(std::llround(m_at), false));
        }
        int64_t first, last; d->pipe.Requests(n, first, last);
        if (last <= to) return true;
        frameData[0] = PackRange(from, last);
        for (int64_t i = to + 1; i <= last; ++i) a->requestFrameFilter(int(i), d->node, fc);
        return false;
    }
private:
    double m_at = 0;   // the newest picture's end, 100 ns from the stream's first one
};

} // namespace pmvs
