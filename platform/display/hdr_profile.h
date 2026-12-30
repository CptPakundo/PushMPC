// HDR calibration profile pin, Windows part (the rule: logic/hdr/profile_pin.h; the screens: hdr_watch.h
// ReadActiveDisplays): the OS's current HDR default per active screen, the rule's LiveScreen, the raw restore record,
// the write (Add setAsDefault) and its undo, and the post-write check with a new DXGI factory.
// mscms is loaded from System32 only, its functions by GetProcAddress; missing = no API (PushMPC-only numbers).
// Never ColorProfileGetDisplayList, never the list order: the default comes only from GetDisplayDefault (HDRPIN-2).
// Writes go to the per-user scope only (the rule writes only when the OS reports it); never elevate.
#pragma once
#include "hdr_watch.h"
#include "dxgi_output.h"
#include "../../logic/hdr/profile_pin.h"
#include "../os/writer_lock.h"

#ifdef _WIN32
#include <dxgi1_6.h>
#include <algorithm>
#include <chrono>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include "../../engine/include/pushmpc/pm_root.h"
#include "../../base/utf8.h"   // the one UTF-8 conversion (D20)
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
// the names in a raw REG_MULTI_SZ, and such a value from names
inline std::vector<std::string> Names(const std::vector<uint8_t>& raw)
{
    std::vector<std::string> out;
    const wchar_t* p = reinterpret_cast<const wchar_t*>(raw.data());
    for (size_t i = 0, len = raw.size() / sizeof(wchar_t), k; i < len && p[i]; i += k + 1) {
        k = wcsnlen(p + i, len - i);   // bounded: the raw bytes need not end in a terminator
        out.push_back(stored::Bytes(std::wstring(p + i, k)));
    }
    return out;
}
inline std::vector<uint8_t> Raw(const std::vector<std::string>& names)
{
    std::wstring t;
    for (const auto& n : names) (t += stored::Wide(n)) += L'\0';
    const uint8_t* p = reinterpret_cast<const uint8_t*>(t.c_str());   // with the terminator behind the text
    return { p, p + (t.size() + 1) * sizeof(wchar_t) };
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
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {   // never throws: runs on the player's threads
        const auto& f = *it;
        if (std::error_code e; !f.is_regular_file(e)) continue;
        std::ifstream in(f.path(), std::ios::binary);
        const std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), {});
        Profile p{ stored::Bytes(f.path().filename().wstring()), ParseProfileLum(b.data(), b.size()) };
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
    const HRESULT hr = m.getDefault(scope, a.adapter, a.sourceId, kIcc, kExtended, &name);
    if (SUCCEEDED(hr) && name) d.osDefault = name;
    else if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) d.api = false;   // not read is not "none": no write follows
    if (name) LocalFree(name);
    return d;
}

