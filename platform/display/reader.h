// The one reader of the player's display on Windows. QueryDisplay asks once, on the caller's thread (an open, a tool). DisplayReader keeps asking
// on its own thread while the filter is open and publishes the answer: whoever decides something reads that answer and never waits for the
// driver, whose VRR question can take seconds under GPU load. When it asks: logic/display/ask.h.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include "../../logic/display/ask.h"
#include "dxgi_output.h"
#include "vrr_query.h"

namespace pm {

// Windows' own facts of the screen the window is on (no window: the primary screen). No driver call. mon null = Windows names no screen.
struct ScreenLook { Display d; HMONITOR mon = nullptr; MONITORINFOEXW mi = {}; };
inline ScreenLook LookAtScreen(HWND wnd)
{
    ScreenLook l; Display& d = l.d;
    l.mon = wnd ? MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    l.mi.cbSize = sizeof(l.mi);
    if (!GetMonitorInfoW(l.mon, &l.mi)) { l.mon = nullptr; return l; }
    DEVMODEW dm = {}; dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(l.mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
        d.width = dm.dmPelsWidth; d.height = dm.dmPelsHeight;
        if (dm.dmDisplayFrequency > 1) { d.refreshHz = dm.dmDisplayFrequency; d.refreshRead = true; }
    }
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS && np) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) == ERROR_SUCCESS) {
            for (UINT32 i = 0; i < np; ++i) {
                const auto& p = paths[i];
                DISPLAYCONFIG_SOURCE_DEVICE_NAME sn = {};
                sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; sn.header.size = sizeof(sn);
                sn.header.adapterId = p.sourceInfo.adapterId; sn.header.id = p.sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&sn.header) != ERROR_SUCCESS || wcscmp(sn.viewGdiDeviceName, l.mi.szDevice) != 0) continue;
                if (p.targetInfo.refreshRate.Denominator) { d.refreshHz = double(p.targetInfo.refreshRate.Numerator) / p.targetInfo.refreshRate.Denominator; d.refreshRead = true; }
                DISPLAYCONFIG_TARGET_DEVICE_NAME tn = {};
                tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME; tn.header.size = sizeof(tn);
                tn.header.adapterId = p.targetInfo.adapterId; tn.header.id = p.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS && tn.monitorFriendlyDeviceName[0]) d.name = tn.monitorFriendlyDeviceName;
                DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac = {};
                ac.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO; ac.header.size = sizeof(ac);
                ac.header.adapterId = p.targetInfo.adapterId; ac.header.id = p.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&ac.header) == ERROR_SUCCESS) { d.hdr = ac.advancedColorEnabled && !ac.wideColorEnforced; d.bitsPerColor = int(ac.bitsPerColorChannel); d.hdrRead = true; }
                break;
            }
        }
    }
    d.fullscreen = WindowFullscreen(wnd, l.mi);
    SYSTEM_POWER_STATUS ps{}; d.battery = GetSystemPowerStatus(&ps) && ps.ACLineStatus == 0;
    return l;
}
// The driver's half: variable refresh. vrrMode: the user's override (Auto = detect); nvidia: the GPU is NVIDIA (VRR detection through NVAPI)
inline void AskVrr(Display& d, HWND wnd, const MONITORINFOEXW& mi, VrrMode vrrMode, bool nvidia)
{
    if (vrrMode == VrrMode::On) { d.vrr = true; d.vrrKnown = true; d.vrrHow = L"assumed (your setting)"; }
    else if (vrrMode == VrrMode::Off) { d.vrr = false; d.vrrKnown = true; d.vrrHow = L"fixed refresh assumed (your setting)"; }
    else {
        const vrr::WinProbeFacts f = ProbeVrr(wnd, mi, nvidia); const vrr::VrrView v = vrr::DecideWin(f, WindowFullscreen(wnd, mi));
        d.vrr = v.active == vrr::Tri::Yes; d.vrrKnown = f.driver != vrr::Backend::Unset; d.vrrHow = v.how; d.vrrCapable = vrr::WinCapable(f); d.vrrReach = vrr::WinReach(f);
    }
}
inline Display QueryDisplay(HWND wnd, VrrMode vrrMode = VrrMode::Auto, bool nvidia = true)
{
    ScreenLook l = LookAtScreen(wnd);
    if (l.mon) AskVrr(l.d, wnd, l.mi, vrrMode, nvidia);
    return l.d;
}

