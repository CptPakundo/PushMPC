// HDR tier Gaming adapter (round R3): engages and releases HDR10+ Gaming per display behind an interface, so the state
// machine is tested against a fake driver and the real one is only ever read in this round.
//   Pure part (portable, unit-tested in filter/tools/hdr_gaming_test.cpp): IGamingBackend, the crash record store
//   interface (in-memory store only so far) and GamingController, one slot per display (keyed on the DisplayConfig
//   target like hdr_watch.h's TierRecord).
//   Engage: read the current mode, write a crash record (display, prior mode, owner process) BEFORE switching, switch;
//   another app holding the override (RESOURCE_IN_USE) = refused (row 12), record cleared, nothing to undo; the mode the
//   switch call returns becomes the restore target; then a post-engage re-check (rule g: mode read back, caps still
//   Gaming, EDID unchanged), on a mismatch switch back at once. Release: back to the restore target, record cleared.
//   Flap hold: an engage within 2 s of the slot's last change waits (window spanning two displays); releases are never held.
//   Display gone while engaged: no call to a missing display; the restore target is kept and applied when the display
//   returns (fresh display id, only if it still reads Gaming). Suspend: release all. Resume: everything re-decided.
//   A refusal is kept across releases (no retry loop) and clears only when the display leaves or on resume. A display
//   that already reads Gaming before our switch is treated as refused (not ours): no call, no record, no restore target.
//   The post-engage mismatch flag clears when the display leaves, on resume, or when the parsed EDID behind the key changes.
//   Startup: leftover crash records of dead owners are restored (only if the display still reads Gaming); a live owner's
//   record (another player instance) is left alone.
//   Windows part: active DisplayConfig targets (key, GDI source name, connector from outputTechnology) and NvapiBackend
//   (System32 nvapi64.dll via nvapi_QueryInterface; layouts mirror NVIDIA's MIT nvapi headers). Its SetOutputMode is
//   not even resolved unless PM_HDR_GAMING_ALLOW_SET is defined (nothing defines it yet: no real switch is possible).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <string>
#include <vector>
#include "hdr_tier.h"

namespace pm::hdr {

// Values of NvAPI_Disp_SetOutputMode / GetOutputMode
enum class OutputMode : int { Sdr = 0, Hdr10 = 1, Hdr10PlusGaming = 2 };
enum class Status { Ok, ResourceInUse, NotFound, Error };

inline const char* ModeText(OutputMode m) { return m == OutputMode::Sdr ? "SDR" : m == OutputMode::Hdr10 ? "HDR10" : m == OutputMode::Hdr10PlusGaming ? "HDR10+ Gaming" : "?"; }
inline const char* StatusText(Status s) { return s == Status::Ok ? "ok" : s == Status::ResourceInUse ? "in use by another app" : s == Status::NotFound ? "not found" : "error"; }

struct IGamingBackend {
    virtual ~IGamingBackend() = default;
    virtual bool Available() = 0;
    virtual Status DisplayIdFor(const std::string& gdiName, uint32_t& id) = 0;
    virtual Status GetCaps(uint32_t id, GpuHdrCaps& caps) = 0;
    virtual Status GetOutputMode(uint32_t id, OutputMode& m) = 0;
    // in: the wanted mode; out: the mode in effect before the call (the driver's semantics)
    virtual Status SetOutputMode(uint32_t id, OutputMode& m) = 0;
    virtual Status GetEdidHash(uint32_t id, uint64_t& hash) = 0;   // FNV-1a 64 of the EDID the GPU sees
};

// Rule (b): the display the GPU reports must be the one whose EDID we parsed. Unknown = disagree (no Gaming on a guess).
inline bool IdsAgree(IGamingBackend& b, uint32_t id, uint64_t recordHash)
{
    uint64_t h = 0;
    return b.GetEdidHash(id, h) == Status::Ok && h == recordHash;
}

struct CrashRecord {
    std::string key, gdiName;
    OutputMode prior = OutputMode::Hdr10;
    uint32_t ownerPid = 0;
    uint64_t ownerStart = 0;   // owner process creation time (FILETIME ticks); 0 = unknown (pid-only liveness)
};
struct ICrashStore {
    virtual ~ICrashStore() = default;
    virtual bool Write(const CrashRecord& r) = 0;              // replaces the record of the same key + owner; false = not stored
    virtual void Clear(const std::string& key, uint32_t ownerPid) = 0;
    virtual std::vector<CrashRecord> Load() = 0;
};
struct MemoryCrashStore : ICrashStore {
    std::vector<CrashRecord> recs;
    bool failWrites = false;
    bool Write(const CrashRecord& r) override { if (failWrites) return false; Clear(r.key, r.ownerPid); recs.push_back(r); return true; }
    void Clear(const std::string& key, uint32_t pid) override
    {
        for (size_t i = 0; i < recs.size();) if (recs[i].key == key && recs[i].ownerPid == pid) recs.erase(recs.begin() + i); else ++i;
    }
    std::vector<CrashRecord> Load() override { return recs; }
};

enum class SlotState { Idle, Engaged, Refused, GoneEngaged };
enum class Outcome { None, Engaged, Released, Held, Refused, Mismatch, Error, RestorePending, Restored, Cleared };
inline const char* OutcomeText(Outcome o)
{
    static const char* t[] = { "none", "engaged", "released", "held", "refused", "mismatch", "error", "restore pending", "restored", "cleared" };
    return t[int(o)];
}

class GamingController {
public:
    static constexpr int64_t kHoldMs = 2000;
    struct Slot {
        std::string key, gdi;
        uint32_t id = 0;
        SlotState state = SlotState::Idle;
        OutputMode prior = OutputMode::Hdr10;   // restore target (what the engage call returned)
        int64_t lastChangeMs = INT64_MIN / 2;
        bool mismatch = false;                  // rule (g) tripped on the last engage
        uint64_t edid = 0;                      // parsed EDID hash last passed in (a change clears the mismatch)
    };

