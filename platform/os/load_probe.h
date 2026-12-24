// platform/os/load_probe.h - ILoadProbe: one snapshot of PC load facts for logic/measure/load.h (design notes MEAS1 2.3).
// WinLoadProbe (Windows): per-process GPU engine running time from the OS counter "\GPU Engine(*)\Running Time" (raw,
// 100 ns; the data behind Task Manager), machine CPU from GetSystemTimes, the probed process's CPU from GetProcessTimes.
// No window, no child process, nothing written. FakeLoadProbe: scripted fractions for contract checks.
// HostLoadProbe (Linux, macOS): the processor alone, from the system's own counters; no program may ask there what others do on a card.
#pragma once
#include <cstdint>
#include <memory>
#include "../../logic/measure/load.h"

namespace pm::platform {

class ILoadProbe {
public:
    virtual ~ILoadProbe() = default;
    virtual measure::LoadSnapshot snapshot() = 0;
};

// Fake: advances its own clock with the given busy fractions on one node per engine class ("fake_<engine>").
class FakeLoadProbe : public ILoadProbe {
public:
    explicit FakeLoadProbe(uint32_t ours = 1, uint32_t cpus = 8) : ours_(ours) { s_.ok = true; s_.cpus = cpus; }
    void run(double dtSec, measure::Engine e, double ours, double others, double cpuOurs = 0, double cpuOthers = 0,
             uint32_t otherPid = 2) {
        const auto d = uint64_t(dtSec * 1e7);
        s_.time100ns += d;
        add(ours_, e, uint64_t(ours * double(d)));
        add(otherPid, e, uint64_t(others * double(d)));
        s_.cpuOurs100ns += uint64_t(cpuOurs * double(d) * s_.cpus);
        s_.cpuBusy100ns += uint64_t((cpuOurs + cpuOthers) * double(d) * s_.cpus);
    }
    void add(uint32_t pid, measure::Engine e, uint64_t running100ns, const char* node = nullptr, uint64_t card = 0) {
        const std::string n = node ? node : std::string("fake_") + measure::engineName(e);
        for (auto& g : s_.gpu)
            if (g.pid == pid && g.node == n) { g.running100ns += running100ns; return; }
        s_.gpu.push_back({pid, n, e, running100ns, card});
    }
    measure::LoadSnapshot& state() { return s_; }
    measure::LoadSnapshot snapshot() override { return s_; }
private:
    uint32_t ours_;
    measure::LoadSnapshot s_;
};

}  // namespace pm::platform

#ifdef _WIN32
#include "win.h"   // windows.h lean, without min / max
#include <tlhelp32.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <charconv>
#include <vector>
#pragma comment(lib, "pdh.lib")

namespace pm::platform {

class WinLoadProbe : public ILoadProbe {
public:
    explicit WinLoadProbe(uint32_t pid = GetCurrentProcessId(), bool processes = false) : pid_(pid), processes_(processes) {   // processes: list them too
        proc_ = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        SYSTEM_INFO si; GetSystemInfo(&si);
        cpus_ = si.dwNumberOfProcessors;
    }
    ~WinLoadProbe() override { if (proc_) CloseHandle(proc_); }
    WinLoadProbe(const WinLoadProbe&) = delete;
    WinLoadProbe& operator=(const WinLoadProbe&) = delete;
    double lastCostMs = 0;   // the probe's own cost per snapshot (it is load too)

