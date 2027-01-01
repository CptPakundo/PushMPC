/* logic/measure/pacing.h - the one pacing record of a picture, the same on every route (design notes MEAS1 2.2): when it was due, asked for,
 * ready, handed over and shown, in 100 ns on one clock, the machine's monotonic clock (QPC, mdate, steady_clock). 0 = not known: what a
 * route cannot measure stays 0, never a guess. Pure code, readable from C (VLC's plug-in): the caller reads the clock. Nothing decides from the
 * record yet (the late rules at the end do, for the DirectShow deliverer and its FG admission): slack as capacity waits for the known-load check (MEAS1 9) and the on-screen reference. Contract: tests/contract/pacing.cpp. */
#ifndef PM_PACING_H
#define PM_PACING_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct pm_pacing {
    int64_t due;       /* when the player wants it on the screen */
    int64_t asked;     /* when the player asked for it */
    int64_t ready;     /* when its picture was finished */
    int64_t handoff;   /* when the route gave it to the player */
    int64_t shown;     /* when it was on the screen: only what the player or the display reports */
} pm_pacing;

/* a - b in ms, NaN when either is not known */
static inline double pm_pacing_ms(int64_t a, int64_t b) { return a && b ? (double)(a - b) / 1e4 : (double)NAN; }
static inline double pm_pacing_late(pm_pacing p) { return pm_pacing_ms(p.handoff, p.due); }    /* > 0: handed over after it was due */
static inline double pm_pacing_slack(pm_pacing p) { return pm_pacing_ms(p.due, p.ready); }     /* the slack check: < 0 = finished only after it was due */
static inline double pm_pacing_wait(pm_pacing p) { return pm_pacing_ms(p.ready, p.asked); }    /* > 0: the player had to wait for it */

/* one stream's records, counted; since = the last time the player's clock started again (a resume): what is older has no place on it */
typedef struct pm_pacing_run {
    int64_t since;
    unsigned long long pictures, due, late, judged, unready, asked, waited, shown;   /* judged: slack known; unready: slack < 0 */
    double worst_ms, wait_ms;
} pm_pacing_run;

/* the one call of a route, at the hand-off: the record as it counts */
static inline pm_pacing pm_pacing_note(pm_pacing_run *r, pm_pacing p)
{
    if (p.asked < r->since) p.asked = 0;
    if (p.ready < r->since) p.ready = 0;
    r->pictures++;
    if (p.due) r->due++;
    if (p.due && p.handoff > p.due) { r->late++; r->worst_ms = fmax(r->worst_ms, pm_pacing_late(p)); }
    if (p.due && p.ready) { r->judged++; if (p.ready > p.due) r->unready++; }
    if (p.asked) r->asked++;
    if (p.asked && p.ready > p.asked) { r->waited++; r->wait_ms += pm_pacing_wait(p); }
    if (p.shown) r->shown++;
    return p;
}

/* the run as one log line */
static inline void pm_pacing_text(const pm_pacing_run *r, char *b, size_t n)
{
    char due[120] = "due time not known", asked[80] = "request time not known";
    if (r->due) snprintf(due, sizeof(due), "late %llu of %llu (worst %.1f ms), finished after the due time %llu of %llu", r->late, r->due, r->worst_ms, r->unready, r->judged);
    if (r->asked) snprintf(asked, sizeof(asked), "the player waited for %llu of %llu (%.2f ms on average)", r->waited, r->asked, r->waited ? r->wait_ms / (double)r->waited : 0.0);
    snprintf(b, n, "pacing: %llu pictures handed over; %s; %s; time on screen known for %llu", r->pictures, due, asked, r->shown);
}

#ifdef __cplusplus
#include <algorithm>
#include <string>
namespace pm {
inline std::string PacingText(const pm_pacing_run& r) { char b[320]; pm_pacing_text(&r, b, sizeof(b)); return b; }
namespace measure {
// The deliverer's late rules (P71: `step` is the pair's own span, the median source step only when it is not known; before
// P71 always the median, so on VFR content a long pair's frames were judged against the short median and dropped).
// A generated frame: later than half an output interval of its pair. A real frame: later than its source interval.
inline bool LateGenerated(int64_t late, int64_t step, uint32_t mult) { return late > step / int64_t(std::max<uint32_t>(1, mult)) / 2; }
inline bool LateReal(int64_t late, int64_t step) { return late > step; }
// P368/P370: a delivered generated frame for the FG admission. lateAtStart = stream time at the Deliver call's start - sample
// start, lateAfter = the same after the call returned (the old stamp), refresh = one refresh of the window's display (all 100 ns).
// Late at hand-over -> counted. On time after the call -> not counted. On time at the start but held by the renderer:
// a hold up to 1.5 refreshes (MPC-VR's Present(1,0) waiting for one vblank) is NOT counted; a longer stall IS counted.
// refresh <= 0 (display not read yet): the old rule. Never counts a frame the old rule does not.
inline bool AdmissionLateGenerated(int64_t lateAtStart, int64_t lateAfter, int64_t step, uint32_t mult, int64_t refresh)
{
    if (!LateGenerated(lateAfter, step, mult)) return false;
    if (refresh <= 0) return true;
    if (LateGenerated(lateAtStart, step, mult)) return true;
    return lateAfter - lateAtStart > refresh + refresh / 2;
}
}
}
#endif
#endif