// the questions a DisplayReader asks (the contract check gives its own)
struct DisplayIo {
    std::function<ScreenLook(HWND)> look = LookAtScreen;
    std::function<void(Display&, HWND, const MONITORINFOEXW&, VrrMode, bool)> driver = AskVrr;
    std::function<display::OutputLuminance(HMONITOR)> light = [](HMONITOR m) { return display::ReadOutputLuminance(m); };
};
class DisplayReader {
public:
    struct Want { HWND wnd = nullptr; VrrMode vrr = VrrMode::Auto; bool nvidia = true; };
    struct Answer { Display d; display::OutputLuminance light; HWND wnd = nullptr; display::Asked asked; };   // never changed once published
    using AnswerPtr = std::shared_ptr<const Answer>;
    // spawn: starts a detached thread that keeps this DLL loaded. Nobody joins it: a driver call that hangs holds only its own thread and its state
    using Spawn = std::function<void(std::function<void()>)>;
    explicit DisplayReader(Spawn spawn, DisplayIo io = {}) : m_spawn(std::move(spawn)), m_io(std::move(io)) {}
    ~DisplayReader() { Stop(); }

    void Start(const Want& w)   // the first question is asked at once; already running: only the question changes
    {
        if (m_st.load()) { Ask(w); return; }
        auto st = std::make_shared<State>(); st->io = m_io; st->want = w;
        m_st = st;
        m_spawn([st] { Run(*st); });
    }
    // Returns at once. The thread ends after the question it is in; that late answer is dropped. The next Start has its own state.
    void Stop() { if (const auto st = m_st.exchange(nullptr)) { std::lock_guard<std::mutex> lk(st->m); st->stop = true; st->cv.notify_all(); } }
    // Ends every wait in Now() (the player stops): a stop never waits for the driver. The reader goes on.
    void Cancel() { if (const auto st = m_st.load()) { std::lock_guard<std::mutex> lk(st->m); ++st->cancels; st->cv.notify_all(); } }

    void Ask(const Want& w) { if (const auto st = m_st.load()) { std::lock_guard<std::mutex> lk(st->m); Set(*st, w); } }   // never waits
    AnswerPtr Latest() const { const auto st = m_st.load(); if (!st) return {}; std::lock_guard<std::mutex> lk(st->m); return st->last; }   // never waits; null = no answer yet
    uint32_t Changes() const { const auto st = m_st.load(); return st ? st->changes.load() : 0; }   // moves with every answer that differs from the one before
    // For a plan that must start right (the open): the latest answer when it still describes this window and screen, else the next one that does.
    // Not started, stopped or cancelled: what Windows says by itself (fixed refresh, as when no driver answers). Never null.
    AnswerPtr Now(const Want& w)
    {
        const auto st = m_st.load();
        std::optional<uint32_t> cancels;
        for (;;) {
            const ScreenLook l = m_io.look(w.wnd);
            const auto plain = [&] { return std::make_shared<const Answer>(Answer{ l.d, {}, w.wnd, {} }); };
            if (!st) return plain();
            std::unique_lock<std::mutex> lk(st->m);
            if (!cancels) cancels = st->cancels;
            if (st->stop || st->cancels != *cancels) return plain();
            Set(*st, w);
            if (st->last && display::Current(display::WakeOf(st->last->asked, About(w, l), l.d, NowMs()))) return st->last;
            st->again = true; st->cv.notify_all();
            st->cv.wait(lk, [&, n = st->answers] { return st->stop || st->cancels != *cancels || st->answers != n; });
        }
    }
    static int64_t NowMs() { return int64_t(GetTickCount64()); }

private:
    struct State {
        DisplayIo io;
        std::mutex m; std::condition_variable cv;   // the members below; held only to copy them
        Want want; AnswerPtr last;
        uint32_t answers = 0, cancels = 0; bool stop = false, again = false;   // again: look now, not at the next look
        std::atomic<uint32_t> changes{ 0 };
    };
    static display::Question About(const Want& w, const ScreenLook& l) { return { uint64_t(uintptr_t(w.wnd)), uint64_t(uintptr_t(l.mon)), w.vrr, w.nvidia }; }
    static void Set(State& s, const Want& w)
    {
        if (w.wnd == s.want.wnd && w.vrr == s.want.vrr && w.nvidia == s.want.nvidia) return;
        s.want = w; s.again = true; s.cv.notify_all();
    }
    static void Run(State& s)
    {
        display::OutputLuminance light; int64_t lightMs = 0;
        std::unique_lock<std::mutex> lk(s.m);
        while (!s.stop) {
            s.again = false;
            const Want w = s.want;
            const display::Asked before = s.last ? s.last->asked : display::Asked{};
            lk.unlock();
            const ScreenLook l = s.io.look(w.wnd);
            auto a = std::make_shared<Answer>(Answer{ l.d, {}, w.wnd, { NowMs(), About(w, l), l.d } });
            const display::Wake why = display::WakeOf(before, a->asked.q, l.d, a->asked.atMs);
            if (why != display::Wake::None) {
                if (l.mon) s.io.driver(a->d, w.wnd, l.mi, w.vrr, w.nvidia);
                if (why != display::Wake::Timer || a->asked.atMs - lightMs >= display::kLightEveryMs) { light = s.io.light(l.mon); lightMs = a->asked.atMs; }
                a->light = light;
            }
            lk.lock();
            if (why != display::Wake::None && !s.stop) {
                if (!s.last || !(a->d == s.last->d)) ++s.changes;
                s.last = std::move(a); ++s.answers; s.cv.notify_all();
            }
            s.cv.wait_for(lk, std::chrono::milliseconds(display::kLookEveryMs), [&] { return s.stop || s.again; });
        }
    }
    const Spawn m_spawn; const DisplayIo m_io;
    std::atomic<std::shared_ptr<State>> m_st;   // null = not running
};