    GamingController(IGamingBackend& b, ICrashStore& s, uint32_t pid, uint64_t start = 0) : b_(b), s_(s), pid_(pid), start_(start) {}

    // wantGaming comes from Decide (route.wire == Hdr10PlusGaming). Releases are never held; only engages wait out
    // the flap hold.
    Outcome Apply(const std::string& key, const std::string& gdi, uint64_t edidHash, bool wantGaming, int64_t nowMs)
    {
        Slot& sl = SlotFor(key);
        sl.gdi = gdi;
        if (sl.mismatch && edidHash != sl.edid) sl.mismatch = false;   // another display behind the key
        sl.edid = edidHash;
        if (!wantGaming) return Release(sl, nowMs);
        if (sl.state == SlotState::Refused) return Outcome::Refused;   // kept until the display leaves or resume
        if (sl.state == SlotState::Engaged) return Outcome::None;
        if (sl.state == SlotState::GoneEngaged) return Outcome::RestorePending;
        if (nowMs - sl.lastChangeMs < kHoldMs) return Outcome::Held;
        uint32_t id = 0;
        if (b_.DisplayIdFor(gdi, id) != Status::Ok) return Outcome::Error;
        sl.id = id;
        OutputMode cur = OutputMode::Hdr10;
        if (b_.GetOutputMode(id, cur) != Status::Ok) return Outcome::Error;
        if (cur == OutputMode::Hdr10PlusGaming) {              // already Gaming, not by us: never record it as a restore target
            sl.state = SlotState::Refused; sl.lastChangeMs = nowMs;
            return Outcome::Refused;
        }
        if (!s_.Write({ key, gdi, cur, pid_, start_ })) { sl.lastChangeMs = nowMs; return Outcome::Error; }   // no crash record = no switch
        OutputMode m = OutputMode::Hdr10PlusGaming;
        const Status st = b_.SetOutputMode(id, m);
        if (st != Status::Ok) {
            s_.Clear(key, pid_);
            sl.lastChangeMs = nowMs;
            if (st == Status::ResourceInUse) { sl.state = SlotState::Refused; return Outcome::Refused; }
            return Outcome::Error;
        }
        // The mode the driver says was in effect. If the call hands back Gaming (or leaves the value unchanged) or any value
        // other than SDR/HDR10, fall back
        // to the mode read before the switch: Gaming never becomes a restore target.
        if (m != OutputMode::Sdr && m != OutputMode::Hdr10) m = cur;
        sl.prior = m;
        if (m != cur) s_.Write({ key, gdi, m, pid_, start_ });   // a failure keeps the first record (target = mode read before)
        sl.state = SlotState::Engaged; sl.lastChangeMs = nowMs; sl.mismatch = false;
        // rule (g): re-check after engaging; the read-back alone is never proof, so caps + EDID are read again too
        OutputMode back = OutputMode::Sdr; GpuHdrCaps caps;
        const bool ok = b_.GetOutputMode(id, back) == Status::Ok && back == OutputMode::Hdr10PlusGaming
            && b_.GetCaps(id, caps) == Status::Ok && caps.known && caps.hdr10plusGaming && IdsAgree(b_, id, edidHash);
        if (!ok) { Release(sl, nowMs); sl.mismatch = true; return Outcome::Mismatch; }
        return Outcome::Engaged;
    }

