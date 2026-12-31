// Is this process the one the user sees? Android goes on running a program behind another one and says so in the process's own number: 0 for the one in front and what belongs to it, more
// for all others (Documentation/filesystems/proc, oom_score_adj; Android sets it). Elsewhere a program may well be used behind another window: true
#pragma once
#include <filesystem>
#include <fstream>

namespace pm::platform {
inline bool InFrontBy(const std::filesystem::path& number) { int n = 0; std::ifstream(number) >> n; return n <= 0; }   // one that cannot be read: nobody says it is behind
inline bool InFront()
{
#ifdef __ANDROID__
    return InFrontBy("/proc/self/oom_score_adj");
#else
    return true;
#endif
}
}  // namespace pm::platform
