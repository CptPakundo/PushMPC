// platform/os/cpu_name.h - the processor's name as its maker writes it: whose figures the processor engine's costs are (cost_store.h CostKey.card)
#pragma once
#include <string>
#ifdef _WIN32
#include "win.h"
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#else
#include <fstream>
#endif

namespace pm::platform {

inline std::string CpuName()
{
    std::string s;
#ifdef _WIN32
    char b[256] = {}; DWORD n = sizeof b;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", RRF_RT_REG_SZ, nullptr, b, &n) == ERROR_SUCCESS) s = b;
#elif defined(__APPLE__)
    char b[256] = {}; size_t n = sizeof b - 1;
    if (!sysctlbyname("machdep.cpu.brand_string", b, &n, nullptr, 0)) s = b;
#else
    std::ifstream in("/proc/cpuinfo");
    for (std::string l; s.empty() && std::getline(in, l);) if (l.starts_with("model name") || l.starts_with("Hardware")) s = l.substr(l.find(':') + 1);   // not every Arm kernel says it
#endif
    const size_t a = s.find_first_not_of(" \t"), z = s.find_last_not_of(" \t\r\n");
    return a == s.npos ? "processor" : s.substr(a, z - a + 1);
}

}  // namespace pm::platform
