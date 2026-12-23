// logic/display/ask.h - when the display is asked again: the pure rule behind the one reader (platform/display/reader.h). Windows' own facts cost
// about 0.03 ms a look, so they are compared often; the driver's VRR question can take seconds under load, so it is asked only when this rule says so.
#pragma once
#include <cstdint>
#include "../auto/plan_types.h"   // pm::Display

namespace pm::display {

inline constexpr int64_t kLookEveryMs = 250;     // Windows' facts (median 0.03 ms, worst 0.5 ms: round DISP-SNAP); the watcher's own wait (hdr_watch.h)
inline constexpr int64_t kAskEveryMs = 1000;     // the driver: its "VRR running" flag and its program profile change without any signal known to us
inline constexpr int64_t kLightEveryMs = 5000;   // the reported brightness: some monitors change it with their own picture mode

// What was asked about. window and screen are the OS handles as numbers (screen 0 = the OS names none): two screens of one model in one mode differ
// only here.
struct Question {
    uint64_t window = 0, screen = 0;
    VrrMode vrr = VrrMode::Auto;
    bool nvidia = false;
    bool operator==(const Question&) const = default;
};
// When and about what. atMs is when the asking BEGAN: a change during a slow answer is newer than that answer.
struct Asked { int64_t atMs = -1; Question q; ::pm::Display seen; };   // seen: the OS's own facts at that moment, without the driver's
inline int64_t AgeMs(const Asked& a, int64_t nowMs) { return a.atMs < 0 ? -1 : nowMs - a.atMs; }

enum class Wake { None, First, Asked, Screen, Timer };   // Asked: another question (window, screen, setting); Screen: the screen itself changed
// now: the OS's facts read for q. No screen (one on its way out or in, a locked session) is no change: the last answer stands until there is one.
inline Wake WakeOf(const Asked& last, const Question& q, const ::pm::Display& now, int64_t nowMs)
{
    if (last.atMs < 0) return Wake::First;
    if (!q.screen) return Wake::None;
    if (!(q == last.q)) return Wake::Asked;
    if (!(now == last.seen)) return Wake::Screen;
    return AgeMs(last, nowMs) >= kAskEveryMs ? Wake::Timer : Wake::None;
}
// An answer still describes what it was asked about (its age alone does not make it wrong)
inline bool Current(Wake w) { return w == Wake::None || w == Wake::Timer; }

}  // namespace pm::display