// moved from routes/dshow/src/PushMpcAuto.h (plan row e06): the host player and its window, whose display the reader asks for
// Round 2 (MPC-BE): the player hosting this filter, from the process's exe name.
enum class Host { MpcHc, MpcBe, PotPlayer, Other };
inline Host HostFromExe(const std::wstring& exe)
{
    std::wstring n = exe;
    if (const size_t s = n.find_last_of(L"\\/"); s != std::wstring::npos) n.erase(0, s + 1);
    for (auto& ch : n) ch = wchar_t(towlower(ch));
    if (n.rfind(L"mpc-hc", 0) == 0) return Host::MpcHc;
    if (n.rfind(L"mpc-be", 0) == 0) return Host::MpcBe;
    if (n.rfind(L"potplayer", 0) == 0) return Host::PotPlayer;
    return Host::Other;
}
inline Host HostPlayer()
{
    static const Host h = [] { wchar_t p[MAX_PATH] = {}; GetModuleFileNameW(nullptr, p, MAX_PATH); return HostFromExe(p); }();
    return h;
}
inline const wchar_t* HostName(Host h)
{
    switch (h) { case Host::MpcHc: return L"MPC-HC"; case Host::MpcBe: return L"MPC-BE"; case Host::PotPlayer: return L"PotPlayer"; default: return L"the player"; }
}
inline const wchar_t* HostName() { return HostName(HostPlayer()); }
// the main window class: MPC-HC MediaPlayerClassicW, MPC-BE "MPC-BE" (mpc_defines.h MPC_WND_CLASS_NAMEW),
// PotPlayer x64 PotPlayer64 (unverified); another host: none (the display is then the primary monitor)
inline const wchar_t* HostWindowClass(Host h)
{
    switch (h) { case Host::MpcHc: return L"MediaPlayerClassicW"; case Host::MpcBe: return L"MPC-BE"; case Host::PotPlayer: return L"PotPlayer64"; default: return nullptr; }
}
// WM_COMMAND ID_FILE_REOPEN: 976 in MPC-HC and MPC-BE (resource.h of both); PotPlayer has no known reopen command
inline bool HostCanReopen(Host h) { return h == Host::MpcHc || h == Host::MpcBe; }

// ------------------------------------------------------------------------------------------------ the window's display
inline HWND PlayerWindow()
{
    const wchar_t* want = HostWindowClass(HostPlayer());
    if (!want) return nullptr;
    struct Ctx { HWND found; DWORD pid; const wchar_t* cls; } ctx = { nullptr, GetCurrentProcessId(), want };
    EnumWindows([](HWND h, LPARAM l) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(l);
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        wchar_t cls[64] = {};
        if (pid == c->pid && GetClassNameW(h, cls, 64) && wcscmp(cls, c->cls) == 0) { c->found = h; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

}  // namespace pm
