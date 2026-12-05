// PushMPC filter: FG admission helpers (CPushMpcFilter::AdmissionTick), header-only so filter\tools\auto_test.cpp can
// test them without the filter.
//
// Round 6 (F5, the 9bf476f retest, run 20261129-201916): on a live clip with flashes the admission stepped 8x down to the
// 2X midpoints 0.2 s after pushcore held a flash pair whole, although the full groups measured 22.9 ms against a 30.7 ms
// budget. The GPU timings around it stayed flat (22-25 ms); each pair held whole was followed 8-16 ms later by one
// ~10-20 ms Deliver call into the renderer, after which every Deliver took one refresh and every generated frame
// counted as late (Deliver returned more than half an output interval after its time): 30 of 51 in that window, and
// the same in the next ones (every frame handed over in time, none dropped: the renderer one refresh behind, which
// lasts until a frame is dropped; at 15 s further stalls dropped three and ended it). The stall itself is fixed where it
// starts (round 6b: pushcore's hold compose no longer queues a GPU wait on the host's D3D11 context, HoldDefer.h).
// What stays here is bounded: while the measured cost (the full groups plus the route's work) fits the budget, the window
// with a whole-pair hold and the window after it are not evidence for a step down (a deliberate pass, the flash shown
// as drawn, is no group over the GPU budget); their late frames are counted apart (Auto's delivery check takes them out
// too; the filter's own stats lines and frame log still count every one). Nothing past those two windows is excused:
// a stall that lasts is a real fault, and the admission sees it. Masked holds (objects held on the armed route, often
// on every few pairs) never start it.
#pragma once
#include <cstdint>

namespace pm {

// One 250 ms admission window: generated frames presented, and late (dropped late, or Deliver returned more than half an
// output interval after the frame's time).
struct AdmWin { uint32_t pres, late; };
// The step-down rules (moved here unchanged from AdmissionTick, round 6, so a replay can test them): hist[0] is the
// newest of n (<= 4) windows. Two windows in a row more than a quarter late; while a step up is being probed, one; at
// full groups (level 0), more than 12 % late over the last four.
inline bool AdmissionBad(const AdmWin* hist, int n, int level, bool probing)
{
    auto lateFrac = [](const AdmWin& w) { return (w.pres + w.late) ? double(w.late) / double(w.pres + w.late) : 0.0; };
    bool bad = false;
    if (n >= 2) {
        const AdmWin& a = hist[0]; const AdmWin& b = hist[1];
        bad = a.pres + a.late >= 3 && b.pres + b.late >= 3 && lateFrac(a) > 0.25 && lateFrac(b) > 0.25;
    }
    if (!bad && probing && n >= 1) {
        const AdmWin& a = hist[0];
        bad = a.pres + a.late >= 3 && lateFrac(a) > 0.25;
    }
    if (!bad && n >= 4 && level == 0) {
        uint32_t p = 0, l = 0;
        for (int i = 0; i < 4; ++i) { p += hist[i].pres; l += hist[i].late; }
        bad = p + l >= 8 && double(l) > 0.12 * double(p + l);
    }
    return bad;
}

// A grace window (after activation, a handover, Run, a seek: the first GPU batches run cold) is left out of the history
// unless it is severe: at least 6 generated frames late and more than half of them (moved here from AdmissionTick, P71).
inline bool GraceSevere(uint64_t pres, uint64_t late) { return late >= 6 && late * 2 > pres + late; }
// P71: the grace windows a seek gets (armed at the first submit after the flush; Run gives the same two)
constexpr int kSeekGraceWindows = 2;

class HoldExcuse {
public:
    // One admission window. wholeHolds: PushCoreStats.holdFlashes now (pairs held whole, cumulative for the running
    // graph; < 0 = not reported). costFits: the measured full groups (with the route's work) fit the budget. true = this
    // window's late frames do not count for the admission: a whole-pair hold in it, or in the window before.
    bool Window(int64_t wholeHolds, bool costFits)
    {
        bool held = false;
        if (wholeHolds >= 0) {
            if (m_seen >= 0 && wholeHolds > m_seen) held = true;
            m_seen = wholeHolds;   // a smaller value: a new graph (its count starts again), the new baseline
        }
        const bool excused = costFits && (held || m_after);
        m_after = held;   // the window after the hold, at most; never further
        return excused;
    }
    void Reset() { m_seen = -1; m_after = false; }

private:
    int64_t m_seen = -1;
    bool m_after = false;
};

// Round 14 (F3-mixed delivery, W11 run 20261130-235759 and W10 run 20261130-205440): the admission stepped down to the 2X
// midpoints on the graph that ran before an Auto reload (in the reload's drain, or before it), and the level stayed on
// the graph the reload built: the new graph (Auto's new decision, with the route's measured cost in it) ran 2X midpoints
// until four clean windows and the hold time had passed, 1.4-1.6 s after 'settings reloaded' (the frame log: 21 ms steps,
// one generated frame per source frame, inside the judged stretch). The level is a verdict on the graph whose windows it
// read: a graph that a reload builds starts at full groups and its own windows decide, with the two grace windows every
// reload gives (a severe window still steps down at once; the step-down rules are unchanged). A live apply ('settings
// applied live') keeps the graph, and the level with it, unless it changed the multiplier (round 15a: the multiplier
// changes on the running graph; its pairs are then other pairs, as a new graph's); a flush and a rate change keep their
// own rules.
struct AdmNewGraph { int level; int grace; int histN; int good; };
inline AdmNewGraph AdmissionNewGraph(int /*levelOfTheOldGraph*/) { return { 0, 2, 0, 0 }; }

// P278 (P274 run B, P275 diagnosis): during a seamless swap the playing graph went to the 2X midpoints for ~1.5 s
// although its measured full groups (30.3 ms) stayed inside the budget (38.4 ms): its generated frames were delivered
// 2-4 ms late while the new graph was being created beside it (the idle quick graph's teardown, a new D3D12 device, the
// optical-flow session), and 33 of 248 over 1 s tripped the four-window 12 % rule by 1.3 points. That lateness is the
// overlap's creation work, not this graph's groups: while the swap is open, for at most kSwapExcuseMs from its start, a
// window whose measured cost fits the budget is left out unless it is severe (GraceSevere: a severe window still steps
// down at once). After that the normal rules apply. true = this window's late frames do not count.
constexpr double kSwapExcuseMs = 2000.0;   // 8 windows of 250 ms
inline bool SwapExcused(bool swapOpen, double msSinceSwapStart, bool costFits, uint64_t pres, uint64_t late)
{
    return swapOpen && msSinceSwapStart >= 0.0 && msSinceSwapStart <= kSwapExcuseMs && costFits && late > 0 && !GraceSevere(pres, late);
}

}  // namespace pm
