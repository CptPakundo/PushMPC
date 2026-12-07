// MPC Video Renderer adapter (platform/renderer): which renderer sits behind the filter's output, and session-only
// changes of its settings through its own IVideoRenderer::GetSettings / SetSettings. SaveSettings is never called, so
// nothing reaches the registry; a renderer made for the next file starts from the user's saved settings again.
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

namespace pm::mpcvr {

// the renderer's file version a.b.c.rev (rev = the source's commit count, revision.h REV_NUM); found: the module is
// MpcVideoRenderer*.ax (another renderer once reused its CLSID, so the module name is checked too)
struct Identity { bool found = false; unsigned major = 0, minor = 0, build = 0, rev = 0; std::wstring module; };
// layouts read from the renderer's source (git show <commit>:Source/IVideoRenderer.h, DX11VideoProcessor.cpp):
//   vp: Settings_t up to VPFmts, the per-format VP switch and IVideoRenderer's method order are the same from 1e8c292
//       (0.10.9.2605, the release SVP ships) through 39a5fe00 (0.11.2.2651, the build PushMPC pins) and upstream
//       883bbc74 (0.11.2.2669): no commit in between touches those lines (git log -G over the header is empty);
//   toneMap: the HDR tone-map fields sit where this build's header has them from 7650797 (0.11.2.2622) on.
struct Layout { unsigned major, minor, build, revMin, revMax; bool vp, toneMap; };
inline constexpr Layout kLayouts[] = {
    { 0, 10, 9, 2605, 2605, true, false },
    { 0, 11, 2, 2605, 2621, true, false },
    { 0, 11, 2, 2622, 2669, true, true },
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

enum class VpResult : uint8_t { SwitchedOff, AlreadyOff, NotProven, NoRenderer };
inline const char* VpResultText(VpResult r)
{
    static const char* const t[] = { "switched off for this session (restored at disconnect, never saved)", "already off (the user's own setting): left as it is",
                                     "renderer build not in the proven layout table: left untouched", "no MPC Video Renderer settings interface: nothing to do" };
    return t[size_t(r)];
}

// The renderer's video processor off for one format, for the session; End puts the user's value back. P: a pointer or
// a COM smart pointer to the renderer interface; S: its Settings_t.
template <class S, class P> class VpSession {
public:
    VpResult Begin(const P& vr, const Identity& id, vrr::VpSwitch sw)
    {
        if (m_vr) return VpResult::SwitchedOff;   // already ours this session: a second connect attempt must not record our "off" as the user's value
        if (!vr) return VpResult::NoRenderer;
        const Layout* l = LayoutOf(id);
        if (!l || !l->vp) return VpResult::NotProven;
        Padded<S> st; vr->GetSettings(st.s);
        if (!VpBitsSane(st.s.VPFmts)) return VpResult::NotProven;
        bool& b = VpBit(st.s.VPFmts, sw);
        if (!b) return VpResult::AlreadyOff;
        b = false; vr->SetSettings(st.s);
        m_vr = vr; m_sw = sw;
        return VpResult::SwitchedOff;
    }
    // re-read, and only our switch back on, only while it still reads as we left it (a change the user made meanwhile stays)
    void End()
    {
        if (!m_vr) return;
        Padded<S> st; m_vr->GetSettings(st.s);
        bool& b = VpBit(st.s.VPFmts, m_sw);
        if (VpBitsSane(st.s.VPFmts) && !b) { b = true; m_vr->SetSettings(st.s); }
        m_vr = P{};
    }
    bool Active() const { return bool(m_vr); }
private:
    P m_vr{};
    vrr::VpSwitch m_sw = vrr::VpSwitch::Other;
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

}  // namespace pm::mpcvr
