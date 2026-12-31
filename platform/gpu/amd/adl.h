// AMD's Display Library (atiadlxx.dll, in System32 with AMD's driver): FreeSync of one display, read, and switched for the screen a film plays
// on (ScreenSync, the only write here). Structure layouts from AMD's public ADL interface (GPUOpen display-library, adl_structures.h /
// adl_defines.h, MIT), entry points as its documentation (display.h) declares them; no SDK file shipped. System32 copy only, pinned,
// one context. PUSHMPC_NO_AMD_ADL=1 (or PushFPS's VEYRA_NO_AMD_ADL=1) skips it.
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include "../../os/win.h"   // windows.h lean, without min / max
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "../../../logic/settings/adapter_arg.h"   // NumberArg
#include "../../../logic/vrr/switch.h"

namespace pm::adl {

// AMD FreeSync as ADL answers it (PushFPS PushFreeSync.h pushFreeSyncFrom): capStatus / stateStatus ADL return codes
// (0 = ADL_OK; a display without FreeSync makes the driver refuse the capability query), caps the capability bits
// (ADL_FREESYNC_CAP_DISPLAYSUPPORTED 1<<2, ADL_FREESYNC_CAP_CURRENTMODESUPPORTED 1<<3), useCases the use cases
// FreeSync is switched on for (0 = off)
inline vrr::DisplaySync FreeSyncFrom(int capStatus, int caps, int stateStatus, int useCases)
{
    vrr::DisplaySync s;
    if (capStatus != 0) return s;
    s.supported = (caps & (1 << 2)) != 0;
    s.usableInMode = (caps & (1 << 3)) != 0;
    s.switchedOn = s.supported && s.usableInMode && stateStatus == 0 && useCases != 0;
    return s;
}
struct Adapter {
    int size, index; char udid[256]; int bus, device, function, vendor;
    char adapterName[256], displayName[256]; int present, exist;
    char driverPath[256], driverPathExt[256], pnp[256]; int osDisplayIndex;
};
struct Display {
    int logical, physical, logicalAdapter, physicalAdapter, controller;
    char name[256], manufacturer[256]; int type, outputType, connector, mask, value;
};
struct Cap { int caps, minMicroHz, maxMicroHz; unsigned char label; char reserved[3]; int reservedEx[4]; };
static_assert(sizeof(Adapter) == 1572 && sizeof(Display) == 552 && sizeof(Cap) == 32, "ADL layouts");
struct Library {
    using Alloc = void*(__stdcall*)(int);
    using Create = int(__cdecl*)(Alloc, int, void**);
    using Count = int(__cdecl*)(void*, int*);
    using Adapters = int(__cdecl*)(void*, Adapter*, int);
    using Displays = int(__cdecl*)(void*, int, int*, Display**, int);
    using GetCap = int(__cdecl*)(void*, int, int, Cap*);
    using GetState = int(__cdecl*)(void*, int, int, int*, int*, int*, int*);
    void* context = nullptr; Count count = nullptr; Adapters adapters = nullptr; Displays displays = nullptr;
    GetCap getCap = nullptr; GetState getState = nullptr;
    int(__cdecl* setState)(void*, int, int, int, int) = nullptr;   // both optional, not in ready()
    int(__cdecl* refresh)(void*) = nullptr;
    bool ready() const { return context && count && adapters && displays && getCap && getState; }
};
inline void* __stdcall Allocate(int size) { return size > 0 ? std::malloc(size_t(size)) : nullptr; }
inline const Library& Lib()
{
    static const Library lib = [] {
        Library l;
        wchar_t skip[4]{};
        if ((pm_env_w(L"PUSHMPC_NO_AMD_ADL", skip, 4) && skip[0] == L'1') || (pm_env_w(L"VEYRA_NO_AMD_ADL", skip, 4) && skip[0] == L'1')) return l;
        wchar_t sys[MAX_PATH]{};
        const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return l;
        HMODULE m = LoadLibraryExW((std::wstring(sys) + L"\\atiadlxx.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return l;
        HMODULE pinned = nullptr; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(m), &pinned);
        auto create = reinterpret_cast<Library::Create>(GetProcAddress(m, "ADL2_Main_Control_Create"));
        Library t;
        t.count = reinterpret_cast<Library::Count>(GetProcAddress(m, "ADL2_Adapter_NumberOfAdapters_Get"));
        t.adapters = reinterpret_cast<Library::Adapters>(GetProcAddress(m, "ADL2_Adapter_AdapterInfo_Get"));
        t.displays = reinterpret_cast<Library::Displays>(GetProcAddress(m, "ADL2_Display_DisplayInfo_Get"));
        t.getCap = reinterpret_cast<Library::GetCap>(GetProcAddress(m, "ADL2_Display_FreeSync_Cap"));
        t.getState = reinterpret_cast<Library::GetState>(GetProcAddress(m, "ADL2_Display_FreeSyncState_Get"));
        t.setState = reinterpret_cast<decltype(t.setState)>(GetProcAddress(m, "ADL2_Display_FreeSyncState_Set"));
        t.refresh = reinterpret_cast<decltype(t.refresh)>(GetProcAddress(m, "ADL2_Main_Control_Refresh"));
        if (!create || !t.count || !t.adapters || !t.displays || !t.getCap || !t.getState) return l;
        void* context = nullptr;
        if (create(&Allocate, 1, &context) != 0 || !context) return l;   // 1 = connected adapters only
        t.context = context;
        return t;
    }();
    return lib;
}
// one call at a time: a context made as ours is not safe for two threads at once (AMD's adl_defines.h, ADL_THREADING_UNLOCKED), and the display reader's
// and the screen watcher's share it
inline std::recursive_mutex& Turn() { static std::recursive_mutex m; return m; }
struct At { int adapter = -1, display = -1; bool operator==(const At&) const = default; };
// The displays with this GDI name (MONITORINFOEXW::szDevice; more than one where they are cloned); none = the AMD driver does not know it
inline std::vector<At> DisplaysAt(const Library& lib, const wchar_t* gdiDevice)
{
    std::vector<At> all;
    if (!lib.ready() || !gdiDevice || !gdiDevice[0]) return all;
    char device[CCHDEVICENAME * 2]{};
    if (!WideCharToMultiByte(CP_ACP, 0, gdiDevice, -1, device, int(sizeof(device)), nullptr, nullptr)) return all;
    int count = 0;
    if (lib.count(lib.context, &count) != 0 || count <= 0 || count > 64) return all;
    std::vector<Adapter> list(static_cast<size_t>(count));
    for (auto& a : list) { std::memset(&a, 0, sizeof(a)); a.size = int(sizeof(Adapter)); }
    if (lib.adapters(lib.context, list.data(), int(sizeof(Adapter)) * count) != 0) return all;
    for (auto& a : list) {
        a.displayName[sizeof(a.displayName) - 1] = 0;
        if (std::strcmp(a.displayName, device) != 0) continue;
        int n = 0; Display* info = nullptr;
        if (lib.displays(lib.context, a.index, &n, &info, 0) == 0 && info && n > 0 && n <= 64)
            for (int i = 0; i < n; ++i)
                if (info[i].logicalAdapter == a.index && (info[i].value & 0x3) == 0x3) all.push_back({ a.index, info[i].logical });   // connected | mapped
        std::free(info);
    }
    return all;
}
// the same, where a name is not known: the driver's list is as old as the context until it is told to look again (AMD: ADL2_Main_Control_Refresh), and a screen
// may have come since. Once in a while: next to another maker's card every one of its screens is such a name
inline std::vector<At> FindDisplays(const Library& lib, const wchar_t* gdiDevice)
{
    constexpr ULONGLONG kLooksEveryMs = 10000;
    static std::map<void*, ULONGLONG> looked;   // per context, under Turn
    std::vector<At> all = DisplaysAt(lib, gdiDevice);
    if (!all.empty() || !lib.refresh || !lib.ready() || !gdiDevice || !gdiDevice[0]) return all;
    if (ULONGLONG& at = looked[lib.context]; at && GetTickCount64() - at < kLooksEveryMs) return all; else at = GetTickCount64();
    return lib.refresh(lib.context) == 0 ? DisplaysAt(lib, gdiDevice) : all;
}
// FreeSync of that display; returns the use cases it is on for, -1 where the driver does not say
inline int UsesAt(const Library& lib, const At& at, vrr::DisplaySync& out)
{
    Cap cap{}; int useCases = 0, defaults = 0, minHz = 0, maxHz = 0;
    const int capStatus = lib.getCap(lib.context, at.adapter, at.display, &cap);
    const int stateStatus = capStatus == 0 ? lib.getState(lib.context, at.adapter, at.display, &useCases, &defaults, &minHz, &maxHz) : capStatus;
    out = FreeSyncFrom(capStatus, cap.caps, stateStatus, useCases);
    return stateStatus == 0 ? useCases : -1;
}
inline bool QueryFreeSync(const Library& lib, const wchar_t* gdiDevice, vrr::DisplaySync& out)
{
    const std::lock_guard<std::recursive_mutex> one(Turn()); const auto all = FindDisplays(lib, gdiDevice);
    if (!all.empty()) UsesAt(lib, all.front(), out);
    return !all.empty();
}

// FreeSync of a screen as a value of the one switch (logic/vrr/film.h): its slot is the monitor's connection as Windows keeps it over a restart
// (display::DisplayFacts::attachment), its text the driver's use cases as a figure, 0 = off. On: all three of AMD's (static screen,
// video, gaming), as AMD's own sample switches it, at the rate the driver chooses. AMD keeps a change over a restart only when told to (ADL_Flush_Driver_Data):
// it is not told. Not tried on a real card (schema/vrr.json).
class ScreenSync : public vrr::ValueIo {
public:
    using Name = std::function<std::wstring(const std::wstring& slot)>;   // the GDI name that screen has now; empty: it is away
    // lib is asked at the first use: no AMD card, no use. asked: the slot of the screen a page or a player's start is on
    ScreenSync(const Library& (*lib)(), Name gdi, std::function<std::wstring()> asked) : m_lib(lib), m_gdi(std::move(gdi)), m_asked(std::move(asked)) {}
    std::wstring Slot(const vrr::Program&) override { return m_asked(); }
    bool Read(const std::wstring& slot, vrr::Value& v) override
    {
        const int uses = Look(slot).uses;
        if (uses < 0) return false;
        v = std::to_wstring(uses); return true;
    }
    bool Write(const std::wstring& slot, const vrr::Value& v) override
    {
        const std::lock_guard<std::recursive_mutex> one(Turn()); const int want = v ? int(NumberArg(*v)) : 0; const Seen s = Look(slot);
        return v && s.uses >= 0 && (!want || s.sync.usableInMode) && m_lib().setState && m_lib().setState(m_lib().context, s.at.adapter, s.at.display, want, 0) == 0;
    }
    std::wstring Cannot() override { return m_lib().ready() && !m_lib().setState ? L"this version of AMD's driver has no way to switch it" : L""; }
    std::wstring On(const vrr::Value& now) override { return now && *now != L"0" ? *now : std::to_wstring(kStatic | kVideo | kGaming); }

private:
    static constexpr int kStatic = 1, kVideo = 2, kGaming = 4;   // ADL_FREESYNC_USECASE_*
    struct Seen { vrr::DisplaySync sync; int uses = -1; At at; };
    Seen Look(const std::wstring& slot) const   // uses -1: away, no FreeSync, or no answer
    {
        Seen best; const std::wstring gdi = m_gdi(slot); if (gdi.empty()) return best;
        const std::lock_guard<std::recursive_mutex> one(Turn()); const auto all = FindDisplays(m_lib(), gdi.c_str());
        for (const At& at : all) {   // cloned ones share the name: the one this slot was, else (a helper, the next start) one that is on
            Seen s; s.at = at; s.uses = UsesAt(m_lib(), at, s.sync); if (!s.sync.supported) s.uses = -1;
            const auto was = m_was.find(slot); const bool his = was != m_was.end() && was->second == at;
            if (his || best.at == At{} || (best.uses <= 0 && s.uses > 0)) best = s;
            if (his) break;
        }
        if (best.uses >= 0) m_was[slot] = best.at;
        return best;
    }
    const Library& (*m_lib)(); Name m_gdi; std::function<std::wstring()> m_asked;
    mutable std::map<std::wstring, At> m_was;   // the driver's number of each slot's display, as last seen (under Turn)
};

}  // namespace pm::adl
