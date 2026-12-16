// Intel's graphics control library (ControlLib.dll, in System32 with Intel's driver): can Adaptive Sync run on one display, and is
// it switched on. Structure layouts and entry points from Intel's public igcl_api.h (version 1.1; no SDK file shipped). Read only;
// loaded once, and only when an Intel adapter drives the player's screen (vrr_query.h). It does not say whether a flip is shown in
// variable refresh now, so the rule is FreeSync's: on, and the player covers the screen (logic/vrr/policy.h DecideIntel).
#pragma once
#include "../../os/win.h"   // windows.h lean, without min / max
#include <cstdint>
#include <vector>
#include "../../../logic/vrr/policy.h"

namespace pm::igcl {

struct Init { uint32_t size; uint8_t version; uint32_t app, flags, supported; uint8_t id[16]; };
struct Output {   // ctl_display_properties_t; target: Windows' display target id
    uint32_t size; uint8_t version; union { uint32_t target; struct { void* data; uint32_t bytes; } other; } id;
    uint32_t type, mux, converter; uint8_t spec[3]; uint32_t bits, converterAt, config, features[4];
    struct { uint32_t size; uint8_t version; uint64_t clock; uint32_t pixels[8]; float hz; uint32_t signal; uint8_t vic; } timing;
    uint32_t reserved[16];
};
struct SyncInfo { uint32_t size; uint8_t version; bool supported; float minHz, maxHz; uint32_t moreUs, lessUs; };
struct SyncProfile { uint32_t size; uint8_t version; uint32_t profile; float maxHz, minHz; uint32_t moreUs, lessUs; };
static_assert(sizeof(Init) == 36 && sizeof(Output) == 200 && sizeof(SyncInfo) == 24 && sizeof(SyncProfile) == 28, "IGCL layouts");
constexpr uint32_t kActive = 1, kProfileInvalid = 0, kProfileOff = 5;   // Output::config's display active bit; SyncProfile::profile

struct Library {
    using List = int(__cdecl*)(void*, uint32_t*, void**);
    void* api = nullptr; List devices = nullptr, outputs = nullptr;
    int(__cdecl* output)(void*, Output*) = nullptr; int(__cdecl* info)(void*, SyncInfo*) = nullptr; int(__cdecl* profile)(void*, SyncProfile*) = nullptr;
    bool ready() const { return api && devices && outputs && output && info && profile; }
};
inline const Library& Lib()
{
    static const Library lib = [] {
        Library l;
        const HMODULE m = LoadLibraryExW(L"ControlLib.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);   // never freed: its threads may outlive a close
        if (!m) return l;
        const auto init = reinterpret_cast<int(__cdecl*)(Init*, void**)>(GetProcAddress(m, "ctlInit"));
        l.devices = reinterpret_cast<Library::List>(GetProcAddress(m, "ctlEnumerateDevices"));
        l.outputs = reinterpret_cast<Library::List>(GetProcAddress(m, "ctlEnumerateDisplayOutputs"));
        l.output = reinterpret_cast<decltype(l.output)>(GetProcAddress(m, "ctlGetDisplayProperties"));
        l.info = reinterpret_cast<decltype(l.info)>(GetProcAddress(m, "ctlGetIntelArcSyncInfoForMonitor"));
        l.profile = reinterpret_cast<decltype(l.profile)>(GetProcAddress(m, "ctlGetIntelArcSyncProfile"));
        Init a{}; a.size = sizeof(a); a.app = (1u << 16) | 1u;   // the interface version the layouts above are from
        if (!init || init(&a, &l.api) != 0) l.api = nullptr;
        return l;
    }();
    return lib;
}
inline std::vector<void*> Listed(Library::List get, void* of)
{
    uint32_t n = 0; std::vector<void*> v;
    if (get(of, &n, nullptr) != 0 || !n || n > 64) return v;
    v.resize(n);
    if (get(of, &n, v.data()) != 0) v.clear();
    if (n < v.size()) v.resize(n);
    return v;
}
// The display with this target id, or the only active one Intel drives; false: not known (none, several and none of them it, a refused query)
inline bool AdaptiveSyncOf(const Library& lib, uint32_t target, vrr::DisplaySync& s)
{
    if (!lib.ready()) return false;
    void *pick = nullptr, *only = nullptr; int active = 0;
    for (void* d : Listed(lib.devices, lib.api)) for (void* o : Listed(lib.outputs, d)) {
        Output p{}; p.size = sizeof(p); p.timing.size = sizeof(p.timing);
        if (lib.output(o, &p) != 0 || !(p.config & kActive)) continue;
        ++active; only = o;
        if (p.id.target == target) pick = o;
    }
    if (!pick && active == 1) pick = only;
    SyncInfo i{}; i.size = sizeof(i); SyncProfile f{}; f.size = sizeof(f);
    if (!pick || lib.info(pick, &i) != 0) return false;
    if (i.supported && (lib.profile(pick, &f) != 0 || f.profile == kProfileInvalid)) return false;
    s.supported = s.usableInMode = i.supported;
    s.switchedOn = i.supported && f.profile != kProfileOff;
    return true;
}

}  // namespace pm::igcl