    // The display left while engaged: nothing is called on it; the restore target waits for its return.
    Outcome DisplayGone(const std::string& key)
    {
        Slot* sl = Find(key);
        if (!sl) return Outcome::None;
        sl->mismatch = false;
        if (sl->state == SlotState::Engaged) { sl->state = SlotState::GoneEngaged; return Outcome::RestorePending; }
        if (sl->state == SlotState::Refused) sl->state = SlotState::Idle;
        return Outcome::None;
    }
    // The display is back (id resolved afresh): restore only if it still reads Gaming.
    Outcome DisplayBack(const std::string& key, const std::string& gdi, int64_t nowMs)
    {
        Slot* sl = Find(key);
        if (!sl || sl->state != SlotState::GoneEngaged) return Outcome::None;
        sl->gdi = gdi;
        uint32_t id = 0; OutputMode cur = OutputMode::Sdr;
        if (b_.DisplayIdFor(gdi, id) != Status::Ok || b_.GetOutputMode(id, cur) != Status::Ok) return Outcome::RestorePending;
        sl->id = id;
        Outcome o = Outcome::Cleared;
        if (cur == OutputMode::Hdr10PlusGaming) {
            OutputMode m = sl->prior;
            if (b_.SetOutputMode(id, m) != Status::Ok) return Outcome::Error;
            o = Outcome::Restored;
        }
        s_.Clear(key, pid_);
        sl->state = SlotState::Idle; sl->lastChangeMs = nowMs;
        return o;
    }
    // Sleep / lock / driver reset: release everything engaged; displays that are gone keep their restore target.
    int Suspend(int64_t nowMs)
    {
        int n = 0;
        for (auto& sl : slots_) if (sl.state == SlotState::Engaged && Release(sl, nowMs) == Outcome::Released) ++n;
        return n;
    }
    // After resume nothing is engaged: every known display is decided again (returns their keys).
    std::vector<std::string> Resume()
    {
        std::vector<std::string> k;
        for (auto& sl : slots_) { if (sl.state == SlotState::Refused) sl.state = SlotState::Idle; sl.mismatch = false; k.push_back(sl.key); }
        return k;
    }
    int Stop(int64_t nowMs) { return Suspend(nowMs); }

    // Next player start: restore what a killed instance left behind. alive(pid) = that process still runs.
    int StartupRestore(const std::function<bool(uint32_t)>& alive)
    {
        return StartupRestoreBy([&](uint32_t p, uint64_t) { return alive(p); });
    }
    // Same with the recorded start time: alive(pid, start) is false for a reused pid (another creation time).
    int StartupRestoreBy(const std::function<bool(uint32_t, uint64_t)>& alive)
    {
        int restored = 0;
        for (const auto& r : s_.Load()) {
            const bool self = r.ownerPid == pid_ && r.ownerStart == start_;
            if (!self && alive(r.ownerPid, r.ownerStart)) continue;            // another live instance holds it
            uint32_t id = 0; OutputMode cur = OutputMode::Sdr;
            if (b_.DisplayIdFor(r.gdiName, id) != Status::Ok || b_.GetOutputMode(id, cur) != Status::Ok) continue;   // display absent: keep
            if (cur == OutputMode::Hdr10PlusGaming) {
                OutputMode m = r.prior;
                if (b_.SetOutputMode(id, m) != Status::Ok) continue;
                ++restored;
            }
            s_.Clear(r.key, r.ownerPid);
        }
        return restored;
    }