    measure::LoadSnapshot snapshot() override {
        LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
        measure::LoadSnapshot s;
        s.cpus = cpus_;
        // a fresh query per snapshot: the wildcard instance list is fixed when the counter is added (M2: a new
        // process's instances were never seen by a long-lived query)
        PDH_HQUERY q = nullptr; PDH_HCOUNTER c = nullptr;
        if (PdhOpenQueryW(nullptr, 0, &q) == ERROR_SUCCESS) {
            if (PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Running Time", 0, &c) == ERROR_SUCCESS &&
                PdhCollectQueryData(q) == ERROR_SUCCESS) {
                s.time100ns = now100ns();
                cpuTimes(s);
                DWORD bytes = 0, n = 0;
                if (PdhGetRawCounterArrayW(c, &bytes, &n, nullptr) == PDH_MORE_DATA) {
                    std::vector<unsigned char> buf(bytes);
                    auto* items = reinterpret_cast<PDH_RAW_COUNTER_ITEM_W*>(buf.data());
                    if (PdhGetRawCounterArrayW(c, &bytes, &n, items) == ERROR_SUCCESS) {
                        s.ok = true;
                        for (DWORD i = 0; i < n; ++i) parse(items[i].szName, uint64_t(items[i].RawValue.FirstValue), s);
                    }
                } else s.ok = true;   // no GPU engine instances at all: an idle machine without GPU clients
            }
            PdhCloseQuery(q);
        }
        if (processes_ && s.ok) s.ok = listProcesses(s.processes);
        QueryPerformanceCounter(&t1);
        lastCostMs = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
        return s;
    }

private:
    static bool listProcesses(std::vector<measure::Process>& out) {
        const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return false;
        PROCESSENTRY32W pe{ sizeof(pe) };
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
            std::string name;
            for (const wchar_t* c = pe.szExeFile; *c; ++c) name += *c < 128 ? char(*c) : '?';   // only compared with our own names
            out.push_back({ pe.th32ProcessID, pe.th32ParentProcessID, std::move(name) });
        }
        CloseHandle(snap);
        return true;
    }
    static uint64_t ft(const FILETIME& t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; }
    static uint64_t now100ns() { FILETIME t; GetSystemTimePreciseAsFileTime(&t); return ft(t); }
    void cpuTimes(measure::LoadSnapshot& s) {
        FILETIME idle, kern, user, cr, ex, pk, pu;
        if (GetSystemTimes(&idle, &kern, &user)) s.cpuBusy100ns = ft(kern) - ft(idle) + ft(user);  // kernel includes idle
        if (proc_ && GetProcessTimes(proc_, &cr, &ex, &pk, &pu)) s.cpuOurs100ns = ft(pk) + ft(pu);
    }
public:
    // "pid_1234_luid_0x00000000_0x0000D1F2_phys_0_eng_0_engtype_3D" -> pid 1234, node "luid_..._eng_0", engine 3D, card 0xD1F2
    static void parse(const wchar_t* name, uint64_t running, measure::LoadSnapshot& s) {
        std::wstring w(name);
        const size_t l = w.find(L"_luid_"), e = w.find(L"_engtype_");
        if (w.rfind(L"pid_", 0) != 0 || l == std::wstring::npos || e == std::wstring::npos || e < l) return;
        measure::GpuNodeTime g;
        g.pid = uint32_t(wcstoul(w.c_str() + 4, nullptr, 10));
        g.node.assign(w.begin() + l + 1, w.begin() + e);   // ASCII by format
        const std::wstring t = w.substr(e + 9);
        g.engine = measure::engineFromType(std::string(t.begin(), t.end()));
        g.running100ns = running;
        for (size_t at = 0; at < g.node.size() && (at = g.node.find("_0x", at)) != g.node.npos;) {   // the adapter's two halves, the high one first
            uint32_t half = 0; at += 3; std::from_chars(g.node.data() + at, g.node.data() + g.node.size(), half, 16); g.card = g.card << 32 | half;
        }
        s.gpu.push_back(std::move(g));
    }
private:
    uint32_t pid_; bool processes_;
    HANDLE proc_ = nullptr;
    uint32_t cpus_ = 0;
};

inline uint32_t ThisProcess() { return GetCurrentProcessId(); }
inline std::unique_ptr<ILoadProbe> MakeLoadProbe() { return std::make_unique<WinLoadProbe>(ThisProcess(), true); }

}  // namespace pm::platform
#else
#include <sys/resource.h>
#include <unistd.h>
#include <fstream>
#include <string>
#include <thread>
#include "../../base/clock.h"
#ifdef __APPLE__
#include <mach/mach.h>
#endif

namespace pm::platform {

class HostLoadProbe : public ILoadProbe {
public:
    measure::LoadSnapshot snapshot() override
    {
        measure::LoadSnapshot s; s.cpus = std::thread::hardware_concurrency(); s.time100ns = uint64_t(Mono100ns());
        uint64_t ticks = 0;   // all processors' work, in the system's clock ticks
#ifdef __APPLE__
        host_cpu_load_info_data_t d{}; mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
        s.ok = host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&d), &n) == KERN_SUCCESS;
        ticks = uint64_t(d.cpu_ticks[CPU_STATE_USER]) + d.cpu_ticks[CPU_STATE_SYSTEM] + d.cpu_ticks[CPU_STATE_NICE];
#else
        std::string cpu; uint64_t user = 0, nice = 0, system = 0, idle = 0, wait = 0, irq = 0, soft = 0;
        s.ok = bool(std::ifstream("/proc/stat") >> cpu >> user >> nice >> system >> idle >> wait >> irq >> soft);
        ticks = user + nice + system + irq + soft;
#endif
        s.cpuBusy100ns = ticks * 10000000 / uint64_t(sysconf(_SC_CLK_TCK));
        rusage u{}; getrusage(RUSAGE_SELF, &u);
        for (const timeval& t : { u.ru_utime, u.ru_stime }) s.cpuOurs100ns += uint64_t(t.tv_sec) * 10000000 + uint64_t(t.tv_usec) * 10;
        return s;
    }
};

inline uint32_t ThisProcess() { return uint32_t(::getpid()); }
inline std::unique_ptr<ILoadProbe> MakeLoadProbe() { return std::make_unique<HostLoadProbe>(); }

}  // namespace pm::platform
#endif
