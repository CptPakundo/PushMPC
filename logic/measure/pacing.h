// logic/measure/pacing.h - the one pacing record of a shown frame, the same on every route (design notes MEAS1 2.2): when it was due,
// when its picture was ready and when it was handed to the presenter, on one clock (the route's stream time, 100 ns). Pure code: no OS,
// no GPU, no I/O. Nothing decides from it yet: slack as capacity waits for the synthetic-load check (MEAS1 9) and the on-screen reference.
#pragma once
#include <cstdint>

namespace pm::measure {

struct PacingRecord {
    int64_t due = 0, ready = 0, handoff = 0;
    int64_t Lateness() const { return handoff - due; }   // > 0: late at the hand-off
    int64_t Slack() const { return due - ready; }        // how early the picture was ready; < 0: ready only after it was due
};

}  // namespace pm::measure
