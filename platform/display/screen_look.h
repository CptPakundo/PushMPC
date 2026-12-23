// What Windows and the driver say of the screen a window is on, asked once on the caller's thread. reader.h keeps asking.
#pragma once
#include <cwchar>
#include <optional>
#include <vector>
#include "../../logic/auto/plan_types.h"   // Display, VrrMode
#include "../../logic/display/identity.h"   // PresentRate
#include "../os/power.h"
#include "vrr_query.h"

namespace pm {

// The rate frames are shown at on path i's screen (display::PresentRate). Several screens showing one picture: Windows lists the one that leads first
inline std::optional<display::Rational> RateOf(const std::vector<DISPLAYCONFIG_PATH_INFO>& paths, size_t i)
{
    std::vector<display::DisplayFacts> live;
    const auto& me = paths[i].sourceInfo;
    for (const auto& p : paths) if (p.sourceInfo.id == me.id && p.sourceInfo.adapterId.LowPart == me.adapterId.LowPart && p.sourceInfo.adapterId.HighPart == me.adapterId.HighPart) {
        display::DisplayFacts f; f.mirrorGroup = "one picture"; f.syncSource = live.empty();
        f.refresh = { p.targetInfo.refreshRate.Numerator, p.targetInfo.refreshRate.Denominator };
        live.push_back(std::move(f));
    }
    return display::PresentRate(0, live);
}
// Windows' own facts of the screen the window is on (no window: the primary screen). No driver call. mon null = Windows names no screen.
struct ScreenLook { Display d; HMONITOR mon = nullptr; MONITORINFOEXW mi = {}; };
inline ScreenLook LookAtScreen(HWND wnd)
{
    ScreenLook l; Display& d = l.d;
    l.mon = wnd ? MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    l.mi.cbSize = sizeof(l.mi);
    if (!GetMonitorInfoW(l.mon, &l.mi)) { l.mon = nullptr; return l; }
    DEVMODEW dm = {}; dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(l.mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
        d.width = dm.dmPelsWidth; d.height = dm.dmPelsHeight;
        if (dm.dmDisplayFrequency > 1) { d.refreshHz = dm.dmDisplayFrequency; d.refreshRead = true; }
    }
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS && np) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) == ERROR_SUCCESS) {
            paths.resize(np);
            for (UINT32 i = 0; i < np; ++i) {
                const auto& p = paths[i];
                DISPLAYCONFIG_SOURCE_DEVICE_NAME sn = {};
                sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; sn.header.size = sizeof(sn);
                sn.header.adapterId = p.sourceInfo.adapterId; sn.header.id = p.sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS || wcscmp(sn.viewGdiDeviceName, l.mi.szDevice) != 0) continue;
                if (const auto r = RateOf(paths, i)) { d.refreshHz = double(r->num) / r->den; d.refreshRead = true; }
                DISPLAYCONFIG_TARGET_DEVICE_NAME tn = {};
                tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME; tn.header.size = sizeof(tn);
                tn.header.adapterId = p.targetInfo.adapterId; tn.header.id = p.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS && tn.monitorFriendlyDeviceName[0]) d.name = tn.monitorFriendlyDeviceName;
                DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac = {};
                ac.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO; ac.header.size = sizeof(ac);
                ac.header.adapterId = p.targetInfo.adapterId; ac.header.id = p.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&ac.header) == ERROR_SUCCESS) { d.hdr = ac.advancedColorEnabled && !ac.wideColorEnforced; d.bitsPerColor = int(ac.bitsPerColorChannel); d.hdrRead = true; }
                break;
            }
        }
    }
    d.fullscreen = WindowFullscreen(wnd, l.mi);
    d.battery = platform::OnBattery();
    return l;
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
