// HDR tier display watcher, Windows part: the active displays' EDIDs and DisplayWatcher (the pure part, its record
// and change lines: logic/hdr/watch.h).
#pragma once
#include "../../logic/hdr/watch.h"
#include "../../logic/display/identity.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")

namespace pm::hdr {

struct ActiveDisplay {
    TierRecord record;
    std::vector<uint8_t> edid;     // raw bytes (never logged; local dumps only)
    std::string how;               // read path / failure step
    LUID adapter = {};             // target adapter + source id: the mscms colour association key (hdr_profile.h)
    uint32_t sourceId = 0;
    display::DisplayFacts facts;   // the display model's input (logic/display/identity.h): what this one walk read
};

namespace detail {
inline display::Transport TransportOf(DISPLAYCONFIG_VIDEO_OUTPUT_TECHNOLOGY t)
{
    using T = display::Transport;
    switch (t) {
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL: case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED: case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS: return T::Internal;
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI: return T::Hdmi;
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL: return T::Dp;
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_MIRACAST: return T::Wireless;
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED: return T::IndirectWired;
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL: return T::IndirectVirtual;
    default: return T::Unknown;    // with a valid EDID still a physical screen (Classify)
    }
}
inline std::string Narrow(const wchar_t* w)
{
    std::string s; for (; w && *w; ++w) s += (*w < 128) ? char(*w) : '?';
    return s;
}
// The EDID of a monitor interface path, only if its device node is present. Read-only throughout.
inline bool ReadPresentEdid(const wchar_t* interfacePath, std::vector<uint8_t>& edid, std::string& instance, std::string& how)
{
    static const DEVPROPKEY kInstanceId = { { 0x78c34fc8, 0x104a, 0x4aca, { 0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57 } }, 256 };
    wchar_t id[MAX_DEVICE_ID_LEN + 1] = {};
    DEVPROPTYPE type = 0; ULONG size = sizeof(id);
    if (CM_Get_Device_Interface_PropertyW(interfacePath, &kInstanceId, &type, reinterpret_cast<PBYTE>(id), &size, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING) { how = "no instance id"; return false; }
    instance = Narrow(id);
    DEVINST dev = 0;
    if (CM_Locate_DevNodeW(&dev, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) { how = "node not present"; return false; }
    HKEY key = nullptr;
    if (CM_Open_DevNode_Key(dev, KEY_READ, 0, RegDisposition_OpenExisting, &key, CM_REGISTRY_HARDWARE) != CR_SUCCESS || !key) { how = "no hardware key"; return false; }
    DWORD bytes = 0, vt = 0;
    LONG rc = RegQueryValueExW(key, L"EDID", nullptr, &vt, nullptr, &bytes);
    if (rc == ERROR_SUCCESS && vt == REG_BINARY && bytes >= 128 && bytes <= 4096) {
        edid.resize(bytes);
        rc = RegQueryValueExW(key, L"EDID", nullptr, &vt, edid.data(), &bytes);
        edid.resize(rc == ERROR_SUCCESS ? bytes : 0);
    } else rc = ERROR_INVALID_DATA;
    RegCloseKey(key);
    how = rc == ERROR_SUCCESS ? "present node" : "no EDID value";
    return rc == ERROR_SUCCESS;
}
}  // namespace detail

// Every active DisplayConfig target with its EDID (from the present device node only) and Windows HDR state
inline std::vector<ActiveDisplay> ReadActiveDisplays()
{
    std::vector<ActiveDisplay> out;
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np) return out;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return out;
    for (UINT32 i = 0; i < np; ++i) {
        const auto& t = paths[i].targetInfo;
        ActiveDisplay a;
        char k[64]; std::snprintf(k, sizeof(k), "%08lx%08lx:%u", (unsigned long)t.adapterId.HighPart, (unsigned long)t.adapterId.LowPart, t.id);
        a.record.key = k;
        a.adapter = t.adapterId; a.sourceId = paths[i].sourceInfo.id;
        bool clone = false;
        for (UINT32 j = 0; j < np; ++j)
            clone |= j != i && paths[j].sourceInfo.id == a.sourceId && paths[j].sourceInfo.adapterId.LowPart == paths[i].sourceInfo.adapterId.LowPart
                && paths[j].sourceInfo.adapterId.HighPart == paths[i].sourceInfo.adapterId.HighPart;
        bool dup = false;
        for (const auto& o : out) dup |= o.record.key == a.record.key;
        if (dup) continue;
        DISPLAYCONFIG_TARGET_DEVICE_NAME tn = {};
        tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME; tn.header.size = sizeof(tn);
        tn.header.adapterId = t.adapterId; tn.header.id = t.id;
        if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS && tn.monitorDevicePath[0]) {
            if (detail::ReadPresentEdid(tn.monitorDevicePath, a.edid, a.record.instance, a.how)) {
                a.record.edidRead = true;
                a.record.edid = ParseEdid(a.edid.data(), a.edid.size());
            }
        } else a.how = "no monitor path";
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac = {};
        ac.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO; ac.header.size = sizeof(ac);
        ac.header.adapterId = t.adapterId; ac.header.id = t.id;
        if (DisplayConfigGetDeviceInfo(&ac.header) == ERROR_SUCCESS) a.record.windowsHdr = ac.advancedColorEnabled && !ac.wideColorEnforced;
        auto& f = a.facts;
        f.session = k; f.attachment = a.record.instance; f.edid = a.record.edid.id; f.edidValid = a.record.edid.valid; f.edidPeak = a.record.edid.maxNits;
        f.transport = detail::TransportOf(t.outputTechnology); f.remoteSession = GetSystemMetrics(SM_REMOTESESSION) != 0;
        if (clone) f.mirrorGroup = std::to_string(a.sourceId) + "@" + std::to_string(a.adapter.HighPart) + ":" + std::to_string(a.adapter.LowPart);
        if (const UINT32 m = paths[i].sourceInfo.modeInfoIdx; m < nm && modes[m].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            const auto& sm = modes[m].sourceMode;
            f.desktop = { sm.position.x, sm.position.y, int64_t(sm.position.x) + sm.width, int64_t(sm.position.y) + sm.height };
        }
        f.refresh = { t.refreshRate.Numerator, t.refreshRate.Denominator }; f.hdrOn = a.record.windowsHdr;
        out.push_back(std::move(a));
    }
    return out;
}

// Start() when a player opens, Stop() (or the destructor) when it closes: nothing runs without an open player.
// log gets the change lines (one per changed display) after each debounced decision; it runs on the watcher thread.
class DisplayWatcher {
public:
    using Log = std::function<void(const std::string&)>;
    using StateOf = std::function<DisplayState(const TierRecord&)>;
    // every read of the active screens: on player start, after a screen joined (one the last read did not have: plugged in,
    // or put back into the desktop), and after any other change; e.g. the HDR profile pin (hdr_pin_host.h)
    enum class Seen { Start, Joined, Changed };
    using OnScreens = std::function<void(Seen)>;
    ~DisplayWatcher() { Stop(); }
    bool Start(Log log, StateOf state, TitleTier title = TitleTier::Hdr10, Policy policy = {}, OnScreens onScreens = {})
    {
        if (m_thread.joinable()) return true;
        m_log = std::move(log); m_state = std::move(state); m_title = title; m_policy = policy; m_screens = std::move(onScreens);
        m_stop = false;
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        m_thread = std::thread([this, ready] { Run(ready); });
        WaitForSingleObject(ready, 5000);
        CloseHandle(ready);
        return m_wnd != nullptr;
    }
    void Stop()
    {
        if (!m_thread.joinable()) return;
        m_stop = true;
        if (HWND w = m_wnd.load()) PostMessageW(w, WM_NULL, 0, 0);
        m_thread.join();
    }
    // the host's own display poll saw a change (HDR on/off, window on another display, DXGI factory not current)
    void NotePoll() { if (HWND w = m_wnd.load()) PostMessageW(w, kMsgEvent, WPARAM(WatchEvent::PollChange), 0); }
    int Decisions() const { return m_decisions; }

private:
    static constexpr UINT kMsgEvent = WM_APP + 0x4d1;
    static int64_t NowMs() { return int64_t(GetTickCount64()); }
    static DWORD CALLBACK OnCm(HCMNOTIFICATION, PVOID ctx, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA, DWORD)
    {
        // pool thread: post and return (never unregister here)
        auto* self = static_cast<DisplayWatcher*>(ctx);
        if (HWND w = self->m_wnd.load()) {
            if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL) PostMessageW(w, kMsgEvent, WPARAM(WatchEvent::MonitorArrival), 0);
            else if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEREMOVAL) PostMessageW(w, kMsgEvent, WPARAM(WatchEvent::MonitorRemoval), 0);
        }
        return ERROR_SUCCESS;
    }
    static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp)
    {
        auto* self = reinterpret_cast<DisplayWatcher*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self && m == WM_DISPLAYCHANGE) { self->m_debounce.Event(WatchEvent::DisplayChange, NowMs()); return 0; }
        if (self && m == kMsgEvent) { self->m_debounce.Event(WatchEvent(wp), NowMs()); return 0; }
        return DefWindowProcW(h, m, wp, lp);
    }
    void Snapshot(const char* why, unsigned mask, int events)
    {
        std::vector<TierRecord> now;
        const auto active = ReadActiveDisplays();
        for (auto& a : active) now.push_back(a.record);
        bool joined = false;
        for (const auto& n : now) joined |= std::none_of(m_records.begin(), m_records.end(), [&](const TierRecord& o) { return o.key == n.key && o.instance == n.instance; });
        if (m_screens) m_screens(mask == 0 ? Seen::Start : joined ? Seen::Joined : Seen::Changed);   // mask 0 = start
        auto lines = ChangeLines(m_records, now, m_title, m_policy, m_state);
        ++m_decisions;
        if (m_log) {
            m_log(std::string("hdr watch: ") + why + " (" + EventMaskText(mask) + ", " + std::to_string(events) + " events): " + (lines.empty() ? "no change" : std::to_string(lines.size()) + " change(s)"));
            for (const auto& l : lines) m_log("  " + l);
        }
        m_records = std::move(now);
    }
    void Run(HANDLE ready)
    {
        HMODULE inst = nullptr;   // this module, not the player's exe: two of our DLLs in one player must not share a window class
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&WndProc), &inst);
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"PushMpcHdrWatch";
        RegisterClassExW(&wc);
        // top-level (WM_DISPLAYCHANGE is broadcast to top-level windows only), never shown: no WS_VISIBLE, no ShowWindow
        HWND w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
        if (w) SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        HCMNOTIFICATION note = nullptr;
        if (w) {
            CM_NOTIFY_FILTER f = {};
            f.cbSize = sizeof(f);
            f.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
            f.u.DeviceInterface.ClassGuid = { 0xe6f07b5f, 0xee97, 0x4a90, { 0xb0, 0x76, 0x33, 0xf5, 0x7b, 0xf4, 0xea, 0xa7 } };   // monitor interface class
            if (CM_Register_Notification(&f, this, &DisplayWatcher::OnCm, &note) != CR_SUCCESS) note = nullptr;
        }
        m_cmRegistered = note != nullptr;
        m_wnd = w;
        SetEvent(ready);
        if (!w) return;
        Snapshot("start", 0, 0);
        while (!m_stop) {
            const int64_t wait = m_debounce.WaitMs(NowMs());
            MsgWaitForMultipleObjects(0, nullptr, FALSE, wait < 0 ? 250 : DWORD((std::min)(wait, int64_t(250))), QS_ALLINPUT);
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            unsigned mask = 0; int events = 0;
            if (m_debounce.Due(NowMs(), &mask, &events)) Snapshot("decide", mask, events);
        }
        if (note) CM_Unregister_Notification(note);   // before the window goes, then the thread ends
        m_wnd = nullptr;
        SetWindowLongPtrW(w, GWLP_USERDATA, 0);
        DestroyWindow(w);
        UnregisterClassW(wc.lpszClassName, inst);
    }

    std::thread m_thread;
    std::atomic<HWND> m_wnd{ nullptr };
    std::atomic<bool> m_stop{ false };
    std::atomic<int> m_decisions{ 0 };
    bool m_cmRegistered = false;
    Debounce m_debounce;                 // watcher thread only
    std::vector<TierRecord> m_records;   // watcher thread only
    Log m_log; StateOf m_state; OnScreens m_screens; TitleTier m_title = TitleTier::Hdr10; Policy m_policy;
public:
    bool CmRegistered() const { return m_cmRegistered; }
};

}  // namespace pm::hdr
#endif
