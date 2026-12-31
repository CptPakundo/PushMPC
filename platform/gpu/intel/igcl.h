// Intel's graphics control library (ControlLib.dll, in System32 with Intel's driver): can Adaptive Sync run on one display, and is
// it switched on; and one 3D feature per program, variable refresh for a windowed picture (WindowedSync, the only write here). Structure
// layouts and entry points from Intel's public igcl_api.h (version 1.1; no SDK file shipped). Loaded once, and only when an Intel adapter drives the player's screen (vrr_query.h). It does not say whether a flip is shown in
// variable refresh now, so the rule is FreeSync's: on, and the player covers the screen (logic/vrr/policy.h DecideIntel).
#pragma once
#include "../../os/win.h"   // windows.h lean, without min / max
#include <cstdint>
#include <vector>
#include <string>
#include "../../../logic/vrr/switch.h"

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
// ctl_3d_feature_details_t, _caps_t, _getset_t; value = the enum member of their unions
struct FeatureDetail { uint32_t feature, valueType; uint64_t types; uint32_t def; uint64_t rest; int32_t customBytes; void* custom; bool perApp; int64_t conflicts; int16_t misc[4]; };
struct FeatureCaps { uint32_t size; uint8_t version; uint32_t count; FeatureDetail* list; };
struct FeatureValue { uint32_t size; uint8_t version; uint32_t feature; char* app; int8_t appChars; bool set; uint32_t valueType, value, valueRest; int32_t customBytes; void* custom; };
static_assert(sizeof(FeatureDetail) == 72 && sizeof(FeatureCaps) == 24 && sizeof(FeatureValue) == 56, "IGCL 3D feature layouts");
constexpr uint32_t kVrrWindowedBlt = 14, kEnumValue = 4, kWindowedOn = 1, kWindowedLast = 2;   // CTL_3D_FEATURE_VRR_WINDOWED_BLT ("Control VRR for windowed mode game"), CTL_PROPERTY_VALUE_TYPE_ENUM, ..._RESERVED_TURN_ON (0 auto, 2 off)
constexpr uint32_t kActive = 1, kProfileInvalid = 0, kProfileOff = 5;   // Output::config's display active bit; SyncProfile::profile

struct Library {
    using List = int(__cdecl*)(void*, uint32_t*, void**);
    void* api = nullptr; List devices = nullptr, outputs = nullptr;
    int(__cdecl* output)(void*, Output*) = nullptr; int(__cdecl* info)(void*, SyncInfo*) = nullptr; int(__cdecl* profile)(void*, SyncProfile*) = nullptr;
    int(__cdecl* features)(void*, FeatureCaps*) = nullptr; int(__cdecl* feature)(void*, FeatureValue*) = nullptr;   // optional, not in ready()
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
        l.features = reinterpret_cast<decltype(l.features)>(GetProcAddress(m, "ctlGetSupported3DCapabilities"));
        l.feature = reinterpret_cast<decltype(l.feature)>(GetProcAddress(m, "ctlGetSet3DFeature"));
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

// Variable refresh of a windowed picture per program, as a value of the one switch (logic/vrr/switch.h): its slot is the bare program name
// (the driver knows no path, so a name other programs share is never written), its text the value on every Intel card that has the
// feature per program, a figure a card: "00". No such card: no slot. Intel's header calls the feature reserved, and does not say what a program
// without an entry answers: not tried on a real card (schema/vrr.json).
class WindowedSync : public vrr::ValueIo {
public:
    explicit WindowedSync(const Library& lib) : m_lib(lib)
    {
        if (lib.api && lib.devices && lib.features && lib.feature) for (void* d : Listed(lib.devices, lib.api)) if (PerProgram(d)) m_cards.push_back(d);
    }
    bool Here() const { return !m_cards.empty(); }
    std::wstring Slot(const vrr::Program& p) override { const vrr::Player* k = vrr::FindByExe(p.exe); return Here() && k && k->nv != vrr::NvKind::SharedName ? std::wstring(k->exe) : std::wstring(); }
    bool Read(const std::wstring& exe, vrr::Value& v) override
    {
        std::wstring all;
        for (void* card : m_cards) { uint32_t one = 0; if (!Call(card, exe, false, one) || one > kWindowedLast) return false; all += Mark(one); }
        if (all.empty()) return false;
        v = all; return true;
    }
    bool Write(const std::wstring& exe, const vrr::Value& v) override   // a card gone since is left out, a new one is not touched
    {
        bool ok = v.has_value();
        for (size_t i = 0; ok && i < m_cards.size() && i < v->size(); ++i) { uint32_t one = uint32_t((*v)[i] - Mark(0)); ok = one <= kWindowedLast && Call(m_cards[i], exe, true, one); }
        return ok;
    }
    std::wstring On(const vrr::Value&) override { return std::wstring(m_cards.size(), Mark(kWindowedOn)); }

private:
    static wchar_t Mark(uint32_t value) { return wchar_t(L'0' + value); }
    bool PerProgram(void* card) const
    {
        FeatureCaps c{}; c.size = sizeof(c);
        if (m_lib.features(card, &c) != 0 || !c.count || c.count > 256) return false;
        std::vector<FeatureDetail> list(c.count); c.list = list.data();
        if (m_lib.features(card, &c) != 0) return false;
        for (const FeatureDetail& f : list) if (f.feature == kVrrWindowedBlt) return f.perApp && f.valueType == kEnumValue;
        return false;
    }
    bool Call(void* card, const std::wstring& exe, bool set, uint32_t& value) const
    {
        std::string name; for (wchar_t ch : exe) name += char(ch);   // the players' names are ASCII (policy.h kPlayers)
        FeatureValue f{}; f.size = sizeof(f); f.feature = kVrrWindowedBlt; f.app = name.data(); f.appChars = int8_t(name.size()); f.set = set; f.valueType = kEnumValue; f.value = value;
        if (m_lib.feature(card, &f) != 0) return false;
        if (!set) value = f.value;
        return true;
    }
    const Library& m_lib; std::vector<void*> m_cards;
};

}  // namespace pm::igcl
