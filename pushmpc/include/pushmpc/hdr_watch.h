// HDR tier display watcher (round R2): notices display changes while a player is open and logs, per active display,
// the old -> new tier record (EDID hash + parsed tiers) and the route decision for it. Logging only: it never changes a
// display, a driver setting or the registry, and it acts on nothing.
//   Pure part (portable, unit-tested in filter/tools/hdr_watch_test.cpp): the 1.5 s debounce with injected time, the
//   per-display record and the change line.
//   Windows part: the EDID of each ACTIVE display (DisplayConfig target -> its monitor interface -> the present device
//   node -> that node's hardware key, read-only). The registry keeps EDIDs of monitors that are not connected any more,
//   so a bare registry entry is never read; a node that is not present fails the locate step and gives no EDID.
//   DisplayWatcher: one thread with a never-shown hidden top-level window (WM_DISPLAYCHANGE is broadcast only to
//   top-level windows; message-only windows get none) plus a monitor-interface arrival/removal notification; NotePoll()
//   lets the host's own ~1 s display poll feed changes it sees (HDR on/off, window moved) into the same debounce.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "hdr_tier.h"

namespace pm::hdr {

// ---- pure part ---------------------------------------------------------------------------------------------------
enum class WatchEvent : unsigned { MonitorArrival = 1, MonitorRemoval = 2, DisplayChange = 4, PollChange = 8 };
inline constexpr int64_t kDebounceMs = 1500;   // an EDID swap fires several events and blanks the display ~1-2 s

// One decision 1.5 s after the last event of a burst. Time is injected (ms, monotonic).
struct Debounce {
    int64_t lastMs = -1;
    unsigned mask = 0;      // the event kinds of the pending burst
    int events = 0;         // events in the pending burst
    void Event(WatchEvent e, int64_t nowMs) { lastMs = nowMs; mask |= unsigned(e); ++events; }
    bool Pending() const { return lastMs >= 0; }
    // true once when the burst has been quiet for kDebounceMs; then the burst is cleared (mask/events stay readable
    // through the out-parameters)
    bool Due(int64_t nowMs, unsigned* firedMask = nullptr, int* firedEvents = nullptr)
    {
        if (lastMs < 0 || nowMs - lastMs < kDebounceMs) return false;
        if (firedMask) *firedMask = mask;
        if (firedEvents) *firedEvents = events;
        lastMs = -1; mask = 0; events = 0;
        return true;
    }
    // ms until Due can fire (for the wait timeout); -1 = nothing pending
    int64_t WaitMs(int64_t nowMs) const { return lastMs < 0 ? -1 : (std::max)(int64_t(0), lastMs + kDebounceMs - nowMs); }
};

inline std::string EventMaskText(unsigned m)
{
    std::string s;
    auto add = [&](unsigned bit, const char* t) { if (m & bit) { if (!s.empty()) s += '+'; s += t; } };
    add(unsigned(WatchEvent::MonitorArrival), "arrival"); add(unsigned(WatchEvent::MonitorRemoval), "removal");
    add(unsigned(WatchEvent::DisplayChange), "display-change"); add(unsigned(WatchEvent::PollChange), "poll");
    return s.empty() ? "none" : s;
}

// Per active display (keyed on the DisplayConfig target: clone mode has several targets per source)
struct TierRecord {
    std::string key;          // adapter LUID + target id
    std::string instance;     // the present monitor device instance the EDID came from ("" = none)
    bool edidRead = false;
    EdidCaps edid;
    bool windowsHdr = false;
    bool operator==(const TierRecord& o) const
    {
        return key == o.key && instance == o.instance && edidRead == o.edidRead && edid.hash == o.edid.hash && windowsHdr == o.windowsHdr;
    }
};

inline const char* ReasonText(Reason r)
{
    switch (r) {
    case Reason::HdrOff: return "HDR off";
    case Reason::Hdr10OnlySetting: return "HDR10-only setting";
    case Reason::NonWindows: return "not Windows";
    case Reason::NotNvidia: return "not NVIDIA";
    case Reason::DisplayPort: return "DisplayPort";
    case Reason::GamingEngaged: return "HDR10+ Gaming";
    case Reason::GamingNotGated: return "Gaming not gated yet";
    case Reason::GamingSettingOff: return "Gaming setting off";
    case Reason::GamingRefused: return "Gaming refused";
    case Reason::CapsDisagree: return "caps disagree";
    case Reason::NoGamingCaps: return "no Gaming caps";
    case Reason::NoHdr10PlusDisplay: return "no HDR10+ display";
    case Reason::NotHdrTitle: return "not an HDR title";
    }
    return "?";
}
inline const char* WireText(Wire w) { return w == Wire::SdrToneMap ? "SDR tone map" : w == Wire::Hdr10Static ? "HDR10 static" : "HDR10+ Gaming"; }

inline std::string TiersText(const TierRecord& r)
{
    if (!r.edidRead) return "no EDID";
    const EdidCaps& c = r.edid;
    char b[256];
    std::snprintf(b, sizeof(b), "hash %016llx%s pq%d hlg%d max %.0f | hdr10+ %d | dv %d (%.0f nits) | allm %d",
        (unsigned long long)c.hash, c.valid ? "" : " INVALID", c.eotfPq, c.eotfHlg, c.maxNits, c.hdr10plus, c.dolbyVision, c.dvTargetMaxNits, c.allm);
    return b;
}

// What changed between two snapshots of the active displays (matched on key). Empty when nothing changed.
// state(r) builds the DisplayState for Decide (the host supplies caps/connector; logging only here).
template <class StateOf>
std::vector<std::string> ChangeLines(const std::vector<TierRecord>& before, const std::vector<TierRecord>& now,
                                     TitleTier title, const Policy& policy, StateOf state)
{
    std::vector<std::string> out;
    auto find = [](const std::vector<TierRecord>& v, const std::string& k) -> const TierRecord* {
        for (const auto& r : v) if (r.key == k) return &r;
        return nullptr;
    };
    for (const auto& n : now) {
        const TierRecord* o = find(before, n.key);
        if (o && *o == n) continue;
        const Route rt = Decide(title, state(n), policy);
        std::string what = !o ? "new display" : o->instance != n.instance ? "device changed" : o->edid.hash != n.edid.hash || o->edidRead != n.edidRead ? "EDID changed" : "HDR " + std::string(n.windowsHdr ? "on" : "off");
        out.push_back("display " + n.key + ": " + what + ": " + (o ? TiersText(*o) + (o->windowsHdr ? " hdr" : " sdr") : std::string("-")) + " -> "
            + TiersText(n) + (n.windowsHdr ? " hdr" : " sdr") + " | route " + WireText(rt.wire) + " (" + ReasonText(rt.reason) + ")");
    }
    for (const auto& o : before)
        if (!find(now, o.key)) out.push_back("display " + o.key + ": gone: " + TiersText(o) + " -> -");
    return out;
}

}  // namespace pm::hdr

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
};

namespace detail {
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
    ~DisplayWatcher() { Stop(); }
    bool Start(Log log, StateOf state, TitleTier title = TitleTier::Hdr10, Policy policy = {})
    {
        if (m_thread.joinable()) return true;
        m_log = std::move(log); m_state = std::move(state); m_title = title; m_policy = policy;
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
        for (auto& a : ReadActiveDisplays()) now.push_back(a.record);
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
        HINSTANCE inst = GetModuleHandleW(nullptr);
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
    Log m_log; StateOf m_state; TitleTier m_title = TitleTier::Hdr10; Policy m_policy;
public:
    bool CmRegistered() const { return m_cmRegistered; }
};

}  // namespace pm::hdr
#endif