// Read-only: the instance's per-user HDR list, raw: its driver key (DEVPKEY_Device_Driver) names the HKCU key
// ...\ICM\ProfileAssociations\Display\<driver key>, value ICMProfileAC (REG_MULTI_SZ). Opened KEY_READ. No key or no
// value = present false (a valid record: undo must leave it absent). false = unreadable (then no write may follow).
// The key path for an instance, present or not (PHANTOM finds a disconnected screen's device node too).
inline bool IcmKeyPath(const std::string& instance, std::wstring& path)
{
    static const DEVPROPKEY kDriver = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 11 };
    std::wstring id = stored::Wide(instance);
    DEVINST dev = 0;
    if (id.empty() || CM_Locate_DevNodeW(&dev, &id[0], CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS) return false;
    wchar_t drv[256] = {}; DEVPROPTYPE type = 0; ULONG size = sizeof(drv) - sizeof(wchar_t);
    if (CM_Get_DevNode_PropertyW(dev, &kDriver, &type, reinterpret_cast<PBYTE>(drv), &size, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING) return false;
    path = std::wstring(L"Software\\Microsoft\\Windows NT\\CurrentVersion\\ICM\\ProfileAssociations\\Display\\") + drv;
    return true;
}
inline bool ReadIcmValue(const std::wstring& path, bool& present, std::vector<uint8_t>& list)
{
    present = false; list.clear();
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

inline bool ReadIcmList(const std::string& instance, bool& present, std::vector<uint8_t>& list)
{
    std::wstring path;
    present = false; list.clear();
    return IcmKeyPath(instance, path) && ReadIcmValue(path, present, list);
}

// The two ways UndoPin (logic) gives a screen back, used only by UndoAllPins (the "Restore Windows profiles" button, Uninstall).
// A connected screen: Windows' own calls.
inline PinHands ScreenHands(const ActiveDisplay& a, const PinRecord& r)
{
    const auto& m = detail::Mscms::Get();
    return { [&](std::vector<std::string>& list, std::string& def) {
                 const HdrDefault now = ReadHdrDefault(a); bool present = false; std::vector<uint8_t> raw;
                 if (!m.Writes() || !now.api || !ReadIcmList(r.instance, present, raw)) return false;
                 list = detail::Names(raw); def = stored::Bytes(now.osDefault);
                 return true; },
             [&](const std::string& n) { return SUCCEEDED(m.remove(detail::kUser, stored::Wide(n).c_str(), a.adapter, a.sourceId, TRUE)); },
             [&](const std::string& n) { return SUCCEEDED(m.setDefault(detail::kUser, stored::Wide(n).c_str(), detail::kIcc, detail::kExtended, a.adapter, a.sourceId)); } };
}
// One that is not connected: Windows' calls do not know it, so the name goes out of its per-user list (IcmKeyPath) where it stands. The same names as before
// our first write = that value's own bytes, or no value where there was none, and with them the default. In a list the user changed since nobody can tell which
// one is the default (the order does not say it, HDRPIN-2): the order stays as it is, and Windows decides.
inline PinHands ListHands(const std::wstring& path, const PinRecord& r)
{
    const auto remove = [path, &r](const std::string& name) {
        bool present = false; std::vector<uint8_t> raw;
        if (!ReadIcmValue(path, present, raw)) return false;
        std::vector<std::string> names = detail::Names(raw);
        std::erase_if(names, [&](const std::string& n) { return SameText(n, name); });
        const bool before = names == detail::Names(r.list);
        if (before && !r.listPresent) { const LONG rc = RegDeleteKeyValueW(HKEY_CURRENT_USER, path.c_str(), L"ICMProfileAC"); return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND; }
        raw = before ? r.list : detail::Raw(names);
        return RegSetKeyValueW(HKEY_CURRENT_USER, path.c_str(), L"ICMProfileAC", REG_MULTI_SZ, raw.data(), DWORD(raw.size())) == ERROR_SUCCESS; };
    return { [path](std::vector<std::string>& list, std::string& def) {
                 bool present = false; std::vector<uint8_t> raw;
                 if (!ReadIcmValue(path, present, raw)) return false;
                 list = detail::Names(raw); def.clear();
                 return true; },
             remove, nullptr };
}

// Read-only: the screen's MaxLuminance as reported (the display module's one DXGI walk, a new factory); -1 = not found.
// The output is matched by the source's GDI name.
inline double DxgiPeak(const ActiveDisplay& a)
{
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sn = {};
    sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; sn.header.size = sizeof(sn);
    sn.header.adapterId = a.adapter; sn.header.id = a.sourceId;
    return DisplayConfigGetDeviceInfo(&sn.header) == ERROR_SUCCESS ? pm::display::ReadOutputLuminance(nullptr, sn.viewGdiDeviceName).raw : -1;
}
// Post-write check (critic #15): no "followed" test yet. One screen, one state: on 12-08 the monitor read DXGI 1015.27 while
// its HDR default's MHC2 peak was 1000 (its HDR state was not recorded), so equality is only a candidate; the on-screen round
// reads before and after the write with the HDR state beside both and defines the check from that.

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
    return LoadStore(stored::Bytes(w), st);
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
inline bool WritePinStore(const PinStore& st)   // only under UpdatePinStore's lock
{
    const std::wstring t = stored::Wide(SaveStore(st));
    return RegSetKeyValueW(HKEY_CURRENT_USER, Root().c_str(), L"HdrPinStore", REG_SZ, t.c_str(), DWORD((t.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}
// The ONE writer (player hook records, the page's picks, the give-back button): load -> fn -> save when fn changed it,
// all under one cross-process mutex so no writer overwrites another's part. Lock not had (WriterLock) = Busy, no write. A damaged
// store is moved aside (KeepDamagedStore) and fn starts from an empty one = Reset; if the copy fails nothing is replaced.
template <class F> inline PinSave UpdatePinStore(F&& fn)
{
    const WriterLock lock(names::kHdrPinMutexWin);
    if (!lock.held()) return PinSave::Busy;
    PinStore st;
    const bool damaged = !LoadPinStore(st);
    if (damaged) st = {};
    if (damaged && !KeepDamagedStore()) return PinSave::WriteFailed;
    if (!fn(st) && !damaged) return PinSave::Unchanged;
    return !WritePinStore(st) ? PinSave::WriteFailed : damaged ? PinSave::Reset : PinSave::Ok;
}
inline int64_t UnixMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// The pin rule's view of this PC (logic PinOs). makeDefault is the only call that changes a colour association: one Add
// (setAsDefault), per-user scope only (the rule writes only when the OS reports it). Built by hdr_pin_host.h; the companion
// app's page builds it to read only (now, profiles).
inline PinOs WinPinOs(const std::vector<ActiveDisplay>& live)
{
    PinOs os;
    os.profiles = [] { return ReadProfiles(ColorDir()); };
    os.now = [&live](size_t i) { const HdrDefault d = ReadHdrDefault(live[i]); return PinOs::Now{ d.api && detail::Mscms::Get().Writes(), d.userScope, stored::Bytes(d.osDefault) }; };
    os.snapshot = [](size_t, PinRecord& r) { return ReadIcmList(r.instance, r.listPresent, r.list); };
    os.listed = [](const PinRecord& r, const std::string& name) { const auto n = detail::Names(r.list); return std::any_of(n.begin(), n.end(), [&](const std::string& x) { return SameText(x, name); }); };
    os.save = &WritePinStore;
    os.makeDefault = [&live](size_t i, const std::string& name) { return SUCCEEDED(detail::Mscms::Get().add(detail::kUser, stored::Wide(name).c_str(), live[i].adapter, live[i].sourceId, TRUE, TRUE)); };
    os.clock = &UnixMs;
    return os;
}
// Uninstall / "Restore Windows profiles": every screen by the one rule (UndoPin), live ones through the OS calls, absent ones in
// their list, under the store lock. Restored rows leave the store, pairings stay (the user can switch it back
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
            std::wstring path;
            const bool ok = it != live.end() ? UndoPin(r, ScreenHands(*it, r)) : IcmKeyPath(r.instance, path) && UndoPin(r, ListHands(path, r));
            if (!ok) { all = false; keep.push_back(std::move(r)); }
        }
        const bool changed = keep.size() != st.records.size();
        st.records = std::move(keep);
        return changed;
    });
}

}  // namespace pm::hdr
#endif
