// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glturn: whose turn it is to take the OpenGL context; see pm_glturn.h.
#include "pm_glturn.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace {
constexpr mtime_t kLong = CLOCK_FREQ / 50;     // a window that waited so long lost a step of its movement to a drawing
constexpr mtime_t kStep = CLOCK_FREQ / 15;     // after that, so long from one taking of the context to the next it still moves: two steps of VLC's window, which makes 30 a second (its Windows.m)
constexpr mtime_t kRest = CLOCK_FREQ / 2;      // and it has come to rest when it has not asked for so long: before its first step into full screen VLC fades for 0.3 s, which asks for nothing
constexpr mtime_t kMost = CLOCK_FREQ / 4;      // the film waits no longer
}

struct pm_glturn {
    std::mutex lock; std::condition_variable gave;   // the lock is held for a few lines only, and none is taken under it
    int asks = 0;                                    // of the window's thread, one in the other
    mtime_t since = 0, until = 0, last = 0;          // since when it asks; so long the context is left to it, though it does not ask; when it gave it back last
    bool waited = false, never = false;              // it had to wait; the film has waited for this asking as long as it may
    bool slow = false;                               // it had to wait since it began to move
};

pm_glturn *PM_GlTurn(void) { return new pm_glturn; }
void PM_GlTurnEnd(pm_glturn *t) { delete t; }

void PM_GlTurnAsk(pm_glturn *t)
{
    if (!t) return;
    const std::lock_guard hold(t->lock);
    if (t->asks++ > 0) return;
    t->since = mdate(); t->never = false;
    t->slow = t->slow && t->since - t->last < kRest;
}

mtime_t PM_GlTurnTook(pm_glturn *t)
{
    if (!t) return 0;
    const std::lock_guard hold(t->lock);
    const mtime_t waited = t->asks == 1 ? mdate() - t->since : 0;
    if (waited >= kLong) t->waited = t->slow = true;
    return waited;
}

void PM_GlTurnGave(pm_glturn *t)
{
    if (!t) return;
    const std::lock_guard hold(t->lock);
    if (--t->asks > 0) return;
    const mtime_t now = t->last = mdate();
    if (t->waited || now < t->until) t->until = now + kStep;
    t->waited = false;
    t->gave.notify_all();
}

bool PM_GlTurnMoves(pm_glturn *t)
{
    const std::lock_guard hold(t->lock);
    return t->slow && (t->asks > 0 || mdate() - t->last < kRest);
}

void PM_GlTurnLet(pm_glturn *t)
{
    std::unique_lock hold(t->lock);
    const mtime_t end = mdate() + kMost;
    for (mtime_t now; now = mdate(), (t->asks > 0 && !t->never) || now < t->until;) {
        if (now >= end) { t->never = true; t->until = 0; return; }
        t->gave.wait_for(hold, std::chrono::microseconds((t->asks > 0 ? end : std::min(end, t->until)) - now));
    }
}
