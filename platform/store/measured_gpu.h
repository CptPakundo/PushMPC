// The GPU the player measured when it last opened a file (ruling D12-1 (b): the measured answer wins over the adapter read,
// platform/gpu/adapter.h, which only seeds it before anything has played): PushCoreApi.capabilities' family and capability bits, and
// the adapter's name and LUID. One REG_SZ value under the root, written by the player at open (only with a known family), read by
// the companion app. Text: family, available, hardware, LUID in hex, then the name (the rest of the value, any character).
#pragma once
#include <cwchar>
#include <format>
#include <optional>
#include "registry.h"

namespace pm {

struct MeasuredGpu {
    uint32_t family = 0, available = 0, hardware = 0;   // caps.h Gpu: family, bit per Cap
    uint64_t luid = 0;
    std::wstring name;
};
inline constexpr const wchar_t* kMeasuredGpuValue = L"MeasuredGpu";

inline bool SaveMeasuredGpu(const MeasuredGpu& g)
{
    const std::wstring t = std::format(L"{:x} {:x} {:x} {:x} {}", g.family, g.available, g.hardware, g.luid, g.name);
    return RegSetKeyValueW(HKEY_CURRENT_USER, Root().c_str(), kMeasuredGpuValue, REG_SZ, t.c_str(), DWORD((t.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}
// none: no record, or not one this writer made
inline std::optional<MeasuredGpu> LoadMeasuredGpu()
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    const std::wstring t = RegReadStr(k, kMeasuredGpuValue);
    RegCloseKey(k);
    MeasuredGpu g;
    const wchar_t* p = t.c_str();
    wchar_t* end = nullptr;
    uint64_t f[4] = {};
    for (uint64_t& x : f) {
        x = std::wcstoull(p, &end, 16);
        if (end == p || *end != L' ') return {};
        p = end + 1;
    }
    g.family = uint32_t(f[0]); g.available = uint32_t(f[1]); g.hardware = uint32_t(f[2]); g.luid = f[3]; g.name = p;
    return g;
}

}  // namespace pm
