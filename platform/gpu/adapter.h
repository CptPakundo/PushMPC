// platform/gpu/adapter.h - the one read of the PC's graphics adapters on Windows (DXGI): each adapter's PCI vendor and device id,
// name, LUID, software flag, and its family by the one table (logic/auto/caps.h FamilyOf over schema/gpu.json). Setup lists every
// adapter (GpuAdapters); a host with a D3D11 device reads the adapter behind it (AdapterOfDevice). Facts only: which adapter a
// reader means, and which ones it skips, stay the reader's. This is the GPU before anything has played; once the player has
// measured its Gpu (pushcore_capabilities), that answer wins.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "../../logic/auto/caps.h"
#include <windows.h>
#include <dxgi.h>

namespace pm {

struct GpuAdapter {
    uint32_t vendor = 0, device = 0;   // PCI ids
    uint32_t family = kOtherGpu;       // FamilyOf(vendor, name); no adapter: other GPU
    uint64_t luid = 0;
    bool software = false;             // DXGI_ADAPTER_FLAG_SOFTWARE (WARP)
    std::wstring name;
};
inline GpuAdapter GpuAdapterOf(const DXGI_ADAPTER_DESC1& d)
{
    return { d.VendorId, d.DeviceId, FamilyOf(d.VendorId, d.Description), (uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart,
             (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0, d.Description };
}
// every adapter DXGI lists, in its order (none when there is no factory)
inline std::vector<GpuAdapter> GpuAdapters()
{
    std::vector<GpuAdapter> v;
    IDXGIFactory1* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f)))) return v;
    IDXGIAdapter1* a = nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d{}; a->GetDesc1(&d); a->Release();
        v.push_back(GpuAdapterOf(d));
    }
    f->Release();
    return v;
}
// the adapter behind a D3D11 device (the player's or the decoder's: the one Auto judges, not DXGI's first); false: none
inline bool AdapterOfDevice(IUnknown* dev, GpuAdapter& out)
{
    IDXGIDevice* dx = nullptr; IDXGIAdapter* ad = nullptr; IDXGIAdapter1* ad1 = nullptr; DXGI_ADAPTER_DESC1 d{};
    const bool ok = dev && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&ad)) &&
                    SUCCEEDED(ad->QueryInterface(IID_PPV_ARGS(&ad1))) && SUCCEEDED(ad1->GetDesc1(&d));
    for (IUnknown* p : { static_cast<IUnknown*>(ad1), static_cast<IUnknown*>(ad), static_cast<IUnknown*>(dx) }) if (p) p->Release();
    if (ok) out = GpuAdapterOf(d);
    return ok;
}

}  // namespace pm
