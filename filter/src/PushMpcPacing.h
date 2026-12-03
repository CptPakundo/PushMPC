// PushMPC filter: the deliverer's timing rules (CPushMpcFilter::DelivererLoop / CopierLoop), header-only so
// filter\tools\auto_test.cpp can test them without the filter (P71, from P68 compare.md #7).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>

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

// The source pair an output lies in, from the submitted source timestamps (a map pts -> anything): the span from the latest
// submitted pts <= pts to the next one (a real frame: its own interval to the next source frame). 0 = not known (a
// neighbour missing, not increasing, longer than 1 s): the caller uses the median step. Timestamps in 100 ns of stream
// time, as the deliverer's clock (the splitter divides them by the playback rate).
template <class Map>
inline int64_t PairSpan100ns(const Map& submitted, int64_t pts)
{
    const auto next = submitted.upper_bound(pts);
    if (next == submitted.end() || next == submitted.begin()) return 0;
    const int64_t span = int64_t(next->first) - int64_t(std::prev(next)->first);
    return span > 0 && span <= 10000000 ? span : 0;
}
// The deliverer's late rules (P71: `step` is the pair's own span, the median source step only when it is not known; before
// P71 always the median, so on VFR content a long pair's frames were judged against the short median and dropped).
// A generated frame: later than half an output interval of its pair. A real frame: later than its source interval.
inline bool LateGenerated(int64_t late, int64_t step, uint32_t mult) { return late > step / int64_t(std::max<uint32_t>(1, mult)) / 2; }
inline bool LateReal(int64_t late, int64_t step) { return late > step; }

} // namespace pm
