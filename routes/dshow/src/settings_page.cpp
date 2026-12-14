// The settings page. Rows and their values: PushMpcPageRows.h.
#include "routes/dshow/src/pages.h"
#include "routes/dshow/src/config.h"
#include "routes/dshow/src/core_library.h"
#include "routes/dshow/src/log.h"
#include "routes/dshow/src/page_status.h"
#include "pushmpc/unlocks.h"
#include "routes/dshow/src/resource.h"
#include "routes/dshow/src/PushMpcPageRows.h"
#include "routes/dshow/src/PushMpcSettings.h"   // LoadSettings: the one reader (binds the policy set the preset combo lists)
#include "routes/dshow/src/PushMpcShows.h"
#include "routes/dshow/src/PushMpcExtras.h"
#include "routes/dshow/src/PushMpcTips.h"
#ifndef WM_DPICHANGED_AFTERPARENT
#define WM_DPICHANGED_AFTERPARENT 0x02E3
#endif

static constexpr int kDropNarrow = 95, kDropWide = 175, kPageMargin = 7;   // dialog units
static constexpr int kWheelLines = 3;
static constexpr int kLumaR = 299, kLumaG = 587, kLumaB = 114, kDarkPage = 96000;   // BT.601 luma in thousandths; below this the page is dark
class CPushMpcPage : public CBasePropertyPage
{
public:
    static CUnknown* WINAPI CreateInstance(LPUNKNOWN pUnk, HRESULT* phr)
    {
        auto* p = new CPushMpcPage(pUnk, phr);
        if (!p) *phr = E_OUTOFMEMORY;
        return p;
    }
    CPushMpcPage(LPUNKNOWN pUnk, HRESULT* phr) : CBasePropertyPage(NAME("PushMPC page"), pUnk, IDD_PUSHMPC_PAGE, IDS_PUSHMPC_TITLE) { (void)phr; }
    HRESULT OnActivate() override { return Guarded("PushMPC page OnActivate", E_FAIL, [&] { return ActivateImpl(); }); }
    HRESULT OnDeactivate() override { return Guarded("PushMPC page OnDeactivate", S_OK, [&] { KillTimer(m_Dlg, 1); return S_OK; }); }
    INT_PTR OnReceiveMessage(HWND hwnd, UINT msg, WPARAM w, LPARAM l) override { return Guarded("PushMPC page message", INT_PTR(FALSE), [&] { return MessageImpl(hwnd, msg, w, l); }); }
    HRESULT OnApplyChanges() override { return Guarded("PushMPC page Apply", E_FAIL, [&] { return ApplyImpl(); }); }
    HRESULT ActivateImpl()
    {
        FillCombo(m_Dlg, IDC_PM_SMOOTH, { L"Auto", L"Off", L"2x", L"3x", L"4x", L"5x", L"6x", L"7x", L"8x", L"9x", L"10x", L"11x", L"12x", L"13x", L"14x", L"15x", L"16x" });
        FillCombo(m_Dlg, IDC_PM_SHARP, { L"Auto", L"Off", L"Level 1", L"Level 2", L"Level 3", L"Level 4" });
        // Neural Rendering's own drop-down (the general Auto never turns it on): Off, the four presets (each runs NR's own
        // Auto), Custom (pm::NrPageIndex order; W4a; the user's words without "Auto - ": W4d)
        FillCombo(m_Dlg, IDC_PM_CLEAN, { pm::NrPageLabel(0), pm::NrPageLabel(1), pm::NrPageLabel(2), pm::NrPageLabel(pm::NrPageIndex(pm::kNrAuto, pm::NrPreset(2))), pm::NrPageLabel(4), pm::NrPageLabel(pm::kNrPageCustom) });
        FillCombo(m_Dlg, IDC_PM_HDR, { L"Auto", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_HDRBOOST, { L"Auto", L"Off", L"Low", L"Medium", L"High" });
        FillCombo(m_Dlg, IDC_PM_HDRMETHOD, { L"Auto (PushMPC curve)", L"RTX Video HDR" });
        FillCombo(m_Dlg, IDC_PM_DISPPEAK, { L"Auto", L"400", L"600", L"1000" });
        FillCombo(m_Dlg, IDC_PM_OSD, { L"Off", L"Brief at start", L"Always" });
        FillCombo(m_Dlg, IDC_PM_OSDDETAIL, { L"Basic", L"Detailed", L"Detailed + stats" });   // pm::OsdDetail order
        FillCombo(m_Dlg, IDC_PM_BATTERY, { L"Light", L"Same as plugged in" });
        FillCombo(m_Dlg, IDC_PM_OSDCORNER, { L"Top left", L"Top right" });   // P873: pm::OsdCorner order
        // what Auto spends the GPU on first: the loaded policy set, by name, in its order (PushMpcPageRows.h PolicyRow)
        m_shown = pm::LoadSettings();   // first: it binds the user's preset files the fill lists
        { Controls c{ *this }; pm::Settings none; pm::PageRows(pm::PageFill<Controls>{ c }, none, false); }
        m_presetTip = pm::stored::Wide(pm::policy::MenuTip(pm::policy::Menu()));   // the not-loaded sentences
        if (!m_presetTip.empty()) m_tips.Add(m_Dlg, IDC_PM_PRESET, m_presetTip.c_str());
        FillCombo(m_Dlg, IDC_PM_FGQ, { L"Auto", L"Low", L"Medium", L"High" });
        FillCombo(m_Dlg, IDC_PM_TARGET, { L"Screen", L"1440p", L"4K", L"5K" });
        FillCombo(m_Dlg, IDC_PM_STRENGTH, { pm::StrengthLabel(pm::CleanStrength::Subtle), pm::StrengthLabel(pm::CleanStrength::Balanced), pm::StrengthLabel(pm::CleanStrength::Strong) });   // Light / Medium / Strong (W4a)
        FillCombo(m_Dlg, IDC_PM_NRHDR, { L"Off", L"On" });   // pm::PinIdx order
        // a greyed combo gets no mouse messages: its row's label (SS_NOTIFY, never greyed) carries the same tooltip, so the row says why
        for (const auto& [ids, tip] : { std::pair{ std::array{ IDC_PM_STRENGTH, IDC_PM_STRENGTH_LBL }, L"How strongly Neural Rendering works on the picture. Needs Neural Rendering set to Custom." },
                                        std::pair{ std::array{ IDC_PM_NRHDR, IDC_PM_NRHDR_LBL }, L"Neural Rendering on HDR video: On keeps the brightest areas (sunlit skies, lamps) as the video has them. Off, the default as Veyra's developer set it, lets Neural Rendering work on the whole picture. Needs Neural Rendering on." },
                                        std::pair{ std::array{ IDC_PM_HDRCURVE, IDC_PM_HDRCURVE_LBL }, L"Veyra's brightness curve for HDR video on an HDR screen. Off leaves the picture exactly as it is. The presets lift dark scenes, suit a bright or dark room, or soften very bright highlights, scaled to your screen's peak brightness. Needs PushMPC's core installed." } })
            for (int id : ids) m_tips.Add(m_Dlg, id, tip);
        // Veyra's HDR curve presets need no playback: the core is loaded once here (as Import does; a failed runtime check loads nothing)
        { std::wstring err; const Runtime rt = ResolveRuntime(ReadConfig(UserSettings())); if (rt.error.empty()) LoadApi(rt, err); }
        // RTX VSR model family: standard (balanced), high bitrate (keeps detail), streaming (cleans hardest)
        FillCombo(m_Dlg, IDC_PM_STYLE, { L"Auto", L"Standard", L"Keep detail", L"Clean hard" });
        FillCapsCombos();
        FillCombo(m_Dlg, IDC_PM_VRR, { L"Auto", L"Assume VRR", L"Assume fixed" });
        FillCombo(m_Dlg, IDC_PM_DEBAND, { L"Auto", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_GRAIN, { L"Auto", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_DBSTR, { L"Low", L"Medium", L"High" });
        FillCombo(m_Dlg, IDC_PM_ANIM, { L"Auto", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_ANIMMODE, { L"Auto", L"Full", L"Camera only", L"Off" });
        FillCombo(m_Dlg, IDC_PM_FLASH, { pm::kHoldTransientsAuto ? L"Auto (on)" : L"Auto (off)", L"Off", L"On" });   // HoldTransients
        FillCombo(m_Dlg, IDC_PM_POPIN, { pm::kHoldUnexplainedAuto ? L"Auto (on)" : L"Auto (off)", L"Off", L"On" });   // HoldUnexplained (P55)
        FillCombo(m_Dlg, IDC_PM_SUBHOLD, { (g_coreFeatures & PUSHCORE_FEATURE_SUBTITLE_HOLD_AUTO) && pmu::ReadUnlockMode(pmu::Unlock::SubtitleHoldAuto) != pmu::UnlockMode::Off ? L"Auto (on text)" : pm::kSubtitleHoldAuto ? L"Auto (on)" : L"Auto (off)", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_HUDLOCK, { (g_coreFeatures & PUSHCORE_FEATURE_HUD_LOCK) ? L"Auto (on logos)" : L"Auto (off)", L"Off", L"On" });
        // drop-down widths in dialog units (they scale with the font and the display's DPI, as the template does)
        for (int id : { IDC_PM_STYLE, IDC_PM_DEBAND, IDC_PM_DBSTR, IDC_PM_GRAIN, IDC_PM_VRR }) SendDlgItemMessageW(m_Dlg, id, CB_SETDROPPEDWIDTH, Dlu(kDropNarrow), 0);
        for (int id : { IDC_PM_FGMETHOD, IDC_PM_UPSCALER, IDC_PM_HDRMETHOD }) SendDlgItemMessageW(m_Dlg, id, CB_SETDROPPEDWIDTH, Dlu(kDropWide), 0);
        m_scrollY = 0;
        m_nrImported = {};
        Show(m_shown);
        m_pushFpsData = PushFpsDataDir();
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_IMPORT), m_pushFpsData.empty() ? SW_HIDE : SW_SHOW);
        // the G-SYNC offer: NVIDIA, a VRR-capable display, and MPC-HC's driver profile without G-SYNC for windowed and full screen
        {
            bool nvidia = false; { std::lock_guard<std::mutex> lk(g_statusLock); nvidia = g_gpuKnown && g_gpu.family >= pm::kRtx50 && g_gpu.family <= pm::kGtx; }
            m_gsyncOffer = nvidia && pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Auto, true).vrrCapable && pm::NvGsyncState() == 0;
            if (pm::MpcBeInstalled()) SetDlgItemTextW(m_Dlg, IDC_PM_GSYNC, L"Turn on G-SYNC for MPC-HC and MPC-BE");
            m_tips.Add(m_Dlg, IDC_PM_GSYNC_ALLOW, L"Windows asks for permission once; PushMPC then changes only NVIDIA's setting that keeps G-SYNC off for this player, and uninstalling puts it back.");
            m_tips.Add(m_Dlg, IDC_PM_GSYNC_NOTNOW, L"Leaves NVIDIA's settings as they are.");
        }
        m_noteRow = { IDC_PM_GSYNC_NOTE };   // a new page comes from the template: the row is open
        ShowAdvanced(false);
        m_loading = false;
        Refresh();
        SetTimer(m_Dlg, 1, 1000, nullptr);
        return S_OK;
    }
    // dialog units (horizontal) to pixels at the page's current font and DPI
    int Dlu(int x) const { RECT r = { 0, 0, x, 8 }; MapDialogRect(m_Dlg, &r); return r.right; }
    // F-UI1: the host sizes the page from the template only when it first builds the sheet, and on the first open
    // the sheet can come out shorter than the page with Advanced shown (MPC-HC grew it only after the About tab had
    // been visited). The page scrolls itself when its content is taller than the space it has, at any DPI.
    int ContentBottom() const
    {
        int bottom = 0;
        for (HWND c = GetWindow(m_Dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
            if (!IsWindowVisible(c)) continue;
            RECT r; GetWindowRect(c, &r); MapWindowPoints(nullptr, m_Dlg, reinterpret_cast<POINT*>(&r), 2);
            bottom = std::max<int>(bottom, r.bottom + m_scrollY);
        }
        RECT m = { 0, 0, 0, kPageMargin }; MapDialogRect(m_Dlg, &m);
        return bottom + m.bottom;
    }
    void ScrollTo(int y)
    {
        RECT cr; GetClientRect(m_Dlg, &cr);
        const int maxY = std::max<int>(0, ContentBottom() - (cr.bottom - cr.top));
        y = std::clamp(y, 0, maxY);
        if (y != m_scrollY) {
            ScrollWindowEx(m_Dlg, 0, m_scrollY - y, nullptr, nullptr, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
            m_scrollY = y;
        }
        SCROLLINFO si = { sizeof(si) };
        si.fMask = SIF_POS; si.nPos = m_scrollY;
        SetScrollInfo(m_Dlg, SB_VERT, &si, TRUE);
    }
    void UpdateScroll()
    {
        RECT vr; GetClientRect(m_Dlg, &vr);
        if (!m_themeChecked && IsWindowVisible(m_Dlg) && ContentBottom() > vr.bottom) {
            // MPC-HC's dark theme colours the page's controls but not the page's own scroll bar: when the bar is first
            // needed, look at the page's painted background (top-left corner) and use Windows' dark scroll bar on a
            // dark one
            m_themeChecked = true;
            HDC dc = GetDC(m_Dlg);
            const COLORREF px = GetPixel(dc, 2, 2);
            ReleaseDC(m_Dlg, dc);
            if (px != CLR_INVALID && GetRValue(px) * kLumaR + GetGValue(px) * kLumaG + GetBValue(px) * kLumaB < kDarkPage) {
                if (HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
                    if (auto set = reinterpret_cast<HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR)>(GetProcAddress(ux, "SetWindowTheme"))) set(m_Dlg, L"DarkMode_Explorer", nullptr);
            }
        }
        RECT cr; GetClientRect(m_Dlg, &cr);
        const int h = cr.bottom - cr.top, content = ContentBottom();
        SCROLLINFO si = { sizeof(si) };
        si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
        si.nMin = 0; si.nMax = content > h ? content - 1 : 0; si.nPage = content > h ? UINT(h) : 0; si.nPos = m_scrollY;
        SetScrollInfo(m_Dlg, SB_VERT, &si, TRUE);   // hides the bar when everything fits
        ScrollTo(m_scrollY);                         // keeps the position inside the new range
    }
    bool ScrollMessage(UINT msg, WPARAM w)
    {
        RECT one = { 0, 0, 0, 16 }; MapDialogRect(m_Dlg, &one);
        const int line = std::max<int>(1, one.bottom);
        if (msg == WM_VSCROLL) {
            RECT cr; GetClientRect(m_Dlg, &cr);
            SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_ALL; GetScrollInfo(m_Dlg, SB_VERT, &si);
            int y = m_scrollY;
            switch (LOWORD(w)) {
            case SB_LINEUP: y -= line; break;
            case SB_LINEDOWN: y += line; break;
            case SB_PAGEUP: y -= cr.bottom - line; break;
            case SB_PAGEDOWN: y += cr.bottom - line; break;
            case SB_THUMBTRACK: case SB_THUMBPOSITION: y = si.nTrackPos; break;
            case SB_TOP: y = 0; break;
            case SB_BOTTOM: y = INT_MAX / 2; break;
            default: return true;
            }
            ScrollTo(y);
            return true;
        }
        if (msg == WM_MOUSEWHEEL) {
            SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_PAGE; GetScrollInfo(m_Dlg, SB_VERT, &si);
            if (!si.nPage) return false;   // nothing to scroll
            ScrollTo(m_scrollY - GET_WHEEL_DELTA_WPARAM(w) * kWheelLines * line / WHEEL_DELTA);
            return true;
        }
        return false;
    }
    INT_PTR MessageImpl(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
    {
        if (msg == WM_TIMER) { Refresh(); return TRUE; }
        if ((msg == WM_VSCROLL && !l) || msg == WM_MOUSEWHEEL) { if (ScrollMessage(msg, w)) { SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, 0); return TRUE; } }
        if (msg == WM_SIZE || msg == WM_DPICHANGED_AFTERPARENT) { UpdateScroll(); }
        if (msg == WM_COMMAND && !m_loading) {
            const int id = LOWORD(w), code = HIWORD(w);
            if (code == BN_CLICKED && id == IDC_PM_ADVANCED) { ShowAdvanced(!m_advanced); return TRUE; }
            if (code == BN_CLICKED && id == IDC_PM_IMPORT) { Import(); return TRUE; }
            if (code == BN_CLICKED && id == IDC_PM_GSYNC) {
                // the players' own NVIDIA profiles only (never the global one); the previous values are kept for uninstall
                std::wstring detail; const std::wstring r = pm::NvGsyncApply(&detail, &m_gated);
                Log("G-SYNC for the players: " + Narrow(r) + " [" + Narrow(detail) + "]");
                SetDlgItemTextW(m_Dlg, IDC_PM_GSYNC_NOTE, r.c_str());
                // NVIDIA's gate keeps a player off: ask (Allow / Not now in this row), or go straight on when the OK is remembered
                if (pm::NvGsyncRemembered(m_gated)) GsyncAllow(); else GsyncAsk(!m_gated.empty()); ShowWindow(GetDlgItem(m_Dlg, IDC_PM_GSYNC), pm::NvGsyncState() == 0 && m_advanced ? SW_SHOW : SW_HIDE);
                return TRUE;
            }
            if (code == BN_CLICKED && id == IDC_PM_GSYNC_ALLOW) { GsyncAllow(); return TRUE; }
            if (code == BN_CLICKED && id == IDC_PM_GSYNC_NOTNOW) { SetDlgItemTextW(m_Dlg, IDC_PM_GSYNC_NOTE, L""); GsyncAsk(false); return TRUE; }
            if ((code == BN_CLICKED && (id == IDC_PM_ENABLE || id == IDC_PM_FRAMELOG || id == IDC_PM_HDRLIMIT)) || code == CBN_SELCHANGE || (code == CBN_EDITCHANGE && id == IDC_PM_DISPPEAK)) { Dirty(); if (code == CBN_SELCHANGE) { UpdateCapsNote(); if (id == IDC_PM_CLEAN) UpdateNrRows(); } return TRUE; }
        }
        return CBasePropertyPage::OnReceiveMessage(hwnd, msg, w, l);
    }
    HRESULT ApplyImpl()
    {
        pm::Settings s; pm::VrrMode was = {};
        const pm::StoreSave saved = pm::UpdateSettings([&](pm::Settings& now) { was = now.vrr; Read(now); s = now; });
        g_settingsSerial++;
        Log("property page: " + pm::SavedLine(saved, s));
        if (saved == pm::StoreSave::Busy || saved == pm::StoreSave::Failed) return E_FAIL;   // the page stays as it is, Apply stays on
        pm::NrImportApplied(m_nrImported);   // the import's exact values live in the registry now
        m_loading = true; Show(m_shown = s); m_loading = false;   // what another writer changed meanwhile shows too
        // VRR turned off: NVIDIA's settings go back as PushMPC found them (the gated ones through Windows' permission)
        if (s.vrr == pm::VrrMode::Off && was != pm::VrrMode::Off) { std::wstring n; pm::NvGsyncRestore({ m_Dlg, pm::UpdaterPath() }, &n); Log("VRR off, NVIDIA restore: " + Narrow(n)); }
        return S_OK;
    }
private:
    bool m_advanced = false, m_loading = true;
    int m_scrollY = 0;   // pixels the page is scrolled down (F-UI1)
    bool m_themeChecked = false;
    std::wstring m_pushFpsData;
    void Dirty() { m_bDirty = TRUE; if (m_pPageSite) m_pPageSite->OnStatusChange(PROPPAGESTATUS_DIRTY); }
    // Frame generation method and upscaler: every choice is listed; one this GPU cannot run says so in its text, the note
    // under the rows gives the reason, and choosing it anyway keeps Auto's pick (the note says that too). Before a
    // file has been played the GPU is not known yet: everything is listed as is.
    pm::Gpu m_capsGpu; bool m_capsKnown = false;
    bool m_gsyncOffer = false, m_asking = false;
    pm::NoteRow m_noteRow{ IDC_PM_GSYNC_NOTE };
    std::vector<std::wstring> m_gated;   // the players NVIDIA's gate keeps off (from the last G-SYNC click)
    pm::PageTips m_tips;
    std::wstring m_presetTip;   // the preset combo's tooltip (PageTips keeps the pointer)
    pm::Settings m_shown;   // the stored settings the page showed: Apply writes only what differs from them (an import is not stored yet)
    pm::NrImported m_nrImported;   // PushFPS's exact tone / structure from the last Import (Read keeps them while the strength is unchanged)
    // Neural Rendering's strength applies to Custom only: greyed for Off and Auto
    void UpdateNrRows()
    {
        const pm::NrRows on = pm::NrRowsOn(ComboSel(m_Dlg, IDC_PM_CLEAN));
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_STRENGTH), on.strength);
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_NRHDR), on.hdrProtect);
    }
    // Veyra's HDR curve: Off + the loaded core's presets (pm::HdrCurveItems); greyed while no core with the stage is loaded
    std::vector<std::string> m_curveIds;
    std::string CurveSel() const { const int i = ComboSel(m_Dlg, IDC_PM_HDRCURVE); return i >= 0 && i < int(m_curveIds.size()) ? m_curveIds[i] : std::string(); }
    void FillCurve(const std::string& keep)
    {
        std::string list; { std::lock_guard<std::mutex> lk(g_libLock); list = g_hdrCurvePresets; }
        m_curveIds = pm::HdrCurveItems(list, keep);
        SendDlgItemMessageW(m_Dlg, IDC_PM_HDRCURVE, CB_RESETCONTENT, 0, 0);
        for (const auto& id : m_curveIds) SendDlgItemMessageW(m_Dlg, IDC_PM_HDRCURVE, CB_ADDSTRING, 0, (LPARAM)pm::HdrCurveLabel(id).c_str());
        ComboSet(m_Dlg, IDC_PM_HDRCURVE, int(std::find(m_curveIds.begin(), m_curveIds.end(), keep) - m_curveIds.begin()));
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_HDRCURVE), !list.empty());
    }
    void FillCapsCombos()
    {
        { std::lock_guard<std::mutex> lk(g_statusLock); m_capsGpu = g_gpu; m_capsKnown = g_gpuKnown; }
        const int fsel = ComboSel(m_Dlg, IDC_PM_FGMETHOD), usel = ComboSel(m_Dlg, IDC_PM_UPSCALER);
        // a GPU limit and missing files are told apart (pushcore's hardware bit: the GPU could run it with its files)
        auto item = [&](const wchar_t* label, uint32_t cap) {
            return std::wstring(label) + (!m_capsKnown || m_capsGpu.has(cap) ? L"" : m_capsGpu.hw(cap) ? L" (files missing)" : L" (not on this GPU)"); };
        const std::wstring f[] = { L"Auto", item(m_capsKnown && !m_capsGpu.nativeVfg() ? L"DirectML VFG (Experimental)" : L"NVIDIA VFG", pm::kCapVfg), item(L"DLSS-G", pm::kCapDlssg), item(L"PushFlow", pm::kCapPushFlow),
                                   item(m_capsGpu.family == pm::kRdna4 ? L"FSR 4 FG" : L"FSR 3.1 FG", pm::kCapFsrFg), item(L"AMD FRC", pm::kCapFrc), item(L"NVOF FG (NVIDIA optical flow + FSR)", pm::kCapNvofFg),
                                   item(L"XeSS FG (Intel)", pm::kCapXefg), item(L"Intel VPL frame interpolation", pm::kCapVplFi) };
        SendDlgItemMessageW(m_Dlg, IDC_PM_FGMETHOD, CB_RESETCONTENT, 0, 0);
        for (const auto& s : f) SendDlgItemMessageW(m_Dlg, IDC_PM_FGMETHOD, CB_ADDSTRING, 0, (LPARAM)s.c_str());
        SendDlgItemMessageW(m_Dlg, IDC_PM_UPSCALER, CB_RESETCONTENT, 0, 0);
        for (const pm::UpRow& r : pm::kUpRows) SendDlgItemMessageW(m_Dlg, IDC_PM_UPSCALER, CB_ADDSTRING, 0, (LPARAM)(r.v == pm::Upscaler::Auto ? std::wstring(r.text) : item(r.text, r.cap)).c_str());
        if (fsel >= 0) ComboSet(m_Dlg, IDC_PM_FGMETHOD, fsel);
        if (usel >= 0) ComboSet(m_Dlg, IDC_PM_UPSCALER, usel);
        // the rows this GPU has nothing to choose in are greyed out
        auto count = [&](std::initializer_list<uint32_t> caps) { int n = 0; for (uint32_t c : caps) n += m_capsGpu.has(c) ? 1 : 0; return n; };
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_FGMETHOD), !m_capsKnown || count({ pm::kCapVfg, pm::kCapDlssg, pm::kCapPushFlow, pm::kCapFsrFg, pm::kCapFrc, pm::kCapNvofFg, pm::kCapXefg, pm::kCapVplFi }) > 0);
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_UPSCALER), !m_capsKnown || std::count_if(std::begin(pm::kUpRows), std::end(pm::kUpRows), [&](const pm::UpRow& r) { return r.v != pm::Upscaler::Auto && m_capsGpu.has(r.cap); }) > 1);
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_STYLE), !m_capsKnown || m_capsGpu.has(pm::kCapVsrFamilies));
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_HDR), !m_capsKnown || true);
        FillCurve(CurveSel());
        UpdateCapsNote();
    }
    void UpdateCapsNote()
    {
        std::wstring note;
        if (!m_capsKnown) note = L"What this GPU can run shows here once a file has played.";
        else {
            const int f = ComboSel(m_Dlg, IDC_PM_FGMETHOD), u = ComboSel(m_Dlg, IDC_PM_UPSCALER);
            const uint32_t fc[] = { 0, pm::kCapVfg, pm::kCapDlssg, pm::kCapPushFlow, pm::kCapFsrFg, pm::kCapFrc, pm::kCapNvofFg, pm::kCapXefg, pm::kCapVplFi };
            if (f > 0 && f < int(std::size(fc)) && !m_capsGpu.has(fc[f])) note += std::format(L"{}: {}; Auto's method is used. ", f == 1 && !m_capsGpu.nativeVfg() ? L"DirectML VFG (Experimental)" : pm::FgMethodLabel(pm::FgMethod(f)), m_capsGpu.reason[fc[f]]);
            if (u > 0 && u < int(std::size(pm::kUpRows)) && !m_capsGpu.has(pm::kUpRows[u].cap)) note += std::format(L"Upscaler: {}; {} is used. ", m_capsGpu.reason[pm::kUpRows[u].cap], pm::UpscalerName(pm::UpscalerThatRuns(m_capsGpu, pm::kUpRows[u].v)));
            if (!m_capsGpu.has(pm::kCapVsrFamilies)) note += L"Upscale style: " + m_capsGpu.reason[pm::kCapVsrFamilies] + L". ";
            if (!m_capsGpu.has(pm::kCapNr)) note += L"Neural Rendering: " + m_capsGpu.reason[pm::kCapNr] + L". ";
            if (ComboSel(m_Dlg, IDC_PM_HDRMETHOD) == 1 && !m_capsGpu.has(pm::kCapRtxHdr)) note += L"RTX Video HDR: " + m_capsGpu.reason[pm::kCapRtxHdr] + L"; PushMPC's curve is used. ";
            if (note.empty()) note = std::format(L"{} ({}): every choice here runs on it.", m_capsGpu.name, pm::FamilyName(m_capsGpu.family));
            else note = std::format(L"{} ({}): ", m_capsGpu.name, pm::FamilyName(m_capsGpu.family)) + note;
        }
        SetIfChanged(m_Dlg, IDC_PM_CAPS_NOTE, note);
    }
    void RefreshCaps()
    {
        bool known; uint32_t avail;
        { std::lock_guard<std::mutex> lk(g_statusLock); known = g_gpuKnown; avail = g_gpu.available; }
        if (known != m_capsKnown || avail != m_capsGpu.available) { const bool was = m_loading; m_loading = true; FillCapsCombos(); m_loading = was; }
    }
    struct Controls {   // the page's controls as PushMpcPageRows.h reads and writes them
        CPushMpcPage& p;
        int sel(int id) const { return ComboSel(p.m_Dlg, id); }
        void set(int id, int i) { ComboSet(p.m_Dlg, id, i); }
        bool checked(int id) const { return IsDlgButtonChecked(p.m_Dlg, id) == BST_CHECKED; }
        void check(int id, bool on) { CheckDlgButton(p.m_Dlg, id, on ? BST_CHECKED : BST_UNCHECKED); }
        std::wstring text(int id) const { wchar_t b[32] = {}; GetDlgItemTextW(p.m_Dlg, id, b, 32); return b; }
        void setText(int id, const std::wstring& s) { SetDlgItemTextW(p.m_Dlg, id, s.c_str()); }
        std::string curve() const { return p.CurveSel(); }
        void setCurve(const std::string& id) { p.FillCurve(id); }
        void fill(int id, const std::vector<std::wstring>& v) { FillCombo(p.m_Dlg, id, {}); for (const auto& w : v) SendDlgItemMessageW(p.m_Dlg, id, CB_ADDSTRING, 0, (LPARAM)w.c_str()); }
    };
    void Show(const pm::Settings& s)
    {
        const std::wstring show = pm::CurrentShow();   // the show playing now (its own choice), else the default for every show
        Controls c{ *this };
        pm::PageRows(pm::PageShow<Controls>{ c }, s, !show.empty());
        if (!show.empty()) c.set(IDC_PM_ANIMMODE, pm::DrawnMotion::idx(pm::ReadShow(show).choice));
        SetDlgItemTextW(m_Dlg, IDC_PM_ANIMMODE_LBL, show.empty() ? L"Drawn motion" : L"This show");
        UpdateNrRows(); UpdateCapsNote();
    }
    void Read(pm::Settings& s)   // the user's changes in the page, onto s
    {
        const std::wstring show = pm::CurrentShow();
        const Controls c{ *this };
        pm::ReadPage(c, m_shown, s, !show.empty());
        pm::KeepNrImported(s, m_nrImported);      // after an Import: PushFPS's exact values win, while the strength is the imported one
        if (!show.empty()) pm::WriteShowDword(show, L"Choice", c.sel(IDC_PM_ANIMMODE) - 1);   // sticky for this show (-1 Auto); the default stays as it is
    }
    // the G-SYNC row: Allow / Not now take the note's place while the gate waits for the user's OK (advanced view only)
    void GsyncAsk(bool ask)
    {
        m_asking = ask;
        for (int id : { IDC_PM_GSYNC_ALLOW, IDC_PM_GSYNC_NOTNOW }) ShowWindow(GetDlgItem(m_Dlg, id), ask && m_advanced ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_GSYNC_NOTE), !ask && m_advanced ? SW_SHOW : SW_HIDE);
        if (pm::CollapseEmptyRow(m_Dlg, m_noteRow)) UpdateScroll();   // no message: the rows below move up
    }
    void GsyncAllow()
    {
        SetDlgItemTextW(m_Dlg, IDC_PM_GSYNC_NOTE, pm::NvGsyncAllow(m_gated, { m_Dlg, pm::UpdaterPath() }).c_str());
        GsyncAsk(false);
        m_gsyncOffer = pm::NvGsyncState() == 0;
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_GSYNC), m_gsyncOffer && m_advanced ? SW_SHOW : SW_HIDE);
    }
    void ShowAdvanced(bool on)
    {
        m_advanced = on;
        if (!on) ScrollTo(0);   // back to the top before the section goes
        for (int id : { IDC_PM_ADV_GROUP, IDC_PM_FGQ_LBL, IDC_PM_FGQ, IDC_PM_TARGET_LBL, IDC_PM_TARGET, IDC_PM_STRENGTH_LBL, IDC_PM_STRENGTH, IDC_PM_NRHDR_LBL, IDC_PM_NRHDR, IDC_PM_FRAMELOG, IDC_PM_IMPORT_NOTE,
                        IDC_PM_STYLE_LBL, IDC_PM_STYLE, IDC_PM_DEBAND_LBL, IDC_PM_DEBAND, IDC_PM_DBSTR_LBL, IDC_PM_DBSTR, IDC_PM_GRAIN_LBL, IDC_PM_GRAIN, IDC_PM_DEBAND_NOW,
                        IDC_PM_FGMETHOD_LBL, IDC_PM_FGMETHOD, IDC_PM_VRR_LBL, IDC_PM_VRR, IDC_PM_UPSCALER_LBL, IDC_PM_UPSCALER, IDC_PM_CAPS_NOTE,
                        IDC_PM_HDRMETHOD_LBL, IDC_PM_HDRMETHOD, IDC_PM_HDRLIMIT, IDC_PM_DISPPEAK_LBL, IDC_PM_DISPPEAK, IDC_PM_HDRCURVE_LBL, IDC_PM_HDRCURVE,
                        IDC_PM_OSD_LBL, IDC_PM_OSD, IDC_PM_OSDDETAIL_LBL, IDC_PM_OSDDETAIL, IDC_PM_BATTERY_LBL, IDC_PM_BATTERY, IDC_PM_OSDCORNER_LBL, IDC_PM_OSDCORNER, IDC_PM_GSYNC_NOTE, IDC_PM_SUBHOLD_LBL, IDC_PM_SUBHOLD, IDC_PM_SUBHOLD_NOTE, IDC_PM_HUDLOCK_LBL, IDC_PM_HUDLOCK, IDC_PM_HUDLOCK_NOTE,
                        IDC_PM_ANIM_LBL, IDC_PM_ANIM, IDC_PM_ANIM_NOTE, IDC_PM_ANIMMODE_LBL, IDC_PM_ANIMMODE, IDC_PM_ANIMMODE_NOTE,
                        IDC_PM_FLASH_LBL, IDC_PM_FLASH, IDC_PM_FLASH_NOTE, IDC_PM_POPIN_LBL, IDC_PM_POPIN, IDC_PM_POPIN_NOTE })
            ShowWindow(GetDlgItem(m_Dlg, id), on ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_IMPORT), on && !m_pushFpsData.empty() ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_GSYNC), on && m_gsyncOffer ? SW_SHOW : SW_HIDE);
        GsyncAsk(m_asking);
        SetDlgItemTextW(m_Dlg, IDC_PM_ADVANCED, on ? L"Hide advanced settings" : L"Show advanced settings");
        UpdateScroll();
    }
    static void SetIfChanged(HWND dlg, int id, const std::wstring& s)
    {
        wchar_t cur[4096] = {};
        GetDlgItemTextW(dlg, id, cur, 4096);
        if (s != cur) SetDlgItemTextW(dlg, id, s.c_str());
    }
    void Refresh()
    {
        const PageStatus st = PageSnapshot();
        // F-UI2: a "Now:" line that does not fit its space loses its explanations in brackets first ("Medium (High at
        // 5x would take ...)" -> "Medium"); the Status box keeps the full story. The rest is cut with an ellipsis.
        auto fit = [&](int id, std::wstring s) {
            HWND c = GetDlgItem(m_Dlg, id);
            if (!c || s.empty()) return s;
            RECT r; GetClientRect(c, &r);
            HDC dc = GetDC(c);
            HGDIOBJ old = SelectObject(dc, reinterpret_cast<HGDIOBJ>(SendMessageW(c, WM_GETFONT, 0, 0)));
            auto width = [&](const std::wstring& t) { SIZE z{}; GetTextExtentPoint32W(dc, t.c_str(), int(t.size()), &z); return z.cx; };
            while (width(s) > r.right) {
                size_t open = std::wstring::npos;
                for (const wchar_t* o : { L" (", L" [" }) { const size_t p = s.rfind(o); if (p != std::wstring::npos && (open == std::wstring::npos || p > open)) open = p; }
                if (open == std::wstring::npos) break;
                const wchar_t openCh = s[open + 1], closeCh = openCh == L'(' ? L')' : L']';
                int depth = 0; size_t end = std::wstring::npos;
                for (size_t i = open + 1; i < s.size(); ++i) {
                    if (s[i] == openCh) ++depth;
                    else if (s[i] == closeCh && --depth == 0) { end = i; break; }
                }
                s.erase(open, end == std::wstring::npos ? std::wstring::npos : end - open + 1);
            }
            SelectObject(dc, old);
            ReleaseDC(c, dc);
            return s;
        };
        auto now = [](const std::wstring& n) { return n.empty() ? std::wstring() : L"Now: " + n; };
        SetIfChanged(m_Dlg, IDC_PM_SMOOTH_NOW, fit(IDC_PM_SMOOTH_NOW, now(st.smoother)));
        SetIfChanged(m_Dlg, IDC_PM_SHARP_NOW, fit(IDC_PM_SHARP_NOW, now(st.sharper)));
        SetIfChanged(m_Dlg, IDC_PM_CLEAN_NOW, fit(IDC_PM_CLEAN_NOW, now(st.cleanUp)));
        SetIfChanged(m_Dlg, IDC_PM_HDR_NOW, fit(IDC_PM_HDR_NOW, now(st.sdrToHdr)));
        SetIfChanged(m_Dlg, IDC_PM_DEBAND_NOW, fit(IDC_PM_DEBAND_NOW, st.deband.empty() ? std::wstring() : L"Deband now: " + st.deband));
        SetIfChanged(m_Dlg, IDC_PM_STATUS, st.live.empty() ? st.state : st.state + L"\r\n" + st.live);
        RefreshCaps();
    }
    // Reads the installed PushFPS's saved chain session once (read-only, through pushcore with PushFPS's own store) and
    // maps it onto these settings; Apply keeps them.
    void Import()
    {
        Runtime rt = ResolveRuntime(ReadConfig(UserSettings()));
        std::wstring err;
        const PushCoreApi* api = rt.error.empty() || FileExists(rt.corePath) ? LoadApi(rt, err) : nullptr;
        if (!api) { SetDlgItemTextW(m_Dlg, IDC_PM_IMPORT_NOTE, (L"Not imported: " + (err.empty() ? rt.error : err)).c_str()); return; }
        PushCoreSettings in = {};
        char eb[512] = {};
        if (api->importChainSession(m_pushFpsData.c_str(), &in, eb, sizeof(eb)) != PUSHCORE_OK) {
            SetDlgItemTextW(m_Dlg, IDC_PM_IMPORT_NOTE, (L"Not imported: " + Widen(eb)).c_str());
            return;
        }
        pm::Settings s = m_shown; Read(s);
        s.smoother = in.multiplier >= 2 ? std::min(int(in.multiplier), pm::kMaxSmoother) : pm::kOff;
        s.sharper = !in.sr ? pm::kOff : in.srQuality >= 1 && in.srQuality <= 4 ? int(in.srQuality) : pm::kAuto;
        s.cleanUp = in.nr ? pm::kNrCustom : pm::kOff;
        s.sdrToHdr = in.videoHdr ? 1 : pm::kOff;
        s.fgQuality = pm::FgQuality(std::min(in.vfgQuality, 2u));
        s.target = in.srTarget == PUSHCORE_SR_TARGET_1440P ? pm::UpscaleTarget::P1440 : in.srTarget == PUSHCORE_SR_TARGET_5K ? pm::UpscaleTarget::K5 : pm::UpscaleTarget::K4;
        s.strength = pm::NearestStrength(in.nrTone, in.nrStructure);
        m_nrImported = {};
        if (in.nr) { m_nrImported = { true, s.strength, in.nrTone, in.nrStructure }; pm::KeepNrImported(s, m_nrImported); }   // PushFPS's exact look, not just the nearest preset
        s.vsrStyle = in.srFamily == PUSHCORE_SR_FAMILY_HIGH_BITRATE ? pm::VsrStyle::HighBitrate : in.srFamily == PUSHCORE_SR_FAMILY_STREAMING ? pm::VsrStyle::Streaming : pm::VsrStyle::Standard;
        m_loading = true; Show(s); m_loading = false;
        Dirty();
        SetDlgItemTextW(m_Dlg, IDC_PM_IMPORT_NOTE, L"Imported. Press Apply to keep them.");
        Log(std::format("property page: imported the PushFPS settings (multiplier {}, SR {} quality {}, Neural Rendering {}, video HDR {}); not saved until Apply",
            in.multiplier, in.sr, in.srQuality, in.nr, in.videoHdr));
    }
};

CUnknown* WINAPI NewSettingsPage(LPUNKNOWN outer, HRESULT* phr) { return CPushMpcPage::CreateInstance(outer, phr); }
