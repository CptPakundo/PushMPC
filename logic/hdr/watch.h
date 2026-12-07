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
#include "tier.h"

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
