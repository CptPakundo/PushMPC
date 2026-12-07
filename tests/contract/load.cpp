// Module "load": contract check of logic/measure/load.h through platform/os/load_probe.h's fake (no OS, no GPU).
// Tools (Windows; the live self-test of design notes MEAS1 2.4 "load probe", run on demand, never by the default run):
//   logic_test --tool load_selftest <cpu|gpu>        identity + 25/50/75 % duty arms, a known synthetic second process
//   logic_test --tool load_burn <cpu|gpu> <duty> <s> the second process: ends itself after <s> seconds; exit code =
//                                                    its own achieved busy fraction x 10000
#include "logic_test.h"
#include <cmath>
#include "../../platform/os/load_probe.h"

using namespace pm;
using measure::Engine;
static bool near(double a, double b) { return std::fabs(a - b) <= 1e-6; }

LOGIC_MODULE(load) {
    platform::FakeLoadProbe p(/*ours*/ 1, /*cpus*/ 8);
    auto a = p.snapshot();
    p.run(2.0, Engine::k3D, 0.2, 0.5, 0.1, 0.3);   // known fractions in, the same fractions out
    auto b = p.snapshot();
    auto s = measure::loadBetween(a, b, 1);
    CHECK(s.ok && near(s.dtSec, 2.0));
    CHECK(near(s.ourBusy[int(Engine::k3D)], 0.2) && near(s.othersBusy[int(Engine::k3D)], 0.5));
    CHECK(near(s.othersBusy[int(Engine::Compute)], 0) && near(s.cpuOurs, 0.1) && near(s.cpuOthers, 0.3));
    // "ours" is any pid: from the other process's view the roles swap
    auto t = measure::loadBetween(a, b, 2);
    CHECK(near(t.ourBusy[int(Engine::k3D)], 0.5) && near(t.othersBusy[int(Engine::k3D)], 0.2));
    // a process that started inside the window counts from 0; a counter that went back (reused pid) counts from 0;
    // two nodes of one class (two adapters / two decoders): the busiest node, never their sum
    p.add(7, Engine::k3D, uint64_t(0.1 * 1e7));         // new pid, 0.1 s on the shared fake 3D node
    p.add(9, Engine::VideoDecode, uint64_t(0.6 * 1e7), "luid_A_eng_1");
    p.add(9, Engine::VideoDecode, uint64_t(0.2 * 1e7), "luid_B_eng_1");
    p.state().time100ns += uint64_t(1e7);
    auto c = p.snapshot();
    c.gpu[1].running100ns = uint64_t(0.3 * 1e7);         // pid 2's counter fell from 1.0 s to 0.3 s: reset
    auto u = measure::loadBetween(b, c, 1);
    CHECK(near(u.othersBusy[int(Engine::k3D)], 0.4));     // 0.1 (new pid) + 0.3 (reset pid)
    CHECK(near(u.othersBusy[int(Engine::VideoDecode)], 0.6) && u.nodesOverOne == 0);
    // engine type text -> class; an invalid or backwards window is not a sample
    CHECK(measure::engineFromType("Compute_1") == Engine::Compute && measure::engineFromType("Cuda") == Engine::Compute);
    CHECK(measure::engineFromType("3D") == Engine::k3D && measure::engineFromType("Security") == Engine::Other);
    CHECK(!measure::loadBetween(b, a, 1).ok && !measure::loadBetween({}, b, 1).ok);
}

#ifdef _WIN32
#include <d3d11.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "d3d11.lib")

