// platform/gpu/adapter.h - the one read of the PC's graphics adapters on Windows (DXGI): each adapter's PCI vendor and device id,
// name, LUID, software flag, driver version, and its family by the one table (logic/auto/caps.h FamilyOf over schema/gpu.json).
// Setup, the filter and its tools list every adapter (GpuAdapters); a host with a D3D11 device reads the adapter behind it
// (AdapterOfDevice) and its video memory now (VideoMemoryOfDevice). Readers outside this file are counted (scripts/structure.json "graphics adapter read"). Facts only: which adapter a
// reader means, and which ones it skips, stay the reader's. This is the GPU before anything has played; once the player has
// measured its Gpu (pushcore_capabilities), that answer wins.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "../../logic/auto/caps.h"
#include <windows.h>
#include <dxgi1_4.h>

namespace pm {

struct GpuAdapter {
    uint32_t vendor = 0, device = 0;   // PCI ids
    uint32_t family = kOtherGpu;       // FamilyOf(vendor, name); no adapter: other GPU
    uint64_t luid = 0;
    bool software = false;             // DXGI_ADAPTER_FLAG_SOFTWARE (WARP)
    std::wstring name;
    uint64_t driver = 0;               // the user-mode driver version (CheckInterfaceSupport); 0 = not known
};
inline GpuAdapter GpuAdapterOf(const DXGI_ADAPTER_DESC1& d)
{
    return { d.VendorId, d.DeviceId, FamilyOf(d.VendorId, d.Description), (uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart,
             (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0, d.Description };
}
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
// the GPU named before anything has played: the first hardware adapter (Windows' software adapter skipped); none: an empty one
inline GpuAdapter FirstGpu()
{
    for (const GpuAdapter& a : GpuAdapters()) if (!a.software) return a;
    return {};
}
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
// the local video memory of a D3D11 device's adapter as the OS budgets it now (QueryVideoMemoryInfo); false: not known
inline bool VideoMemoryOfDevice(IUnknown* dev, uint64_t& budget, uint64_t& usage)
{
    IDXGIDevice* dx = nullptr; IDXGIAdapter* ad = nullptr; IDXGIAdapter3* ad3 = nullptr; DXGI_QUERY_VIDEO_MEMORY_INFO mi{};
    const bool ok = dev && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&ad)) &&
                    SUCCEEDED(ad->QueryInterface(IID_PPV_ARGS(&ad3))) && SUCCEEDED(ad3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi));
    for (IUnknown* p : { static_cast<IUnknown*>(ad3), static_cast<IUnknown*>(ad), static_cast<IUnknown*>(dx) }) if (p) p->Release();
    if (ok) { budget = mi.Budget; usage = mi.CurrentUsage; }
    return ok;
}

}  // namespace pm
