// HDR calibration profile pin, Windows part (the rule: logic/hdr/profile_pin.h; the screens: hdr_watch.h
// ReadActiveDisplays): the OS's current HDR default per active screen, the rule's LiveScreen, the raw restore record,
// the write (Add setAsDefault) and its undo, and the post-write check with a new DXGI factory.
// mscms is loaded from System32 only, its functions by GetProcAddress; missing = no API (PushMPC-only numbers).
// Never ColorProfileGetDisplayList, never the list order: the default comes only from GetDisplayDefault (HDRPIN-2).
// Writes go to the per-user scope only (the rule writes only when the OS reports it); never elevate.
#pragma once
#include "hdr_watch.h"
#include "../../logic/hdr/profile_pin.h"

#ifdef _WIN32
#include <dxgi1_6.h>
#include <algorithm>
#include <chrono>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include "../../pushmpc/include/pushmpc/pm_root.h"
#pragma comment(lib, "dxgi.lib")

namespace pm::hdr {

struct HdrDefault {
    bool api = false;              // mscms has both read functions (Windows 10 2004+ / 11)
    bool userScope = false;        // the screen's associations are per user (write allowed); false = system-wide or unknown
    std::wstring osDefault;        // current HDR (EXTENDED_DISPLAY_COLOR_MODE) default profile, "" = none
};

namespace detail {
enum { kSystem = 0, kUser = 1, kIcc = 0, kExtended = 8 };   // WCS_PROFILE_MANAGEMENT_SCOPE, CPT_ICC, CPST_EXTENDED_DISPLAY_COLOR_MODE
struct Mscms {
    using GetScope = HRESULT(WINAPI*)(LUID, UINT32, int*);
    using GetDefault = HRESULT(WINAPI*)(int, LUID, UINT32, int, int, LPWSTR*);
    using Add = HRESULT(WINAPI*)(int, PCWSTR, LUID, UINT32, BOOL, BOOL);            // setAsDefault, associateAsAdvancedColor
    using Remove = HRESULT(WINAPI*)(int, PCWSTR, LUID, UINT32, BOOL);               // dissociateAdvancedColor
    using SetDefault = HRESULT(WINAPI*)(int, PCWSTR, int, int, LUID, UINT32);       // type, subtype
    GetScope getScope = nullptr;
    GetDefault getDefault = nullptr;
    Add add = nullptr;
    Remove remove = nullptr;
    SetDefault setDefault = nullptr;
    Mscms()
    {
        if (HMODULE m = LoadLibraryExW(L"mscms.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            getScope = reinterpret_cast<GetScope>(GetProcAddress(m, "ColorProfileGetDisplayUserScope"));
            getDefault = reinterpret_cast<GetDefault>(GetProcAddress(m, "ColorProfileGetDisplayDefault"));
            add = reinterpret_cast<Add>(GetProcAddress(m, "ColorProfileAddDisplayAssociation"));
            remove = reinterpret_cast<Remove>(GetProcAddress(m, "ColorProfileRemoveDisplayAssociation"));
            setDefault = reinterpret_cast<SetDefault>(GetProcAddress(m, "ColorProfileSetDisplayDefaultAssociation"));
        }
    }
    bool Writes() const { return add && remove && setDefault; }
    static const Mscms& Get() { static const Mscms s; return s; }
};
inline std::wstring Wide(const std::string& s)
{
    std::wstring w(size_t(s.empty() ? 0 : MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    if (!w.empty()) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], int(w.size()));
    return w;
}
inline std::string Utf8(const std::wstring& w)
{
    std::string s(size_t(w.empty() ? 0 : WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr)), '\0');
    if (!s.empty()) WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &s[0], int(s.size()), nullptr, nullptr);
    return s;
}
// a raw REG_MULTI_SZ holds name (case-insensitive, as the OS's two lists spell names differently; critic #18)
inline bool ListHas(const std::vector<uint8_t>& raw, const std::string& name)
{
    const std::wstring n = Wide(name);
    const wchar_t* p = reinterpret_cast<const wchar_t*>(raw.data());
    for (size_t i = 0, len = raw.size() / sizeof(wchar_t), k; i < len && p[i]; i += k + 1) {
        k = wcsnlen(p + i, len - i);   // bounded: the raw bytes need not end in a terminator
        if (k == n.size() && !_wcsnicmp(p + i, n.c_str(), k)) return true;
    }
    return false;
}
}  // namespace detail

