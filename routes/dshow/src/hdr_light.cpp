// How bright the picture may be, the DirectShow route's side: the display's light, SDR to HDR's curve for it, MPC Video Renderer's HDR settings, and the
// HDR metadata a sample goes out with (HDR10 from Dolby Vision, the scene's MaxCLL).
#include "routes/dshow/src/filter.h"
#include "engine/include/pushmpc/pm_root.h"
#include <algorithm>
#include <cmath>
#include <cstring>

static constexpr DWORD kVrToneMapType = 7;                 // MPC Video Renderer's HdrLocalToneMappingType
static constexpr double kMasterMinNits = 0.0001;

bool CPushMpcFilter::CoreSupportsDvP5()
{
    std::wstring err;
    if (!m_rt.error.empty() || m_rt.root.empty()) ResolveRt();
    if (!m_rt.error.empty() || !LoadApi(m_rt, err)) return false;
    return (g_coreFeatures & PUSHCORE_FEATURE_DV_P5) != 0;
}
void CPushMpcFilter::UseDvP5()
{
    m_dvP5 = true;
    DXVA2_ExtendedFormat ex; ex.value = 0;
    ex.SampleFormat = AMCONTROL_USED | AMCONTROL_COLORINFO_PRESENT;
    ex.NominalRange = DXVA2_NominalRange_0_255;
    ex.VideoTransferMatrix = 4;
    ex.VideoPrimaries = kPrimBt2020;
    ex.VideoTransferFunction = kTransPQ;
    m_inCtrl = ex.value;
}
DvP5 CPushMpcFilter::DvOf(IUnknown* sample)
{
    ComPtr<IMediaSideData> sd;
    const BYTE* p = nullptr; size_t n = 0;
    if (sample && SUCCEEDED(sample->QueryInterface(__uuidof(IMediaSideData), (void**)&sd))
        && SUCCEEDED(sd->GetSideData(IID_MediaSideDataDOVIMetadataV2, &p, &n)) && p && n == sizeof(MediaSideDataDOVIMetadata))
        return BuildDvP5(*reinterpret_cast<const MediaSideDataDOVIMetadata*>(p));
    return {};
}
void CPushMpcFilter::ToP5Output(SideData& s) const
{
    auto dovi = s.m.find(IID_MediaSideDataDOVIMetadataV2);
    if (dovi != s.m.end() && dovi->second.size() == sizeof(MediaSideDataDOVIMetadata) && !s.m.count(IID_MediaSideDataHDR)) {
        double maxLum = 0, minLum = 0; unsigned cll = 0, fall = 0;
        const auto& md = *reinterpret_cast<const MediaSideDataDOVIMetadata*>(dovi->second.data());
        if (!DvLevel6(md, maxLum, minLum, cll, fall) && md.ColorMetadata.source_max_pq > 0) {
            // no level 6: the mastering range from the RPU's source_min_pq / source_max_pq (12-bit PQ), as MPC-VR does
            maxLum = std::round(PqToNits(md.ColorMetadata.source_max_pq / 4095.0)); minLum = PqToNits(md.ColorMetadata.source_min_pq / 4095.0);
        }
        if (maxLum > 0) {
            SetHdr10Side(s, 0, maxLum, minLum, cll, fall);
        }
    }
    if (m_sceneCll.load() && dovi != s.m.end()) SceneMaxCll(s);   // L1 while the RPU is still here
    s.m.erase(IID_MediaSideDataDOVIMetadataV2);
    s.m.erase(IID_MediaSideDataDOVIRPU);
}
void CPushMpcFilter::OpenScreens() { m_screens = pm::hdr::ScreenHost::Open([](const std::string& s) { Log(s); }, false); }
void CPushMpcFilter::CloseScreens()
{
    if (auto s = m_screens.exchange(nullptr)) fs::Detach([s = std::move(s)]() mutable { s.reset(); });   // a close never waits for a display call
}
void CPushMpcFilter::TellTitle()
{
    const auto screens = m_screens.load(); if (!screens) return;
    DXVA2_ExtendedFormat ex; ex.value = m_inCtrl;
    screens->Playing(m_title, pm::hdr::TitleOf(InputHdr() && ex.VideoTransferFunction == kTransPQ, InputHdr() && ex.VideoTransferFunction == kTransHLG, m_osdSide.hdr10Plus, m_dvP5 || m_dvProfile > 0),
                     [] { return pm::PlayerWindow(); });
}
void CPushMpcFilter::LetTitleGo() { CAutoLock lk(&m_csReceive); m_title.reset(); }   // the base class's Stop holds it already
bool CPushMpcFilter::ItmDisplay(float& peak, float& fullFrame)
{
    const auto a = m_displays.Latest(); const HWND wnd = a ? a->wnd : pm::PlayerWindow();
    pm::display::OutputLuminance l; if (a) l = a->light;
    const auto screens = m_screens.load(); m_osdSide.pin = int(pm::hdr::ScreenLight(wnd, screens.get(), l, !a).word);
    const auto why = screens ? screens->Why() : std::nullopt; m_osdSide.gaming = why ? int(*why) : -1;
    peak = float(l.peakNits); fullFrame = float(l.fullFrameNits); const float minL = float(l.minNits);
    dxgiPeak_ = peak; dxgiFull_ = fullFrame;
    // the user's display peak (a QD-OLED "True Black 400" mode reports what its 1000-nit mode reports)
    const int user = m_appliedSettings.Now().displayPeak; const bool set = user > 0;   // S36: the settings in play
    if (set) { peak = float(user); if (fullFrame > peak) fullFrame = peak; }
    m_osdSide.peakNits = peak; m_osdSide.fullFrameNits = fullFrame; m_osdSide.minNits = minL; m_osdSide.peakSetting = set;
    return peak > 0.0f;
}
// the HDR light of choice c in the connection as it is: the inverse tone-map boost (an SDR source in HDR10) and the per-scene
// MaxCLL (an HDR source on an SDR display; m_sceneCll's one writer). Returns whether the connection is HDR
bool CPushMpcFilter::HdrLightFor(const pm::Choice& c, bool displayHdr)
{
    const bool hdrFmt = IsHdrFmt(OutFmtNow().fmt);
    const bool hdr = InputHdr();
    SetItm(c, c.hdr && hdrFmt && !hdr);
    m_sceneCll = hdr && hdrFmt && !displayHdr;
    return hdrFmt;
}
void CPushMpcFilter::ConfigureMpcVr()
{
    HKEY pk = nullptr; DWORD manage = 1, sz = sizeof(manage), type = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, pm::SettingsKey().c_str(), 0, KEY_READ, &pk) == ERROR_SUCCESS) {
        if (RegQueryValueExW(pk, L"ManageMpcVr", nullptr, &type, (BYTE*)&manage, &sz) != ERROR_SUCCESS || type != REG_DWORD) manage = 1;
        RegCloseKey(pk);
    }
    if (!manage) return;
    float peak = 0, full = 0;
    if (!ItmDisplay(peak, full)) return;   // no peak known: leave MPC-VR's nits alone
    const DWORD nits = DWORD(std::clamp(std::lround(peak), 100L, 10000L));
    HKEY vr = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MPC-BE Filters\\MPC Video Renderer", 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &vr, nullptr) != ERROR_SUCCESS) return;
    HKEY bk = nullptr; DWORD disp = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubMpcVrBackup).c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &bk, &disp) == ERROR_SUCCESS) {
        if (disp == REG_CREATED_NEW_KEY) {   // first time: keep what MPC-VR had ("absent" = the value did not exist)
            for (const wchar_t* n : { L"HdrLocalToneMapping", L"HdrLocalToneMappingType", L"HdrDisplayNits" }) {
                DWORD v = 0, s = sizeof(v), ty = 0;
                if (RegQueryValueExW(vr, n, nullptr, &ty, (BYTE*)&v, &s) == ERROR_SUCCESS && ty == REG_DWORD) RegSetValueExW(bk, n, 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
                else { const wchar_t a[] = L"absent"; RegSetValueExW(bk, n, 0, REG_SZ, (const BYTE*)a, sizeof(a)); }
            }
        }
        RegCloseKey(bk);
    }
    std::string changed;
    auto set = [&](const wchar_t* n, DWORD want) {
        DWORD v = 0, s = sizeof(v), ty = 0;
        if (RegQueryValueExW(vr, n, nullptr, &ty, (BYTE*)&v, &s) == ERROR_SUCCESS && ty == REG_DWORD && v == want) return;
        RegSetValueExW(vr, n, 0, REG_DWORD, (const BYTE*)&want, sizeof(want));
        changed += std::format("{}{}={}", changed.empty() ? "" : " ", Narrow(n), want);
    };
    set(L"HdrLocalToneMapping", 1); set(L"HdrLocalToneMappingType", kVrToneMapType); set(L"HdrDisplayNits", nits);
    RegCloseKey(vr);
    if (!changed.empty()) Log("MPC Video Renderer HDR settings written: " + changed);
    ApplyMpcVrLive(nits);
}
void CPushMpcFilter::SetItm(const pm::Choice& c, bool active)
{
    Itm n; n.boost = c.hdrBoost; n.limit = c.hdrLimit;
    n.on = active && c.hdrItm; n.rtx = active && !c.hdrItm && c.hdrLimit;
    const bool on = n.on;
    if (n.on || n.rtx) {
        float peak = 0, full = 0;
        n.reported = ItmDisplay(peak, full);
        n.peak = pm::hdr::CurvePeak(peak);   // 0 = not reported
        n.fullFrame = full;
        static_cast<pm::hdr::SdrCurve&>(n) = pm::hdr::SdrCurveFor(pm::BoostTimes(c.hdrBoost), peak, full, m_appliedSettings.Now().sdrGamma24);
        if (n.rtx) { n.white = pm::hdr::SdrCurve{}.white; n.gain = 1.0f; }   // RTX Video HDR's mid-grey 44 = paper white ~200 cd/m2
    }
    bool changed;
    {
        std::lock_guard<std::mutex> lk(m_itmLock);
        changed = !(n == m_itm);
        m_itm = n;
        if (changed) {
            m_itmSide.m.clear();
            if (on) {
                const float cll = n.Peak();
                // the usual convention for SDR shown as HDR10: P3-D65 mastering, BT.709 content
                SetHdr10Side(m_itmSide, 0, std::round(cll), kMasterMinNits, unsigned(std::lround(cll)), n.limit ? unsigned(std::lround(std::min(n.average, cll))) : 0u);
            }
        }
    }
    m_itmOn = on; m_rtxLim = n.rtx;
    if (changed && n.rtx)
        Log(std::format("SDR to HDR: RTX Video HDR, PushMPC's bright-scene limiter on its output (light above {:.0f} cd/m2 scaled down; frame average {:.0f} cd/m2)", n.white, n.average));
    if (changed && on)
        Log(std::format("SDR to HDR: PushMPC's curve, boost {} (M {:.2f}), paper white {:.0f} cd/m2, peak {:.0f} cd/m2 ({}{}), decode power {:.1f}, "
                        "limiter {} frame average {:.0f} cd/m2 ({}); HDR10 metadata MaxCLL {:.0f}{}", Narrow(pm::HdrBoostStr(n.boost)), 1.0f + n.gain, n.white, n.peak,
                        m_appliedSettings.Now().displayPeak > 0 ? "the user's display peak" : n.reported ? "the display's reported peak" : "not reported: 600",
                        std::format("; DXGI MaxLuminance {:.0f}, MaxFullFrameLuminance {:.0f}", dxgiPeak_, dxgiFull_), n.gamma, n.limit ? "on," : "OFF (would be", n.average, n.fullFrame > 0 ? "0.6 x the reported full-frame luminance" : "0.5 x peak",
                        n.Peak(), m_cfg.itmBypass ? "; ItmBypass: the curve is skipped (timing A/B)" : ""));
}
void CPushMpcFilter::SceneMaxCll(SideData& sd, double sceneNits)
{
    if (sceneNits <= 0.0) {
        if (auto p = sd.m.find(IID_MediaSideDataHDR10Plus); p != sd.m.end() && p->second.size() == sizeof(MediaSideDataHDR10Plus)) {
            const auto& h = *reinterpret_cast<const MediaSideDataHDR10Plus*>(p->second.data());
            if (h.num_windows >= 1) sceneNits = 10000.0 * std::max({ h.windows[0].maxscl[0], h.windows[0].maxscl[1], h.windows[0].maxscl[2] });
        } else if (auto d = sd.m.find(IID_MediaSideDataDOVIMetadataV2); d != sd.m.end() && d->second.size() == sizeof(MediaSideDataDOVIMetadata)) {
            const auto& m = *reinterpret_cast<const MediaSideDataDOVIMetadata*>(d->second.data());
            for (int i = 0; i < LAV_DOVI_MAX_EXTENSIONS; ++i) if (m.Extensions[i].level == 1) { sceneNits = PqToNits(m.Extensions[i].Level1.max_pq / 4095.0); break; }
        }
    }
    if (sceneNits <= 0.0) return;
    double cap = 0.0; unsigned fall = 0;
    if (auto c = sd.m.find(IID_MediaSideDataHDRContentLightLevel); c != sd.m.end() && c->second.size() == sizeof(MediaSideDataHDRContentLightLevel)) {
        cap = reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(c->second.data())->MaxCLL; fall = reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(c->second.data())->MaxFALL;
    }
    if (cap <= 0.0) if (auto h = sd.m.find(IID_MediaSideDataHDR); h != sd.m.end() && h->second.size() == sizeof(MediaSideDataHDR)) cap = reinterpret_cast<const MediaSideDataHDR*>(h->second.data())->max_display_mastering_luminance;
    const double v = std::max(100.0, cap > 0.0 ? std::min(sceneNits, cap) : sceneNits);
    MediaSideDataHDRContentLightLevel l = { unsigned(std::lround(v)), fall };
    sd.m[IID_MediaSideDataHDRContentLightLevel] = std::vector<BYTE>((const BYTE*)&l, (const BYTE*)&l + sizeof(l));
}
// MPC Video Renderer's HDR settings at once, through its own settings interface (platform/renderer/mpcvr.h: only builds
// whose Settings_t layout is proven); otherwise the registry values apply from its next start
void CPushMpcFilter::ApplyMpcVrLive(DWORD nits)
{
    ComPtr<IVideoRenderer> vr;
    if (!m_down || FAILED(m_down.As(&vr))) return;
    if (const std::string note = pm::mpcvr::ApplyHdrToneMap<Settings_t>(vr, pm::mpcvr::Identify(m_down.Get()), int(nits)); !note.empty()) Log(note);
}
