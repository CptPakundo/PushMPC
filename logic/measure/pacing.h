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
#include <utility>
namespace pm {
inline std::string PacingText(const pm_pacing_run& r) { char b[320]; pm_pacing_text(&r, b, sizeof(b)); return b; }
namespace measure {
// The deliverer's late rules (P71: `step` is the pair's own span, the median source step only when it is not known; before
// P71 always the median, so on VFR content a long pair's frames were judged against the short median and dropped).
// A generated frame: later than half an output interval of its pair. A real frame: later than its source interval.
inline bool LateGenerated(int64_t late, int64_t step, uint32_t mult) { return late > step / int64_t(std::max<uint32_t>(1, mult)) / 2; }
inline bool LateReal(int64_t late, int64_t step) { return late > step; }
// A film behind its clock (100 ns units; real: a clock that always runs). The film's time is the clock's, less what it is behind (Behind); Skip is asked once per source picture as it comes.
//   Behind a hole (the source gave nothing for as long as the film is late now) the sound goes on with the packet that comes, and its renderer, which is the graph's clock, makes up for the hole
// in one of two ways: its clock stood meanwhile, and nothing is late; or it ran on, is set back now, and stands for as long as the sound is behind it (Windows' DirectSound renderer, measured: from
// 4 to 37 ms behind the packet on; MPC Audio Renderer, by its source). So the film plays on from the picture that came, in real time as the sound does: what the clock stands is taken off what the
// film is behind, and it is on the clock when that runs again. A clock that runs on has no such sound, or one that had no hole: then the film goes to the clock.
//   Late for any other reason, pictures are skipped while that brings the film back: where the source has what comes next ready, within moments. Where pictures come no faster than they play,
// skipping would take every picture to come, so the film goes on behind the clock, by as much as it is late and the lead its pictures need to be made in time, and makes that up where it has more
class CatchUp {
public:
    static constexpr int64_t kLook = 10000000, kBack = 20000000;   // how long it skips before it judges: a decoder on a full PC may starve for moments, and is fast again; the longest it may take to come back that way
    static constexpr int64_t kHole = 2500000, kWatch = 5000000;   // a source that gave nothing for so long stood; so long the clock has to show that it stands for the sound
    static constexpr int64_t kStands = 300000;                    // ... which is more than any sound renderer's clock jumps (Windows' gives the same time for up to 20 ms)
    static constexpr int kLead = 3, kEase = 20;                   // the lead, in source pictures: a pair needs its second one, and a route works on one more; the film plays 1/20 faster while it makes up
    int64_t Behind(int64_t clock, int64_t real)
    {
        if (!m_by) return 0;
        if (!std::exchange(m_runs, true)) { m_clock = clock; m_real = real; }
        return std::max<int64_t>(0, m_by - std::max<int64_t>(0, m_even + Stood(clock, real)));
    }
    void Pauses(int64_t clock, int64_t real) { m_by = Behind(clock, real); m_runs = false; }   // the graph's clock has no time of a pause
    // waited: so long the source gave nothing before this picture. true: it is not shown
    bool Skip(int64_t clock, int64_t real, int64_t waited, int64_t pts, int64_t step)
    {
        const bool stands = Settle(clock, real); int64_t late = clock - m_by - pts;
        if (m_now == Now::Watches && !stands && real - m_since >= kWatch) { m_now = Now::Clock; late += std::exchange(m_by, 0); }
        if (m_now == Now::Sound) { const int64_t ease = std::min(m_lead, step / kEase); m_lead -= ease; m_by -= std::min(m_by, ease); late = clock - m_by - pts; if (!m_by) m_now = Now::Clock; }
        if (!LateReal(late, step)) {
            m_skips = false;
            if (m_now == Now::Clock && late < -(kLead + 1) * step) m_by -= std::min(m_by, step / kEase);
            return false;
        }
        if (waited >= kHole && waited + step >= late) return Falls(late, step, Now::Watches, real);
        if (!std::exchange(m_skips, true)) { m_since = real; m_stood = 0; m_lateThen = late; }
        else if (stands && m_now == Now::Clock) return Falls(late, step, Now::Sound, real);   // what goes by the sound already is late by a hitch
        const int64_t passed = real - m_since, gained = m_lateThen - late;
        if (passed < kLook || (gained > 0 && double(late) * double(passed) <= double(gained) * double(kBack))) return true;
        return Falls(late, step, Now::Clock, real);
    }
    bool ForSound() const { return m_now != Now::Clock; }   // it is behind because its sound is, or may be
private:
    enum class Now { Clock, Watches, Sound };   // what it goes by: the clock; a hole's first moments, until the clock has shown what it does; the sound, to which the clock comes back
    int64_t Stood(int64_t clock, int64_t real) const { return (real - m_real) - (clock - m_clock); }
    bool Falls(int64_t late, int64_t step, Now to, int64_t real) { m_skips = false; m_by += late + kLead * step; m_lead = kLead * step; m_even = 0; if (to == Now::Watches) { m_since = real; m_stood = 0; } m_now = to; return false; }
    // up to now: what the clock stood is taken off. true: it has stood since the film fell behind (m_since)
    bool Settle(int64_t clock, int64_t real)
    {
        const int64_t by = Behind(clock, real), stood = m_runs ? Stood(clock, real) : 0, ran = m_runs ? clock - m_clock : 0;
        m_even = std::clamp<int64_t>(m_even + stood, -kStands, 0); m_by = by; m_clock = clock; m_real = real; m_runs = true; m_stood += stood; m_ran = stood > ran ? 0 : m_ran + ran;
        if (m_now == Now::Watches && m_stood >= kStands) m_now = Now::Sound;
        if (m_now == Now::Sound && m_ran >= kStands) m_by = std::min(m_by, m_lead);   // the clock runs again, and the sound is there
        return m_stood >= kStands;
    }
    Now m_now = Now::Clock; bool m_skips = false, m_runs = false;
    int64_t m_by = 0, m_lead = 0, m_clock = 0, m_real = 0, m_even = 0;   // what it was behind at that time; how much of that is its lead; a coarse clock catches up in steps: what it ran more than the time that passed
    int64_t m_since = 0, m_lateThen = 0, m_stood = 0, m_ran = 0;      // since when it skips or watches, and how late it was; how long the clock stood since; how long it has run without standing
};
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
