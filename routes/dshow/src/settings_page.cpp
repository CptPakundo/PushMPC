// The settings page. Rows and their values: PushMpcPageRows.h; their order, captions, tooltips and groups: page_table.h (generated).
#include "routes/dshow/src/pages.h"
#include "routes/dshow/src/page_table.h"
#include "routes/dshow/src/config.h"
#include "routes/dshow/src/core_library.h"
#include "platform/core/loader.h"   // HdrCurves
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

static constexpr int kPageMargin = 7;   // dialog units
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
        // what Auto spends the GPU on first: the loaded policy set, by name, in its order (PushMpcPageRows.h PolicyRow)
        m_shown = pm::LoadSettings();   // first: it binds the user's preset files the fill lists
        // Veyra's HDR curve presets need no playback: the core is loaded once here (as Import does; a failed runtime check loads
        // nothing), before the fill, whose run-time Auto words read the core's features (AutoState)
        { std::wstring err; const Runtime rt = ResolveRuntime(ReadConfig(UserSettings())); if (rt.error.empty()) LoadApi(rt, err); }
        { Controls c{ *this }; pm::Settings none; pm::PageRows(pm::PageFill<Controls>{ c }, none); }   // the descriptors' words and the preset set's names
        // every row's caption and tooltip are its descriptor's label and tip (a list row adds its list's sentence, as the app's
        // host does); a greyed combo gets no mouse messages: its caption (never greyed) carries the same tooltip, so the row says why
        const std::wstring menuTip = pm::stored::Wide(pm::policy::MenuTip(pm::policy::Menu()));   // the not-loaded presets
        m_rowText.clear(); m_rowText.reserve(2 * std::size(pm::page::kRows));   // PageTips keeps the pointers
        for (const pm::page::Row& r : pm::page::kRows) {
            const pm::settings::Desc& d = pm::settings::kTable[r.row];
            const std::wstring& label = m_rowText.emplace_back(pm::stored::Wide(d.label));
            const std::wstring& tip = m_rowText.emplace_back(pm::stored::Wide(d.tip) + (*d.shut ? L" " + pm::stored::Wide(d.shut) : L"") + (d.list == pm::settings::List::Policy && !menuTip.empty() ? L" " + menuTip : L""));
            SetDlgItemTextW(m_Dlg, r.lbl ? r.lbl : r.ctl, label.c_str());
            if (*d.shut) EnableWindow(GetDlgItem(m_Dlg, r.ctl), FALSE);   // it does nothing yet: its caption's tooltip says why
            for (int id : { r.ctl, r.lbl }) if (id) m_tips.Add(m_Dlg, id, tip.c_str());
        }
        FillCapsCombos();   // fits the lists too
        m_scrollY = 0;
        m_nrImported = {};
        Show(m_shown);
        m_pushFpsData = PushFpsDataDir();
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_IMPORT), m_pushFpsData.empty() ? SW_HIDE : SW_SHOW);
        // the variable-refresh offer: a display that can, and something here that can switch it on for the player and has not yet
        {
            AskVrrOffer(pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Auto, true).vrrCapable);
            if (m_vrrRow) {
                std::wstring text = m_vrrRow->offer; const std::wstring who = L"{players}";
                if (const size_t at = text.find(who); at != std::wstring::npos) text.replace(at, who.size(), pm::players::FindPlayer(pm::vrr::kNvPlayers[1]).empty() ? L"MPC-HC" : L"MPC-HC and MPC-BE");
                SetDlgItemTextW(m_Dlg, IDC_PM_GSYNC, text.c_str());
                if (*m_vrrRow->tip) m_tips.Add(m_Dlg, IDC_PM_GSYNC, m_vrrRow->tip);
            }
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
                // the players' own entries only (never a system-wide one); the previous values are kept for uninstall
                const bool tried = m_vrrRow && m_vrrRow->experimental;
                VrrDone(WithVrr([&](const pm::vrr::SwitchPc& pc) { return pm::SwitchVrr(pc, tried ? pm::vrr::SwitchMode::Experimental : pm::vrr::SwitchMode::On); }));
                return TRUE;
            }
            if (code == BN_CLICKED && id == IDC_PM_GSYNC_ALLOW) { VrrDone(WithVrr([](const pm::vrr::SwitchPc& pc) { return pm::vrr::Allow(pc); })); return TRUE; }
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
        // VRR turned off: every setting the switch changed goes back as PushMPC found it (the gated ones through Windows' permission)
        if (s.vrr == pm::VrrMode::Off && was != pm::VrrMode::Off) Log("VRR off: " + Narrow(WithVrr([](const pm::vrr::SwitchPc& pc) { return pm::SwitchVrr(pc, pm::vrr::SwitchMode::Off); }).say));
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
    const pm::vrr::SwitchRow* m_vrrRow = nullptr;   // what can switch variable refresh on here
    pm::PageTips m_tips;
    std::vector<std::wstring> m_rowText;   // the rows' captions and tooltips (PageTips keeps the pointers)
    pm::Settings m_shown;   // the stored settings the page showed: Apply writes only what differs from them (an import is not stored yet)
    pm::NrImported m_nrImported;   // PushFPS's exact tone / structure from the last Import (Read keeps them while the strength is unchanged)
    // Neural Rendering's strength applies to Custom only: greyed for Off and Auto
    void UpdateNrRows()
    {
        const pm::NrRows on = pm::NrRowsOn(ComboSel(m_Dlg, IDC_PM_CLEAN));
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_STRENGTH), on.strength);
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_NRHDR), on.hdrProtect);
    }
    // Veyra's HDR curve: Off + the loaded core's presets (pm::HdrCurveItems); greyed while no core is loaded
    std::vector<std::string> m_curveIds;
    std::string CurveSel() const { const int i = ComboSel(m_Dlg, IDC_PM_HDRCURVE); return i >= 0 && i < int(m_curveIds.size()) ? m_curveIds[i] : std::string(); }
    void FillCurve(const std::string& keep)
    {
        const PushCoreApi* core = LoadedCore(); const std::string list = core ? pm::HdrCurves(*core) : "";
        m_curveIds = pm::HdrCurveItems(list, keep);
        SendDlgItemMessageW(m_Dlg, IDC_PM_HDRCURVE, CB_RESETCONTENT, 0, 0);
        for (const auto& id : m_curveIds) SendDlgItemMessageW(m_Dlg, IDC_PM_HDRCURVE, CB_ADDSTRING, 0, (LPARAM)pm::HdrCurveLabel(id).c_str());
        ComboSet(m_Dlg, IDC_PM_HDRCURVE, int(std::find(m_curveIds.begin(), m_curveIds.end(), keep) - m_curveIds.begin()));
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_HDRCURVE), !list.empty());
    }
    void FillCapsCombos()
    {
        { std::lock_guard<std::mutex> lk(g_statusLock); m_capsGpu = g_gpu; m_capsKnown = g_gpuKnown; }
        // the capped rows again: a GPU limit and missing files are told apart (pm::CapWords), greyed with nothing to choose; each keeps its selection
        { Controls c{ *this }; pm::Settings none; pm::PageRows(pm::PageFill<Controls>{ c, m_capsKnown ? &m_capsGpu : nullptr, true }, none); }
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_STYLE), !m_capsKnown || m_capsGpu.has(pm::kCapVsrFamilies));
        FillCurve(CurveSel());
        UpdateCapsNote();
        FitDrops();
    }
    // every row's drop-down list as wide as its widest item in the page's font (at least the field), so no item is cut
    void FitDrops()
    {
        HDC dc = GetDC(m_Dlg); const HGDIOBJ was = SelectObject(dc, (HFONT)SendMessageW(m_Dlg, WM_GETFONT, 0, 0));
        for (const pm::page::Row& r : pm::page::kRows) {
            if (!r.lbl) continue;   // a check box
            const HWND c = GetDlgItem(m_Dlg, r.ctl);
            int wide = 0;
            for (int i = 0, n = int(SendMessageW(c, CB_GETCOUNT, 0, 0)); i < n; ++i) {
                std::wstring t(size_t(SendMessageW(c, CB_GETLBTEXTLEN, i, 0)) + 1, L'\0'); SendMessageW(c, CB_GETLBTEXT, i, LPARAM(t.data()));
                SIZE z = {}; GetTextExtentPoint32W(dc, t.c_str(), int(wcslen(t.c_str())), &z); wide = std::max<int>(wide, z.cx);
            }
            COMBOBOXINFO ci = { sizeof(ci) }; GetComboBoxInfo(c, &ci);   // the field's own text inset and arrow, as the list's
            SendMessageW(c, CB_SETDROPPEDWIDTH, wide + 2 * ci.rcItem.left + (ci.rcButton.right - ci.rcButton.left), 0);
        }
        SelectObject(dc, was); ReleaseDC(m_Dlg, dc);
    }
    void UpdateCapsNote()
    {
        std::wstring note;
        if (!m_capsKnown) note = L"What this GPU can run shows here once a file has played.";
        else {
            const pm::settings::Desc &fd = pm::settings::kTable[pm::settings::kRow_fgMethod], &ud = pm::settings::kTable[pm::settings::kRow_upscaler];
            const int f = ComboSel(m_Dlg, IDC_PM_FGMETHOD), u = ComboSel(m_Dlg, IDC_PM_UPSCALER);   // items by the descriptors' maps
            const double fv = f > 0 ? pm::ItemVal(fd, f) : 0, uv = u > 0 ? pm::ItemVal(ud, u) : 0;
            if (f > 0 && !m_capsGpu.has(pm::ItemCap(fd, fv))) note += std::format(L"{}: {}; Auto's method is used. ", pm::ItemName(fd, fv, m_capsGpu, pm::ItemWords(fd)[f]), m_capsGpu.reason[pm::ItemCap(fd, fv)]);   // the list's own name
            if (u > 0 && !m_capsGpu.has(pm::ItemCap(ud, uv))) note += std::format(L"{}: {}; {} is used. ", pm::stored::Wide(ud.label), m_capsGpu.reason[pm::ItemCap(ud, uv)], pm::UpscalerName(pm::UpscalerThatRuns(m_capsGpu, pm::Upscaler(int(uv)))));
            if (!m_capsGpu.has(pm::kCapVsrFamilies)) note += pm::stored::Wide(pm::settings::kTable[pm::settings::kRow_vsrStyle].label) + L": " + m_capsGpu.reason[pm::kCapVsrFamilies] + L". ";
            if (!m_capsGpu.has(pm::kCapNr)) note += L"Neural Rendering: " + m_capsGpu.reason[pm::kCapNr] + L". ";
            if (const int h = ComboSel(m_Dlg, IDC_PM_HDRMETHOD); h >= 0 && pm::HdrMethod(int(pm::ItemVal(pm::settings::kTable[pm::settings::kRow_hdrMethod], h))) == pm::HdrMethod::Rtx && !m_capsGpu.has(pm::kCapRtxHdr)) note += L"RTX Video HDR: " + m_capsGpu.reason[pm::kCapRtxHdr] + L"; PushMPC's curve is used. ";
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
        void enable(int id, bool on) { EnableWindow(GetDlgItem(p.m_Dlg, id), on); }
        void fill(int id, const std::vector<std::wstring>& items) { const int s = sel(id); SendDlgItemMessageW(p.m_Dlg, id, CB_RESETCONTENT, 0, 0); for (const auto& t : items) SendDlgItemMessageW(p.m_Dlg, id, CB_ADDSTRING, 0, LPARAM(t.c_str())); if (s >= 0) set(id, s); }
        // the Auto state a row's Auto word names (settings.json autoSay): the one switch resolution with the loaded core's gates (the
        // SubtitleHoldAuto unlock switched off takes its gate away) and the shown preset's autoOn
        int autoState(int row) const
        {
            const std::optional<bool> on = pm::policy::AutoSays(pm::policy::OrderOf(p.m_shown.preset).policy, pm::settings::kTable[row].field);
            const int at = pm::AutoSwitch(pm::kAuto, on.value_or(false), pm::AutoGated(row, pmu::ReadUnlockMode(pmu::Unlock::SubtitleHoldAuto) != pmu::UnlockMode::Off));
            return !on && at != 2 ? -1 : at;   // it depends on the video: plain Auto
        }
    };
    void Show(const pm::Settings& s)
    {
        const std::wstring show = pm::CurrentShow();   // the show playing now (its own choice), else the default for every show
        Controls c{ *this };
        pm::PageRows(pm::PageShow<Controls>{ c }, s, !show.empty());
        for (const pm::page::Row& p : pm::page::kRows) if (const pm::settings::Desc& d = pm::settings::kTable[p.row]; d.perShow) {   // a show playing: these rows are its own choice
            if (!show.empty()) c.set(p.ctl, pm::ItemIdx(d, pm::ShowValue(show, d)));
            SetDlgItemTextW(m_Dlg, p.lbl, show.empty() ? pm::stored::Wide(d.label).c_str() : L"This show");
        }
        UpdateNrRows(); UpdateCapsNote();
    }
    void Read(pm::Settings& s)   // the user's changes in the page, onto s
    {
        const std::wstring show = pm::CurrentShow();
        const Controls c{ *this };
        pm::ReadPage(c, m_shown, s, !show.empty());
        pm::KeepNrImported(s, m_nrImported);      // after an Import: PushFPS's exact values win, while the strength is the imported one
        for (const pm::page::Row& p : pm::page::kRows)   // sticky for this show (the item's value); the default stays as it is
            if (const pm::settings::Desc& d = pm::settings::kTable[p.row]; !show.empty() && d.perShow && c.sel(p.ctl) >= 0) pm::WriteShowValue(show, d, pm::ItemVal(d, c.sel(p.ctl)));
    }
    // the G-SYNC row: Allow / Not now take the note's place while the gate waits for the user's OK (advanced view only)
    void GsyncAsk(bool ask)
    {
        m_asking = ask;
        for (int id : { IDC_PM_GSYNC_ALLOW, IDC_PM_GSYNC_NOTNOW }) ShowWindow(GetDlgItem(m_Dlg, id), ask && m_advanced ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_GSYNC_NOTE), !ask && m_advanced ? SW_SHOW : SW_HIDE);
        if (pm::CollapseEmptyRow(m_Dlg, m_noteRow)) UpdateScroll();   // no message: the rows below move up
    }
    template <class F> auto WithVrr(F&& f) { pm::WinVrrWriters w(m_Dlg); return f(pm::WinSwitchPc(w, pm::PlayerWindow(), pm::HostExe())); }
    void AskVrrOffer(bool capable)
    {
        const pm::vrr::Offer o = capable ? WithVrr([](const pm::vrr::SwitchPc& pc) { return pm::vrr::Ask(pc); }) : pm::vrr::Offer{};
        if (o.row) m_vrrRow = o.row;
        m_gsyncOffer = o.Open(pm::vrr::SwitchMode(pm::LoadSettings().vrrSwitch));
    }
    void VrrDone(const pm::vrr::Did& d)   // a player whose change needs the user's OK: ask (Allow / Not now in this row)
    {
        Log("variable refresh for the players: " + Narrow(d.say) + " [" + Narrow(d.log) + "]");
        SetDlgItemTextW(m_Dlg, IDC_PM_GSYNC_NOTE, d.say.c_str());
        GsyncAsk(!d.gated.empty());
        AskVrrOffer(true);
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_GSYNC), m_gsyncOffer && m_advanced ? SW_SHOW : SW_HIDE);
    }
    void ShowAdvanced(bool on)
    {
        m_advanced = on;
        if (!on) ScrollTo(0);   // back to the top before the section goes
        for (const pm::page::Row& r : pm::page::kRows) if (r.group) for (int id : { r.ctl, r.lbl }) if (id) ShowWindow(GetDlgItem(m_Dlg, id), on ? SW_SHOW : SW_HIDE);   // the folded group's rows
        for (int id : { IDC_PM_ADV_GROUP, IDC_PM_IMPORT_NOTE, IDC_PM_DEBAND_NOW, IDC_PM_CAPS_NOTE, IDC_PM_GSYNC_NOTE })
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
        auto in = pmSized<PushCoreSettings>();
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
