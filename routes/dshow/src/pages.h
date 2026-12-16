// The two property pages (settings_page.cpp, about_page.cpp): their creators for the COM class table, and the combo helpers both use.
#pragma once
#include <streams.h>
#include <initializer_list>

CUnknown* WINAPI NewSettingsPage(LPUNKNOWN outer, HRESULT* phr);
CUnknown* WINAPI NewAboutPage(LPUNKNOWN outer, HRESULT* phr);

// ------------------------------------------------------------------------------------------------ property pages
// MPC-HC: Play > Filters > PushMPC Filter, or Options > External Filters > PushMPC Filter > Properties. DirectShow page
// conventions: a change marks the page dirty (PROPPAGESTATUS_DIRTY, MPC-HC enables Apply); Apply and OK write
// HKCU\Software\PushMPC and the running filter picks the new values up at once (g_settingsSerial; another MPC-HC process
// within 2 s); Cancel leaves the registry unchanged. The "Now:" notes and the status refresh once a second.
inline void FillCombo(HWND dlg, int id, std::initializer_list<const wchar_t*> items)
{
    SendDlgItemMessageW(dlg, id, CB_RESETCONTENT, 0, 0);
    for (auto* s : items) SendDlgItemMessageW(dlg, id, CB_ADDSTRING, 0, (LPARAM)s);
}
inline int ComboSel(HWND dlg, int id) { return int(SendDlgItemMessageW(dlg, id, CB_GETCURSEL, 0, 0)); }
inline void ComboSet(HWND dlg, int id, int i) { SendDlgItemMessageW(dlg, id, CB_SETCURSEL, WPARAM(i), 0); }
