// Process liveness. ProcessRuns, on every system: does the player of a note (logic/components/installed.h Note) still run. Windows alone: a process's
// creation time, whether a pid still names that process, and the wait for its end. Used by the HDR
// Gaming crash records (platform/os/crash_store.h), the helper that outlives a player (keeper.h) and the renderer's marks
// (platform/renderer/mpcvr.h); no HDR types.
#pragma once
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#ifdef _WIN32
#include "win.h"   // windows.h lean, without min / max

namespace pm::hdr {

// Creation time of a process (FILETIME ticks), 0 if unreadable.
inline uint64_t ProcessStartTime(HANDLE h)
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(h, &c, &e, &k, &u)) return 0;
    return (uint64_t(c.dwHighDateTime) << 32) | c.dwLowDateTime;
}
// this start of the PC: Windows counts them, for every program at one place (KUSER_SHARED_DATA.BootId; the registry has the same figure)
inline uint32_t BootId() { constexpr uintptr_t kAt = 0x7FFE02C4; return *reinterpret_cast<const volatile uint32_t*>(kAt); }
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

// Returns once that process has ended, with no timer; a reused pid has ended already. false = it cannot be watched: nothing is known of it.
inline bool WaitForEnd(uint32_t pid, uint64_t start)
{
    const HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_INVALID_PARAMETER;   // no such process
    const bool ended = (start && ProcessStartTime(h) != start) || WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0;
    CloseHandle(h);
    return ended;
}

}  // namespace pm::hdr
#elif defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#else
#include <fstream>
#include <sstream>
#endif

namespace pm {
inline uint64_t Digits(std::string_view t) { uint64_t n = 0; std::from_chars(t.data(), t.data() + t.size(), n); return n; }   // the number it starts with, or 0
#ifndef _WIN32
inline uint64_t ProcessStart(long pid)   // when it started, as this system counts it; 0 = there is no such process
{
#ifdef __APPLE__
    constexpr uint64_t kMicro = 1000000;
    proc_bsdinfo b{}; return proc_pidinfo(pid_t(pid), PROC_PIDTBSDINFO, 0, &b, sizeof b) == int(sizeof b) ? b.pbi_start_tvsec * kMicro + b.pbi_start_tvusec : 0;
#else
    constexpr int kBehindName = 20;   // proc(5): starttime is field 22, the name in brackets the second
    std::ifstream in("/proc/" + std::to_string(pid) + "/stat"); std::string line; std::getline(in, line); const size_t name = line.rfind(')'); if (name == line.npos) return 0;
    std::istringstream fields(line.substr(name + 1)); std::string f; for (int i = 0; i < kBehindName; i++) fields >> f;
    return Digits(f);
#endif
}
#endif
inline bool ProcessRuns(const std::string& process)   // "<pid>-<its start time>"
{
    const size_t d = process.find('-'); if (d == process.npos) return false;
    const uint64_t pid = Digits(process), then = Digits(std::string_view(process).substr(d + 1));
#ifdef _WIN32
    return hdr::ProcessAlive(uint32_t(pid), then);
#else
    const uint64_t now = ProcessStart(long(pid)); return now && (!then || now == then);
#endif
}
}  // namespace pm
