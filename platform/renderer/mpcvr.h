// MPC Video Renderer adapter (platform/renderer): which renderer sits behind the filter's output, and session-only
// changes of its settings through its own IVideoRenderer::GetSettings / SetSettings. Our changes are not saved; a
// renderer made for the next file starts from the user's saved settings again. The renderer saves ALL its settings
// itself on its property page's OK / Apply and on its statistics toggle (VideoRenderer.cpp SaveSettings): if that ran
// while our switch was off, VpSession::End saves the user's value back through the same SaveSettings.
// Settings_t is an unversioned C++ struct: each part is touched only for the renderer builds whose layout was read from
// the renderer's source (kLayouts, data). The decisions (when, which switch) are logic/vrr/policy.h.
// The session walk is a template over the renderer interface and its Settings_t, so the contract check drives the same
// code with a fake (tests/contract/mpcvr.cpp); the filter instantiates it with IVideoRenderer.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>
#include "../../logic/vrr/policy.h"
#pragma comment(lib, "version.lib")
#pragma comment(lib, "advapi32.lib")

namespace pm::mpcvr {

// the renderer's file version a.b.c.rev (rev = the source's commit count, revision.h REV_NUM); found: the module is
// MpcVideoRenderer*.ax (another renderer once reused its CLSID, so the module name is checked too)
struct Identity { bool found = false; unsigned major = 0, minor = 0, build = 0, rev = 0; std::wstring module; };
// layouts read from the renderer's source (git show <commit>:Source/IVideoRenderer.h, DX11VideoProcessor.cpp):
//   vp: Settings_t up to VPFmts, the per-format VP switch and IVideoRenderer's method order are the same from 1e8c292
//       (0.10.9.2605, the release SVP ships) through 39a5fe00 (0.11.2.2651) and 883bbc74 (0.11.2.2669, the build
//       PushMPC pins): no commit in between touches those lines (git log -G over the header and over
//       VPFmts|disableD3D11VP|OPT_VPEnable in Source/ is empty);
//   toneMap: the HDR tone-map fields sit where this build's header has them from 7650797 (rev 2622) on; the whole
//       header is identical at the 0.11.1 tag 6be828b (rev 2636) and at 39a5fe00. Version.h: 0.11.1 = rev 2636..2637,
//       0.11.2 = rev 2638 on (so no 0.11.2 build predates the tone-map tail).
struct Layout { unsigned major, minor, build, revMin, revMax; bool vp, toneMap; };
inline constexpr Layout kLayouts[] = {
    { 0, 10, 9, 2605, 2605, true, false },
    { 0, 11, 1, 2636, 2637, true, true },
    { 0, 11, 2, 2638, 2669, true, true },
};
inline const Layout* LayoutOf(const Identity& id)
{
    if (!id.found) return nullptr;
    for (const Layout& l : kLayouts)
        if (l.major == id.major && l.minor == id.minor && l.build == id.build && id.rev >= l.revMin && id.rev <= l.revMax) return &l;
    return nullptr;
}
inline std::string VersionText(const Identity& id) { return std::to_string(id.major) + "." + std::to_string(id.minor) + "." + std::to_string(id.build) + "." + std::to_string(id.rev); }

// the module that implements a COM object (its vtable's first entry) and that module's file version
inline Identity Identify(IUnknown* obj)
{
    Identity id;
    HMODULE mod = nullptr; wchar_t path[MAX_PATH] = {};
    if (!obj || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, *reinterpret_cast<LPCWSTR*>(obj), &mod)
        || !GetModuleFileNameW(mod, path, MAX_PATH)) return id;
    const wchar_t* base = wcsrchr(path, L'\\'); id.module = base ? base + 1 : path;
    DWORD h = 0; const DWORD sz = GetFileVersionInfoSizeW(path, &h);
    std::string vi(sz, '\0'); VS_FIXEDFILEINFO* ffi = nullptr; UINT len = 0;
    if (_wcsnicmp(id.module.c_str(), L"MpcVideoRenderer", 16) != 0 || !sz || !GetFileVersionInfoW(path, 0, sz, vi.data())
        || !VerQueryValueW(vi.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) || !ffi) return id;
    id.found = true;
    id.major = HIWORD(ffi->dwFileVersionMS); id.minor = LOWORD(ffi->dwFileVersionMS); id.build = HIWORD(ffi->dwFileVersionLS); id.rev = LOWORD(ffi->dwFileVersionLS);
    return id;
}

