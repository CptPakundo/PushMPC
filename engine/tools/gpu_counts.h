// gpu_counts.h: what this process puts on the graphics card, as counts (pushcore_gpu_harness --counts 1). Every D3D12 queue and
// command list of the process goes through one table of functions each; count() puts its own in front of eight of them, so the calls
// of every DLL are seen: submits, signals, waits, dispatches, copies and barriers. Two builds that do the same work have the same line.
#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <string>

namespace gpucounts {
enum { kSubmits, kSignals, kWaits, kDispatches, kBufferCopies, kTextureCopies, kWholeCopies, kBarriers, kKinds };
using Counts = std::array<long, kKinds>;
inline std::atomic<long> now[kKinds];
template <int Kind, class F> struct Hook;
template <int Kind, class R, class... A> struct Hook<Kind, R (STDMETHODCALLTYPE*)(A...)> {
    static inline R (STDMETHODCALLTYPE* real)(A...) = nullptr;
    static R STDMETHODCALLTYPE call(A... a) { ++now[Kind]; return real(a...); }
    static void put(IUnknown* object, int slot) {
        void** table = *reinterpret_cast<void***>(object);
        if (table[slot] == reinterpret_cast<void*>(&call)) return;
        DWORD old = 0;
        VirtualProtect(table + slot, sizeof(void*), PAGE_READWRITE, &old);
        real = reinterpret_cast<R (STDMETHODCALLTYPE*)(A...)>(table[slot]);
        table[slot] = reinterpret_cast<void*>(&call);
        VirtualProtect(table + slot, sizeof(void*), old, &old);
    }
};
// the slots of ID3D12CommandQueue and ID3D12GraphicsCommandList in d3d12.h's own order; from here on every call counts. The device and
// the list stay to the end of the process: the lists' table goes with the last device of the adapter. false = no device, or the
// look at itself failed: a barrier on a list made after the hooks must have been counted
inline bool start(IUnknown* adapter) {
    using Microsoft::WRL::ComPtr;
    using Q = ID3D12CommandQueue; using L = ID3D12GraphicsCommandList; using Res = ID3D12Resource; using At = const D3D12_TEXTURE_COPY_LOCATION*;
    static ComPtr<ID3D12Device> d; static ComPtr<Q> q; static ComPtr<ID3D12CommandAllocator> a, b; static ComPtr<L> l; ComPtr<L> later;
    const D3D12_COMMAND_QUEUE_DESC direct{};
    if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d))) || FAILED(d->CreateCommandQueue(&direct, IID_PPV_ARGS(&q))) ||
        FAILED(d->CreateCommandAllocator(direct.Type, IID_PPV_ARGS(&a))) || FAILED(d->CreateCommandList(0, direct.Type, a.Get(), nullptr, IID_PPV_ARGS(&l)))) return false;
    Hook<kSubmits, void (STDMETHODCALLTYPE*)(Q*, UINT, ID3D12CommandList* const*)>::put(q.Get(), 10);
    Hook<kSignals, HRESULT (STDMETHODCALLTYPE*)(Q*, ID3D12Fence*, UINT64)>::put(q.Get(), 14);
    Hook<kWaits, HRESULT (STDMETHODCALLTYPE*)(Q*, ID3D12Fence*, UINT64)>::put(q.Get(), 15);
    Hook<kDispatches, void (STDMETHODCALLTYPE*)(L*, UINT, UINT, UINT)>::put(l.Get(), 14);
    Hook<kBufferCopies, void (STDMETHODCALLTYPE*)(L*, Res*, UINT64, Res*, UINT64, UINT64)>::put(l.Get(), 15);
    Hook<kTextureCopies, void (STDMETHODCALLTYPE*)(L*, At, UINT, UINT, UINT, At, const D3D12_BOX*)>::put(l.Get(), 16);
    Hook<kWholeCopies, void (STDMETHODCALLTYPE*)(L*, Res*, Res*)>::put(l.Get(), 17);
    Hook<kBarriers, void (STDMETHODCALLTYPE*)(L*, UINT, const D3D12_RESOURCE_BARRIER*)>::put(l.Get(), 26);
    D3D12_RESOURCE_BARRIER any{}; any.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    if (FAILED(d->CreateCommandAllocator(direct.Type, IID_PPV_ARGS(&b))) || FAILED(d->CreateCommandList(0, direct.Type, b.Get(), nullptr, IID_PPV_ARGS(&later)))) return false;
    const long before = now[kBarriers];
    later->ResourceBarrier(1, &any);
    later->Close();
    return now[kBarriers] == before + 1;
}
// the calls since the last line, e.g. once per source frame: "COUNTS <what> submits .. signals .. ..."
inline std::string line(const std::string& what) {
    static Counts last{};
    Counts n{};
    for (int i = 0; i < kKinds; ++i) { const long v = now[i]; n[i] = v - last[i]; last[i] = v; }
    return std::format("COUNTS {} submits {} signals {} waits {} dispatches {} copies {} + {} + {} barriers {}\n", what, n[kSubmits], n[kSignals], n[kWaits],
                       n[kDispatches], n[kBufferCopies], n[kTextureCopies], n[kWholeCopies], n[kBarriers]);
}
}  // namespace gpucounts