    Slot* Find(const std::string& key) { for (auto& s : slots_) if (s.key == key) return &s; return nullptr; }
    // Feeds the controller's knowledge back into Decide's input (row 12, rule g).
    DisplayState Annotate(DisplayState d, const std::string& key)
    {
        if (Slot* s = Find(key)) { d.gamingRefused = s->state == SlotState::Refused; d.postEngageMismatch = s->mismatch; }
        return d;
    }

private:
    Slot& SlotFor(const std::string& key)
    {
        if (Slot* s = Find(key)) return *s;
        slots_.push_back({}); slots_.back().key = key;
        return slots_.back();
    }
    Outcome Release(Slot& sl, int64_t nowMs)
    {
        if (sl.state == SlotState::Refused) return Outcome::None;   // never ours: no call; the refusal is kept
        if (sl.state != SlotState::Engaged) return sl.state == SlotState::GoneEngaged ? Outcome::RestorePending : Outcome::None;
        OutputMode m = sl.prior;
        if (b_.SetOutputMode(sl.id, m) != Status::Ok) return Outcome::Error;
        s_.Clear(sl.key, pid_);
        sl.state = SlotState::Idle; sl.lastChangeMs = nowMs;
        return Outcome::Released;
    }
    IGamingBackend& b_;
    ICrashStore& s_;
    uint32_t pid_;
    uint64_t start_;
    std::vector<Slot> slots_;
};

}  // namespace pm::hdr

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

namespace nvm {   // layout mirrors of the MIT nvapi headers (checked against the SDK in the test build)
struct HdrCapsV3 {
    uint32_t version;
    uint32_t flags;            // bit 0 ST2084, 1 trad HDR gamma, 2 EDR, 3 expand defaults, 4 trad SDR gamma, 5 DV, 6 HDR10+, 7 HDR10+ Gaming
    int32_t staticMetadataDescriptorId;
    uint16_t displayData[11];      // primaries x/y (8), max, min, max frame-average luminance
    uint32_t dvFlags;
    uint16_t dvData[10];
    uint16_t hdr10plusVsvdb;
};
struct EdidDataV2 {
    uint32_t version;
    uint8_t* pEdid;
    uint32_t sizeOfEdid;
    uint32_t reserved[8];
};
constexpr uint32_t Ver(uint32_t size, uint32_t v) { return size | (v << 16); }
constexpr int kOk = 0, kResourceInUse = -231, kInsufficientBuffer = -14;
}  // namespace nvm

