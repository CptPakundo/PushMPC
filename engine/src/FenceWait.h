// pushcore: the CPU waits for a GPU fence value before it reuses what the GPU may still read (a command allocator, a
// texture) or before it goes on with work that needs the GPU's result.
//
// The idea of Veyra 2.2.3's FenceEventWait (src/gfx/FenceEventWait.h, its CommandSlotRing waits): a wake of the event is
// no proof that THIS wait's value completed. pushcore shares one auto-reset event between several waits (allocator reuse
// and the poll's deadline waits). A poll wait that times out leaves its SetEventOnCompletion registration armed; when that
// value completes later the event is set, and the next allocator wait used to return at once and Reset() an allocator the
// GPU still executed (undefined behaviour: garbage commands, a device removal or a freeze). Only the fence's completed
// value authorises the reuse, so it is checked again after every wake. The wait runs in 25 ms slices and asks the device
// after each slice, so a removed device is noticed within about 25 ms instead of after the whole timeout (10 s before).
// A removed device also shows as the completed value UINT64_MAX.
//
// Header-only and templated on the fence type (ID3D12Fence, ID3D11Fence, or a fake in routes\dshow\tools\fence_wait_test.cpp)
// and on the device check, so the rule is tested without a GPU.
#pragma once
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cstdint>

namespace pushmpc::fence {

enum class Wait {
    Done,     // the fence reached the value: what it guards may be reused
    Timeout,  // the time ran out with the device alive: the GPU may still use it
    Lost,     // the device is removed (completed value UINT64_MAX, or the device check failed)
    Failed,   // no fence or event, SetEventOnCompletion or WaitForSingleObject failed
};
inline const char* WaitName(Wait w)
{
    switch (w) {
    case Wait::Done: return "done";
    case Wait::Timeout: return "timed out";
    case Wait::Lost: return "device lost";
    default: return "failed";
    }
}

constexpr DWORD kSliceMs = 25;

// Waits until fence's completed value >= target, at most timeoutMs (0 = only look). alive(): false once the device is
// removed. The event may be shared with other waits on this thread (auto-reset or manual-reset): its state is never
// trusted, only the completed value.
template <class Fence, class Alive>
Wait WaitFor(Fence* fence, HANDLE event, uint64_t target, DWORD timeoutMs, Alive&& alive)
{
    using namespace std::chrono;
    if (!fence) return Wait::Failed;
    uint64_t done = fence->GetCompletedValue();
    if (done == UINT64_MAX) return Wait::Lost;
    if (done >= target) return Wait::Done;
    if (!timeoutMs) return alive() ? Wait::Timeout : Wait::Lost;
    if (!event) return Wait::Failed;
    if (FAILED(fence->SetEventOnCompletion(target, event))) return alive() ? Wait::Failed : Wait::Lost;
    const auto deadline = steady_clock::now() + milliseconds(timeoutMs);
    for (;;) {
        done = fence->GetCompletedValue();
        if (done == UINT64_MAX) return Wait::Lost;
        if (done >= target) return Wait::Done;
        const auto left = ceil<milliseconds>(deadline - steady_clock::now()).count();
        if (left <= 0) return alive() ? Wait::Timeout : Wait::Lost;
        const DWORD w = WaitForSingleObject(event, DWORD(std::min<long long>(left, kSliceMs)));
        if (w != WAIT_OBJECT_0 && w != WAIT_TIMEOUT) return Wait::Failed;
        if (w == WAIT_TIMEOUT && !alive()) return Wait::Lost;
        // WAIT_OBJECT_0: maybe an earlier registration's value (or another fence's) set it: the loop checks again
    }
}

// the device check for a D3D12 / D3D11 device (GetDeviceRemovedReason; no device = nothing to ask)
template <class Device>
auto AliveOf(Device* d)
{
    return [d] { return !d || SUCCEEDED(d->GetDeviceRemovedReason()); };
}

} // namespace pushmpc::fence
