// The property pages' UI helpers. PageTips: the one tooltip helper (VRR-W6): every control gets its tooltip through Add(dlg, id, text), so the page
// rendered from the settings descriptors (rebuild b07) calls it once per control. Hover: one tooltips_class32 window per
// page, a TTF_IDISHWND|TTF_SUBCLASS tool per control. Keyboard focus: one tracking tool shown under the focused control
// while Windows shows focus cues (keyboard navigation; a mouse click hides them, so clicks do not pop it up).
#pragma once
#include <windows.h>
#include <commctrl.h>
#include <climits>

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
// A note row that takes no space while it says nothing (VRR-W7, calm UI): while the note is hidden or empty, every control
// below it moves up by the row's height (the note's top to the next row's top, measured on the page when it collapses)
// and a group box spanning it shrinks with it; text brings the row back. One state per note row; b07 reuses it per
// descriptor row. The caller shows the note before asking (text decides). Returns true when the layout changed (the page then updates its scroll range).
struct NoteRow { int id; int rowPx = 0; bool collapsed = false; };
inline bool CollapseEmptyRow(HWND dlg, NoteRow& row)
{
    HWND n = GetDlgItem(dlg, row.id);
    if (!n) return false;
    const bool want = !(GetWindowLongW(n, GWL_STYLE) & WS_VISIBLE) || GetWindowTextLengthW(n) == 0;
    if (want) ShowWindow(n, SW_HIDE);   // an empty note draws nothing over the rows that moved up (the page shows it again with text)
    if (want == row.collapsed) return false;
    auto rectOf = [dlg](HWND c) { RECT r; GetWindowRect(c, &r); MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT*>(&r), 2); return r; };
    const RECT nr = rectOf(n);
    if (want) {
        int next = INT_MAX;
        for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
            if (c != n) { const RECT r = rectOf(c); if (r.top >= nr.top && r.top < next) next = r.top; }
        if (next == INT_MAX) return false;   // nothing below: nothing to move
        row.rowPx = next - nr.top;
    }
    const int dy = want ? -row.rowPx : row.rowPx;
    for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        if (c == n) continue;
        const RECT r = rectOf(c);
        if (r.top >= nr.top) SetWindowPos(c, nullptr, r.left, r.top + dy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        else if (r.bottom > nr.bottom) SetWindowPos(c, nullptr, 0, 0, r.right - r.left, r.bottom - r.top + dy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);   // a group box around it
    }
    row.collapsed = want;
    InvalidateRect(dlg, nullptr, TRUE);
    return true;
}
}   // namespace pm
