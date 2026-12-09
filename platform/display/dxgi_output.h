// The one DXGI output walk of the display module (Windows): a screen's reported luminance from DXGI_OUTPUT_DESC1
// (MaxLuminance / MaxFullFrameLuminance / MinLuminance; Microsoft: "usually come from the EDID ... or sometimes from an
// override"). A NEW factory per call (an old one keeps stale output data). Read-only. Used by the filter's display peak
// (PushMpcFilter ItmDisplay) and the HDR profile pin's post-write read (hdr_profile.h DxgiPeak).
#pragma once
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi1_6.h>
#include <cwchar>
#pragma comment(lib, "dxgi.lib")

namespace pm::display {

inline constexpr float kFullFrameFloorNits = 50.0f;   // a reported full-frame luminance below this is not plausible
inline constexpr float kBlackCeilingNits = 50.0f;     // a reported black level at or above this is not plausible
struct OutputLuminance {
    double raw = -1;               // MaxLuminance as reported; -1 = no output matched
    double peakNits = 0, fullFrameNits = 0, minNits = 0;   // validated; 0 = not reported
};
// The output that shows monitor `mon` (when not null) or GDI source `gdi` (when not null). Validity: peak 100..10000,
// full-frame 50..peak, minimum above 0 and below 50; anything else reads 0 (no peak known).
inline OutputLuminance ReadOutputLuminance(HMONITOR mon, const wchar_t* gdi = nullptr)
{
    OutputLuminance r;
    IDXGIFactory1* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f)))) return r;
    IDXGIAdapter1* ad = nullptr;
    for (UINT i = 0; r.raw < 0 && f->EnumAdapters1(i, &ad) == S_OK; ++i) {
        IDXGIOutput* o = nullptr;
        for (UINT j = 0; r.raw < 0 && ad->EnumOutputs(j, &o) == S_OK; ++j) {
            IDXGIOutput6* o6 = nullptr; DXGI_OUTPUT_DESC1 d = {};
            if (SUCCEEDED(o->QueryInterface(__uuidof(IDXGIOutput6), reinterpret_cast<void**>(&o6))) && SUCCEEDED(o6->GetDesc1(&d))
                && ((mon && d.Monitor == mon) || (gdi && !std::wcscmp(d.DeviceName, gdi)))) {
                r.raw = d.MaxLuminance;
                if (d.MaxLuminance >= 100.0f && d.MaxLuminance <= 10000.0f) {
                    r.peakNits = d.MaxLuminance;
                    r.fullFrameNits = d.MaxFullFrameLuminance >= kFullFrameFloorNits && d.MaxFullFrameLuminance <= d.MaxLuminance ? d.MaxFullFrameLuminance : 0.0;
                    r.minNits = d.MinLuminance > 0.0f && d.MinLuminance < kBlackCeilingNits ? d.MinLuminance : 0.0;
                }
            }
            if (o6) o6->Release();
            o->Release();
        }
        ad->Release();
    }
    f->Release();
    return r;
}

}  // namespace pm::display
#endif