// The installed calibration profiles (MHC2 only) with their stored luminance; createdAt = the later of the file's creation
// and write time, Unix ms (a copied-in or rewritten calibration counts as new).
inline std::filesystem::path ColorDir()
{
    wchar_t sys[MAX_PATH] = {};
    return GetSystemDirectoryW(sys, MAX_PATH) ? std::filesystem::path(sys) / "spool" / "drivers" / "color" : std::filesystem::path();
}
inline std::vector<Profile> ReadProfiles(const std::filesystem::path& dir)
{
    std::vector<Profile> out;
    std::error_code ec;
    for (const auto& f : std::filesystem::directory_iterator(dir, ec)) {
        if (!f.is_regular_file()) continue;
        std::ifstream in(f.path(), std::ios::binary);
        const std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), {});
        Profile p{ detail::Utf8(f.path().filename().wstring()), ParseProfileLum(b.data(), b.size()) };
        WIN32_FILE_ATTRIBUTE_DATA fa = {};
        if (!p.lum.mhc2 || !GetFileAttributesExW(f.path().c_str(), GetFileExInfoStandard, &fa)) continue;
        auto ms = [](FILETIME t) { return int64_t((uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime) - 116444736000000000ull) / 10000; };
        p.createdAt = (std::max)(ms(fa.ftCreationTime), ms(fa.ftLastWriteTime));
        out.push_back(std::move(p));
    }
    return out;
}

// Read-only. Scope from GetDisplayUserScope (never assumed); the default in that scope, HDR subtype.
inline HdrDefault ReadHdrDefault(const ActiveDisplay& a)
{
    using namespace detail;
    const auto& m = Mscms::Get();
    HdrDefault d;
    d.api = m.getScope && m.getDefault;
    if (!d.api) return d;
    int scope = kSystem;
    if (FAILED(m.getScope(a.adapter, a.sourceId, &scope))) return d;
    d.userScope = scope == kUser;
    LPWSTR name = nullptr;
    if (SUCCEEDED(m.getDefault(scope, a.adapter, a.sourceId, kIcc, kExtended, &name)) && name) d.osDefault = name;
    if (name) LocalFree(name);
    return d;
}

// The rule's input for one live screen: identity from the one EDID parse, the OS facts, the instance's stored record.
inline LiveScreen ToLiveScreen(const ActiveDisplay& a, const HdrDefault& d, const std::vector<PinRecord>& store)
{
    LiveScreen s;
    s.id = a.record.edid.id;
    s.api = d.api && detail::Mscms::Get().Writes();
    s.userScope = d.userScope; s.clone = a.clone; s.osDefault = detail::Utf8(d.osDefault);
    s.rec.instance = a.record.instance;
    for (const auto& r : store) if (SameText(r.instance, a.record.instance)) s.rec = r;
    return s;
}

