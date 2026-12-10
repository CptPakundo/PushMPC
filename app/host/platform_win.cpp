// Windows part of the host (platform.h). One named event is both the single-instance mark and the "come forward" signal.
#include <windows.h>
#include <objbase.h>
#include <WebView2.h>
#include <optional>
#include <stdexcept>
#include "platform.h"
#include "../../pushmpc/include/pushmpc/pm_root.h"

namespace pm { namespace app { namespace os {
namespace {
constexpr UINT kComeForward = WM_APP, kStoreChanged = WM_APP + 1, kReadAgain = WM_APP + 2;
constexpr int kWidth = 960, kHeight = 720;   // at 100 % scaling
HANDLE g_one = nullptr, g_wait = nullptr;
HWND g_wnd = nullptr, g_view = nullptr;
std::function<void()> g_again;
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
        if (g_again) g_again();
        return 0;
    case kStoreChanged: {
        if (!g_store) return 0;
        const bool was = g_store->there;
        g_store.emplace();
        if ((was || g_store->there) && g_again) g_again();   // else another key came or went beside the missing one
        return 0;
    }
    case WM_DISPLAYCHANGE: PostMessageW(w, kReadAgain, 0, 0); return 0;   // posted: no call into the web view from inside a sent message
    case kReadAgain: if (g_again) g_again(); return 0;
    case WM_DESTROY:   // free the mark first: a start from now on opens its own window
        if (g_wait) UnregisterWaitEx(g_wait, INVALID_HANDLE_VALUE);
        CloseHandle(g_one);
        g_store.reset();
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
    const DWORD n = ExpandEnvironmentStringsW(names::kAppDataWin, g_data, MAX_PATH);
    if (!n || n > MAX_PATH) throw std::runtime_error("no folder for the app's data");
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
void OnReadAgain(std::function<void()> f) { g_again = std::move(f); if (g_again) g_store.emplace(); else g_store.reset(); }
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
