// logic/auto/step/given.h: when what a film gave up comes back, one rule for every player. By itself while the film plays, as soon as there is time to spare (the user, 12-30), and where the
// film breaks anyway (Breaks): a seek, a pause, a change of speed; the next film and the user's own change start everything over. What failed again after it came back is barred for a
// while (Bar), a count longer each time, so it does not go up and down. NextCount is the next lower count of made pictures. No clock, lock, log or thread
#pragma once
#include <algorithm>
#include <cstdint>
#include <utility>
#include "params.h"

namespace pm::step {

// The film's breaks, counted. Whoever sees one posts it; a reader keeps the counts it has acted on and compares, so nobody clears a break another reader
// still needs, and one that could not be acted on (a busy lock, a graph on its way) is still there at the next look
enum class Broke : uint8_t { Stand, Speed, Anew };   // a seek or a resume; the playing speed; the next film or the user's own change
struct Breaks {
    uint32_t any = 0; uint16_t speed = 0, anew = 0;   // any: every kind
    bool operator==(const Breaks&) const = default;
};
inline Breaks BreaksOf(uint64_t word) { return { uint32_t(word), uint16_t(word >> 32), uint16_t(word >> 48) }; }
template <class AtomicU64> inline void PostBreak(AtomicU64& word, Broke what)
{
    uint64_t was = word.load();
    for (;;) {
        Breaks b = BreaksOf(was); ++b.any; b.speed += what == Broke::Speed; b.anew += what == Broke::Anew;
        if (word.compare_exchange_weak(was, uint64_t(b.any) | uint64_t(b.speed) << 32 | uint64_t(b.anew) << 48)) return;
    }
}

// What came back and was given up again within watchMs stays away for firstMs, twice as long after each further try that failed, mostMs at the most; one that held starts that over. A picture step's
// wait is always the same, a count's grows (CountBar). Where the film breaks nobody sees the change: there only a try that failed at once counts (upgradeWatchMs), for failedUpgradeBarMs at the
// most. Milliseconds of the host's clock
struct Bar {
    double watchMs = kParams.upgradeWatchMs, firstMs = kParams.failedUpgradeBarMs, mostMs = kParams.failedUpgradeBarMs;
    double backMs = -1, untilMs = 0, breakMs = 0, waitMs = 0, goneMs = 0;   // when it last came back (-1: never); barred until, and until at a break; how long that was; when it was last given up
    bool failed = false, ran = false, stall = false;   // this try has failed; the film has been on time with it; it had been when it was given up
    void Came(double now) { backMs = now; failed = ran = stall = false; }
    void Gone(double now)
    {
        stall = stall || ran; ran = false; goneMs = now;
        if (backMs < 0) return;
        if (now - backMs >= watchMs) { if (!failed) waitMs = 0; return; }
        if (!std::exchange(failed, true)) waitMs = waitMs > 0 ? std::min(mostMs, 2 * waitMs) : firstMs;
        untilMs = now + waitMs;
        if (now - backMs < kParams.upgradeWatchMs) breakMs = now + std::min(waitMs, kParams.failedUpgradeBarMs);
    }
    bool Holds(double now) const { return now < untilMs; }
    bool HoldsAtBreak(double now) const { return now < breakMs; }
    void Ran(double onTimeMs) { ran = ran || onTimeMs >= kParams.countSpareMs; }                               // the film plays with it, on time for so long now
    bool Open(double now, double onTimeMs) const { return onTimeMs >= kParams.countSpareMs && !Holds(now); }   // it may come back while the film plays, if there is room for it
    // the film had been on time with it: a stall may be all that was, or a load nobody here can measure. One try for that; what fails then had not been on time
    bool Stalled(double now) const { return stall && now - goneMs >= kParams.countWaitMs; }
};
inline Bar CountBar() { return { kParams.countWaitMostMs, kParams.countWaitMs, kParams.countWaitMostMs }; }

// The most made pictures a film still takes, 0: none were given up (the ladder's half and Auto's own lower plan; a host without the windows, film.h)
struct FilmCount {
    int most = 0; Bar bar = CountBar();
    void Give(int k, double now) { if (k >= 1 && (!most || k < most)) { most = k; bar.Gone(now); } }
    bool Back(double now, bool anew)
    {
        if (anew) bar = CountBar();
        if (!most || bar.HoldsAtBreak(now)) return false;
        most = 0; bar.Came(now); return true;
    }
    void Lift(int k, double now) { most = k; bar.Came(now); }   // while the film plays: so many from here, 0: all
};

// The counts a film has run at, where Auto itself moves them (MPC): most, the highest that has held; one that did not is taken back out. A return to one of them is watched here:
// neither the ladder's bar hears of it (it lifted no cap) nor the watch of an upgrade (it is none). While the bar holds, a break does not free the count
struct CountHad {
    int most = 0; Bar bar = CountBar(); bool low = false;   // low: the ladder holds a lower count or none
    bool Back(int from, int to) const { return to > from && to <= most; }
    void Moved(int from, int to, double now) { most = std::max({ most, from, to }); if (to < from) bar.Gone(now); }   // for whatever reason it went: what came back did not hold
    void Failed(int before) { most = before; }
    void Returned(double now) { bar.Came(now); }                        // Auto went back up to one
    void Ladder(bool gaveUp, double now) { if (gaveUp && !low) bar.Gone(now); low = gaveUp; }   // once a tick
    int Spare(int k, double now, double onTimeMs) const { return k < most && !low && bar.Open(now, onTimeMs) ? most : 0; }   // count.h Since.spare: the film runs at k, on time for so long
};

// The next lower count below k: the highest up to `top` that paces evenly on the screen; none does: two, then none made (1)
template <class Even> inline int NextCount(int k, int top, Even&& even)
{
    for (int t = std::min(k - 1, top); t > 1; --t) if (even(t)) return t;
    return k > 2 && top > 1 ? 2 : 1;
}

}  // namespace pm::step
