// platform/gpu/adapter.h - the one read of the PC's graphics adapters on Windows (DXGI): each adapter's PCI vendor and device id,
// name, LUID, software flag, driver version, and its family by the one table (logic/auto/caps.h FamilyOf over schema/gpu.json).
// Setup, the filter and its tools list every adapter (GpuAdapters); a host with a D3D11 device reads the adapter behind it
// (AdapterOfDevice) and its video memory now (VideoMemoryOfDevice). Which cards a video can play on, and which of them comes first, is PlayingGpus: the core, the trials, the
// self-test and Setup all ask it. Readers outside this file are counted (scripts/structure.json "graphics adapter read"). This is the GPU before anything has played; once the player has
// measured its Gpu (PushCoreApi.capabilities), that answer wins.
#pragma once
#include <algorithm>
#include <cstdint>
#include <format>
#include <string>
#include <vector>
#include "../../logic/auto/caps.h"
#include <windows.h>
#include <dxgi1_6.h>

namespace pm {

struct GpuAdapter {
    uint32_t vendor = 0, device = 0;   // PCI ids
    uint32_t family = kOtherGpu;       // FamilyOf(vendor, name); no adapter: other GPU
    uint64_t luid = 0;
    bool software = false;             // DXGI_ADAPTER_FLAG_SOFTWARE (WARP)
    std::wstring name;
    uint64_t driver = 0;               // the user-mode driver version (CheckInterfaceSupport); 0 = not known
};
inline uint64_t LuidNumber(const LUID& l) { return (uint64_t(uint32_t(l.HighPart)) << 32) | l.LowPart; }
inline GpuAdapter GpuAdapterOf(const DXGI_ADAPTER_DESC1& d)
{
    return { d.VendorId, d.DeviceId, FamilyOf(d.VendorId, d.Description), LuidNumber(d.AdapterLuid),
             (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0, d.Description };
}
// GpuAdapter::driver as every self-test and note names it ("32.0.15.9140"); "" = not known
inline std::string DriverText(uint64_t v)
{
    LARGE_INTEGER n; n.QuadPart = LONGLONG(v); std::string t;
    if (v) for (const WORD w : { HIWORD(n.HighPart), LOWORD(n.HighPart), HIWORD(n.LowPart), LOWORD(n.LowPart) }) t += (t.empty() ? "" : ".") + std::to_string(w);
    return t;
}
// the card as a refusal names it (logic/components/installed.h On): another card may have the same driver
inline std::string CardText(const GpuAdapter& a) { return std::format("{:04X}:{:04X}", a.vendor, a.device); }
// one adapter's facts and its driver version
inline GpuAdapter GpuAdapterOf(IDXGIAdapter1* a)
{
    DXGI_ADAPTER_DESC1 d{}; a->GetDesc1(&d);
    GpuAdapter g = GpuAdapterOf(d);
    LARGE_INTEGER umd{};
    if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) g.driver = uint64_t(umd.QuadPart);
    return g;
}
// every adapter DXGI lists, in its order (none when there is no factory)
inline std::vector<GpuAdapter> GpuAdapters()
{
    std::vector<GpuAdapter> v;
    IDXGIFactory1* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f)))) return v;
    IDXGIAdapter1* a = nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
        v.push_back(GpuAdapterOf(a)); a->Release();
    }
    f->Release();
    return v;
}
// of these, the cards a video can play on (Windows' software adapter is none), in the order of `fast`; one it does not name comes after, as it stood
inline std::vector<GpuAdapter> PlayingOf(std::vector<GpuAdapter> all, const std::vector<uint64_t>& fast)
{
    std::erase_if(all, [](const GpuAdapter& a) { return a.software; });
    std::stable_sort(all.begin(), all.end(), [&](const GpuAdapter& a, const GpuAdapter& b) { return std::find(fast.begin(), fast.end(), a.luid) < std::find(fast.begin(), fast.end(), b.luid); });
    return all;
}
// of this PC, the fast one first, as Windows ranks them: a laptop lists its integrated card first and plays on the other. A Windows without that ranking: its plain order
inline std::vector<GpuAdapter> PlayingGpus()
{
    std::vector<uint64_t> fast; IDXGIFactory6* f = nullptr; IDXGIAdapter1* a = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
        for (UINT i = 0; SUCCEEDED(f->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a))); i++) {
            DXGI_ADAPTER_DESC1 d{}; if (SUCCEEDED(a->GetDesc1(&d))) fast.push_back(LuidNumber(d.AdapterLuid));
            a->Release();
        }
        f->Release();
    }
    return PlayingOf(GpuAdapters(), fast);
}
// the card a video plays on when nobody names one; none: an empty one
inline GpuAdapter FirstGpu() { const std::vector<GpuAdapter> v = PlayingGpus(); return v.empty() ? GpuAdapter{} : v.front(); }
// the adapter behind a D3D11 device (the player's or the decoder's: the one Auto judges, not DXGI's first); false: none
inline bool AdapterOfDevice(IUnknown* dev, GpuAdapter& out)
{
    IDXGIDevice* dx = nullptr; IDXGIAdapter* ad = nullptr; IDXGIAdapter1* ad1 = nullptr;
    const bool ok = dev && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&ad)) &&
                    SUCCEEDED(ad->QueryInterface(IID_PPV_ARGS(&ad1)));
    if (ok) out = GpuAdapterOf(ad1);
    for (IUnknown* p : { static_cast<IUnknown*>(ad1), static_cast<IUnknown*>(ad), static_cast<IUnknown*>(dx) }) if (p) p->Release();
    return ok;
}
// an adapter's local video memory as the OS budgets it now (QueryVideoMemoryInfo); false: not known
inline bool VideoMemoryOf(IDXGIAdapter* ad, uint64_t& budget, uint64_t& usage)
{
    IDXGIAdapter3* ad3 = nullptr; DXGI_QUERY_VIDEO_MEMORY_INFO mi{};
    const bool ok = ad && SUCCEEDED(ad->QueryInterface(IID_PPV_ARGS(&ad3))) && SUCCEEDED(ad3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi));
    if (ad3) ad3->Release();
    if (ok) { budget = mi.Budget; usage = mi.CurrentUsage; }
    return ok;
}
// the adapter with that LUID, the caller releases it; null: none
inline IDXGIAdapter* AdapterWithLuid(uint64_t luid)
{
    IDXGIFactory4* f = nullptr; IDXGIAdapter* ad = nullptr;
    const LUID l{ DWORD(luid), LONG(luid >> 32) };
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) && FAILED(f->EnumAdapterByLuid(l, IID_PPV_ARGS(&ad)))) ad = nullptr;
    if (f) f->Release();
    return ad;
}
// its description; luid 0: the first card's. false: none, or Windows' software adapter, which only a test that names it takes
inline bool AdapterDesc(uint64_t luid, DXGI_ADAPTER_DESC1& out, bool software = false)
{
    if (!luid) luid = FirstGpu().luid;
    IDXGIAdapter* ad = luid ? AdapterWithLuid(luid) : nullptr; IDXGIAdapter1* ad1 = nullptr; DXGI_ADAPTER_DESC1 d{};
    const bool ok = ad && SUCCEEDED(ad->QueryInterface(IID_PPV_ARGS(&ad1))) && SUCCEEDED(ad1->GetDesc1(&d)) && (software || !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE));
    if (ok) out = d;
    for (IUnknown* p : { static_cast<IUnknown*>(ad1), static_cast<IUnknown*>(ad) }) if (p) p->Release();
    return ok;
}
// of it (a D3D12 device names its adapter so)
inline bool VideoMemoryOfAdapter(uint64_t luid, uint64_t& budget, uint64_t& usage)
{
    IDXGIAdapter* ad = AdapterWithLuid(luid);
    const bool ok = VideoMemoryOf(ad, budget, usage);
    if (ad) ad->Release();
    return ok;
}
// of a D3D11 device's adapter
inline bool VideoMemoryOfDevice(IUnknown* dev, uint64_t& budget, uint64_t& usage)
{
    IDXGIDevice* dx = nullptr; IDXGIAdapter* ad = nullptr;
    const bool ok = dev && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&ad)) && VideoMemoryOf(ad, budget, usage);
    for (IUnknown* p : { static_cast<IUnknown*>(ad), static_cast<IUnknown*>(dx) }) if (p) p->Release();
    return ok;
}
// bytes that stay free on the card when something of ours that a film can do without takes memory: the player, its decoder and other programs take more while it plays
inline constexpr uint64_t kVideoMemoryLeft = 1024ull << 20;
// the same as a reader to hand on (GraphMemory, platform/core/change_over.h); the device outlives it
inline auto VideoMemoryReader(IUnknown* dev) { return [dev](uint64_t& budget, uint64_t& usage) { return VideoMemoryOfDevice(dev, budget, usage); }; }

}  // namespace pm
