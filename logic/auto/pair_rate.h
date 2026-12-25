// logic/auto/pair_rate.h - the steady on-screen rate of a file whose cadence changes (24p and 30p in one file): per pair of source pictures its
// distance, the rate to hold and how many pictures to make. Every route's submit path asks PairOf; what it is fed by is StepTracker
// (logic/measure/step.h). Pure, C++17. Contract: tests/contract/pacing.cpp.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include "../measure/step.h"
#include "cadence.h"
#include "plan_types.h"   // PlanOf

namespace pm {

// a pair's k = BuiltMult for the one cadence it plays at (stepMs, at the playback rate; 0 = none -> 0) at the plan's on-screen rate
// R = plan x 1000 / planStepMs, bounded by the running graph (its built multiplier; a higher k needs a rebuild). plan 0 (part A) -> R 0 -> 0
inline int PairMult(uint32_t plan, double planStepMs, double stepMs, uint32_t graph) { const double f = stepMs > 0 ? 1000.0 / stepMs : 0; return planStepMs > 0 ? BuiltMult(plan * 1000.0 / planStepMs, &f, 1, int(graph)) : 0; }
// the seen cadences as fps at the playback rate, the count first, then the elements (a writer on another thread stores them before the
// count; a new stream's refill may mix old and new for one Auto tick, accepted); returns how many it copied
template <class A, class N> inline size_t SeenFps(const A* ms, const N& n, double rate, double* out, size_t cap) { size_t m = 0; for (size_t i = 0, c = std::min<size_t>(n, cap); i < c; ++i) if (const double v = ms[i]; v > 1.0) out[m++] = 1000.0 / v * (rate > 0 ? rate : 1.0); return m; }

struct PairPlan { double stepMs = 0, rate = 0; int k = 0; };   // k 0: part A, the graph's own multiplier (no per-pair call)
// the pair ENDING at this picture. last: the seen cadence (ms at 1.0x) the last matched pair played at, the host's own (0 on a new stream; atomic where
// another thread resets it). spanMs: the pair's distance at 1.0x, 0 = none (the first picture, a cut in the time line); one that is no seen cadence
// (a gap, a drop) keeps the last one. planStepMs: StepTracker::Plan at the playback rate; plan, graph: what runs
template <class Cad> inline PairPlan PairOf(Cad& last, const StepTracker& t, double spanMs, double rate, uint32_t plan, double planStepMs, uint32_t graph)
{
    if (const double c = t.Seen(spanMs); c > 0) last = c;
    const double step = last / rate;
    return { step, planStepMs > 0 ? plan * 1000.0 / planStepMs : 0, PairMult(plan, planStepMs, step, graph) };
}

// One file's cadences and the count for each of its pairs, for a host with no measuring loop of its own (mpv, the bridge; measured at 1.0x). The rule
// is the same for all: a cut or a seek starts the measuring again and keeps the seen cadences, a pause changes nothing (no picture comes), a new file
// resets, and only a plan that holds one rate for every seen cadence is taken; else the host's choice at its container's rate stands.
struct SourcePace {
    StepTracker steps; double cad = 0;   // cad: PairOf's last
    double spanMs = 0, planMs = 0;   // the newest picture's distance; the plan's source step when Auto last took the cadences
    size_t taken = 1;                // the seen cadences it was asked with (0 and 1 are one state, as SourceMoved)
    double tagMs = 0;                // the container's own step
    void Reset() { *this = {}; }
    // every picture before it is submitted (pts 100 ns; tagFps: the container's rate; speed: the playback speed a player's times are divided by).
    // The same picture again (the core was busy) is no new one
    void Feed(long long pts, bool disc, double tagFps, double speed = 1.0)
    {
        tagMs = tagFps > 0 ? 1000.0 / tagFps : 0;
        if (disc) steps.Reset(); else if (pts == steps.last) return;
        spanMs = steps.last == LLONG_MIN ? 0 : double(pts - steps.last) / 1e4 * speed;
        if (steps.Add(pts, disc, speed) == StepTracker::First && tagFps > 0) steps.SnapBase(1000.0 / tagFps);
    }
    bool OffTag() const { return steps.seen.size() == 1 && tagMs > 0 && !StepTracker::Same(steps.seen[0], tagMs); }   // one cadence, and not the container's
    size_t Seen() const { return OffTag() ? 0 : std::max<size_t>(steps.seen.size(), 1); }
    bool Moved() const { return Seen() != taken; }   // a new cadence is sustained: the host asks Auto again, then Take()
    void Take() { taken = Seen(); planMs = steps.Plan(1.0); }
    template <class S, class D> auto Decide(const S& src, D&& decide) const
    {
        if (Seen() > 1) {
            S all = src; all.nCad = SeenFps(steps.seen.data(), steps.seen.size(), 1.0, all.cad, std::size(all.cad)); all.fps = 1000.0 / steps.Plan(1.0);
            if (auto c = decide(all); PlanOf(c)) return c;
        }
        S own = src; own.fps = RateOf(src.fps);
        return decide(own);
    }
    double RateOf(double tagFps) const { return OffTag() ? 1000.0 / steps.seen[0] : tagFps; }   // what one cadence is planned at
    int Next(uint32_t plan, uint32_t graph) { return PairOf(cad, steps, spanMs, 1.0, plan, planMs, graph).k; }   // the pair ending at the newest picture
    // until a second cadence is sustained (3 windows): a pair at another distance than the running plan's gets the count that keeps the plan's on-screen
    // rate, where one does. fps, k: what runs was planned at; room: the most a pair may get. A host asks only where the count is Auto's
    static constexpr double kHeldMs = 1.0;   // a container's 1 ms stamps
    int Held(double fps, int k, int room) const
    {
        if (fps <= 0 || k < 2 || spanMs <= 0 || StepTracker::Same(spanMs, 1000.0 / fps)) return k;
        const double each = 1000.0 / (fps * k);
        const int j = int(std::lround(spanMs / each));
        return j >= 1 && j <= room && std::fabs(spanMs - j * each) <= kHeldMs ? j : k;
    }
    // what a player is told once per stream: the count at its container's rate (graph: what runs, plan: PlanSettings')
    uint32_t Nominal(double tagFps, uint32_t plan, uint32_t graph) const { const int k = tagFps > 0 ? PairMult(plan, planMs, 1000.0 / tagFps, graph) : 0; return k ? uint32_t(k) : PlanMult(graph, plan); }
};

}  // namespace pm
