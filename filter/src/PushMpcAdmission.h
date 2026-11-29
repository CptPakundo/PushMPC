// PushMPC filter: FG admission helpers (CPushMpcFilter::AdmissionTick), header-only so filter\tools\auto_test.cpp can
// test them without the filter.
//
// Round 6 (F5, the 9bf476f retest, run 20261129-201916): on a live clip with flashes the admission stepped 8x down to the
// 2X midpoints 0.2 s after pushcore held a flash pair whole, although the full groups measured 22.9 ms against a 30.7 ms
// budget. The GPU timings around it stayed flat (22-25 ms); each pair held whole was followed 8-16 ms later by one
// ~10-20 ms Deliver call into the renderer, after which every Deliver took one refresh and every generated frame
// counted as late (Deliver returned more than half an output interval after its time): 30 of 51 in that window, and
// the same in the next ones (every frame handed over in time, none dropped: the renderer one refresh behind, which
// lasts until a frame is dropped; at 15 s further stalls dropped three and ended it). The pair held whole is a
// deliberate pass (the flash shown as drawn), not a group that missed the GPU budget, and fewer generated frames do not
// end that state. So, while the measured cost (the full groups plus the route's work) fits the budget, the window with
// a whole-pair hold, the window after it (the stall's own drops) and the windows after those whose late frames were
// all handed over in time (none dropped: the renderer still one refresh behind since the hold) are not evidence for a
// step down; their late frames are counted apart (Auto's delivery check takes them out too). A window with a drop, a
// clean window, or a measured cost that does not fit ends it; masked holds (objects held on the armed route, often on
// every few pairs) never start it.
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

class HoldExcuse {
public:
    // One admission window. wholeHolds: PushCoreStats.holdFlashes now (pairs held whole, cumulative for the running
    // graph; < 0 = not reported). costFits: the measured full groups (with the route's work) fit the budget. late /
    // dropped: this window's late generated frames and, of them, those dropped (not handed over in time). true = this
    // window's late frames do not count for the admission.
    bool Window(int64_t wholeHolds, bool costFits, uint64_t late, uint64_t dropped)
    {
        bool held = false;
        if (wholeHolds >= 0) {
            if (m_seen >= 0 && wholeHolds > m_seen) held = true;
            m_seen = wholeHolds;   // a smaller value: a new graph (its count starts again), the new baseline
        }
        bool excused = false;
        if (held) { excused = true; m_after = true; m_behind = true; }
        else if (m_after) { excused = true; m_after = false; }                      // the stall's own drops
        else if (m_behind && late > 0 && dropped == 0) excused = true;               // still one refresh behind
        else m_behind = false;                                                       // a drop or a clean window ends it
        if (!costFits) { m_after = false; m_behind = false; return false; }          // over the budget: counts as before
        return excused;
    }
    void Reset() { m_seen = -1; m_after = m_behind = false; }

private:
    int64_t m_seen = -1;
    bool m_after = false, m_behind = false;
};

}  // namespace pm
