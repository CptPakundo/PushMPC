// platform/os/slow_disk.h: does a second reader of this file slow the first one down: it lies on another PC, or on a disk whose head has to move. Windows; not known: no
#pragma once
#ifdef _WIN32
#include "win.h"
#include <winioctl.h>
#include <string>

namespace pm {
inline bool SlowDisk(const std::wstring& path)
{
    constexpr size_t kDrive = 3;   // "C:\"
    if (path.starts_with(L"\\\\") && !path.starts_with(L"\\\\?\\")) return true;
    if (path.size() < kDrive || path[1] != L':') return false;
    if (GetDriveTypeW(path.substr(0, kDrive).c_str()) == DRIVE_REMOTE) return true;
    const HANDLE h = CreateFileW((L"\\\\.\\" + path.substr(0, 2)).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY q{}; q.PropertyId = StorageDeviceSeekPenaltyProperty; q.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR d{}; DWORD n = 0;
    const bool is = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &n, nullptr) && n >= sizeof d && d.IncursSeekPenalty;
    CloseHandle(h);
    return is;
}
}  // namespace pm
#endif
