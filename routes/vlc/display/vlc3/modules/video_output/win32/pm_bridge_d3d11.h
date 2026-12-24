// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC: what the Direct3D 11 output asks of pm_pushcore.dll (pm_pcsr_d3d11, pm_hdr_d3d11): the one load, a stream as the bridge takes it,
// and the window's screen.
#pragma once
#include <algorithm>
#include <string>
#include <vlc_common.h>
#include <vlc_es.h>
#include <vlc_variables.h>
#include "pm_pushcore.h"        // routes/vlc/pushcore_bridge: the bridge's C interface (no link dependency)
#include "pm_pcsr_core.h"       // routes/vlc/pushcore_bridge: BridgeFns
#include "../../../../../../../platform/display/screen_look.h"   // LookAtScreen: Windows' own facts of a window's screen

namespace pmv {

struct Bridge {
    bool tried = false;
    HMODULE dll = nullptr;
    uint32_t abi = 2;
    pmpc::BridgeFns fns;
};
inline Bridge B;                         // never unloaded: pushcore stays warm for the next file
inline SRWLOCK lockB = SRWLOCK_INIT;

inline pm::ScreenLook (*LookAt)(HWND) = pm::LookAtScreen;   // a test says it itself

inline constexpr uint32_t kOldestAbi = 3;   // with the upscaler and the settings update

// pm_pushcore.dll next to this plugin (as the PushMPC filter loads it); false with the reason
inline bool LoadBridge(std::string &why)
{
    AcquireSRWLockExclusive(&lockB);
    if (!B.tried) {
        B.tried = true;
        HMODULE self = nullptr;
        wchar_t path[MAX_PATH * 2];
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(reinterpret_cast<void *>(&LoadBridge)), &self) &&
            GetModuleFileNameW(self, path, MAX_PATH * 2)) {
            wchar_t *slash = wcsrchr(path, L'\\');
            if (slash && size_t(slash + 1 - path) + 16 < MAX_PATH * 2) {
                wcscpy(slash + 1, L"pm_pushcore.dll");
                B.dll = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            }
        }
        if (B.dll) {
            B.fns = pmpc::BridgeFns::From(B.dll);
            const auto abiFn = reinterpret_cast<pm_pc_abi_fn>(reinterpret_cast<void *>(GetProcAddress(B.dll, "pm_pc_abi")));
            B.abi = abiFn && B.fns.update && B.fns.output ? std::min<uint32_t>(abiFn(), PM_PC_ABI) : 2u;
        }
    }
    bool ok = false;
    if (!B.dll) why = "pm_pushcore.dll is not next to the plugin";
    else if (!B.fns.open || !B.fns.push || !B.fns.pollTex || !B.fns.close || !B.fns.describe) why = "pm_pushcore.dll has no zero-copy path";
    else if (B.abi < kOldestAbi) why = "pm_pushcore.dll is older than ABI 3 (no upscaler, no settings update)";
    else ok = true;
    ReleaseSRWLockExclusive(&lockB);
    return ok;
}

// the screen the video window is on (its mode, in pixels), at least the window
inline void ScreenOf(HWND wnd, unsigned &w, unsigned &h)
{
    HMONITOR mon = MonitorFromWindow(wnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    if (mon && GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
        w = std::max<unsigned>(w, dm.dmPelsWidth); h = std::max<unsigned>(h, dm.dmPelsHeight);
    } else if (mon && GetMonitorInfoW(mon, &mi)) {
        w = std::max<unsigned>(w, unsigned(mi.rcMonitor.right - mi.rcMonitor.left));
        h = std::max<unsigned>(h, unsigned(mi.rcMonitor.bottom - mi.rcMonitor.top));
    }
}
// the stream, its visible picture at bits per channel (matrix: from the stream, else its size)
inline pm_pc_cfg StreamCfg(vlc_object_t *o, const video_format_t *src, int bits)
{
    const unsigned w = src->i_visible_width, h = src->i_visible_height;
    constexpr int kBt709 = 1, kBt601 = 6, kBt2020 = 9, kPq = 16, kHlg = 18, kStudio = 1, kFull = 2;   // H.273's codes; the bridge's range
    constexpr unsigned kHdW = 1024, kHdH = 600, kUhdW = 3200, kUhdH = 1800;
    const bool hd = w >= kHdW || h >= kHdH, uhd = w >= kUhdW || h >= kUhdH;
    pm_pc_cfg c = {};
    c.abi = PM_PC_ABI; c.struct_size = sizeof(c);
    c.width = w; c.height = h; c.bits = bits;
    c.fps_num = int(src->i_frame_rate); c.fps_den = int(src->i_frame_rate_base);
    c.matrix = src->space == COLOR_SPACE_BT2020 ? kBt2020 : src->space == COLOR_SPACE_BT601 ? kBt601 :
               src->space == COLOR_SPACE_BT709 ? kBt709 : hd ? (uhd && bits > 8 ? kBt2020 : kBt709) : kBt601;
    c.transfer = src->transfer == TRANSFER_FUNC_SMPTE_ST2084 ? kPq : src->transfer == TRANSFER_FUNC_HLG ? kHlg : kBt709;
    c.primaries = src->primaries == COLOR_PRIMARIES_BT2020 || c.matrix == kBt2020 ? kBt2020 : kBt709;
    c.range = src->b_color_range_full ? kFull : kStudio;
    PM_PC_CFG_STATIC_META(&c, src);   // HDR10 static metadata, the same fill as the filter route
    c.fullscreen = var_InheritBool(o, "fullscreen") ? 1 : 0;
    c.anime_model = PM_PC_ANIME_NONE;
    return c;
}

} // namespace pmv
