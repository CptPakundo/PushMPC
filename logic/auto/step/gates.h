// pm::step, the Auto tick's small gates (a08): a method that did not start, the route term Decide sees while the route's state dwells, the
// content class Decide sees until a change settled, Neural Rendering Auto's hold until the next scene cut. Facts in (read once by the host),
// one pure step each, what to log and store out. No clock, lock, log or thread. RouteDwell and NrCutHold came word for word from the
// filter's Auto header.
#pragma once
#include <cstdint>

namespace pm {

// P583 (E): the held-frame route's arm / disarm counts for Auto only once that state held kRouteDwellMs (the 12-06 logs: the
// gate flapped every 2-7 s and every arm re-ran the stateless Decide). Until then the measured-cost path's pacing applies.
constexpr double kRouteDwellMs = 10000.0;
struct RouteDwell {
    bool state = false; double sinceMs = -1;
    bool Settled(bool counted, double nowMs)
    {
        if (sinceMs < 0 || counted != state) { state = counted; sinceMs = nowMs; }
        return nowMs - sinceMs >= kRouteDwellMs;
    }
};
// W3c: Neural Rendering Auto's switch-off for measured hand-drawn animation lands at the next scene cut, not mid-shot. One
// Step per Auto tick, with the class Decide sees (after the settle gate). cuts: a scene-cut counter (the host's: the
// artifact meter's cut-closed shots + pushcore's cut guard count, which counts only with frame generation); the baseline is
// the count when the hold starts, and a counter that went down (a new core) re-bases. Without any cut signal (NR at 1x and no
// meter cut) the hold lasts until the next input change (settings / display / rate: a rebuild comes anyway) or a new file.
// W3c-2: the filter's Auto tick feeds it (PushMpcFilter.cpp AutoLoop: the cut count, the Step call, the apply-now clamp).
struct NrCutHold {
    int state = 0;            // Source::nrCut
    uint64_t baseCuts = 0;
    bool released = false;    // this Step released the hold at a cut (the host applies the plan at once)
    void NewFile() { *this = {}; }
    // nrAuto: the drop-down is Auto with an NR runtime; pickOff: NrAutoPick says off for the class Decide sees; nrRunning: the
    // running graph has NR on; inputChange: an input changed this tick (its rebuild carries the switch-off)
    int Step(bool nrAuto, bool pickOff, bool nrRunning, uint64_t cuts, bool inputChange) {
        released = false;
        if (!nrAuto || inputChange) { state = 0; return 0; }
        if (state == 2) return 2;
        if (state == 1) {
            if (!nrRunning) { state = 0; return 0; }        // W3c-3: NR stopped without an input change (e.g. a fallback): no hold
            if (!pickOff) { state = 0; return 0; }          // the class left hand-drawn before the cut: NR stays on, no flip
            if (cuts < baseCuts) baseCuts = cuts;            // the counter started again (a new core)
            if (cuts > baseCuts) { state = 2; released = true; }
            return state;
        }
        if (pickOff && nrRunning) { state = 1; baseCuts = cuts; }
        return state;
    }
};

}  // namespace pm
