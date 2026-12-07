// HDR tier Gaming adapter, Windows display part: the active DisplayConfig targets (the state machine: logic/hdr/gaming.h;
// the crash records: platform/os/crash_store.h; the NVIDIA driver back end: platform/gpu/nvidia/hdr_gaming.h).
#pragma once
#include "../../logic/hdr/gaming.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace pm::hdr {

struct GamingTarget {
    std::string key;       // adapter LUID + target id (same format as TierRecord::key)
    std::string gdiName;   // \\.\DISPLAYn of the source
    Connector connector = Connector::Unknown;
};

inline Connector ConnectorOf(DISPLAYCONFIG_VIDEO_OUTPUT_TECHNOLOGY t)
{
    switch (t) {
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI: return Connector::Hdmi;
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL: return Connector::DisplayPort;
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED: return Connector::Internal;
    default: return int(t) == 18 ? Connector::DisplayPort : Connector::Unknown;   // 18 = DisplayPort over USB tunnel (newer SDKs)
    }
}

// Active DisplayConfig targets with their GDI source name and connector. Read-only.
inline std::vector<GamingTarget> ReadGamingTargets()
{
    std::vector<GamingTarget> out;
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np) return out;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return out;
    for (UINT32 i = 0; i < np; ++i) {
        const auto& t = paths[i].targetInfo;
        GamingTarget g;
        char k[64]; std::snprintf(k, sizeof(k), "%08lx%08lx:%u", (unsigned long)t.adapterId.HighPart, (unsigned long)t.adapterId.LowPart, t.id);
        g.key = k;
        bool dup = false;
        for (const auto& o : out) dup |= o.key == g.key;
        if (dup) continue;
        g.connector = ConnectorOf(t.outputTechnology);
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sn = {};
        sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; sn.header.size = sizeof(sn);
        sn.header.adapterId = paths[i].sourceInfo.adapterId; sn.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&sn.header) == ERROR_SUCCESS)
            for (const wchar_t* w = sn.viewGdiDeviceName; *w; ++w) g.gdiName += (*w < 128) ? char(*w) : '?';
        out.push_back(std::move(g));
    }
    return out;
}

}  // namespace pm::hdr
#endif
