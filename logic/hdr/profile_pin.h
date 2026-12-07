// HDR calibration profile pin (HDRPIN design: one confirmed calibration profile per physical screen). Pure code: no
// Windows, no I/O. The hosts pass in the live screens (identity from the EDID, the OS's current HDR default, scope,
// clone flag), the user's confirmed pairings and the installed profiles' stored luminance (MHC2 parse below); the rule
// returns what to do with the OS default and which peak/min PushMPC's own tone mapping uses.
// Guards (HDRPIN-2 critic, all inputs here): never write before the user confirmed a pick for that screen; a newer
// calibration that is in no pairing is never reverted (ask keep/switch, numbers follow the OS meanwhile); a default
// changed back since our own write is not fought (ask); write only on screen-appears / player-start (never mid-play),
// in the scope the OS reports (system scope = no write, never elevate), never in clone mode, never without the API;
// the raw restore record of a live instance is taken before the first write to it.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace pm::hdr {

// ---- screen identity: an alias set per physical screen ------------------------------------------------------------
struct ScreenId {                  // from the EDID base block (ParseScreenId)
    std::string maker;             // 3-letter PnP id
    std::string name;              // monitor name descriptor
    std::string serialText;        // serial string descriptor ("" = none)
    uint32_t serial = 0;           // binary serial (some screens report a fixed dummy value)
    uint16_t product = 0;          // product code: loose (one screen can report two codes), never required to match
};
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

// Identity fields of an EDID base block (bytes 8-17 and the 18-byte descriptors at 54/72/90/108). Bounds-checked.
inline ScreenId ParseScreenId(const uint8_t* b, size_t n)
{
    ScreenId id;
    if (!b || n < 128) return id;
    const unsigned m = unsigned(b[8]) << 8 | b[9];
    for (int sh : { 10, 5, 0 }) { const unsigned c = (m >> sh) & 31; if (c >= 1 && c <= 26) id.maker += char('A' + c - 1); }
    id.product = uint16_t(b[10] | b[11] << 8);
    id.serial = uint32_t(b[12]) | uint32_t(b[13]) << 8 | uint32_t(b[14]) << 16 | uint32_t(b[15]) << 24;
    for (int d = 54; d <= 108; d += 18) {
        if (b[d] || b[d + 1] || (b[d + 3] != 0xFC && b[d + 3] != 0xFF)) continue;
        std::string t;
        for (int i = 5; i < 18 && b[d + i] != 0x0A; ++i) t += char(b[d + i] >= 32 && b[d + i] < 127 ? b[d + i] : '?');
        while (!t.empty() && t.back() == ' ') t.pop_back();
        (b[d + 3] == 0xFC ? id.name : id.serialText) = t;
    }
    return id;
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
struct LiveScreen {
    ScreenId id;
    std::string instance;          // OS device instance (restore records are per instance)
    bool api = true;               // the OS calls were found (GetProcAddress); false = PushMPC-only numbers
    bool userScope = true;         // the OS reports per-user associations for this screen
    bool clone = false;            // its source drives more than one target
    std::string osDefault;         // the OS's current HDR default profile ("" = none)
    std::string lastWritten;       // what PushMPC last wrote for this instance ("" = never)
    bool snapshotTaken = false;    // this instance's raw list is already saved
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
    auto numbers = [&](const Profile* p, NumbersFrom f) { d.from = f; d.peakNits = p->lum.peakNits; d.minNits = p->lum.minNits; };
    if (mode == PinMode::Off) { d.why = "off"; return d; }
    const Pairing* pair = FindPairing(pairings, s.id);
    if (!pair) { d.why = "no confirmed pick"; return d; }
    const Profile* pin = FindProfile(profiles, pair->profile);
    if (!pin || !pin->lum.mhc2) { d.why = "picked profile missing"; return d; }
    numbers(pin, NumbersFrom::Pin);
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
    // changed back since our own write: show keep/switch instead of fighting
    if (SameText(s.lastWritten, pin->name)) { d.act = PinAct::AskKeepMine; d.profile = s.osDefault; d.why = "changed since our write"; return d; }
    if (mode != PinMode::Everywhere) { d.why = "PushMPC only"; return d; }
    if (ev == PinEvent::MidPlay) { d.why = "mid-play"; return d; }
    if (!s.api) { d.why = "no OS calls"; return d; }
    if (s.clone) { d.why = "clone mode"; return d; }
    if (!s.userScope) { d.why = "system scope"; return d; }
    d.act = PinAct::Write; d.profile = pin->name; d.snapshotFirst = !s.snapshotTaken; d.why = "write";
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
