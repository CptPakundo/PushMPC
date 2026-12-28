// Windows part of the host (platform.h). One named event is both the single-instance mark and the "another start asks" signal. A window that
// is never shown (g_host) belongs to the process: the event, the calls from other threads and the icon beside the clock come to it.
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <WebView2.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include "page_files.h"   // kLogo
#include "platform.h"
#include "tray_menu.h"
#include "../../engine/include/pushmpc/pm_root.h"
#include "../../platform/os/apps_look.h"

namespace pm { namespace app { namespace os {
namespace {
constexpr UINT kStoreChanged = WM_APP + 1, kReadAgain = WM_APP + 2;                 // the window's own
constexpr UINT kAsked = WM_APP, kPosted = WM_APP + 1, kIcon = WM_APP + 2, kIconId = 1;   // the process's (g_host)
constexpr int kWidth = 960, kHeight = 720;   // at 100 % scaling
HANDLE g_one = nullptr, g_wait = nullptr;
HWND g_host = nullptr, g_wnd = nullptr, g_view = nullptr;
std::function<void()> g_again, g_closed, g_start;
std::function<std::vector<TrayItem>()> g_menu;
std::function<void(const TrayItem&)> g_pick;
NOTIFYICONDATAW g_icon{};
UINT g_taskbar = 0;   // the taskbar was made anew: its icons with it
wchar_t g_data[MAX_PATH];   // the app's data folder: the browser part keeps everything of its own in it

// The settings key, watched for ONE change: kStoreChanged is posted once, from a pool thread. Values and the key itself only:
// players keep their own records in its subkeys. No key = the nearest level above it is watched for a new one.
struct StoreWatch {
    HKEY key = nullptr;
    HANDLE changed = CreateEventW(nullptr, TRUE, FALSE, nullptr), wait = nullptr;
    bool there = false;   // it is the settings key that is watched
    StoreWatch()
    {
        std::wstring at = Root(), missing;
        const auto open = [](const std::wstring& path, HKEY& k) { return RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_NOTIFY, &k) == ERROR_SUCCESS; };
        for (;;) {
            if (!open(at, key)) {
                if (at.empty()) return;
                missing = at;
                const size_t cut = at.rfind(L'\\');
                at.resize(cut == at.npos ? 0 : cut);
                continue;
            }
            ResetEvent(changed);   // closing a watched key below signals it
            const LONG r = RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, changed, TRUE);
            HKEY made = nullptr;
            const bool late = r == ERROR_SUCCESS && !missing.empty() && open(missing, made);   // made before the watch was set
            if (made) RegCloseKey(made);
            if (r == ERROR_SUCCESS && !late) break;
            RegCloseKey(key);
            key = nullptr;
            if (!late && r != ERROR_KEY_DELETED) return;
            at = Root(); missing.clear();
        }
        there = missing.empty();
        RegisterWaitForSingleObject(&wait, changed, [](void*, BOOLEAN) { PostMessageW(g_wnd, kStoreChanged, 0, 0); }, nullptr, INFINITE, WT_EXECUTEONLYONCE);
    }
    StoreWatch(const StoreWatch&) = delete; StoreWatch& operator=(const StoreWatch&) = delete;
    ~StoreWatch()   // the wait first: closing the key signals the event, and must not look like a change
    {
        if (wait) UnregisterWaitEx(wait, INVALID_HANDLE_VALUE);
        if (key) RegCloseKey(key);
        if (changed) CloseHandle(changed);
    }
};
std::optional<StoreWatch> g_store;

// The title bar and the icon's menu in the look Windows is set to for apps, as the page (prefers-color-scheme: the web view reads the same
// setting). uxtheme's ordinal 135 (no name, Windows 10 1809 and later): menus of this program may be dark; which one it is follows Windows
void Look()
{
    const BOOL dark = !pm::os::AppsAreLight();
    if (g_wnd) DwmSetWindowAttribute(g_wnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
}
void MenusFollow()
{
    constexpr int kAllowDark = 1; constexpr WORD kSetPreferredAppMode = 135;
    if (const HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        if (const auto set = reinterpret_cast<int(WINAPI*)(int)>(GetProcAddress(ux, MAKEINTRESOURCEA(kSetPreferredAppMode)))) set(kAllowDark);
}

void Resize() { RECT r; if (g_view && GetClientRect(g_wnd, &r)) MoveWindow(g_view, 0, 0, r.right, r.bottom, TRUE); }

void Listen() { RegisterWaitForSingleObject(&g_wait, g_one, [](void*, BOOLEAN) { PostMessageW(g_host, kAsked, 0, 0); }, nullptr, INFINITE, WT_EXECUTEDEFAULT); }
HICON Logo(int metric)
{
    const int px = GetSystemMetrics(metric);
    return CreateIconFromResourceEx(reinterpret_cast<BYTE*>(const_cast<char*>(kLogo.data())), DWORD(kLogo.size()), TRUE, 0x00030000, px, px, LR_DEFAULTCOLOR);
}
bool AddIcon()   // the names table's GUID is the icon's identity (the user's choice to show it stays with it); it is tied to the program's path, so a copy elsewhere goes without
{
    for (const UINT guid : { UINT(NIF_GUID), 0u }) {
        g_icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP | guid;
        if (Shell_NotifyIconW(NIM_ADD, &g_icon)) { Shell_NotifyIconW(NIM_SETVERSION, &g_icon); return true; }
    }
    return false;
}
void PopUp(int x, int y)
{
    const std::vector<TrayItem> rows = g_menu();
    HMENU menu = CreatePopupMenu(), sub = nullptr;
    const std::string* in = nullptr;
    for (size_t i = 0; i < rows.size(); ++i) {
        const TrayItem& r = rows[i];
        if (!r.menu.empty() && (!in || *in != r.menu)) AppendMenuW(menu, MF_POPUP, UINT_PTR(sub = CreatePopupMenu()), stored::Wide(r.menu).c_str());
        in = &r.menu;
        AppendMenuW(r.menu.empty() ? menu : sub, MF_STRING | (r.mark > 0 ? MF_CHECKED : 0), i + 1, stored::Wide(r.text).c_str());
    }
    SetForegroundWindow(g_host);   // else a click beside the menu leaves it open
    const UINT at = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, x, y, 0, g_host, nullptr);
    DestroyMenu(menu);   // with its sub-menus
    if (at) g_pick(rows[at - 1]);
}
LRESULT CALLBACK HostProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == g_taskbar && g_pick) { AddIcon(); return 0; }
    switch (m) {
    case kAsked: if (g_start) g_start(); return 0;
    case kPosted: { const std::unique_ptr<std::function<void()>> f(reinterpret_cast<std::function<void()>*>(lp)); (*f)(); return 0; }
    case WM_CLOSE: if (g_pick) g_pick(g_menu().back()); return 0;   // a program asked to end (an update, the task manager): the menu's last row
    case kIcon:
        if (LOWORD(lp) == WM_CONTEXTMENU) PopUp(GET_X_LPARAM(wp), GET_Y_LPARAM(wp));
        else if (LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT) g_pick(g_menu().front());
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_SIZE: Resize(); return 0;
    case WM_DPICHANGED: {
        const RECT& r = *reinterpret_cast<const RECT*>(lp);
        SetWindowPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETFOCUS: if (g_view) SetFocus(g_view); return 0;
    case kStoreChanged: {
        if (!g_store) return 0;
        const bool was = g_store->there;
        g_store.emplace();
        if ((was || g_store->there) && g_again) g_again();   // else another key came or went beside the missing one
        return 0;
    }
    case WM_SETTINGCHANGE: if (lp && !wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet")) Look(); break;
    case WM_DISPLAYCHANGE: PostMessageW(w, kReadAgain, 0, 0); return 0;   // posted: no call into the web view from inside a sent message
    case kReadAgain: if (g_again) g_again(); return 0;
    case WM_CLOSE:
        ShowWindow(w, SW_HIDE);
        if (g_closed) g_closed(); else PostQuitMessage(0);   // else: its web view is still being made
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
}  // namespace

bool Claim(bool ask)
{
    g_one = CreateEventW(nullptr, FALSE, FALSE, ScopedName(names::kAppMutexWin).c_str());
    if (GetLastError() != ERROR_ALREADY_EXISTS) return true;
    if (ask) {
        AllowSetForegroundWindow(ASFW_ANY);   // this start was the user's click: the running window may take the front
        SetEvent(g_one);
    }
    CloseHandle(g_one);
    return false;
}
void OnStart(std::function<void()> f)
{
    g_start = std::move(f);
    WNDCLASSW c{};
    c.lpfnWndProc = HostProc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = names::kTrayGuidWin;
    RegisterClassW(&c);
    g_host = CreateWindowExW(0, c.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, c.hInstance, nullptr);   // no message-only one: those never hear of a new taskbar
    if (!g_host) throw std::runtime_error("no window");
    Listen();
}
bool Release()
{
    MSG m;
    if (g_wait) UnregisterWaitEx(g_wait, INVALID_HANDLE_VALUE);   // its last call has posted by now
    g_wait = nullptr;
    if (PeekMessageW(&m, g_host, kAsked, kAsked, PM_REMOVE) || WaitForSingleObject(g_one, 0) == WAIT_OBJECT_0) { Listen(); return true; }
    CloseHandle(g_one);
    g_one = nullptr;
    return false;
}

void* MakeWindow()
{
    const DWORD n = pm_env_expand_w(names::kAppDataWin, g_data, MAX_PATH);
    if (!n || n > MAX_PATH) throw std::runtime_error("no folder for the app's data");
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) throw std::runtime_error("COM did not start");
    WNDCLASSW c{};
    c.lpfnWndProc = Proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = names::kTrayTip;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW); c.hIcon = Logo(SM_CXICON);
    RegisterClassW(&c);
    const UINT dpi = GetDpiForSystem();
    g_wnd = CreateWindowExW(0, names::kTrayTip, names::kTrayTip, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                            MulDiv(kWidth, dpi, USER_DEFAULT_SCREEN_DPI), MulDiv(kHeight, dpi, USER_DEFAULT_SCREEN_DPI), nullptr, nullptr, c.hInstance, nullptr);
    if (!g_wnd) throw std::runtime_error("no window");
    Look();
    return g_wnd;
}

void Fill(void* view) { g_view = static_cast<HWND>(view); Resize(); }
void Show()
{
    if (Hidden()) return;
    ShowWindow(g_wnd, IsIconic(g_wnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_wnd);
    SetFocus(g_view);
}
void Loop() { for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;) { TranslateMessage(&m); DispatchMessageW(&m); } }
void EndLoop() { if (g_closed) g_closed(); else PostQuitMessage(0); }
void Post(std::function<void()> f) { auto* p = new std::function<void()>(std::move(f)); if (!PostMessageW(g_host, kPosted, 0, LPARAM(p))) delete p; }
bool TrayOn(std::function<std::vector<TrayItem>()> menu, std::function<void(const TrayItem&)> pick)
{
    g_menu = std::move(menu); g_pick = std::move(pick);
    MenusFollow();
    g_taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    g_icon.cbSize = sizeof g_icon; g_icon.hWnd = g_host; g_icon.uID = kIconId; g_icon.uCallbackMessage = kIcon; g_icon.hIcon = Logo(SM_CXSMICON); g_icon.uVersion = NOTIFYICON_VERSION_4;
    wcscpy_s(g_icon.szTip, names::kTrayTip);
    CLSIDFromString(names::kTrayGuidWin, &g_icon.guidItem);
    if (!AddIcon()) g_pick = {};
    return bool(g_pick);
}
void TrayOff() { if (g_pick) Shell_NotifyIconW(NIM_DELETE, &g_icon); g_pick = {}; }
void OnReadAgain(std::function<void()> f) { g_again = std::move(f); if (g_again) g_store.emplace(); else g_store.reset(); }
void OnClosed(std::function<void()> f) { g_closed = std::move(f); }
void Close() { g_view = nullptr; DestroyWindow(g_wnd); g_wnd = nullptr; }
void Fail(const std::string& why)
{
    if (!Hidden()) MessageBoxW(g_wnd, (L"The window could not open: " + std::wstring(why.begin(), why.end())).c_str(), names::kTrayTip, MB_ICONERROR);
}

} } }  // namespace pm::app::os

// What the web view library calls in place of CreateCoreWebView2EnvironmentWithOptions (renamed for main.cpp in CMakeLists.txt): the
// library has no way to take a folder and asks for a roaming one; the app's own goes in here. Not through the environment, which
// the browser part ignores in a program started as administrator.
STDAPI AppWebEnvironment(PCWSTR browser, PCWSTR, ICoreWebView2EnvironmentOptions* options, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* done)
{
    return CreateCoreWebView2EnvironmentWithOptions(browser, pm::app::os::g_data, options, done);
}
