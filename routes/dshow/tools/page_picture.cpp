// page_picture (VRR-W7): a property page of the filter as a PNG, off screen, for layout checks and rebuild row b07.
//   page_picture <module .ax/.dll> <dialog id> <fixture.txt> <out.png>
// The module is loaded as a resource file only (no code of it runs, no driver, no player). The page dialog is created from
// its template under a hidden WS_POPUP parent that is never shown, filled from the fixture, and drawn with WM_PRINT into a
// memory DC (96 DPI, the system font of the template). Fixture lines, applied in order (UTF-8; '#' starts a comment):
//   show <id> | hide <id> | text <id> <text...> | combo <id> <text...> | check <id> | disable <id> | collapse <id> | crop <top> <bottom>
// combo adds the item if the list lacks it, then selects it (a later line re-selects an earlier item); collapse runs the page's
// own empty-note rule (pm::CollapseEmptyRow) on that row; crop is in dialog units.
// Prints: the size, "clip <id>" for a visible text that needs more height than it has or a combo item wider than the combo's
// text box, "overlap <id> <id>" for visible controls that intersect (group boxes excepted), and "blank" when the picture has
// one colour. Exit 0 = PNG written and no clip / overlap line, 3 = PNG written with such lines (a layout fault), 1 = no PNG. WM_PRINT leaves a drop-down list's selection empty off screen, so the tool draws each
// selection itself in the combo's own text box and font (grey when disabled), clipped to that box.
#include <windows.h>
#include <commctrl.h>
#include <fstream>
#include <algorithm>
#include <map>
#include <sstream>
#include <cstdio>
#include "wic_png.h"
#include "../src/PushMpcTips.h"
#include "../../../base/utf8.h"   // the one UTF-8 conversion (D20)
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

static INT_PTR CALLBACK Quiet(HWND, UINT, WPARAM, LPARAM) { return FALSE; }
static RECT RectIn(HWND dlg, HWND c) { RECT r; GetWindowRect(c, &r); MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT*>(&r), 2); return r; }
static bool Shown(HWND c) { return (GetWindowLongW(c, GWL_STYLE) & WS_VISIBLE) != 0; }
// the gap a drop-down list keeps between its text box and the text, each side (taken as the edge metric; the check and the
// drawn selection share it, so a picture that shows a cut letter is the same verdict as a "clip" line)
static int Inset() { return GetSystemMetrics(SM_CXEDGE); }