// Read-only: the instance's per-user HDR list, raw: its driver key (DEVPKEY_Device_Driver) names the HKCU key
// ...\ICM\ProfileAssociations\Display\<driver key>, value ICMProfileAC (REG_MULTI_SZ). Opened KEY_READ. No key or no
// value = present false (a valid record: undo must leave it absent). false = unreadable (then no write may follow).
// The key path for an instance, present or not (PHANTOM finds a disconnected screen's device node too).
inline bool IcmKeyPath(const std::string& instance, std::wstring& path)
{
    static const DEVPROPKEY kDriver = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 11 };
    std::wstring id = detail::Wide(instance);
    DEVINST dev = 0;
    if (id.empty() || CM_Locate_DevNodeW(&dev, &id[0], CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS) return false;
    wchar_t drv[256] = {}; DEVPROPTYPE type = 0; ULONG size = sizeof(drv) - sizeof(wchar_t);
    if (CM_Get_DevNode_PropertyW(dev, &kDriver, &type, reinterpret_cast<PBYTE>(drv), &size, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING) return false;
    path = std::wstring(L"Software\\Microsoft\\Windows NT\\CurrentVersion\\ICM\\ProfileAssociations\\Display\\") + drv;
    return true;
}
inline bool ReadIcmList(const std::string& instance, bool& present, std::vector<uint8_t>& list)
{
    present = false; list.clear();
    std::wstring path;
    if (!IcmKeyPath(instance, path)) return false;
    HKEY key = nullptr;
    if (const LONG open = RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &key); open != ERROR_SUCCESS) return open == ERROR_FILE_NOT_FOUND;
    DWORD vt = 0, bytes = 0;
    LONG rc = RegQueryValueExW(key, L"ICMProfileAC", nullptr, &vt, nullptr, &bytes);
    bool ok = rc == ERROR_FILE_NOT_FOUND || (rc == ERROR_SUCCESS && vt == REG_MULTI_SZ);
    if (rc == ERROR_SUCCESS && ok) {
        list.resize(bytes);
        ok = present = RegQueryValueExW(key, L"ICMProfileAC", nullptr, &vt, list.data(), &bytes) == ERROR_SUCCESS;
        list.resize(present ? bytes : 0);
    }
    RegCloseKey(key);
    return ok;
}

// Called only by PinOnEvent on DecidePin's Write (R6 runs it once with the user present; never in tests or CI). One write
// per event, per-user scope only. The raw restore record is taken first if the instance has none (critic #12); no record =
// no write. A name the snapshot did not hold joins the written set (undo removes exactly that set).
inline bool ApplyPin(const ActiveDisplay& a, const std::string& profile, const std::string& osDefault, int64_t now, PinRecord& r)
{
    const auto& m = detail::Mscms::Get();
    if (!m.Writes()) return false;
    if (!r.snapshotTaken) {
        r.instance = a.record.instance;
        if (!ReadIcmList(r.instance, r.listPresent, r.list)) return false;
        r.prevDefault = osDefault; r.snapshotTaken = true;
    }
    if (FAILED(m.add(detail::kUser, detail::Wide(profile).c_str(), a.adapter, a.sourceId, TRUE, TRUE))) return false;
    r.lastWritten = profile; r.lastWrittenAt = now;
    bool known = detail::ListHas(r.list, profile);
    for (const auto& w : r.written) known |= SameText(w, profile);
    if (!known) r.written.push_back(profile);
    return true;
}

// Called only by UndoAllPins (the "give Windows its old profiles back" path). Undo = remove every name PushMPC added
// (the written set, never a profile the snapshot held) + the previous default back when there was one; true only when the
// list then equals the snapshot byte for byte (mismatch: report, no retry; critic #12).
inline bool UndoPin(const ActiveDisplay& a, const PinRecord& r)
{
    const auto& m = detail::Mscms::Get();
    if (!m.Writes() || !r.snapshotTaken || r.lastWritten.empty()) return false;
    for (const auto& w : r.written) if (FAILED(m.remove(detail::kUser, detail::Wide(w).c_str(), a.adapter, a.sourceId, TRUE))) return false;
    if (!r.prevDefault.empty() && FAILED(m.setDefault(detail::kUser, detail::Wide(r.prevDefault).c_str(), detail::kIcc, detail::kExtended, a.adapter, a.sourceId))) return false;
    bool present = false; std::vector<uint8_t> list;
    return ReadIcmList(r.instance, present, list) && present == r.listPresent && list == r.list;
}

