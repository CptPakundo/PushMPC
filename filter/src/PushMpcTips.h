// The property pages' one tooltip helper (VRR-W6): every control gets its tooltip through Add(dlg, id, text), so the page
// rendered from the settings descriptors (rebuild b07) calls it once per control. Hover: one tooltips_class32 window per
// page, a TTF_IDISHWND|TTF_SUBCLASS tool per control. Keyboard focus: one tracking tool shown under the focused control
// while Windows shows focus cues (keyboard navigation; a mouse click hides them, so clicks do not pop it up).
#pragma once
#include <windows.h>
#include <commctrl.h>

namespace pm {
class PageTips {
public:
    // one sentence, plain; the text must outlive the page (string literals or descriptor storage)
    void Add(HWND dlg, int id, const wchar_t* text)
    {
        HWND c = GetDlgItem(dlg, id);
        if (!c || !Ensure(dlg)) return;
        TTTOOLINFOW ti{ sizeof(ti) }; ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS; ti.hwnd = dlg; ti.uId = UINT_PTR(c); ti.lpszText = const_cast<wchar_t*>(text);
        SendMessageW(m_tip, TTM_ADDTOOLW, 0, LPARAM(&ti));
        SetWindowSubclass(c, Focus, UINT_PTR(this), DWORD_PTR(text));
    }
private:
    HWND m_tip = nullptr, m_dlg = nullptr;
    bool Ensure(HWND dlg)
    {
        if (m_tip && IsWindow(m_tip) && m_dlg == dlg) return true;   // a page re-created after deactivation gets a new window
        INITCOMMONCONTROLSEX ic{ sizeof(ic), ICC_WIN95_CLASSES }; InitCommonControlsEx(&ic);
        m_dlg = dlg;
        m_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, dlg, nullptr, nullptr, nullptr);
        if (!m_tip) return false;
        SendMessageW(m_tip, TTM_SETMAXTIPWIDTH, 0, 360);   // wraps a sentence instead of one long line
        TTTOOLINFOW ti{ sizeof(ti) }; ti.uFlags = TTF_TRACK | TTF_ABSOLUTE; ti.hwnd = dlg; ti.uId = 0; ti.lpszText = const_cast<wchar_t*>(L"");
        SendMessageW(m_tip, TTM_ADDTOOLW, 0, LPARAM(&ti));
        return true;
    }
    void Track(HWND c, const wchar_t* text, bool on)
    {
        TTTOOLINFOW ti{ sizeof(ti) }; ti.hwnd = m_dlg; ti.uId = 0;
        if (on) {
            ti.lpszText = const_cast<wchar_t*>(text); SendMessageW(m_tip, TTM_UPDATETIPTEXTW, 0, LPARAM(&ti));
            RECT r; GetWindowRect(c, &r); SendMessageW(m_tip, TTM_TRACKPOSITION, 0, MAKELPARAM(r.left, r.bottom + 2));
        }
        SendMessageW(m_tip, TTM_TRACKACTIVATE, on, LPARAM(&ti));
    }
    static LRESULT CALLBACK Focus(HWND c, UINT msg, WPARAM w, LPARAM l, UINT_PTR self, DWORD_PTR text)
    {
        auto* t = reinterpret_cast<PageTips*>(self);
        if (msg == WM_SETFOCUS && t->m_tip && IsWindow(t->m_tip) && !(SendMessageW(c, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) t->Track(c, reinterpret_cast<const wchar_t*>(text), true);
        else if ((msg == WM_KILLFOCUS || msg == WM_NCDESTROY) && t->m_tip && IsWindow(t->m_tip)) t->Track(c, nullptr, false);
        if (msg == WM_NCDESTROY) RemoveWindowSubclass(c, Focus, self);
        return DefSubclassProc(c, msg, w, l);
    }
};
}   // namespace pm
