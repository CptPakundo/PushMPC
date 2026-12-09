// Windows part of the host (platform.h). One named event is both the single-instance mark and the "come forward" signal.
#include <windows.h>
#include <objbase.h>
#include <stdexcept>
#include "platform.h"
#include "../../pushmpc/include/pushmpc/pm_root.h"

namespace pm { namespace app { namespace os {
namespace {
constexpr UINT kComeForward = WM_APP;
constexpr int kWidth = 960, kHeight = 720;   // at 100 % scaling
HANDLE g_one = nullptr, g_wait = nullptr;
HWND g_wnd = nullptr, g_view = nullptr;
std::function<void()> g_second;

bool Hidden() { return GetEnvironmentVariableW(names::kEnvNoWindow, nullptr, 0) != 0; }
void Resize() { RECT r; if (g_view && GetClientRect(g_wnd, &r)) MoveWindow(g_view, 0, 0, r.right, r.bottom, TRUE); }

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
    case kComeForward:
        if (!Hidden()) { if (IsIconic(w)) ShowWindow(w, SW_RESTORE); SetForegroundWindow(w); }
        if (g_second) g_second();
        return 0;
    case WM_DESTROY:   // free the mark first: a start from now on opens its own window
        if (g_wait) UnregisterWaitEx(g_wait, INVALID_HANDLE_VALUE);
        CloseHandle(g_one);
        g_one = g_wait = nullptr; g_view = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
}  // namespace

bool Claim()
{
    g_one = CreateEventW(nullptr, FALSE, FALSE, ScopedName(names::kAppMutexWin).c_str());
    if (GetLastError() != ERROR_ALREADY_EXISTS) return true;
    AllowSetForegroundWindow(ASFW_ANY);   // this start was the user's click: the running window may take the front
    SetEvent(g_one);
    CloseHandle(g_one);
    return false;
}

void* MakeWindow()
{
    // the browser part's folder: the app's data folder (the web view library would use a roaming folder of its own)
    wchar_t dir[MAX_PATH];
    const DWORD n = ExpandEnvironmentStringsW(names::kAppDataWin, dir, MAX_PATH);
    if (!n || n > MAX_PATH || !SetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER", dir)) throw std::runtime_error("no folder for the app's data");
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) throw std::runtime_error("COM did not start");
    WNDCLASSW c{};
    c.lpfnWndProc = Proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = names::kTrayTip;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW); c.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassW(&c);
    const UINT dpi = GetDpiForSystem();
    g_wnd = CreateWindowExW(0, names::kTrayTip, names::kTrayTip, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                            MulDiv(kWidth, dpi, USER_DEFAULT_SCREEN_DPI), MulDiv(kHeight, dpi, USER_DEFAULT_SCREEN_DPI), nullptr, nullptr, c.hInstance, nullptr);
    if (!g_wnd) throw std::runtime_error("no window");
    RegisterWaitForSingleObject(&g_wait, g_one, [](void*, BOOLEAN) { PostMessageW(g_wnd, kComeForward, 0, 0); }, nullptr, INFINITE, WT_EXECUTEDEFAULT);
    return g_wnd;
}

void Fill(void* view) { g_view = static_cast<HWND>(view); Resize(); }
void Show() { if (!Hidden()) { ShowWindow(g_wnd, SW_SHOWNORMAL); SetFocus(g_view); } }
void OnSecondStart(std::function<void()> f) { g_second = std::move(f); }
void Fail(const std::string& why)
{
    if (!Hidden()) MessageBoxW(g_wnd, (L"The window could not open: " + std::wstring(why.begin(), why.end())).c_str(), names::kTrayTip, MB_ICONERROR);
}

} } }  // namespace pm::app::os