// Read-only: the screen's MaxLuminance from a NEW DXGI factory (an old one keeps stale output data); -1 = not found.
// The output is matched by the source's GDI name.
inline double DxgiPeak(const ActiveDisplay& a)
{
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sn = {};
    sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; sn.header.size = sizeof(sn);
    sn.header.adapterId = a.adapter; sn.header.id = a.sourceId;
    IDXGIFactory1* f = nullptr;
    if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS || FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f)))) return -1;
    double peak = -1;
    IDXGIAdapter1* ad = nullptr;
    for (UINT i = 0; peak < 0 && f->EnumAdapters1(i, &ad) == S_OK; ++i) {
        IDXGIOutput* o = nullptr;
        for (UINT j = 0; peak < 0 && ad->EnumOutputs(j, &o) == S_OK; ++j) {
            IDXGIOutput6* o6 = nullptr; DXGI_OUTPUT_DESC1 d = {};
            if (SUCCEEDED(o->QueryInterface(__uuidof(IDXGIOutput6), reinterpret_cast<void**>(&o6))) && SUCCEEDED(o6->GetDesc1(&d))
                && !std::wcscmp(d.DeviceName, sn.viewGdiDeviceName)) peak = d.MaxLuminance;
            if (o6) o6->Release();
            o->Release();
        }
        ad->Release();
    }
    f->Release();
    return peak;
}
// Post-write check (critic #15): no "followed" test yet. One screen, one state: on 12-08 the monitor read DXGI 1015.27 while
// its HDR default's MHC2 peak was 1000 (its HDR state was not recorded), so equality is only a candidate; the on-screen round
// reads before and after the write with the HDR state beside both and defines the check from that.

// A screen that is not connected: its saved raw list written back to its per-user list value (critic #13; the only way to
// restore an absent screen). Called only by UndoAllPins; never in tests or CI.
inline bool RestoreIcmList(const PinRecord& r)
{
    std::wstring path;
    if (!r.snapshotTaken || !IcmKeyPath(r.instance, path)) return false;
    HKEY key = nullptr;
    const LONG open = r.listPresent ? RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr)
                                    : RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_SET_VALUE, &key);
    if (open != ERROR_SUCCESS) return !r.listPresent && open == ERROR_FILE_NOT_FOUND;
    const LONG rc = r.listPresent ? RegSetValueExW(key, L"ICMProfileAC", 0, REG_MULTI_SZ, r.list.data(), DWORD(r.list.size()))
                                  : RegDeleteValueW(key, L"ICMProfileAC");
    RegCloseKey(key);
    return rc == ERROR_SUCCESS || (!r.listPresent && rc == ERROR_FILE_NOT_FOUND);
}

