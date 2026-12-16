// The tree's one reading of the monotonic clock (QPC on Windows), the unit in the name. Pure, no system header: the lowest part (base/),
// which every part may include. Waits and deadlines stay on std::chrono's own time points; VLC's C files read VLC's mdate.
#pragma once
#include <chrono>
#include <cstdint>

namespace pm {

inline std::chrono::nanoseconds MonoNow() { return std::chrono::steady_clock::now().time_since_epoch(); }
inline int64_t Mono100ns() { return MonoNow().count() / 100; }
inline double MonoMs() { return std::chrono::duration<double, std::milli>(MonoNow()).count(); }
inline double MonoS() { return std::chrono::duration<double>(MonoNow()).count(); }

}  // namespace pm
