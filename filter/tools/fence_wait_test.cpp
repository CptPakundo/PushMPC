// P71: pushcore's CPU fence waits (pushmpc/src/FenceWait.h, the idea of Veyra 2.2.3's FenceEventWait). A wake of the
// shared auto-reset event is no proof: only the fence's completed value lets an allocator be reset. Checked with a fake
// fence (registrations and device loss under the test's control), a stress run that leaves stale registrations armed as
// pushcore's poll waits do, the old wait pattern as the mutation (it must fail there), and a real ID3D12Fence on WARP.
// CPU only (WARP is the software rasterizer; no GPU is used).
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "FenceWait.h"

using namespace std::chrono;
using pushmpc::fence::Wait;
using pushmpc::fence::WaitFor;

static int g_pass = 0, g_fail = 0;
static void check(bool ok, const std::string& what)
{
    (ok ? g_pass : g_fail)++;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
}

// A fence as D3D12 has it: a completed value, SetEventOnCompletion registrations that set their event once the value is
// reached (and stay armed until then), UINT64_MAX once the device is removed.
struct FakeFence {
    std::mutex m;
    uint64_t completed = 0;
    bool lost = false;
    bool failRegister = false;
    std::vector<std::pair<uint64_t, HANDLE>> regs;
    int registrations = 0;
    uint64_t GetCompletedValue() { std::lock_guard<std::mutex> l(m); return lost ? UINT64_MAX : completed; }
    HRESULT SetEventOnCompletion(uint64_t v, HANDLE e)
    {
        std::lock_guard<std::mutex> l(m);
        if (failRegister) return E_FAIL;
        if (lost) return DXGI_ERROR_DEVICE_REMOVED;
        ++registrations;
        if (completed >= v) { SetEvent(e); return S_OK; }
        regs.push_back({ v, e });
        return S_OK;
    }
    void Signal(uint64_t v)
    {
        std::lock_guard<std::mutex> l(m);
        completed = std::max(completed, v);
        for (auto it = regs.begin(); it != regs.end();) {
            if (completed >= it->first) { SetEvent(it->second); it = regs.erase(it); } else ++it;
        }
    }
    void Lose() { std::lock_guard<std::mutex> l(m); lost = true; }
};

static double msSince(steady_clock::time_point t) { return duration<double, std::milli>(steady_clock::now() - t).count(); }

// the wait pushcore had before P71 (PushCoreGpu.cpp xBegin / hold copy / regionBegin / flushCopies): register, one wait,
// then the allocator was reset whatever the wait returned
template <class Fence>
static void oldWait(Fence* f, HANDLE e, uint64_t v, DWORD ms)
{
    if (f->GetCompletedValue() < v) { f->SetEventOnCompletion(v, e); WaitForSingleObject(e, ms); }
}