// ---- the one store (logic: PinStore) in the settings key, value HdrPinStore; read here, written only by UpdatePinStore ----
inline bool LoadPinStore(PinStore& st)
{
    st = {};
    std::wstring w(4096, L'\0');
    DWORD bytes = DWORD(w.size() * sizeof(wchar_t));
    LONG rc = RegGetValueW(HKEY_CURRENT_USER, Root().c_str(), L"HdrPinStore", RRF_RT_REG_SZ, nullptr, &w[0], &bytes);
    if (rc == ERROR_MORE_DATA) { w.assign(bytes / sizeof(wchar_t) + 1, L'\0'); rc = RegGetValueW(HKEY_CURRENT_USER, Root().c_str(), L"HdrPinStore", RRF_RT_REG_SZ, nullptr, &w[0], &bytes); }
    if (rc == ERROR_FILE_NOT_FOUND) return true;   // never paired: an empty store
    if (rc != ERROR_SUCCESS) return false;
    w.resize(wcsnlen(w.c_str(), w.size()));
    return LoadStore(detail::Utf8(w), st);
}
// An unreadable store is kept beside it, raw (type + bytes), as HdrPinStore.bad: one copy, newest wins, never deleted.
inline bool KeepDamagedStore()
{
    DWORD type = 0, bytes = 0;
    const auto get = [&](void* d) { return RegGetValueW(HKEY_CURRENT_USER, Root().c_str(), L"HdrPinStore", RRF_RT_ANY | RRF_NOEXPAND, &type, d, &bytes); };
    if (get(nullptr) != ERROR_SUCCESS) return false;
    std::vector<BYTE> b(bytes + 2);
    if (get(b.data()) != ERROR_SUCCESS) return false;
    return RegSetKeyValueW(HKEY_CURRENT_USER, Root().c_str(), L"HdrPinStore.bad", type, b.data(), bytes) == ERROR_SUCCESS;
}
// The ONE writer (player hook records, the page's picks, the give-back button): load -> fn -> save when fn changed it,
// all under one cross-process mutex so no writer overwrites another's part. Lock not had in 2 s = Busy, no write. A damaged
// store is moved aside (KeepDamagedStore) and fn starts from an empty one = Reset; if the copy fails nothing is replaced.
template <class F> inline PinSave UpdatePinStore(F&& fn)
{
    const HANDLE m = CreateMutexW(nullptr, FALSE, L"Local\\PushMPC.HdrPinStore");
    if (!m) return PinSave::WriteFailed;
    const DWORD w = WaitForSingleObject(m, 2000);
    PinSave r = PinSave::Busy;
    if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) {
        PinStore st;
        const bool damaged = !LoadPinStore(st);
        if (damaged) st = {};
        if (damaged && !KeepDamagedStore()) r = PinSave::WriteFailed;
        else if (!fn(st) && !damaged) r = PinSave::Unchanged;
        else {
            const std::wstring t = detail::Wide(SaveStore(st));
            r = RegSetKeyValueW(HKEY_CURRENT_USER, Root().c_str(), L"HdrPinStore", REG_SZ, t.c_str(), DWORD((t.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS
                ? PinSave::WriteFailed : damaged ? PinSave::Reset : PinSave::Ok;
        }
        ReleaseMutex(m);
    }
    CloseHandle(m);
    return r;
}
inline int64_t UnixMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// The one entry for screen-appears / player-start: DecidePin per live screen, ApplyPin on Write (one write per screen per
// event), the record's change-back count stored from these events only. Inert unless the setting is on AND a pairing
// exists: it returns before reading anything else. True = the store changed (the caller saves it).
inline bool PinOnEvent(PinMode mode, PinEvent ev, const std::vector<ActiveDisplay>& screens, PinStore& st)
{
    if (mode == PinMode::Off || ev == PinEvent::MidPlay || st.pairings.empty()) return false;
    const auto profiles = ReadProfiles(ColorDir());
    bool changed = false;
    for (const auto& a : screens) {
        const LiveScreen s = ToLiveScreen(a, ReadHdrDefault(a), st.records);
        const PinDecision d = DecidePin(mode, ev, st.pairings, profiles, s);
        PinRecord r = s.rec;
        bool mine = d.changeBacks != r.changeBacks;
        r.changeBacks = d.changeBacks;
        mine |= d.act == PinAct::Write && ApplyPin(a, d.profile, s.osDefault, UnixMs(), r);
        if (!mine) continue;
        changed = true;
        auto it = std::find_if(st.records.begin(), st.records.end(), [&](const PinRecord& x) { return SameText(x.instance, r.instance); });
        if (it != st.records.end()) *it = std::move(r); else st.records.push_back(std::move(r));
    }
    return changed;
}
// DisplayWatcher's OnScreens hook: player start and monitor arrival; the host's setting is read at each event (a give-back
// that set Off stops a player that is already open).
inline DisplayWatcher::OnScreens PinHook(std::function<PinMode()> mode)
{
    return [mode](const std::vector<ActiveDisplay>& screens, bool started) {
        const PinMode m = mode();
        if (m != PinMode::Off) UpdatePinStore([&](PinStore& st) { return PinOnEvent(m, started ? PinEvent::PlayerStart : PinEvent::ScreenAppears, screens, st); });
    };
}
// Uninstall / "give Windows its old profiles back": live screens through the OS calls (UndoPin), absent ones from their saved
// raw list (RestoreIcmList), under the store lock. Restored rows leave the store, pairings stay (the user can switch it back
// on); all = false: at least one did not restore (kept, reported by the host; rows of a store that was Reset cannot be read,
// so they are not given back). The host sets the setting to Off BEFORE this call.
inline PinSave UndoAllPins(bool& all)
{
    all = true;
    return UpdatePinStore([&](PinStore& st) {
        const auto live = ReadActiveDisplays();
        std::vector<PinRecord> keep;
        for (auto& r : st.records) {
            if (!r.snapshotTaken) continue;
            auto it = std::find_if(live.begin(), live.end(), [&](const ActiveDisplay& a) { return SameText(a.record.instance, r.instance); });
            const bool ok = it != live.end() ? UndoPin(*it, r) : RestoreIcmList(r);
            if (!ok) { all = false; keep.push_back(std::move(r)); }
        }
        const bool changed = keep.size() != st.records.size();
        st.records = std::move(keep);
        return changed;
    });
}

}  // namespace pm::hdr
#endif
