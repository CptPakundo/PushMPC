// HDR tier Gaming adapter, Windows part: process liveness, the crash records on disk and the active DisplayConfig
// targets (the state machine: logic/hdr/gaming.h; the NVIDIA driver back end: platform/gpu/nvidia/hdr_gaming.h).
#pragma once
#include "../../logic/hdr/gaming.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace pm::hdr {

// Creation time of a process (FILETIME ticks), 0 if unreadable.
inline uint64_t ProcessStartTime(HANDLE h)
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(h, &c, &e, &k, &u)) return 0;
    return (uint64_t(c.dwHighDateTime) << 32) | c.dwLowDateTime;
}
inline uint64_t OwnStartTime() { return ProcessStartTime(GetCurrentProcess()); }
// Liveness of a crash record's owner. A process that cannot be opened (gone, or access denied) counts as dead: the
// driver itself refuses a live owner's display, while "alive" on a guess would strand Gaming forever. start != 0 must
// equal the process's creation time (a reused pid is another process).
inline bool ProcessAliveFrom(HANDLE h, uint64_t start)
{
    if (!h) return false;
    bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    if (alive && start) alive = ProcessStartTime(h) == start;
    return alive;
}
inline bool ProcessAlive(uint32_t pid, uint64_t start)
{
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    const bool a = ProcessAliveFrom(h, start);
    if (h) CloseHandle(h);
    return a;
}

// Crash records on disk: one file per record under root (default %LOCALAPPDATA%\PushMPC\hdr, see DefaultCrashRoot),
// named after the FNV-1a hash of the key + the owner pid (the key holds ':'), written to a temp file in the same folder
// and renamed over the old one. Load skips temp files, unreadable files, files whose name does not match their body,
// and records whose restore target is Gaming.
class FileCrashStore : public ICrashStore {
public:
    explicit FileCrashStore(std::wstring root) : root_(std::move(root)) {}
    const std::wstring& Root() const { return root_; }
    std::wstring NameFor(const std::string& key, uint32_t pid) const
    {
        wchar_t b[64];
        swprintf(b, 64, L"%016llx_%u.rec", (unsigned long long)Fnv1a64(reinterpret_cast<const uint8_t*>(key.data()), key.size()), pid);
        return b;
    }
    bool Write(const CrashRecord& r) override
    {
        if (root_.empty()) return false;
        const size_t cut = root_.find_last_of(L"\\/");
        if (cut != std::wstring::npos && cut > 3) CreateDirectoryW(root_.substr(0, cut).c_str(), nullptr);   // PushMPC, then hdr
        if (root_.empty()) return false;   // no root = no record = no switch
        CreateDirectoryW(root_.c_str(), nullptr);
        const std::string body = "pmhdr1\n" + r.key + "\n" + r.gdiName + "\n" + std::to_string(int(r.prior)) + "\n" + std::to_string(r.ownerPid)
            + "\n" + std::to_string(r.ownerStart) + "\n";
        const std::wstring fin = root_ + L"\\" + NameFor(r.key, r.ownerPid);
        const std::wstring tmp = fin + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD n = 0;
        const bool ok = WriteFile(h, body.data(), DWORD(body.size()), &n, nullptr) && n == body.size() && FlushFileBuffers(h);
        CloseHandle(h);
        if (!ok || !MoveFileExW(tmp.c_str(), fin.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { DeleteFileW(tmp.c_str()); return false; }
        return true;
    }
    void Clear(const std::string& key, uint32_t pid) override { DeleteFileW((root_ + L"\\" + NameFor(key, pid)).c_str()); }
    std::vector<CrashRecord> Load() override
    {
        std::vector<CrashRecord> out;
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((root_ + L"\\*.rec").c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE) return out;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const std::wstring name = fd.cFileName;
            if (name.size() < 4 || name.compare(name.size() - 4, 4, L".rec") != 0) continue;   // "*.rec" also matches 8.3 names
            CrashRecord r;
            if (Parse(root_ + L"\\" + name, r) && NameFor(r.key, r.ownerPid) == name) out.push_back(r);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
        return out;
    }

private:
    static bool Parse(const std::wstring& path, CrashRecord& r)
    {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        char buf[2048]; DWORD n = 0;
        const bool rd = ReadFile(h, buf, sizeof(buf), &n, nullptr) != 0;
        CloseHandle(h);
        if (!rd || n == 0 || n >= sizeof(buf)) return false;
        std::vector<std::string> ln; std::string cur;
        for (DWORD i = 0; i < n; ++i) { if (buf[i] == '\n') { ln.push_back(cur); cur.clear(); } else cur += buf[i]; }
        if (!cur.empty() || ln.size() != 6 || ln[0] != "pmhdr1" || ln[1].empty() || ln[2].empty()) return false;
        char* e = nullptr;
        const long pr = std::strtol(ln[3].c_str(), &e, 10);
        if (ln[3].empty() || *e || (pr != int(OutputMode::Sdr) && pr != int(OutputMode::Hdr10))) return false;   // never Gaming
        const unsigned long long pid = std::strtoull(ln[4].c_str(), &e, 10);
        if (ln[4].empty() || *e || pid == 0 || pid > 0xffffffffull) return false;
        const unsigned long long st = std::strtoull(ln[5].c_str(), &e, 10);
        if (ln[5].empty() || *e) return false;
        r.key = ln[1]; r.gdiName = ln[2]; r.prior = OutputMode(pr); r.ownerPid = uint32_t(pid); r.ownerStart = st;
        return true;
    }
    std::wstring root_;
};
// The player's default root; the tests never call it.
inline std::wstring DefaultCrashRoot()
{
    wchar_t b[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH);
    if (!n || n >= MAX_PATH) return L"";
    return std::wstring(b) + L"\\PushMPC\\hdr";
}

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