// Settings_t with slack behind it: the renderer copies its own struct size; only the proven head is read or changed
template <class S> struct Padded { S s; unsigned char slack[512] = {}; };
template <class F> bool& VpBit(F& f, vrr::VpSwitch sw)
{
    switch (sw) { case vrr::VpSwitch::Nv12: return f.bNV12; case vrr::VpSwitch::P01x: return f.bP01x; case vrr::VpSwitch::Yuy2: return f.bYUY2; default: return f.bOther; }
}
template <class F> bool VpBitsSane(const F& f)   // each switch a real bool (0 / 1): else the layout is not the one we know
{
    unsigned char b[4]; std::memcpy(&b[0], &f.bNV12, 1); std::memcpy(&b[1], &f.bP01x, 1); std::memcpy(&b[2], &f.bYUY2, 1); std::memcpy(&b[3], &f.bOther, 1);
    for (unsigned char x : b) if (x > 1) return false;
    return true;
}

// the renderer's saved value of a switch (its own registry key, read only; absent = on, its default): what its next
// instance starts from. GetSettings shows memory only, so this is the one place a save of our "off" is visible.
inline bool SavedVpOn(vrr::VpSwitch sw)
{
    static const wchar_t* const kName[] = { L"VPEnableNV12", L"VPEnableP01x", L"VPEnableYUY2", L"VPEnableOther" };   // VpSwitch order
    DWORD v = 1, n = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\MPC-BE Filters\\MPC Video Renderer", kName[size_t(sw)], RRF_RT_REG_DWORD, nullptr, &v, &n) != ERROR_SUCCESS || v != 0;
}

// Begin's answer, one log line each (the first two come from the policy: not wanted)
enum class VpResult : uint8_t { SwitchedOff, AlreadyOff, UserFixedRefresh, DisplayNoVrr, NotProven, NotRecognised, NoRenderer };
inline std::string VpResultText(VpResult r, const Identity& id)
{
    switch (r) {
    case VpResult::SwitchedOff: return "switched off for this session (the user's value back at disconnect)";
    case VpResult::AlreadyOff: return "already off (the user's own setting): left as it is";
    case VpResult::UserFixedRefresh: return "not switched: VRR is off in PushMPC's settings (fixed refresh)";
    case VpResult::DisplayNoVrr: return "not switched: the display cannot do VRR";
    case VpResult::NotProven: return "not switched: MPC Video Renderer " + VersionText(id) + " is not a build whose settings layout is proven";
    case VpResult::NotRecognised: {
        std::string m; for (const wchar_t c : id.module) m += c < 128 ? char(c) : '?';
        return "not switched: the renderer module (" + m + ") is not a recognised MPC Video Renderer"; }
    default: return "not switched: the renderer has no MPC Video Renderer settings interface";
    }
}
// End's answer
enum class VpEnd : uint8_t { NothingToRestore, Restored, RestoredAndResaved, LeftAsIs };
inline const char* VpEndText(VpEnd e)
{
    static const char* const t[] = { "nothing to restore", "the user's value restored",
                                     "the user's value restored and saved again (the renderer had saved its settings while it was off)",
                                     "changed meanwhile (by the user): left as it is" };
    return t[size_t(e)];
}