int main()
{
    std::printf("fence_wait_test: pushcore's fence waits (FenceWait.h)\n");
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);   // auto-reset, as pushcore's waitEvent
    auto alive = [] { return true; };

    {   // 1. already complete: Done at once; the event is not touched (a stale signal on it stays for whoever owns it)
        FakeFence f; f.Signal(10);
        SetEvent(ev);
        const Wait w = WaitFor(&f, ev, 10, 10000, alive);
        check(w == Wait::Done && f.registrations == 0 && WaitForSingleObject(ev, 0) == WAIT_OBJECT_0, "already complete: done, no registration, the event left alone");
    }
    {   // 2. the bug: the event is already set (an earlier registration's value completed), our value is not reached
        FakeFence f; f.Signal(5);
        SetEvent(ev);
        const auto t = steady_clock::now();
        const Wait w = WaitFor(&f, ev, 10, 120, alive);
        const double ms = msSince(t);
        check(w == Wait::Timeout && ms >= 100, "stale event set, value not reached: no early success (timed out after " + std::to_string(int(ms)) + " ms of 120)");
        FakeFence g; g.Signal(5);
        SetEvent(ev);
        oldWait(&g, ev, 10, 120);
        check(g.GetCompletedValue() < 10, "mutation: the old wait returns with the value not reached (the allocator would be reset in use)");
        ResetEvent(ev);
    }
    {   // 3. a poll wait left its registration (value 7) armed; the allocator wait (value 10) must not end when 7 completes
        FakeFence f; f.Signal(3);
        f.SetEventOnCompletion(7, ev);   // the timed-out poll wait's registration
        std::thread gpu([&] { Sleep(20); f.Signal(7); Sleep(60); f.Signal(10); });
        const auto t = steady_clock::now();
        const Wait w = WaitFor(&f, ev, 10, 10000, alive);
        const uint64_t at = f.GetCompletedValue();
        const double ms = msSince(t);
        gpu.join();
        check(w == Wait::Done && at >= 10 && ms >= 70, "stale registration fires first: done only at the real value (" + std::to_string(int(ms)) + " ms, value " + std::to_string(at) + ")");
        ResetEvent(ev);
    }
    {   // 4. normal completion later: done soon after it, not at a slice boundary
        FakeFence f;
        std::thread gpu([&] { Sleep(50); f.Signal(1); });
        const auto t = steady_clock::now();
        const Wait w = WaitFor(&f, ev, 1, 10000, alive);
        const double ms = msSince(t);
        gpu.join();
        check(w == Wait::Done && ms < 1000, "completes later: done after " + std::to_string(int(ms)) + " ms");
        ResetEvent(ev);
    }
    {   // 5. the device is removed during the wait (completed value UINT64_MAX, nothing sets the event): lost within slices
        FakeFence f;
        std::thread gpu([&] { Sleep(30); f.Lose(); });
        const auto t = steady_clock::now();
        const Wait w = WaitFor(&f, ev, 1, 10000, alive);
        const double ms = msSince(t);
        gpu.join();
        check(w == Wait::Lost && ms < 500, "device removed while waiting (sentinel): lost after " + std::to_string(int(ms)) + " ms, not 10 s");
        ResetEvent(ev);
    }
    {   // 6. the device check fails while the fence still reads a value (removal seen first by the device)
        FakeFence f;
        std::atomic<bool> up{ true };
        std::thread gpu([&] { Sleep(30); up = false; });
        const auto t = steady_clock::now();
        const Wait w = WaitFor(&f, ev, 1, 10000, [&] { return up.load(); });
        const double ms = msSince(t);
        gpu.join();
        check(w == Wait::Lost && ms < 500, "device check fails while waiting: lost after " + std::to_string(int(ms)) + " ms");
    }
    {   // 7. lost before the wait; 8. no time (0 ms); 9. registration fails; 10. timeout with the device removed
        FakeFence f; f.Lose();
        check(WaitFor(&f, ev, 1, 10000, alive) == Wait::Lost, "lost before the wait: lost at once");
        FakeFence g;
        check(WaitFor(&g, ev, 1, 0, alive) == Wait::Timeout && g.registrations == 0, "0 ms: only looks (timeout, no registration)");
        FakeFence h; h.failRegister = true;
        check(WaitFor(&h, ev, 1, 100, alive) == Wait::Failed, "SetEventOnCompletion fails: failed");
        FakeFence k; k.Signal(1);
        check(WaitFor(&k, ev, 5, 0, [] { return false; }) == Wait::Lost, "0 ms with the device removed: lost");
        check(WaitFor(static_cast<FakeFence*>(nullptr), ev, 1, 10, alive) == Wait::Failed, "no fence: failed");
    }
    {   // 11. stress as pushcore runs: a "GPU" thread completes values in order with jitter; the CPU thread alternates the
        // poll's short deadline waits (they time out and leave their registrations armed) and allocator waits (must end
        // only at their value). Then the same schedule with the old wait: it must show early returns (the test sees the bug).
        auto run = [&](bool useNew, int rounds, int& early, int& done) {
            FakeFence f;
            std::atomic<uint64_t> submitted{ 0 };
            std::atomic<bool> stop{ false };
            std::thread gpu([&] {
                std::mt19937 rng(1234);
                uint64_t v = 0;
                while (!stop) {
                    if (v < submitted.load()) { std::this_thread::sleep_for(microseconds(rng() % 1500)); f.Signal(++v); }
                    else std::this_thread::yield();
                }
            });
            early = 0; done = 0;
            std::mt19937 rng(99);
            for (int i = 0; i < rounds; ++i) {
                const uint64_t s = submitted.fetch_add(3) + 3;   // three lists submitted: values s-2, s-1, s
                // the poll waits for the newest with a 1 ms deadline: usually times out, its registration stays armed
                if (useNew) (void)WaitFor(&f, ev, s, 1, alive); else oldWait(&f, ev, s, 1);
                // the allocator of the list two back is needed again
                const uint64_t need = s - 1 - (rng() % 2);
                if (useNew) { if (WaitFor(&f, ev, need, 10000, alive) == Wait::Done) ++done; }
                else oldWait(&f, ev, need, 10000);
                if (f.GetCompletedValue() < need) ++early;   // Reset() here would hit a list the GPU still runs
            }
            stop = true; gpu.join();
            ResetEvent(ev);
        };
        int early = 0, done = 0;
        const auto t = steady_clock::now();
        run(true, 1500, early, done);
        check(early == 0 && done == 1500, "stress 1500 rounds with stale registrations: " + std::to_string(early) + " allocator resets before the value, " + std::to_string(done) + " waits done (" + std::to_string(int(msSince(t))) + " ms)");
        int earlyOld = 0, doneOld = 0;
        run(false, 1500, earlyOld, doneOld);
        check(earlyOld > 0, "mutation: the old wait in the same stress resets " + std::to_string(earlyOld) + " allocators before their value");
    }
    {   // 12. a real ID3D12Fence on WARP (CPU Signal): the template with the D3D12 types and AliveOf(device)
        using Microsoft::WRL::ComPtr;
        ComPtr<IDXGIFactory4> fac; ComPtr<IDXGIAdapter> warp; ComPtr<ID3D12Device> dev; ComPtr<ID3D12Fence> fence;
        const bool up = SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&fac))) && SUCCEEDED(fac->EnumWarpAdapter(IID_PPV_ARGS(&warp))) &&
                        SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))) && SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
        if (!up) check(false, "WARP D3D12 device and fence");
        else {
            fence->Signal(3);
            fence->SetEventOnCompletion(7, ev);   // a stale registration
            std::thread gpu([&] { Sleep(20); fence->Signal(7); Sleep(60); fence->Signal(10); });
            const auto t = steady_clock::now();
            const Wait w = WaitFor(fence.Get(), ev, 10, 10000, pushmpc::fence::AliveOf(dev.Get()));
            const uint64_t at = fence->GetCompletedValue();
            const double ms = msSince(t);
            gpu.join();
            check(w == Wait::Done && at >= 10 && ms >= 70, "WARP ID3D12Fence, stale registration first: done at value " + std::to_string(at) + " after " + std::to_string(int(ms)) + " ms");
            const auto t2 = steady_clock::now();
            const Wait w2 = WaitFor(fence.Get(), ev, 11, 60, pushmpc::fence::AliveOf(dev.Get()));
            check(w2 == Wait::Timeout && msSince(t2) >= 50, "WARP ID3D12Fence, value never signalled: timeout, device alive");
        }
    }
    CloseHandle(ev);
    std::printf("fence_wait_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
