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
#include <cwchar>
#include <string>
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
inline bool ReadIcmList(const std::string& instance, bool& present, std::vector<uint8_t>& list)
{
    static const DEVPROPKEY kDriver = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 11 };
    present = false; list.clear();
    std::wstring id = detail::Wide(instance);
    DEVINST dev = 0;
    if (id.empty() || CM_Locate_DevNodeW(&dev, &id[0], CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return false;
    wchar_t drv[256] = {}; DEVPROPTYPE type = 0; ULONG size = sizeof(drv) - sizeof(wchar_t);
    if (CM_Get_DevNode_PropertyW(dev, &kDriver, &type, reinterpret_cast<PBYTE>(drv), &size, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING) return false;
    const std::wstring path = std::wstring(L"Software\\Microsoft\\Windows NT\\CurrentVersion\\ICM\\ProfileAssociations\\Display\\") + drv;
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

// NOT CALLED YET (R4 wires it to DecidePin's Write; R6 runs it once with the user present). One write per event, per-user
// scope only. The raw restore record is taken first if the instance has none (critic #12); no record = no write.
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
    return true;
}

// NOT CALLED YET. Undo = remove what PushMPC added (not a profile the list already held) + the previous default back when
// there was one; true only when the list then equals the snapshot byte for byte (mismatch: report, no retry; critic #12).
inline bool UndoPin(const ActiveDisplay& a, const PinRecord& r)
{
    const auto& m = detail::Mscms::Get();
    if (!m.Writes() || !r.snapshotTaken || r.lastWritten.empty()) return false;
    if (!detail::ListHas(r.list, r.lastWritten) && FAILED(m.remove(detail::kUser, detail::Wide(r.lastWritten).c_str(), a.adapter, a.sourceId, TRUE))) return false;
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
// Post-write check (critic #15): no "followed" test yet. Measured 12-08 on the monitor: DXGI 1015.27 while its HDR default's
// MHC2 peak is 1000, so equality with the MHC2 peak is not the criterion; the on-screen round measures before/after.

}  // namespace pm::hdr
#endif
