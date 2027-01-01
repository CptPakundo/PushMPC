// Module "load": contract check of logic/measure/load.h through platform/os/load_probe.h's fake (no OS, no GPU).
// Tools (Windows; the live self-test of design notes MEAS1 2.4 "load probe", run on demand, never by the default run):
//   logic_test --tool load_selftest <cpu|gpu>        identity + 25/50/75 % duty arms, a known synthetic second process
//   logic_test --tool load_burn <cpu|gpu> <duty> <s> the second process: ends itself after <s> seconds; exit code =
//                                                    its own achieved busy fraction x 10000
#include "logic_test.h"
#include <array>
#include <chrono>
#include <cmath>
#include <vector>
#include "../../logic/auto/learned_costs.h"   // ForeignShare
#include "../../platform/os/load_probe.h"
#include "../../platform/os/power.h"
#include "../../platform/store/engine_costs.h"   // ForeignOn

using namespace pm;
using measure::Engine;
static bool eq6(double a, double b) { return std::fabs(a - b) <= 1e-6; }

LOGIC_MODULE(load) {
    {   // Linux's power supplies, planted: each one "type online status scope"
        namespace fs = std::filesystem;
        const fs::path at = fs::temp_directory_path() / ("pm-supplies-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        struct { const char* what; std::vector<std::array<const char*, 4>> supplies; bool battery; } const pcs[] = {
            { "a desktop", {}, false },
            { "a desktop with a USB-C port and a mouse", { { "USB", "0", "", "" }, { "Battery", "", "Discharging", "Device" } }, false },
            { "a laptop on its charger", { { "Mains", "1", "", "" }, { "Battery", "", "Charging", "" } }, false },
            { "its charger pulled", { { "Mains", "0", "", "" }, { "Battery", "", "Unknown", "" } }, true },
            { "a laptop charged over USB-C alone", { { "USB", "1", "", "" }, { "USB", "0", "", "" }, { "Battery", "", "Charging", "System" } }, false },
            { "the same, full, a programmable supply", { { "USB", "2", "", "" }, { "Battery", "", "Full", "" } }, false },
            { "the same, pulled", { { "USB", "0", "", "" }, { "USB", "0", "", "" }, { "Battery", "", "Discharging", "" } }, true },
            { "the same, with a barrel plug not in use", { { "Mains", "0", "", "" }, { "USB", "1", "", "" }, { "Battery", "", "Charging", "" } }, false },
            { "a phone charged from the laptop's port", { { "USB", "1", "", "" }, { "Battery", "", "Discharging", "" } }, true },
        };
        for (const auto& pc : pcs) {
            fs::remove_all(at); int n = 0;
            for (const auto& x : pc.supplies) {
                const fs::path one = at / ("s" + std::to_string(n++)); fs::create_directories(one); const char* const files[] = { "type", "online", "status", "scope" };
                for (int i = 0; i < 4; ++i) if (*x[size_t(i)]) std::ofstream(one / files[i]) << x[size_t(i)] << "\n";
            }
            const auto is = platform::SupplyOf(at); CHECK_MSG(is == (pc.battery ? platform::Supply::Battery : platform::Supply::Mains), "power supplies: %s: %d, want on battery %d", pc.what, int(is), int(pc.battery));
        }
        // refused, as Android does it: the folder, or what stands in it. That is no word for the mains
        fs::remove_all(at); std::ofstream(at) << "no folder"; const auto refused = platform::SupplyOf(at); CHECK(refused == platform::Supply::Unknown); fs::remove(at);
        // work nobody asked for, there: a TV box that knows of no battery takes it, a phone at 80 % too, one at 40 % not
        for (const auto& [percent, may] : { std::pair{ 0, true }, std::pair{ -1, true }, std::pair{ 40, false }, std::pair{ 80, true } }) CHECK_MSG(platform::Spares(refused, percent) == may, "a refused folder at %d %%", percent);
        CHECK(!platform::Spares(platform::Supply::Battery, 100) && platform::Spares(platform::Supply::Mains, 10));
        fs::create_directories(at / "battery"); CHECK(platform::SupplyOf(at) == platform::Supply::Unknown);
        fs::remove_all(at);
    }
    platform::FakeLoadProbe p(/*ours*/ 1, /*cpus*/ 8);
    auto a = p.snapshot();
    p.run(2.0, Engine::k3D, 0.2, 0.5, 0.1, 0.3);   // known fractions in, the same fractions out
    auto b = p.snapshot();
    auto s = measure::loadBetween(a, b, 1);
    CHECK(s.ok && eq6(s.dtSec, 2.0));
    CHECK(eq6(s.ourBusy[int(Engine::k3D)], 0.2) && eq6(s.othersBusy[int(Engine::k3D)], 0.5));
    CHECK(eq6(s.othersBusy[int(Engine::Compute)], 0) && eq6(s.cpuOurs, 0.1) && eq6(s.cpuOthers, 0.3));
    // "ours" is any pid: from the other process's view the roles swap
    auto t = measure::loadBetween(a, b, 2);
    CHECK(eq6(t.ourBusy[int(Engine::k3D)], 0.5) && eq6(t.othersBusy[int(Engine::k3D)], 0.2));
    // a process that started inside the window counts from 0; a counter that went back (reused pid) counts from 0;
    // two nodes of one class (two adapters / two decoders): the busiest node, never their sum
    p.add(7, Engine::k3D, uint64_t(0.1 * 1e7));         // new pid, 0.1 s on the shared fake 3D node
    p.add(9, Engine::VideoDecode, uint64_t(0.6 * 1e7), "luid_A_eng_1");
    p.add(9, Engine::VideoDecode, uint64_t(0.2 * 1e7), "luid_B_eng_1");
    p.state().time100ns += uint64_t(1e7);
    auto c = p.snapshot();
    c.gpu[1].running100ns = uint64_t(0.3 * 1e7);         // pid 2's counter fell from 1.0 s to 0.3 s: reset
    auto u = measure::loadBetween(b, c, 1);
    CHECK(eq6(u.othersBusy[int(Engine::k3D)], 0.4));     // 0.1 (new pid) + 0.3 (reset pid)
    CHECK(eq6(u.othersBusy[int(Engine::VideoDecode)], 0.6) && u.nodesOverOne == 0);
    // engine type text -> class; an invalid or backwards window is not a sample
    CHECK(measure::engineFromType("Compute_1") == Engine::Compute && measure::engineFromType("Cuda") == Engine::Compute);
    CHECK(measure::engineFromType("3D") == Engine::k3D && measure::engineFromType("Security") == Engine::Other);
    CHECK(!measure::loadBetween(b, a, 1).ok && !measure::loadBetween({}, b, 1).ok);
    // ours: the player, what it started (a child listed before its parent too), our programs by name and what they started; nobody else
    const std::vector<measure::Process> pc = { { 12, 11, "worker.exe" }, { 10, 4, "mpc-hc64.exe" }, { 11, 10, "helper.exe" }, { 21, 20, "webview.exe" }, { 20, 4, "PUSHMP.exe" }, { 30, 4, "dwm.exe" }, { 40, 4, "game.exe" }, { 41, 40, "game-child.exe" } };
    const std::vector<std::string> ourPrograms = { "PushMP.exe", "dwm.exe" };
    CHECK(measure::oursIn(pc, 10, ourPrograms) == (std::set<uint32_t>{ 10, 11, 12, 20, 21, 30 }) && measure::oursIn({}, 10, ourPrograms) == std::set<uint32_t>{ 10 });
    {   // the watcher, one second a step: who used which node for how much of it -> U unknown, q quiet, L loaded
        using Is = measure::ForeignWatch::Is;
        struct Use { uint32_t pid; Engine e; const char* node; double share; };
        struct Tick { const char* label; std::vector<Use> uses; char want; bool pause = false; };
        const char *a0 = "luid_A_phys_0_eng_0", *a1 = "luid_A_phys_0_eng_1", *aVideo = "luid_A_phys_0_eng_5", *b0 = "luid_B_phys_0_eng_0";
        const Use me{ 10, Engine::k3D, a0, 0.5 };
        const Tick ticks[] = {
            { "the first look", { me }, 'U' }, { "we alone", { me }, 'q' }, { "our helper, the app and the desktop", { me, { 11, Engine::k3D, a0, 0.4 }, { 21, Engine::k3D, a0, 0.2 }, { 30, Engine::k3D, a0, 0.1 } }, 'q' },
            { "others within the reader's own error", { me, { 40, Engine::k3D, a0, 0.13 } }, 'q' }, { "a game", { me, { 40, Engine::k3D, a0, 0.3 } }, 'L' }, { "right after it: its frames still arrive", { me }, 'L' }, { "quiet again", { me }, 'q' },
            { "another program's video decoder", { me, { 40, Engine::VideoDecode, aVideo, 0.6 } }, 'q' }, { "a game on another card", { me, { 40, Engine::k3D, b0, 0.9 } }, 'q' },
            { "compute beside our shaders", { me, { 40, Engine::Compute, a1, 0.3 } }, 'L' }, { "after a pause", { me }, 'U', true },
        };
        platform::FakeLoadProbe probe(10); probe.state().processes = pc; measure::ForeignWatch watch(learned::ForeignShare("visuals")); std::string got, want;
        for (const Tick& t : ticks) {
            if (t.pause) watch.pause();
            probe.state().time100ns += uint64_t(1e7);
            for (const Use& u : t.uses) probe.add(u.pid, u.e, uint64_t(u.share * 1e7), u.node);
            const Is is = watch.look(probe.snapshot(), 10, ourPrograms);
            got += std::string(t.label) + "=" + (is == Is::Unknown ? 'U' : is == Is::Quiet ? 'q' : 'L') + " "; want += std::string(t.label) + "=" + t.want + " ";
        }
        CHECK_EQ(got, want);
        // a card that is asked (the updater's trials): a game on it counts though nothing of ours, nor the desktop, has worked there yet, and one on another card does not
        constexpr uint64_t kA = 0xA, kB = 0x10000000BULL; std::string of;
        for (const uint64_t asked : { uint64_t(0), kA, kB }) {
            platform::FakeLoadProbe two(10); measure::ForeignWatch w(0.05, false, asked); Is is{};
            for (int i = 0; i < 2; ++i) two.state().time100ns += uint64_t(1e7), two.add(10, Engine::k3D, uint64_t(2e6), a0, kA), two.add(40, Engine::k3D, uint64_t(9e6), b0, kB), is = w.look(two.snapshot(), 10, {});
            of += is == Is::Quiet ? 'q' : is == Is::Loaded ? 'L' : 'U';
        }
        CHECK_EQ(of, std::string("qqL"));
#ifdef _WIN32
        measure::LoadSnapshot read; platform::WinLoadProbe::parse(L"pid_40_luid_0x00000001_0x0000D1F2_phys_0_eng_3_engtype_Compute_0", 7, read);
        CHECK(read.gpu.size() == 1 && read.gpu[0].pid == 40 && read.gpu[0].card == 0x10000D1F2ULL && read.gpu[0].node == "luid_0x00000001_0x0000D1F2_phys_0_eng_3" && read.gpu[0].engine == Engine::Compute);
#endif
        CHECK(measure::ForeignWatch(0.05).look({}, 10, ourPrograms) == Is::Unknown);   // no reader on this system
        // the processor is a resource of its own: another program on it alone loads it, not the card, and one on the card not it
        platform::FakeLoadProbe both; measure::ForeignWatch card(0.05), cpu(0.05, true); std::string said;
        for (const auto& [onCard, onCpu] : { std::pair{ 0.0, 0.0 }, std::pair{ 0.0, 0.4 }, std::pair{ 0.0, 0.0 }, std::pair{ 0.0, 0.0 }, std::pair{ 0.4, 0.01 } }) {
            both.run(1, Engine::k3D, 0.5, onCard, 0.3, onCpu);
            for (measure::ForeignWatch* w : { &card, &cpu }) { const Is is = w->look(both.snapshot(), 1, {}); said += is == Is::Unknown ? 'U' : is == Is::Quiet ? 'q' : 'L'; }
        }
        CHECK_EQ(said, std::string("UU" "qL" "qL" "qq" "Lq"));
        // may a test have the card (FreeCard): each letter a second of somebody else's, F free, B busy, S a share below the reader's error; Free asks first, then Taken four times a second
        const struct { const char* label; const char* seconds; bool ok, free; int taken; } cards[] = {   // taken: the second in which the running test learns of somebody, from its start; -1 = never
            { "nobody there", "FFFFFF", true, true, -1 }, { "a game goes on", "BBBBBB", true, false, -1 }, { "it ends while we look", "BFFFFF", true, false, -1 }, { "it begins while we look", "FBFFFF", true, false, -1 },
            { "free, then a game starts", "FFFBBB", true, true, 2 }, { "it starts at once", "FFBBBB", true, true, 1 }, { "others within the reader's own error", "SSSSSS", true, true, -1 }, { "nobody can look", "BBBBBB", false, true, -1 } };
        for (const auto& c : cards) {
            auto fake = std::make_unique<platform::FakeLoadProbe>(platform::ThisProcess()); platform::FakeLoadProbe& pc = *fake; double now = 0; size_t at = 0; pc.state().ok = c.ok;
            const auto pass = [&](double ms) { for (double left = ms; left > 0;) { const double step = std::min(left, 1000 * double(at + 1) - now); const char is = at < strlen(c.seconds) ? c.seconds[at] : c.seconds[strlen(c.seconds) - 1]; pc.run(step / 1000, Engine::k3D, 0.05, is == 'B' ? 0.9 : is == 'S' ? 0.1 : 0, 0, 0, 999999); now += step; left -= step; if (now >= 1000 * double(at + 1)) ++at; } };
            platform::FreeCard card(ForeignOn(measure::Side::Card), platform::ThisProcess(), std::move(fake), { [&] { return now; }, pass });
            const bool free = card.Free(); int taken = -1; const double begun = now;
            for (int i = 0; free && i < 14 && taken < 0; ++i) { pass(250); if (card.Taken()) taken = int(std::ceil((now - begun) / 1000)); }
            CHECK_MSG(free == c.free && taken == c.taken, "%s: free %d, want %d; taken in second %d, want %d", c.label, int(free), int(c.free), taken, c.taken);
        }
        // an engine's look counts by the preset its player plans with, not by the general setting (platform/store/engine_costs.h): a tenth used by others, under a stricter one of the user's
        policy::Policy strict = policy::Find(policy::Build({}), "visuals")->order.policy; strict.id = strict.name = "strict"; strict.readOnly = false; strict.numbers = { { "others", 0.05 } };
        policy::Install(policy::Build({ { "strict", policy::format(strict) } })); std::string by;
        for (const char* preset : { "visuals", "strict" }) {
            PlayerPreset::Is(preset); platform::FakeLoadProbe tenth; measure::ForeignWatch w = ForeignOn(measure::Side::Card); Is is{};
            for (int i = 0; i < 2; ++i) tenth.run(1, Engine::k3D, 0.5, 0.1), is = w.look(tenth.snapshot(), 1, {});
            by += is == Is::Quiet ? 'q' : is == Is::Loaded ? 'L' : 'U';
        }
        PlayerPreset::Is(""); policy::Install(policy::Build({}));
        CHECK_EQ(by, std::string("qL"));
    }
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
    platform::WinLoadProbe probe(GetCurrentProcessId(), true);   // with the process list, as the filter asks it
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