// The renderer's video processor off for one format, for the session; End puts the user's value back. P: a pointer or
// a COM smart pointer to the renderer interface; S: its Settings_t; SavedOn: the saved-value reader (a fake in the check).
template <class S, class P, bool (*SavedOn)(vrr::VpSwitch) = SavedVpOn> class VpSession {
public:
    VpResult Begin(const P& vr, const Identity& id, vrr::VpSwitch sw, vrr::VpOff why)
    {
        if (m_vr) return VpResult::SwitchedOff;   // already ours this session: a second connect attempt must not record our "off" as the user's value
        if (why != vrr::VpOff::Wanted) return why == vrr::VpOff::UserFixedRefresh ? VpResult::UserFixedRefresh : VpResult::DisplayNoVrr;
        if (!vr) return VpResult::NoRenderer;
        if (!id.found) return VpResult::NotRecognised;
        const Layout* l = LayoutOf(id);
        if (!l || !l->vp) return VpResult::NotProven;
        Padded<S> st; vr->GetSettings(st.s);
        if (!VpBitsSane(st.s.VPFmts)) return VpResult::NotProven;
        bool& b = VpBit(st.s.VPFmts, sw);
        if (!b) return VpResult::AlreadyOff;
        b = false; vr->SetSettings(st.s);
        m_vr = vr; m_sw = sw; m_savedOn = SavedOn(sw);
        return VpResult::SwitchedOff;
    }
    // re-read, and only our switch back on, only while it still reads as we left it (a change the user made meanwhile
    // stays); if the renderer saved its settings meanwhile (saved value on -> off), its own save path writes them again
    VpEnd End()
    {
        if (!m_vr) return VpEnd::NothingToRestore;
        Padded<S> st; m_vr->GetSettings(st.s);
        bool& b = VpBit(st.s.VPFmts, m_sw);
        VpEnd e = VpEnd::LeftAsIs;
        if (VpBitsSane(st.s.VPFmts) && !b) {
            b = true; m_vr->SetSettings(st.s); e = VpEnd::Restored;
            if (m_savedOn && !SavedOn(m_sw)) { m_vr->SaveSettings(); e = VpEnd::RestoredAndResaved; }
        }
        m_vr = P{};
        return e;
    }
    bool Active() const { return bool(m_vr); }
private:
    P m_vr{};
    vrr::VpSwitch m_sw = vrr::VpSwitch::Other;
    bool m_savedOn = true;   // the saved value at Begin: on (else a later "off" there is not ours to undo)
};

// MPC Video Renderer's HDR tone map for the session (local tone mapping Spline at the display's nits): only for builds
// whose tail layout is proven (toneMap); others take the registry values the filter writes at their next start
template <class S, class P> std::string ApplyHdrToneMap(const P& vr, const Identity& id, int nits)
{
    if (!vr) return {};
    const Layout* l = LayoutOf(id);
    if (!l || !l->toneMap) return "MPC Video Renderer " + (id.found ? VersionText(id) : std::string("(not identified)")) + ": its HDR settings apply from its next start";
    Padded<S> st; vr->GetSettings(st.s);
    if (st.s.bHdrLocalToneMapping && st.s.iHdrLocalToneMappingType == 7 && st.s.iHdrDisplayMaxNits == nits) return {};
    st.s.bHdrLocalToneMapping = true; st.s.iHdrLocalToneMappingType = 7; st.s.iHdrDisplayMaxNits = nits;
    vr->SetSettings(st.s);
    return "MPC Video Renderer HDR settings applied live (IVideoRenderer::SetSettings): local tone mapping Spline, " + std::to_string(nits) + " cd/m2";
}
// its HDR tone map as it runs (the stats overlay; proven tail layouts only): type << 16 | dvOwn << 15 | nits, 0 = off, pass-through
// or not read. dvOwn: iHdrDoviToneMappingType (same tail from 7650797 on: 6 = ST 2094-10, 0 = the HDR method) is not the HDR
// method, so a Dolby Vision source with L1 metadata (not visible to PushMPC) takes ST 2094-10 (DX11VideoProcessor HdrLocalToneMappingType)
template <class S, class P> int HdrToneMapNow(const P& vr, const Identity& id)
{
    const Layout* l = LayoutOf(id);
    if (!vr || !l || !l->toneMap) return 0;
    Padded<S> st; vr->GetSettings(st.s);
    const int type = st.s.iHdrLocalToneMappingType, nits = st.s.iHdrDisplayMaxNits;
    return st.s.bHdrLocalToneMapping && type > 0 && type < 256 && nits > 0 && nits <= 10000 ? type << 16 | (st.s.iHdrDoviToneMappingType != 0) << 15 | nits : 0;
}

// MPC Video Renderer's SDR "display nits" (HKCU\Software\MPC-BE Filters\MPC Video Renderer, DisplayNits, 25..400, default
// 125: IVideoRenderer.h SDR_NITS_*): the SDR white its own HDR to SDR tone map uses. Read only; PushMPC's tone map uses the
// same white, so the picture does not change brightness with the route.
inline int MpcVrSdrNits()
{
    DWORD v = 0, sz = sizeof(v), type = 0;
    HKEY k = nullptr;
    int nits = 125;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\MPC-BE Filters\\MPC Video Renderer", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"DisplayNits", nullptr, &type, (BYTE*)&v, &sz) == ERROR_SUCCESS && type == REG_DWORD && v >= 25 && v <= 400) nits = int(v);
        RegCloseKey(k);
    }
    return nits;
}
}  // namespace pm::mpcvr
