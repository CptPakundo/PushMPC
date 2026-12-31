// When something on or about a screen has settled. Debounce: one decision after the last event of a burst. Settled: what plays and the screen its
// window is on, decided on once both have stood still: a seek rebuilds the engines of mpv and VapourSynth, a window is dragged across a screen.
// The player's one screen host has it (platform/display/hdr_host.h) and tells whoever switches a screen for a film (logic/hdr/tier_host.h, logic/vrr/film.h). Pure: time comes in (ms, monotonic).
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "identity.h"

namespace pm::display {

enum class WatchEvent : unsigned { MonitorArrival = 1, MonitorRemoval = 2, DisplayChange = 4, PollChange = 8 };
inline constexpr int64_t kDebounceMs = 1500;   // an EDID swap fires several events and blanks the display ~1-2 s

// One decision 1.5 s after the last event of a burst.
struct Debounce {
    int64_t lastMs = -1;
    unsigned mask = 0;      // the event kinds of the pending burst
    int events = 0;         // events in the pending burst
    void Event(WatchEvent e, int64_t nowMs) { lastMs = nowMs; mask |= unsigned(e); ++events; }
    bool Pending() const { return lastMs >= 0; }
    // true once when the burst has been quiet for kDebounceMs; then the burst is cleared (mask/events stay readable
    // through the out-parameters)
    bool Due(int64_t nowMs, unsigned* firedMask = nullptr, int* firedEvents = nullptr)
    {
        if (lastMs < 0 || nowMs - lastMs < kDebounceMs) return false;
        if (firedMask) *firedMask = mask;
        if (firedEvents) *firedEvents = events;
        lastMs = -1; mask = 0; events = 0;
        return true;
    }
    // ms until Due can fire (for the wait timeout); -1 = nothing pending
    int64_t WaitMs(int64_t nowMs) const { return lastMs < 0 ? -1 : (std::max)(int64_t(0), lastMs + kDebounceMs - nowMs); }
};

// a screen a window is on, as both sides name it; cloned: another screen shows the same picture
struct Where { std::string session, attachment; bool cloned = false; bool operator==(const Where&) const = default; };
// Film: what the caller knows a film by, its empty value = nothing plays
template <class Film>
class Settled {
public:
    void Screens(std::vector<DisplayFacts> now) { m_screens = std::move(now); }
    // true = both have settled: decide now. window: none or off every screen (minimised) = it stays with the screen it was on
    bool See(Film now, const std::optional<Rect>& window, int64_t ms)
    {
        Where at = m_seenOn;
        if (const auto i = ScreenOf(window, m_screens)) { const DisplayFacts& f = m_screens[*i]; at = { f.session, f.attachment, !f.mirrorGroup.empty() }; }
        if (now != m_seen || at != m_seenOn) Again(ms);
        m_seen = std::move(now); m_seenOn = std::move(at);
        if (!m_wait.Due(ms)) return false;
        film = m_seen; on = m_seenOn;
        return true;
    }
    void Again(int64_t ms) { m_wait.Event(WatchEvent::PollChange, ms); }   // something else has changed: decided again once it has settled
    Film film{}; Where on;   // as last decided on (no names = no screen yet)
private:
    Debounce m_wait;
    Film m_seen{}; Where m_seenOn;   // as last seen
    std::vector<DisplayFacts> m_screens;
};

}  // namespace pm::display
