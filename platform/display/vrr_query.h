// What the display's driver says about VRR for the window's display (NVIDIA: NVAPI + the driver profile; AMD: ADL FreeSync; Intel:
// IGCL Adaptive Sync): facts only. Both Windows readers, AskVrr (reader.h) and VrrActive (vrr_active.h), decide over them by the one
// rule, logic/vrr/policy.h DecideWin.
#pragma once
#include "../../base/env.h"   // the one environment reader
#include "../os/win.h"   // windows.h lean, without min / max
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <vector>
#include "../../logic/vrr/policy.h"
#include "../gpu/nvidia/nvapi.h"
#include "../gpu/nvidia/drs_profile.h"
#include "../gpu/intel/igcl.h"
#include "hdr_watch.h"   // ReadActiveDisplays: the one walk that knows a screen's target id
#include "screen_look.h"   // Windows' own facts of the screen
namespace pm {
// ------------------------------------------------------------------------------------------------ VRR (G-SYNC)
// Whether variable refresh is active for the display MPC-HC's window is on. NVIDIA: NVAPI (System32 nvapi64.dll, no SDK
// header or runtime shipped; function IDs and layouts from NVIDIA's MIT nvapi headers, as PushFPS's NvidiaVrr.h):
//   NvAPI_Disp_GetVRRInfo on the display's ID: bIsVRREnabled / bIsDisplayInVRRMode = VRR is running now;
//   NvAPI_DISP_GetMonitorCapabilities: the monitor supports VRR in the applied mode;
//   the driver profile (DRS) for mpc-hc64.exe, else the global one: two G-SYNC SCOPE values, both 0 off, 1 fullscreen
//   only, 2 fullscreen and windowed (PushFPS docs\NVIDIA_GSYNC_PROFILE_2026-11-14.md; Profile Inspector names):
//     VRR_MODE        0x1194F158 "GSYNC - Application Mode",
//     VRRREQUESTSTATE 0x1094F1F7 "GSYNC - Global Mode".
// The effective scope is the smaller of the two (each missing value = the driver default 1, fullscreen only). VRR
// counts as active when the monitor supports it in its mode and the scope covers the window: scope 2, or scope 1 with
// MPC-HC's window covering its monitor. The driver's "running" flag is display-wide, so it only confirms that
// prediction (it is not a signal of its own). Fullscreen <-> windowed during playback: the display reader (reader.h) sees
// it and asks again (pm::Display::operator== includes vrr), so a toggle re-runs the decision once.
// Windows' own "Variable refresh rate" switch (DirectXUserGlobalSettings VRROptimizeEnable) only lets older DirectX 11
// games use VRR. MPC Video Renderer presents with a flip-model swap chain only with its "Use Flip model" setting on or
// with HDR output; otherwise it uses a blt swap chain (DXGI_SWAP_EFFECT_DISCARD, Present(1, 0), no tearing flag), so
// windowed VRR then rests on the NVIDIA "fullscreen and windowed" scope (whether that Windows switch upgrades its blt
// swap chain to flip is not verified). It is logged.
// AMD (since PushFPS 4.5.3's PushFreeSync.h / PushAmdAdl.h, the same queries): AMD's Display Library (System32
// atiadlxx.dll) gives the display's FreeSync capability and whether FreeSync is switched on in AMD Software. It cannot
// say whether a flip is shown in VRR right now and has no per-program scope, so the NVIDIA rule's driver default is
// used: VRR counts as active when FreeSync is on and usable in the applied mode and MPC-HC's window covers its monitor
// (FreeSync engages for fullscreen flip presentation). Also asked when NVAPI does not know the display (a display on
// an AMD card next to an NVIDIA one). Intel (igcl.h): the same rule over Adaptive Sync, when Intel's adapter drives the display.

// AMD FreeSync as ADL answers it (PushFPS PushFreeSync.h pushFreeSyncFrom): capStatus / stateStatus ADL return codes
// (0 = ADL_OK; a display without FreeSync makes the driver refuse the capability query), caps the capability bits
// (ADL_FREESYNC_CAP_DISPLAYSUPPORTED 1<<2, ADL_FREESYNC_CAP_CURRENTMODESUPPORTED 1<<3), useCases the use cases
// FreeSync is switched on for (0 = off)
inline vrr::DisplaySync FreeSyncFrom(int capStatus, int caps, int stateStatus, int useCases)
{
    vrr::DisplaySync s;
    if (capStatus != 0) return s;
    s.supported = (caps & (1 << 2)) != 0;
    s.usableInMode = (caps & (1 << 3)) != 0;
    s.switchedOn = s.supported && s.usableInMode && stateStatus == 0 && useCases != 0;
    return s;
}
namespace detail {
// the player's program as the VRR module reads it (vrr::ReadNvProgram over NvApiIo), kept for 10 s (fast start): loading the
// driver's profile database takes 100-250 ms, and a connection asks for the display three times within a second; a change
// in the NVIDIA Control Panel or by PushMPC's windowed-VRR apply shows within 10 s
inline vrr::NvProgram NvProgramCached(const std::wstring& exe)
{
    static std::mutex lock;
    static ULONGLONG at = 0;
    static vrr::NvProgram cached;
    static std::wstring cachedExe;
    std::lock_guard<std::mutex> lk(lock);
    if (!at || GetTickCount64() - at >= 10000 || cachedExe != exe) {
        cached = {}; const nvp::Api a = nvp::Load();
        if (const auto ses = NvSession::Open(a)) cached = vrr::ReadNvProgram(*ses, ses->Find(exe));
        at = GetTickCount64(); cachedExe = exe;
    }
    return cached;
}
// AMD Display Library, as PushFPS's PushAmdAdl.h: structure layouts and entry points from AMD's public ADL interface
// (GPUOpen display-library adl_structures.h / adl_defines.h, MIT; no SDK file shipped). System32 copy only, pinned,
// one context; read only. PUSHMPC_NO_AMD_ADL=1 (or PushFPS's VEYRA_NO_AMD_ADL=1) skips it.
namespace adl {
struct Adapter {
    int size, index; char udid[256]; int bus, device, function, vendor;
    char adapterName[256], displayName[256]; int present, exist;
    char driverPath[256], driverPathExt[256], pnp[256]; int osDisplayIndex;
};
struct Display {
    int logical, physical, logicalAdapter, physicalAdapter, controller;
    char name[256], manufacturer[256]; int type, outputType, connector, mask, value;
};
struct Cap { int caps, minMicroHz, maxMicroHz; unsigned char label; char reserved[3]; int reservedEx[4]; };
static_assert(sizeof(Adapter) == 1572 && sizeof(Display) == 552 && sizeof(Cap) == 32, "ADL layouts");
struct Library {
    using Alloc = void*(__stdcall*)(int);
    using Create = int(__cdecl*)(Alloc, int, void**);
    using Count = int(__cdecl*)(void*, int*);
    using Adapters = int(__cdecl*)(void*, Adapter*, int);
    using Displays = int(__cdecl*)(void*, int, int*, Display**, int);
    using GetCap = int(__cdecl*)(void*, int, int, Cap*);
    using GetState = int(__cdecl*)(void*, int, int, int*, int*, int*, int*);
    void* context = nullptr; Count count = nullptr; Adapters adapters = nullptr; Displays displays = nullptr;
    GetCap getCap = nullptr; GetState getState = nullptr;
    bool ready() const { return context && count && adapters && displays && getCap && getState; }
};
inline void* __stdcall Allocate(int size) { return size > 0 ? std::malloc(size_t(size)) : nullptr; }
inline const Library& Lib()
{
    static const Library lib = [] {
        Library l;
        wchar_t skip[4]{};
        if ((pm_env_w(L"PUSHMPC_NO_AMD_ADL", skip, 4) && skip[0] == L'1') || (pm_env_w(L"VEYRA_NO_AMD_ADL", skip, 4) && skip[0] == L'1')) return l;
        wchar_t sys[MAX_PATH]{};
        const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return l;
        HMODULE m = LoadLibraryExW((std::wstring(sys) + L"\\atiadlxx.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return l;
        HMODULE pinned = nullptr; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(m), &pinned);
        auto create = reinterpret_cast<Library::Create>(GetProcAddress(m, "ADL2_Main_Control_Create"));
        Library t;
        t.count = reinterpret_cast<Library::Count>(GetProcAddress(m, "ADL2_Adapter_NumberOfAdapters_Get"));
        t.adapters = reinterpret_cast<Library::Adapters>(GetProcAddress(m, "ADL2_Adapter_AdapterInfo_Get"));
        t.displays = reinterpret_cast<Library::Displays>(GetProcAddress(m, "ADL2_Display_DisplayInfo_Get"));
        t.getCap = reinterpret_cast<Library::GetCap>(GetProcAddress(m, "ADL2_Display_FreeSync_Cap"));
        t.getState = reinterpret_cast<Library::GetState>(GetProcAddress(m, "ADL2_Display_FreeSyncState_Get"));
        if (!create || !t.count || !t.adapters || !t.displays || !t.getCap || !t.getState) return l;
        void* context = nullptr;
        if (create(&Allocate, 1, &context) != 0 || !context) return l;   // 1 = connected adapters only
        t.context = context;
        return t;
    }();
    return lib;
}
// FreeSync of the display with this GDI name (MONITORINFOEXW::szDevice); false = the AMD driver does not know it
inline bool QueryFreeSync(const wchar_t* gdiDevice, vrr::DisplaySync& out)
{
    const Library& lib = Lib();
    if (!lib.ready() || !gdiDevice || !gdiDevice[0]) return false;
    char device[CCHDEVICENAME * 2]{};
    if (!WideCharToMultiByte(CP_ACP, 0, gdiDevice, -1, device, int(sizeof(device)), nullptr, nullptr)) return false;
    int count = 0;
    if (lib.count(lib.context, &count) != 0 || count <= 0 || count > 64) return false;
    std::vector<Adapter> list(static_cast<size_t>(count));
    for (auto& a : list) { std::memset(&a, 0, sizeof(a)); a.size = int(sizeof(Adapter)); }
    if (lib.adapters(lib.context, list.data(), int(sizeof(Adapter)) * count) != 0) return false;
    for (auto& a : list) {
        a.displayName[sizeof(a.displayName) - 1] = 0;
        if (std::strcmp(a.displayName, device) != 0) continue;
        int n = 0; Display* info = nullptr; int display = -1;
        if (lib.displays(lib.context, a.index, &n, &info, 0) == 0 && info && n > 0 && n <= 64)
            for (int i = 0; i < n; ++i)
                if (info[i].logicalAdapter == a.index && (info[i].value & 0x3) == 0x3) { display = info[i].logical; break; }   // connected | mapped
        std::free(info);
        if (display < 0) continue;
        Cap cap{}; int useCases = 0, defaults = 0, minHz = 0, maxHz = 0;
        const int capStatus = lib.getCap(lib.context, a.index, display, &cap);
        const int stateStatus = capStatus == 0 ? lib.getState(lib.context, a.index, display, &useCases, &defaults, &minHz, &maxHz) : capStatus;
        out = FreeSyncFrom(capStatus, cap.caps, stateStatus, useCases);
        return true;
    }
    return false;
}
}  // namespace adl
}  // namespace detail
// the PCI vendor of the adapter that drives this display (0 = not found)
inline uint16_t DisplayVendor(const MONITORINFOEXW& mi)
{
    DISPLAY_DEVICEW dd{}; dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i, dd = DISPLAY_DEVICEW{}, dd.cb = sizeof(dd))
        if (wcscmp(dd.DeviceName, mi.szDevice) == 0) return vrr::VendorFromDeviceId(dd.DeviceID);
    return 0;
}
// Intel's Adaptive Sync of this display; false = another vendor's adapter drives it, or Intel's driver does not know it
inline bool QueryIntelSync(const MONITORINFOEXW& mi, vrr::DisplaySync& out)
{
    if (DisplayVendor(mi) != vrr::kVenIntel || !igcl::Lib().ready()) return false;
    uint32_t target = 0;
    for (const auto& a : hdr::ReadActiveDisplays()) if (a.facts.desktop.left == mi.rcMonitor.left && a.facts.desktop.top == mi.rcMonitor.top) { target = a.targetId; break; }
    return igcl::AdaptiveSyncOf(igcl::Lib(), target, out);
}
// NVIDIA's facts; false: NVAPI does not answer for this display, and f.none says why
inline bool QueryNvidia(const MONITORINFOEXW& mi, vrr::WinProbeFacts& f)
{
    auto q = detail::NvApi();
    if (!q) { f.none = L"NVAPI unavailable: fixed refresh assumed"; return false; }
    auto idByName = reinterpret_cast<int(__cdecl*)(const char*, uint32_t*)>(q(0xAE457190));
    struct Info { uint32_t version, flags, reserved[4]; };
    auto getVrr = reinterpret_cast<int(__cdecl*)(uint32_t, Info*)>(q(0xDF8FDA57));
    struct Caps { uint32_t version; uint16_t size; uint32_t infoType, connectorType; uint8_t valid; uint8_t data[49]; };
    static_assert(sizeof(Caps) == 68, "NV_MONITOR_CAPABILITIES_V1");
    auto getCaps = reinterpret_cast<int(__cdecl*)(uint32_t, Caps*)>(q(0x3B05C7E1));
    char name[CCHDEVICENAME * 2]{};
    WideCharToMultiByte(CP_ACP, 0, mi.szDevice, -1, name, int(sizeof(name)), nullptr, nullptr);
    uint32_t id = 0;
    if (!idByName || !getVrr || idByName(name, &id) != 0) { f.none = L"NVAPI does not know this display: fixed refresh assumed"; return false; }
    Info info{}; info.version = uint32_t(sizeof(Info)) | (1u << 16);
    if (getVrr(id, &info) != 0) { f.none = L"NVAPI VRR query failed: fixed refresh assumed"; return false; }
    f.nvRunning = (info.flags & 1u) || (info.flags & 16u);
    f.nvPossible = (info.flags & 2u) || (info.flags & 4u);
    if (getCaps) { Caps c{}; c.version = uint32_t(sizeof(Caps)) | (1u << 16); c.size = uint16_t(sizeof(Caps)); c.infoType = 0x1002;
                   if (getCaps(id, &c) == 0 && (c.valid & 1u)) f.nvCaps = (c.data[0] & 1u) && (c.data[0] & 16u); }
    wchar_t exe[MAX_PATH]{}; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const vrr::NvProgram np = detail::NvProgramCached(exe);
    f.scope = np.Scope();
    auto v = [](int x) { return x < 0 ? std::wstring(L"default") : std::to_wstring(x); };
    f.values = std::format(L": application mode {}, global mode {}, override {}{}", v(np.mode), v(np.request), v(np.appOverride), np.f.gated ? L", NVIDIA's gate keeps G-SYNC off" : L"");
    return true;
}
// The facts for the window's display: NVIDIA's driver first where asked for (nvidia), else AMD's, else Intel's
inline vrr::WinProbeFacts ProbeVrr(HWND wnd, const MONITORINFOEXW& mi, bool nvidia)
{
    vrr::WinProbeFacts f; f.windowKnown = wnd != nullptr;
    f.none = L"not detected on this GPU (no NVIDIA, AMD or Intel driver answered for this display): fixed refresh assumed";
    if (nvidia && QueryNvidia(mi, f)) f.driver = vrr::Backend::NvDrs;
    else if (detail::adl::QueryFreeSync(mi.szDevice, f.sync)) f.driver = vrr::Backend::AmdAdl;
    else if (QueryIntelSync(mi, f.sync)) f.driver = vrr::Backend::IntelIgcl;
    return f;
}
// The driver's half: variable refresh. vrrMode: the user's override (Auto = detect); nvidia: the GPU is NVIDIA (VRR detection through NVAPI)
inline void AskVrr(Display& d, HWND wnd, const MONITORINFOEXW& mi, VrrMode vrrMode, bool nvidia)
{
    if (vrrMode == VrrMode::On) { d.vrr = true; d.vrrKnown = true; d.vrrHow = L"assumed (your setting)"; }
    else if (vrrMode == VrrMode::Off) { d.vrr = false; d.vrrKnown = true; d.vrrHow = L"fixed refresh assumed (your setting)"; }
    else {
        const vrr::WinProbeFacts f = ProbeVrr(wnd, mi, nvidia); const vrr::VrrView v = vrr::DecideWin(f, WindowFullscreen(wnd, mi));
        d.vrr = v.active == vrr::Tri::Yes; d.vrrKnown = f.driver != vrr::Backend::Unset; d.vrrHow = v.how; d.vrrCapable = vrr::WinCapable(f); d.vrrReach = vrr::WinReach(f);
    }
}
inline Display QueryDisplay(HWND wnd, VrrMode vrrMode = VrrMode::Auto, bool nvidia = true)
{
    ScreenLook l = LookAtScreen(wnd);
    if (l.mon) AskVrr(l.d, wnd, l.mi, vrrMode, nvidia);
    return l.d;
}
}  // namespace pm
