// A file step that fails only because another program (a virus scanner, a sync program) has the file open for a moment: done again within kHeldMost. On Windows alone: elsewhere no reader
// stands in the way of a rename, and what fails there fails for good
#pragma once
#include <algorithm>
#include <chrono>
#include <thread>
#include "clock.h"

namespace pm {

inline constexpr auto kHeldStep = std::chrono::milliseconds(100), kHeldMost = std::chrono::milliseconds(2000);
// once() = it is done; false = it could not be done all that time (most: where somebody waits for it)
template <class Once> bool Patiently(Once&& once, [[maybe_unused]] std::chrono::milliseconds most = kHeldMost)
{
#ifdef _WIN32
    for (const auto end = MonoNow() + most; !once(); std::this_thread::sleep_for(std::min(kHeldStep, most / 10))) if (MonoNow() >= end) return false;
    return true;
#else
    return once();
#endif
}

}  // namespace pm