static double nowSec() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return double(t.QuadPart) / double(f.QuadPart);
}
static void sleepUntil(double t) {   // high-resolution waitable timer (no 15.6 ms tick error)
    static thread_local HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const double d = t - nowSec();
    if (d <= 0) return;
    LARGE_INTEGER due; due.QuadPart = -LONGLONG(d * 1e7);
    if (h && SetWaitableTimer(h, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(h, INFINITE);
    else Sleep(DWORD(d * 1000));
}
static double procCpu(HANDLE h) {   // seconds of CPU (kernel + user) a process used so far
    FILETIME c, e, k, u;
    if (!GetProcessTimes(h, &c, &e, &k, &u)) return 0;
    return (double((uint64_t(k.dwHighDateTime) << 32) | k.dwLowDateTime) + double((uint64_t(u.dwHighDateTime) << 32) | u.dwLowDateTime)) * 1e-7;
}
static const double kPeriod = 0.1;   // duty period (protocol value; arms are measured over whole windows of 30 periods)

// CPU burner: one thread per logical processor, busy for duty x period of every period, until `secs` have passed.
static double burnCpu(double duty, double secs) {
    SYSTEM_INFO si; GetSystemInfo(&si);
    const double t0 = nowSec(), end = t0 + secs;
    std::vector<std::thread> th;
    for (DWORD i = 0; i < si.dwNumberOfProcessors; ++i)
        th.emplace_back([&] {
            for (double p = t0; p < end; p += kPeriod) {
                volatile unsigned x = 0;
                while (nowSec() < p + duty * kPeriod) x = x + 1;
                sleepUntil(p + kPeriod);
            }
        });
    for (auto& t : th) t.join();
    return procCpu(GetCurrentProcess()) / ((nowSec() - t0) * si.dwNumberOfProcessors);
}

// GPU burner, time-closed: a batch of texture copies (~1 ms), Flush, wait for it, repeat while the period's busy share
// lasts; idle for the rest. Returns its own flush-to-done time / wall (an upper bound of its GPU busy: includes submit).
static double burnGpu(double duty, double secs) {
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)))
        return -1;
    D3D11_TEXTURE2D_DESC td{4096, 4096, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, 0, 0, 0};
    ID3D11Texture2D *ta = nullptr, *tb = nullptr; ID3D11Query* q = nullptr;
    D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
    dev->CreateTexture2D(&td, nullptr, &ta); dev->CreateTexture2D(&td, nullptr, &tb); dev->CreateQuery(&qd, &q);
    if (!ta || !tb || !q) return -1;
    int n = 4;
    auto batch = [&] {   // returns flush-to-done seconds
        for (int i = 0; i < n; ++i) ctx->CopyResource(i & 1 ? ta : tb, i & 1 ? tb : ta);
        ctx->End(q);
        const double t = nowSec();
        ctx->Flush();
        while (ctx->GetData(q, nullptr, 0, 0) == S_FALSE) YieldProcessor();
        return nowSec() - t;
    };
    for (int i = 0; i < 12; ++i) { const double b = batch(); if (b < 0.0008) n = std::min(n * 2, 1 << 14); }   // size to ~1 ms
    double est = batch(), busy = 0;
    const double t0 = nowSec(), end = t0 + secs;
    for (double p = t0; p < end; p += kPeriod) {
        while (nowSec() - p + est / 2 <= duty * kPeriod) { est = batch(); busy += est; }
        sleepUntil(p + kPeriod);
    }
    const double wall = nowSec() - t0;
    q->Release(); ta->Release(); tb->Release(); ctx->Release(); dev->Release();
    return busy / wall;
}

LOGIC_TOOL(load_burn) {
    if (argc < 3) return 2;
    const bool gpu = !std::strcmp(argv[0], "gpu");
    const double duty = std::atof(argv[1]), secs = std::min(std::atof(argv[2]), 10.0);   // hard cap: never longer than 10 s
    const double achieved = gpu ? burnGpu(duty, secs) : burnCpu(duty, secs);
    return achieved < 0 ? 1 : int(std::lround(achieved * 10000)) + 100;   // +100: 0..99 stay error codes
}

// One child of this exe, in a kill-on-close job (gone with us whatever happens).
struct Child {
    HANDLE job = nullptr; PROCESS_INFORMATION pi{};
    bool start(const char* kind, double duty, double secs) {
        wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tool load_burn " + std::wstring(kind, kind + std::strlen(kind)) +
                           L" " + std::to_wstring(duty) + L" " + std::to_wstring(secs);
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{}; li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
        STARTUPINFOW si{sizeof si};
        if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                            nullptr, nullptr, &si, &pi)) return false;
        AssignProcessToJobObject(job, pi.hProcess);
        ResumeThread(pi.hThread);
        return true;
    }
    double finish(DWORD waitMs) {   // the child's own achieved fraction, or -1
        DWORD code = 0;
        const bool done = WaitForSingleObject(pi.hProcess, waitMs) == WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(job);   // closing the job kills a straggler
        return done && code >= 100 ? (code - 100) / 10000.0 : -1;
    }
};

