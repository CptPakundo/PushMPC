// HDR calibration profile pin, Windows part: the OS's current HDR default per active screen (the rule:
// logic/hdr/profile_pin.h; the screens: hdr_watch.h ReadActiveDisplays). Read side only so far; the write path
// (Add setAsDefault / Remove + SetDisplayDefault, raw restore record) lands next to it in a later round.
// mscms is loaded from System32 only, its functions by GetProcAddress; missing = no API (PushMPC-only numbers).
// Never ColorProfileGetDisplayList, never the list order: the default comes only from GetDisplayDefault (HDRPIN-2).
#pragma once
#include "hdr_watch.h"

#ifdef _WIN32
#include <string>

namespace pm::hdr {

struct HdrDefault {
    bool api = false;              // mscms has both functions (Windows 10 2004+ / 11)
    bool userScope = false;        // the screen's associations are per user (write allowed); false = system-wide or unknown
    std::wstring osDefault;        // current HDR (EXTENDED_DISPLAY_COLOR_MODE) default profile, "" = none
};

namespace detail {
struct Mscms {
    using GetScope = HRESULT(WINAPI*)(LUID, UINT32, int*);
    using GetDefault = HRESULT(WINAPI*)(int, LUID, UINT32, int, int, LPWSTR*);
    GetScope getScope = nullptr;
    GetDefault getDefault = nullptr;
    Mscms()
    {
        if (HMODULE m = LoadLibraryExW(L"mscms.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            getScope = reinterpret_cast<GetScope>(GetProcAddress(m, "ColorProfileGetDisplayUserScope"));
            getDefault = reinterpret_cast<GetDefault>(GetProcAddress(m, "ColorProfileGetDisplayDefault"));
        }
    }
    static const Mscms& Get() { static const Mscms s; return s; }
};
}  // namespace detail

// Read-only. Scope from GetDisplayUserScope (never assumed); the default in that scope, HDR subtype.
inline HdrDefault ReadHdrDefault(const ActiveDisplay& a)
{
    enum { kSystem = 0, kUser = 1, kIcc = 0, kExtended = 8 };   // WCS_PROFILE_MANAGEMENT_SCOPE, CPT_ICC, CPST_EXTENDED_DISPLAY_COLOR_MODE
    const auto& m = detail::Mscms::Get();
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

}  // namespace pm::hdr
#endif
