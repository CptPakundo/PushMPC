// logic/auto/step/given.h: when what a film gave up comes back, one rule for every player. It comes back where the film breaks anyway (Breaks): a seek,
// a pause, a change of speed; the next film and the user's own change start everything over. What failed again soon after it came back is barred for a
// while (Bar). NextCount is the next lower count of made pictures. No clock, lock, log or thread
#pragma once
#include <algorithm>
#include <cstdint>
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

// What came back and was given up again within upgradeWatchMs stays away for failedUpgradeBarMs. Milliseconds of the host's clock
struct Bar {
    double backMs = -1, untilMs = 0;   // when it last came back (-1: never); barred until
    void Came(double now) { backMs = now; }
    void Gone(double now) { if (backMs >= 0 && now - backMs < kParams.upgradeWatchMs) untilMs = now + kParams.failedUpgradeBarMs; }
    bool Holds(double now) const { return now < untilMs; }
};

// The most made pictures a film still takes, 0: none were given up (the ladder's half and Auto's own lower plan; a host without the windows, film.h)
struct FilmCount {
    int most = 0; Bar bar;
    void Give(int k, double now) { if (k >= 1 && (!most || k < most)) { most = k; bar.Gone(now); } }
    bool Back(double now, bool anew)
    {
        if (anew) bar = {};
        if (!most || bar.Holds(now)) return false;
        most = 0; bar.Came(now); return true;
    }
};

// The counts a film has run at, where Auto itself moves them at a break (MPC): most, the highest that has held; one that did not is taken back out. A return to one of them is watched here:
// neither the ladder's bar hears of it (it lifted no cap) nor the watch of an upgrade (it is none). While the bar holds, a break does not free the count
struct CountHad {
    int most = 0; Bar bar;
    bool Back(int from, int to) const { return to > from && to <= most; }
    void Ran(int k) { most = std::max(most, k); }
    void Failed(int before) { most = before; }
    void Returned(double now) { bar.Came(now); }                        // Auto went back up to one
    void Ladder(bool gaveUp, double now) { if (gaveUp) bar.Gone(now); }   // once a tick: the ladder holds a lower count or none
};

// The next lower count below k: the highest up to `top` that paces evenly on the screen; none does: two, then none made (1)
template <class Even> inline int NextCount(int k, int top, Even&& even)
{
    for (int t = std::min(k - 1, top); t > 1; --t) if (even(t)) return t;
    return k > 2 && top > 1 ? 2 : 1;
}

}  // namespace pm::step