LOGIC_TOOL(load_selftest) {
    if (argc < 1) { std::printf("usage: --tool load_selftest <cpu|gpu>\n"); return 2; }
    const bool gpu = !std::strcmp(argv[0], "gpu");
    const double kBase = 2.0, kSettle = 0.5, kWin = 3.0, kTick = 0.25;
    platform::WinLoadProbe probe;
    const uint32_t self = GetCurrentProcessId();
    std::vector<double> cost;
    int overOne = 0;
    auto window = [&](double secs, std::vector<measure::LoadSnapshot>& v) {
        const double t0 = nowSec();
        for (int i = 0; nowSec() - t0 < secs + 1e-3 || i == 0; ++i) {
            v.push_back(probe.snapshot()); cost.push_back(probe.lastCostMs);
            sleepUntil(t0 + (i + 1) * kTick);
            if (nowSec() - t0 >= secs) { v.push_back(probe.snapshot()); cost.push_back(probe.lastCostMs); break; }
        }
    };
    auto pick = [&](const measure::LoadSample& s, int e) { return e < 0 ? s.cpuOthers : s.othersBusy[e]; };
    std::vector<measure::LoadSnapshot> base;
    window(kBase, base);
    auto before = measure::loadBetween(base.front(), base.back(), self);
    std::printf("kind duty engine base_before arm_others base_after child_probe child_self expected delta pass sample_min sample_max\n");
    int fails = 0;
    for (double duty : {0.0, 0.25, 0.50, 0.75}) {
        Child ch;
        if (duty > 0 && !ch.start(argv[0], duty, kSettle + kWin + 1.0)) { std::printf("child start failed\n"); return 1; }
        sleepUntil(nowSec() + kSettle);
        std::vector<measure::LoadSnapshot> arm;
        const double c0 = duty > 0 ? procCpu(ch.pi.hProcess) : 0;
        window(kWin, arm);
        const double c1 = duty > 0 ? procCpu(ch.pi.hProcess) : 0;
        const double self_ = duty > 0 ? ch.finish(4000) : 0;
        const auto s = measure::loadBetween(arm.front(), arm.back(), self);
        const auto sc = measure::loadBetween(arm.front(), arm.back(), duty > 0 ? ch.pi.dwProcessId : 0);
        overOne += s.nodesOverOne;
        int eng = -1;   // CPU arm: machine fraction; GPU arm: the engine class that carried the child's work
        if (gpu) { eng = 0; for (int i = 1; i < measure::kEngines; ++i) if (sc.ourBusy[i] > sc.ourBusy[eng]) eng = i; }
        double childProbe = gpu ? sc.ourBusy[eng] : 0;
        if (!gpu) childProbe = (c1 - c0) / (s.dtSec * arm.back().cpus);   // the child's CPU over the same window (OS accounting)
        double mn = 1e9, mx = -1e9;
        for (size_t i = 1; i < arm.size(); ++i) { const double v = pick(measure::loadBetween(arm[i - 1], arm[i], self), eng); mn = std::min(mn, v); mx = std::max(mx, v); }
        std::vector<measure::LoadSnapshot> after;
        window(kBase, after);
        const auto aft = measure::loadBetween(after.front(), after.back(), self);
        const double expected = pick(before, eng) + duty, delta = pick(s, eng) - expected;
        const bool pass = std::fabs(delta) <= 0.05;
        fails += !pass;
        std::printf("%s %.2f %s %.4f %.4f %.4f %.4f %.4f %.4f %+.4f %s %.4f %.4f\n", argv[0], duty, gpu ? measure::engineName(Engine(eng)) : "cpu",
                    pick(before, eng), pick(s, eng), pick(aft, eng), childProbe, self_, expected, delta, pass ? "PASS" : "MISS", mn, mx);
        std::fflush(stdout);
        before = aft;
    }
    std::sort(cost.begin(), cost.end());
    std::printf("probe: %zu snapshots, cost median %.2f ms max %.2f ms; node fractions > 1.0: %d; own cpu %.4f of machine\n", cost.size(),
                cost[cost.size() / 2], cost.back(), overOne, measure::loadBetween(base.front(), base.back(), self).cpuOurs);
    return fails ? 1 : 0;
}
#endif
