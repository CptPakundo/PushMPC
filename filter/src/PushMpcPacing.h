// PushMPC filter: the deliverer's timing rules (CPushMpcFilter::DelivererLoop / CopierLoop), header-only so
// filter\tools\auto_test.cpp can test them without the filter (P71, from P68 compare.md #7).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pm {

// The Deliver lead. Stock MPC-VR's "adjust present time" sleeps until (the frame's time - half a refresh period, whole ms)
// before Present: delivering a little later than that makes it present at once, at the time the deliverer chose. hz = the
// exact refresh rate of the display that shows the player's window (Auto's QueryDisplay, read again every second, so a
// move to another display or a mode change follows). Before P71 it was the primary display's integer Hz, read once per
// process: wrong for a player on a secondary display, after a refresh change, and by 0.1 ms at 59.94 / 119.88 Hz.
constexpr int kLeadMarginUs = 400;
inline int LeadUsFor(double hz)
{
    if (!(hz > 1.0) || !std::isfinite(hz)) hz = 60.0;
    return std::max(0, int(500000.0 / hz) - kLeadMarginUs);
}

} // namespace pm