class NvapiBackend : public IGamingBackend {
public:
    NvapiBackend()
    {
        wchar_t sys[MAX_PATH] = {};
        if (!GetSystemDirectoryW(sys, MAX_PATH)) return;
        mod_ = LoadLibraryExW((std::wstring(sys) + L"\\nvapi64.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod_) return;
        auto qi = reinterpret_cast<void* (*)(uint32_t)>(GetProcAddress(mod_, "nvapi_QueryInterface"));
        if (!qi) return;
        auto init = reinterpret_cast<int (*)()>(qi(0x0150e828));
        unload_ = reinterpret_cast<int (*)()>(qi(0xd22bdd7e));
        byName_ = reinterpret_cast<int (*)(const char*, uint32_t*)>(qi(0xae457190));
        caps_ = reinterpret_cast<int (*)(uint32_t, nvm::HdrCapsV3*)>(qi(0x84f2a8df));
        getMode_ = reinterpret_cast<int (*)(uint32_t, int*)>(qi(0x81fed88d));
        edid_ = reinterpret_cast<int (*)(uint32_t, nvm::EdidDataV2*, int*)>(qi(0x436ced76));
#ifdef PM_HDR_GAMING_ALLOW_SET
        setMode_ = reinterpret_cast<int (*)(uint32_t, int*)>(qi(0x98e7661a));
#endif
        ok_ = init && init() == nvm::kOk && byName_ && caps_ && getMode_;
    }
    ~NvapiBackend() override
    {
        if (ok_ && unload_) unload_();
        if (mod_) FreeLibrary(mod_);
    }
    bool Available() override { return ok_; }
    int lastStatus = 0;        // raw NVAPI status of the last call (logging)
    Status DisplayIdFor(const std::string& gdiName, uint32_t& id) override
    {
        if (!ok_) return Status::Error;
        return Map(byName_(gdiName.c_str(), &id));
    }
    Status GetCaps(uint32_t id, GpuHdrCaps& c) override
    {
        if (!ok_) return Status::Error;
        nvm::HdrCapsV3 v = {}; v.version = nvm::Ver(sizeof(v), 3);
        const Status s = Map(caps_(id, &v));
        if (s != Status::Ok) { c = {}; return s; }
        c.known = true;
        c.dolbyVision = (v.flags >> 5) & 1; c.hdr10plus = (v.flags >> 6) & 1; c.hdr10plusGaming = (v.flags >> 7) & 1;
        rawCapsFlags = v.flags;
        return s;
    }
    uint32_t rawCapsFlags = 0;
    Status GetOutputMode(uint32_t id, OutputMode& m) override
    {
        if (!ok_) return Status::Error;
        int v = int(m);
        const Status s = Map(getMode_(id, &v));
        if (s == Status::Ok) m = OutputMode(v);
        return s;
    }
    Status SetOutputMode(uint32_t id, OutputMode& m) override
    {
        if (!ok_ || !setMode_) return Status::Error;      // not resolved unless PM_HDR_GAMING_ALLOW_SET
        int v = int(m);
        const Status s = Map(setMode_(id, &v));
        if (s == Status::Ok) m = OutputMode(v);
        return s;
    }
    // EDID as the GPU sees it; flag 0 = the one the driver uses, 1 = raw from the display
    Status ReadEdid(uint32_t id, int flag, std::vector<uint8_t>& out)
    {
        out.clear();
        if (!ok_ || !edid_) return Status::Error;
        nvm::EdidDataV2 d = {}; d.version = nvm::Ver(sizeof(d), 2);
        int f = flag;
        Status s = Map(edid_(id, &d, &f));
        if (s != Status::Ok || !d.sizeOfEdid || d.sizeOfEdid > 4096) return s == Status::Ok ? Status::Error : s;
        out.resize(d.sizeOfEdid); d.pEdid = out.data(); f = flag;
        s = Map(edid_(id, &d, &f));
        if (s != Status::Ok) out.clear(); else out.resize(d.sizeOfEdid);
        return s;
    }
    Status GetEdidHash(uint32_t id, uint64_t& hash) override
    {
        std::vector<uint8_t> e;
        const Status s = ReadEdid(id, 1, e);
        if (s == Status::Ok) hash = Fnv1a64(e.data(), e.size());
        return s;
    }

private:
    Status Map(int r)
    {
        lastStatus = r;
        return r == nvm::kOk ? Status::Ok : r == nvm::kResourceInUse ? Status::ResourceInUse : Status::Error;
    }
    HMODULE mod_ = nullptr;
    bool ok_ = false;
    int (*unload_)() = nullptr;
    int (*byName_)(const char*, uint32_t*) = nullptr;
    int (*caps_)(uint32_t, nvm::HdrCapsV3*) = nullptr;
    int (*getMode_)(uint32_t, int*) = nullptr;
    int (*setMode_)(uint32_t, int*) = nullptr;
    int (*edid_)(uint32_t, nvm::EdidDataV2*, int*) = nullptr;
};

}  // namespace pm::hdr
#endif
