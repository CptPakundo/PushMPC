// HDR calibration profile pin (HDRPIN design: one confirmed calibration profile per physical screen). Pure code: no
// Windows, no I/O. The hosts pass in the live screens (identity from ParseEdid, the OS's current HDR default, scope,
// clone flag), the user's confirmed pairings and the installed profiles' stored luminance (MHC2 parse below); the rule
// returns what to do with the OS default and which peak/min PushMPC's own tone mapping uses.
// Guards (HDRPIN-2 critic, all inputs here): never write before the user confirmed a pick for that screen; a newer
// calibration that is in no pairing is never reverted (ask keep/switch, numbers follow the OS meanwhile); a default
// changed back since our own write is not fought (ask, counted; a re-pair resets the record);
// write only on screen-appears / player-start (never mid-play),
// in the scope the OS reports (system scope = no write, never elevate), never in clone mode, never without the API;
// the raw restore record of a live instance is taken before the first write to it.
#pragma once
#include <cstdint>
#include <cstring>
#include "tier.h"
#include <string>
#include <vector>

namespace pm::hdr {

// ---- screen identity: an alias set per physical screen ------------------------------------------------------------
inline bool SameText(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = char(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = char(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}
// Same physical screen: maker + name + serial (string when both have one, else the binary serial). Port, adapter and
// device instance are never part of it; the product code only decides when a screen has no name at all.
inline bool SameScreen(const ScreenId& a, const ScreenId& b)
{
    if (a.maker.empty() || a.maker != b.maker || !SameText(a.name, b.name)) return false;
    const bool serialOk = !a.serialText.empty() && !b.serialText.empty() ? a.serialText == b.serialText : a.serial == b.serial;
    return serialOk && (!a.name.empty() || a.product == b.product);
}

// ---- inputs -------------------------------------------------------------------------------------------------------
struct ProfileLum {                // a profile's stored luminance (ParseProfileLum)
    bool mhc2 = false;             // Microsoft MHC2 tag present (HDR calibration profile)
    double peakNits = 0, minNits = 0;   // MHC2
    double lumiNits = 0;           // ICC lumi tag (Y), 0 = absent
};
struct Profile { std::string name; ProfileLum lum; int64_t createdAt = 0; };   // createdAt: file time, any monotonic unit
struct Pairing {                   // the user's confirmed pick for one physical screen (never inferred from file names)
    std::vector<ScreenId> aliases;
    std::string profile;
    int64_t confirmedAt = 0;       // same unit as Profile::createdAt
};
struct PinRecord {                 // PushMPC's stored state per OS device instance (settings data from R4 on)
    std::string instance;          // OS device instance (restore records are per instance)
    std::string lastWritten;       // what PushMPC last wrote for this instance ("" = never)
    int64_t lastWrittenAt = 0;     // same unit as Pairing::confirmedAt; older than the pick = re-paired since, not ours
    int changeBacks = 0;           // events that found the default changed back since our write (critic #7)
    bool snapshotTaken = false;    // the raw list below is saved (restore record, taken before the first write)
    bool listPresent = false;      // the raw value existed at snapshot time
    std::vector<uint8_t> list;     // raw ICMProfileAC bytes at snapshot time (never logged)
    std::string prevDefault;       // the OS's HDR default at snapshot time ("" = none)
};
struct LiveScreen {
    ScreenId id;
    bool api = true;               // the OS calls were found (GetProcAddress); false = PushMPC-only numbers
    bool userScope = true;         // the OS reports per-user associations for this screen
    bool clone = false;            // its source drives more than one target
    std::string osDefault;         // the OS's current HDR default profile ("" = none)
    PinRecord rec;                 // this instance's stored state (empty = never seen)
};
enum class PinMode { Off, OwnNumbers, Everywhere };   // "HDR calibration per screen"; default Everywhere (user 12-08)
enum class PinEvent { ScreenAppears, PlayerStart, MidPlay };

// ---- decision -----------------------------------------------------------------------------------------------------
enum class PinAct { None, Write, AskKeepMine };
enum class NumbersFrom { Os, Pin, OsDefaultProfile };   // Os = DXGI as today
struct PinDecision {
    PinAct act = PinAct::None;
    bool snapshotFirst = false;    // save the instance's raw list before the write (restore record)
    std::string profile;           // Write: the profile to make the default; Ask: the OS's new default
    NumbersFrom from = NumbersFrom::Os;
    double peakNits = 0, minNits = 0;
    int changeBacks = 0;           // the instance's count after this event (the host stores it)
    const char* why = "";
};

inline const Profile* FindProfile(const std::vector<Profile>& v, const std::string& name)
{
    for (const auto& p : v) if (SameText(p.name, name)) return &p;
    return nullptr;
}
inline const Pairing* FindPairing(const std::vector<Pairing>& v, const ScreenId& id)
{
    for (const auto& p : v) for (const auto& a : p.aliases) if (SameScreen(a, id)) return &p;
    return nullptr;
}

inline PinDecision DecidePin(PinMode mode, PinEvent ev, const std::vector<Pairing>& pairings,
                             const std::vector<Profile>& profiles, const LiveScreen& s)
{
    PinDecision d;
    d.changeBacks = s.rec.changeBacks;
    auto numbers = [&](const Profile* p, NumbersFrom f) { d.from = f; d.peakNits = p->lum.peakNits; d.minNits = p->lum.minNits; };
    if (mode == PinMode::Off) { d.why = "off"; return d; }
    const Pairing* pair = FindPairing(pairings, s.id);
    if (!pair) { d.why = "no confirmed pick"; return d; }
    const Profile* pin = FindProfile(profiles, pair->profile);
    if (!pin || !pin->lum.mhc2) { d.why = "picked profile missing"; return d; }
    numbers(pin, NumbersFrom::Pin);
    const bool ours = !s.rec.lastWritten.empty() && s.rec.lastWrittenAt >= pair->confirmedAt;   // a re-pair resets the record
    if (!ours) d.changeBacks = 0;
    if (SameText(s.osDefault, pin->name)) { d.why = "already set"; return d; }
    // a calibration made after the pick and paired to no screen: never reverted, the OS's numbers meanwhile
    const Profile* cur = s.osDefault.empty() ? nullptr : FindProfile(profiles, s.osDefault);
    bool curPaired = false;
    for (const auto& p : pairings) curPaired |= SameText(p.profile, s.osDefault);
    if (cur && cur->lum.mhc2 && !curPaired && cur->createdAt > pair->confirmedAt) {
        numbers(cur, NumbersFrom::OsDefaultProfile);
        d.act = PinAct::AskKeepMine; d.profile = cur->name; d.why = "newer calibration";
        return d;
    }
    // changed back since our own write: show keep/switch instead of fighting; counts appear/start EVENTS that find it
    // changed back (not distinct changes); a mid-play numbers query never counts
    if (ours && SameText(s.rec.lastWritten, pin->name)) { d.changeBacks += ev != PinEvent::MidPlay; d.act = PinAct::AskKeepMine; d.profile = s.osDefault; d.why = "changed since our write"; return d; }
    if (mode != PinMode::Everywhere) { d.why = "PushMPC only"; return d; }
    if (ev == PinEvent::MidPlay) { d.why = "mid-play"; return d; }
    if (!s.api) { d.why = "no OS calls"; return d; }
    if (s.clone) { d.why = "clone mode"; return d; }
    if (!s.userScope) { d.why = "system scope"; return d; }
    d.act = PinAct::Write; d.profile = pin->name; d.snapshotFirst = !s.rec.snapshotTaken; d.why = "write";
    return d;
}

// ---- profile luminance: ICC tag table -> MHC2 (min/peak, s15Fixed16) + lumi (XYZ, Y) ---------------------------------
// Layout: ICC header 128 bytes, tag count (u32 BE) at 128, then 12-byte entries {signature, offset, size}.
// MHC2 tag (Microsoft, "ICC profile behavior with Advanced Color"): 'MHC2', 4 reserved, u32 LUT size,
// s15Fixed16 min luminance, s15Fixed16 peak luminance, then offsets. Every read is bounds-checked against the buffer.
inline ProfileLum ParseProfileLum(const uint8_t* b, size_t n)
{
    ProfileLum r;
    auto u32 = [&](size_t o) { return uint32_t(b[o]) << 24 | uint32_t(b[o + 1]) << 16 | uint32_t(b[o + 2]) << 8 | uint32_t(b[o + 3]); };
    auto s1516 = [&](size_t o) { return double(int32_t(u32(o))) / 65536.0; };
    if (!b || n < 132 || std::memcmp(b + 36, "acsp", 4) != 0) return r;
    const uint32_t count = u32(128);
    if (count > (n - 132) / 12) return r;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t e = 132 + size_t(i) * 12;
        const uint32_t off = u32(e + 4), size = u32(e + 8);
        if (off > n || size > n - off) continue;
        if (!std::memcmp(b + e, "MHC2", 4) && size >= 20 && !std::memcmp(b + off, "MHC2", 4)) {
            r.mhc2 = true; r.minNits = s1516(off + 12); r.peakNits = s1516(off + 16);
        } else if (!std::memcmp(b + e, "lumi", 4) && size >= 20 && !std::memcmp(b + off, "XYZ ", 4)) {
            r.lumiNits = s1516(off + 12);
        }
    }
    return r;
}

}  // namespace pm::hdr
