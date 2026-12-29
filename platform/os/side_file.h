// The small files PushMPC's engines and the scripts inside a player hand each other, one set per player process: <temp>/pushmpc-<what>-<pid><end>.
// temp: TMP, else TEMP on Windows; elsewhere the player's own folder where it names one (Kodi: Android has none for everybody), else TMPDIR, else /tmp: the same
// rule in the scripts (pushmpc-native.lua, pushmpc.lua, pushmpc-status.lua, Kodi's service.py).
#pragma once
#include "../../base/env.h"   // the one environment reader
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#ifdef _WIN32
#include "win.h"
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#endif

namespace pm {

#ifndef _WIN32
// the folder the player names, once, before its first film. Not on Windows: there each process has one, which every library of ours in the player finds by itself
inline std::string& SideNamed() { static std::string* const s = new std::string(); return *s; }   // never destroyed: a text may end after the statics
#endif
// with its last separator; "" = no temp folder is known: then there are no such files
inline std::string SideFolder()
{
#ifdef _WIN32
    const char* t = pm_env("TMP");
    if (!t || !*t) t = pm_env("TEMP");
    constexpr char kSep = '\\';
#else
    const char* t = SideNamed().empty() ? pm_env("TMPDIR") : SideNamed().c_str();
    if (!t || !*t) t = "/tmp";
    constexpr char kSep = '/';
#endif
    std::string d(t ? t : "");
    if (!d.empty() && d.back() != '/' && d.back() != kSep) d += kSep;
    return d;
}
inline uint32_t SideSelf()
{
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return uint32_t(::getpid());
#endif
}
inline std::string SideFile(const char* what, const char* end = ".txt")
{
    const std::string d = SideFolder();
    return d.empty() ? d : d + "pushmpc-" + what + "-" + std::to_string(SideSelf()) + end;
}
// written whole under another name first, so nobody reads half of one; one try, no wait
inline bool SideWrite(const std::string& p, const void* bytes, size_t n)
{
    const std::string part = p + ".part"; std::error_code e, left;
    std::filesystem::remove(part, e);
#ifdef _WIN32
    FILE* const f = std::fopen(part.c_str(), "wbx");
#else
    const int fd = ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);   // a shared /tmp: this user's alone, never through another's link
    FILE* const f = fd < 0 ? nullptr : ::fdopen(fd, "wb");
#endif
    if (!f) return false;
    const bool wrote = std::fwrite(bytes, 1, n, f) == n;
    if (std::fclose(f) == 0 && wrote && (std::filesystem::rename(part, p, e), !e)) return true;
    std::filesystem::remove(part, left);
    return false;
}
// whether a process of that number runs: the files of one that does not are nobody's
inline bool SideRuns(uint32_t pid)
{
#ifdef _WIN32
    const HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    const bool runs = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return runs;
#else
    return ::kill(pid_t(pid), 0) == 0 || errno == EPERM;
#endif
}

}  // namespace pm
