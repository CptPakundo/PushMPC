// Process liveness (Windows): a process's creation time and whether a pid still names that process. Used by the HDR
// Gaming crash records (platform/os/crash_store.h); no HDR types.
#pragma once
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>

namespace pm::hdr {

// Creation time of a process (FILETIME ticks), 0 if unreadable.
inline uint64_t ProcessStartTime(HANDLE h)
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(h, &c, &e, &k, &u)) return 0;
    return (uint64_t(c.dwHighDateTime) << 32) | c.dwLowDateTime;
}
inline uint64_t OwnStartTime() { return ProcessStartTime(GetCurrentProcess()); }
// Liveness of a crash record's owner. A process that cannot be opened (gone, or access denied) counts as dead: the
// driver itself refuses a live owner's display, while "alive" on a guess would strand Gaming forever. start != 0 must
// equal the process's creation time (a reused pid is another process).
inline bool ProcessAliveFrom(HANDLE h, uint64_t start)
{
    if (!h) return false;
    bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    if (alive && start) alive = ProcessStartTime(h) == start;
    return alive;
}
inline bool ProcessAlive(uint32_t pid, uint64_t start)
{
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    const bool a = ProcessAliveFrom(h, start);
    if (h) CloseHandle(h);
    return a;
}

}  // namespace pm::hdr
#endif