int wmain(int argc, wchar_t** argv)
{
    if (argc < 5) { printf("usage: page_picture <module> <dialog id> <fixture.txt> <out.png>\n"); return 2; }
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    INITCOMMONCONTROLSEX ic{ sizeof(ic), ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES }; InitCommonControlsEx(&ic);
    HMODULE mod = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!mod) { printf("module not loaded (%lu)\n", GetLastError()); return 1; }
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"PmPagePictureHost";
    RegisterClassW(&wc);
    // the hidden parent: WS_POPUP without WS_VISIBLE, never shown; the page is a WS_CHILD of it, so nothing reaches the screen
    HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, -32000, -32000, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
    HWND dlg = host ? CreateDialogParamW(mod, MAKEINTRESOURCEW(_wtoi(argv[2])), host, Quiet, 0) : nullptr;
    if (!dlg) { printf("dialog %ls not created (%lu)\n", argv[2], GetLastError()); return 1; }

    RECT crop{}; bool cropped = false;
    std::map<int, pm::NoteRow> rows;
    std::ifstream fx(argv[3]);
    for (std::string line; std::getline(fx, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream in(line); std::string op; int id = 0;
        if (!(in >> op) || op[0] == '#') continue;
        in >> id; std::string rest; std::getline(in >> std::ws, rest);
        HWND c = GetDlgItem(dlg, id);
        if (op == "crop") { crop = { 0, id, 1, atoi(rest.c_str()) }; MapDialogRect(dlg, &crop); cropped = true; continue; }
        if (!c) { printf("fixture: no control %d\n", id); return 1; }
        if (op == "show" || op == "hide") ShowWindow(c, op == "show" ? SW_SHOWNA : SW_HIDE);
        else if (op == "text") SetWindowTextW(c, pm::stored::Wide(rest).c_str());
        else if (op == "combo") {
            const std::wstring t = pm::stored::Wide(rest);
            const LRESULT i = SendMessageW(c, CB_FINDSTRINGEXACT, WPARAM(-1), LPARAM(t.c_str()));
            SendMessageW(c, CB_SETCURSEL, i == CB_ERR ? SendMessageW(c, CB_ADDSTRING, 0, LPARAM(t.c_str())) : i, 0);
        }
        else if (op == "disable") EnableWindow(c, FALSE);
        else if (op == "check") SendMessageW(c, BM_SETCHECK, BST_CHECKED, 0);
        else if (op == "collapse") { rows.try_emplace(id, pm::NoteRow{ id }); pm::CollapseEmptyRow(dlg, rows[id]); }
        else { printf("fixture: unknown op %s\n", op.c_str()); return 1; }
    }

    // checks on the laid-out page: text that does not fit its box, visible controls that overlap
    HDC probe = CreateCompatibleDC(nullptr);
    int faults = 0;
    for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        if (!Shown(c)) continue;
        wchar_t cls[32] = {}; GetClassNameW(c, cls, 32);
        const RECT r = RectIn(dlg, c);
        if (!lstrcmpiW(cls, L"Static") && GetWindowTextLengthW(c) > 0) {
            wchar_t t[1024] = {}; GetWindowTextW(c, t, 1024);
            HGDIOBJ old = SelectObject(probe, HFONT(SendMessageW(c, WM_GETFONT, 0, 0)));
            RECT need{ 0, 0, r.right - r.left, 0 }; DrawTextW(probe, t, -1, &need, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
            SelectObject(probe, old);
            if (need.bottom > r.bottom - r.top && ++faults) printf("clip %d (needs %ld px, has %ld)\n", GetDlgCtrlID(c), need.bottom, r.bottom - r.top);
        }
        COMBOBOXINFO ci{ sizeof(ci) };
        if (!lstrcmpiW(cls, L"ComboBox") && GetComboBoxInfo(c, &ci)) {   // every item against the combo's text box
            HGDIOBJ old = SelectObject(probe, HFONT(SendMessageW(c, WM_GETFONT, 0, 0)));
            const long has = ci.rcItem.right - ci.rcItem.left - 2 * Inset();
            for (LRESULT i = 0, n = SendMessageW(c, CB_GETCOUNT, 0, 0); i < n; ++i) {
                wchar_t t[512] = {}; SendMessageW(c, CB_GETLBTEXT, i, LPARAM(t));
                SIZE sz{}; GetTextExtentPoint32W(probe, t, lstrlenW(t), &sz);
                if (sz.cx > has && ++faults) printf("clip %d item %d (needs %ld px, has %ld)\n", GetDlgCtrlID(c), int(i), sz.cx, has);
            }
            SelectObject(probe, old);
        }
        if ((GetWindowLongW(c, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX && !lstrcmpiW(cls, L"Button")) continue;
        for (HWND d = GetWindow(c, GW_HWNDNEXT); d; d = GetWindow(d, GW_HWNDNEXT)) {
            wchar_t dc[32] = {}; GetClassNameW(d, dc, 32);
            if (!Shown(d) || ((GetWindowLongW(d, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX && !lstrcmpiW(dc, L"Button"))) continue;
            RECT a = RectIn(dlg, d), x;
            if (!lstrcmpiW(dc, L"ComboBox")) { COMBOBOXINFO ci{ sizeof(ci) }; if (GetComboBoxInfo(d, &ci)) a.bottom = a.top + (ci.rcItem.bottom + ci.rcItem.top); }
            RECT b = r;
            if (!lstrcmpiW(cls, L"ComboBox")) { COMBOBOXINFO ci{ sizeof(ci) }; if (GetComboBoxInfo(c, &ci)) b.bottom = b.top + (ci.rcItem.bottom + ci.rcItem.top); }
            if (IntersectRect(&x, &a, &b) && ++faults) printf("overlap %d %d\n", GetDlgCtrlID(c), GetDlgCtrlID(d));
        }
    }
    DeleteDC(probe);

    RECT pr; GetWindowRect(dlg, &pr);
    const int w = pr.right - pr.left, h = pr.bottom - pr.top;
    BITMAPINFO bi{}; bi.bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB };
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) { printf("no bitmap\n"); return 1; }
    SelectObject(mem, bmp);
    SendMessageW(dlg, WM_PRINT, WPARAM(mem), PRF_CLIENT | PRF_CHILDREN | PRF_ERASEBKGND);
    for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {   // the selections WM_PRINT leaves empty
        wchar_t cls[32] = {}; GetClassNameW(c, cls, 32);
        COMBOBOXINFO ci{ sizeof(ci) };
        const LRESULT sel = SendMessageW(c, CB_GETCURSEL, 0, 0);
        if (!Shown(c) || lstrcmpiW(cls, L"ComboBox") || (GetWindowLongW(c, GWL_STYLE) & 3) != CBS_DROPDOWNLIST || sel < 0 || !GetComboBoxInfo(c, &ci)) continue;
        wchar_t t[512] = {}; SendMessageW(c, CB_GETLBTEXT, sel, LPARAM(t));
        RECT box = ci.rcItem; MapWindowPoints(c, dlg, reinterpret_cast<POINT*>(&box), 2); InflateRect(&box, -Inset(), 0);
        HGDIOBJ old = SelectObject(mem, HFONT(SendMessageW(c, WM_GETFONT, 0, 0)));
        SetBkMode(mem, TRANSPARENT); SetTextColor(mem, GetSysColor(IsWindowEnabled(c) ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT));
        DrawTextW(mem, t, -1, &box, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);   // clipped to the box, as the combo does
        SelectObject(mem, old);
    }
    GdiFlush();
    const int y0 = cropped ? std::max<int>(0, crop.top) : 0, y1 = cropped ? std::min<int>(h, crop.bottom) : h;
    std::vector<uint8_t> bgr; bgr.reserve(size_t(w) * (y1 - y0) * 3);
    const uint32_t* px = static_cast<const uint32_t*>(bits);
    bool blank = true;
    for (int y = y0; y < y1; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t p = px[size_t(y) * w + x];
            blank = blank && p == px[size_t(y0) * w];
            bgr.push_back(uint8_t(p)); bgr.push_back(uint8_t(p >> 8)); bgr.push_back(uint8_t(p >> 16));
        }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ok = y1 > y0 && SavePng(argv[4], bgr, UINT(w), UINT(y1 - y0));
    printf("%dx%d%s %s\n", w, y1 - y0, blank ? " blank" : "", ok ? "PNG-OK" : "FAIL");
    DestroyWindow(dlg); DestroyWindow(host); FreeLibrary(mod);
    return ok && !blank ? (faults ? 3 : 0) : 1;
}
