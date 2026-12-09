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
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "../display/identity.h"

namespace pm::hdr {

using display::SameText;     // the display model's identity rule (logic/display/identity.h)
using display::SameScreen;

// ---- inputs -------------------------------------------------------------------------------------------------------
struct ProfileLum {                // a profile's stored luminance (ParseProfileLum)
    bool mhc2 = false;             // Microsoft MHC2 tag present (HDR calibration profile)
    double peakNits = 0, minNits = 0;   // MHC2
    double lumiNits = 0;           // ICC lumi tag (Y), 0 = absent
};
// Every time here is Unix ms (profile file time, the pick, our write): one unit, so the rule compares them directly.
struct Profile { std::string name; ProfileLum lum; int64_t createdAt = 0; };   // createdAt: the file's time, Unix ms
struct Pairing {                   // the user's confirmed pick for one physical screen (never inferred from file names)
    std::vector<ScreenId> aliases;
    std::string profile;
    int64_t confirmedAt = 0;       // Unix ms; set ONLY by a real user pick (that is the re-pair reset)
    std::string connection;        // OS device instance, set when an identical screen was connected at the pick; "" = on any connection
};
struct PinRecord {                 // PushMPC's stored state per OS device instance (one row of the PinStore)
    std::string instance;          // OS device instance (restore records are per instance)
    std::string lastWritten;       // the pick as PushMPC last wrote it here, or found it already set ("" = never): a different default later is the user's hand
    std::vector<std::string> written;   // every name PushMPC added to this instance's list (undo removes exactly these)
    int64_t lastWrittenAt = 0;     // Unix ms; older than the pick = re-paired since, not ours
    int changeBacks = 0;           // events that found the default changed back since our write (critic #7)
    bool snapshotTaken = false;    // the raw list below is saved (restore record, taken before the first write)
    bool listPresent = false;      // the raw value existed at snapshot time
    std::vector<uint8_t> list;     // raw ICMProfileAC bytes at snapshot time (never logged)
    std::string prevDefault;       // the OS's HDR default at snapshot time ("" = none)
    std::string seen;              // the OS's HDR default at the moment of the pick ("" = none)
    int64_t seenAt = 0;            // that pick's confirmedAt; any other value = not recorded for the current pick
};
struct LiveScreen {
    ScreenId id;
    bool api = true;               // the OS calls were found (GetProcAddress); false = PushMPC-only numbers
    bool userScope = true;         // the OS reports per-user associations for this screen
    bool clone = false;            // its source drives more than one target
    bool physical = true;          // display::Kind::Physical with an identity; virtual, remote and unknown screens are never pinned
    bool twin = false;             // an identical screen (same identity) is connected too: only a pick with this connection may be written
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
    bool inPlace = false;          // the OS uses the pick on this screen now (found so, or written and read back)
    const char* why = "";
};

inline const Profile* FindProfile(const std::vector<Profile>& v, const std::string& name)
{
    for (const auto& p : v) if (SameText(p.name, name)) return &p;
    return nullptr;
}
// the pick made for this very connection, else the one that holds on any connection
inline const Pairing* FindPairing(const std::vector<Pairing>& v, const ScreenId& id, const std::string& connection)
{
    const Pairing* any = nullptr;
    for (const auto& p : v) for (const auto& a : p.aliases) if (SameScreen(a, id)) {
        if (p.connection.empty()) any = any ? any : &p;
        else if (SameText(p.connection, connection)) return &p;
    }
    return any;
}

inline PinDecision DecidePin(PinMode mode, PinEvent ev, const std::vector<Pairing>& pairings,
                             const std::vector<Profile>& profiles, const LiveScreen& s)
{
    PinDecision d;
    d.changeBacks = s.rec.changeBacks;
    auto numbers = [&](const Profile* p, NumbersFrom f) { d.from = f; d.peakNits = p->lum.peakNits; d.minNits = p->lum.minNits; };
    if (mode == PinMode::Off) { d.why = "off"; return d; }
    const Pairing* pair = s.physical ? FindPairing(pairings, s.id, s.rec.instance) : nullptr;
    if (!pair) { d.why = "no confirmed pick"; return d; }
    const Profile* pin = FindProfile(profiles, pair->profile);
    if (!pin || !pin->lum.mhc2) { d.why = "picked profile missing"; return d; }
    numbers(pin, NumbersFrom::Pin);
    const bool ours = !s.rec.lastWritten.empty() && s.rec.lastWrittenAt >= pair->confirmedAt;   // a re-pair resets the record
    if (!ours) d.changeBacks = 0;
    if (SameText(s.osDefault, pin->name)) { d.inPlace = true; d.why = "already set"; return d; }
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
    if (!s.api) { d.why = "no OS calls"; return d; }
    if (s.clone) { d.why = "clone mode"; return d; }
    if (s.twin && pair->connection.empty()) { d.why = "identical screens"; return d; }
    if (!s.userScope) { d.why = "system scope"; return d; }
    // the user switched Windows between the pick and our first write: kept, like a switch after it
    if (!ours && s.rec.seenAt == pair->confirmedAt && !SameText(s.osDefault, s.rec.seen)) { d.act = PinAct::AskKeepMine; d.profile = s.osDefault; d.why = "changed since the pick"; return d; }
    if (ev == PinEvent::MidPlay) { d.why = "mid-play"; return d; }
    d.act = PinAct::Write; d.profile = pin->name; d.snapshotFirst = !s.rec.snapshotTaken; d.why = "write";
    return d;
}

// ---- the one store: the user's pairings + PushMPC's per-instance records -----------------------------------------
// Text, one row per line, tab-split fields: "P profile confirmedAt [maker name serialText serial product]..." (then
// "C connection" when that pick holds on one connection only) and
// "R instance lastWritten lastWrittenAt changeBacks snapshotTaken listPresent base64(list) prevDefault [written]...",
// followed by "S seenAt seen" when the default was recorded at the pick (that row belongs to the R row before it).
// Text fields escape '%', tab and newline as %25 %09 %0A. Load rejects anything malformed (the writer moves it aside, see UpdatePinStore).
struct PinStore { std::vector<Pairing> pairings; std::vector<PinRecord> records; };
// What the one writer (UpdatePinStore) did, and the page's note key for it (the ONE mapping; null = no note).
enum class PinSave { Ok, Unchanged, Busy, Reset, WriteFailed };   // Busy = lock timeout; Reset = damaged store moved aside
inline const char* PinSaveNote(PinSave r)
{
    static constexpr const char* kNote[] = { nullptr, nullptr, "busy", "reset", "busy" };
    return kNote[int(r)];
}
// The user's pick for one screen: the ONLY place confirmedAt is set. A screen already in a pairing re-pairs it (that
// resets its record through DecidePin's confirmedAt rule); sameAs = another identity of that screen (a TV input) joins its
// alias set. "Keep mine" = pick the OS's new default; "switch" = pick the paired profile again: both are this call.
// An empty profile ("None" in the page, or keep-mine when Windows has no default) = PushMPC does not pin this screen: the
// pairing goes (DecidePin then says "no confirmed pick"); its records stay for the give-back.
// connection = the pick is for that connection only (Pairing::connection): it never touches the picks of other connections.
inline void PickProfile(PinStore& st, const ScreenId& id, const std::string& profile, int64_t now, const ScreenId* sameAs = nullptr, const std::string& connection = {})
{
    Pairing* p = nullptr;
    for (auto& x : st.pairings) if (SameText(x.connection, connection)) for (const auto& a : x.aliases) if (SameScreen(a, id) || (sameAs && SameScreen(a, *sameAs))) p = &x;
    if (profile.empty()) { if (p) st.pairings.erase(st.pairings.begin() + (p - st.pairings.data())); return; }
    if (!p) { st.pairings.push_back({ { id }, profile, now, connection }); return; }
    bool known = false;
    for (const auto& a : p->aliases) known |= SameScreen(a, id);
    if (!known) p->aliases.push_back(id);
    p->profile = profile; p->confirmedAt = now;
}
namespace detail {
inline std::string Esc(const std::string& s)
{
    std::string o;
    for (char c : s) o += c == '%' ? "%25" : c == '\t' ? "%09" : c == '\n' ? "%0A" : std::string(1, c);
    return o;
}
inline std::string Unesc(const std::string& s)
{
    std::string o;
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] == '%' && i + 2 < s.size()) { o += char(std::stoi(s.substr(i + 1, 2), nullptr, 16)); i += 2; }
        else o += s[i];
    return o;
}
inline constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
inline std::string B64(const std::vector<uint8_t>& b)
{
    std::string o;
    for (size_t i = 0; i < b.size(); i += 3) {
        const size_t left = b.size() - i;
        const uint32_t v = uint32_t(b[i]) << 16 | (left > 1 ? uint32_t(b[i + 1]) << 8 : 0) | (left > 2 ? b[i + 2] : 0);
        for (size_t k = 0; k < 4; ++k) o += k <= left ? kB64[v >> (18 - 6 * k) & 63] : '=';
    }
    return o;
}
inline bool UnB64(const std::string& s, std::vector<uint8_t>& b)
{
    b.clear();
    if (s.size() % 4) return false;
    for (size_t i = 0; i < s.size(); i += 4) {
        uint32_t v = 0; int pad = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s[i + k];
            const char* p = c && c != '=' ? std::strchr(kB64, c) : nullptr;
            if (c != '=' && !p) return false;
            pad += c == '=';
            v = v << 6 | uint32_t(p ? p - kB64 : 0);
        }
        for (int k = 0; k < 3 - pad; ++k) b.push_back(uint8_t(v >> (16 - 8 * k)));
    }
    return true;
}
}  // namespace detail
inline std::string SaveStore(const PinStore& st)
{
    using namespace detail;
    std::string o;
    for (const auto& p : st.pairings) {
        o += "P\t" + Esc(p.profile) + "\t" + std::to_string(p.confirmedAt);
        for (const auto& a : p.aliases)
            o += "\t" + Esc(a.maker) + "\t" + Esc(a.name) + "\t" + Esc(a.serialText) + "\t" + std::to_string(a.serial) + "\t" + std::to_string(a.product);
        o += "\n";
        if (!p.connection.empty()) o += "C\t" + Esc(p.connection) + "\n";
    }
    for (const auto& r : st.records) {
        o += "R\t" + Esc(r.instance) + "\t" + Esc(r.lastWritten) + "\t" + std::to_string(r.lastWrittenAt) + "\t" + std::to_string(r.changeBacks)
           + "\t" + std::to_string(int(r.snapshotTaken)) + "\t" + std::to_string(int(r.listPresent)) + "\t" + B64(r.list) + "\t" + Esc(r.prevDefault);
        for (const auto& w : r.written) o += "\t" + Esc(w);
        o += "\n";
        if (r.seenAt) o += "S\t" + std::to_string(r.seenAt) + "\t" + Esc(r.seen) + "\n";
    }
    return o;
}
inline bool LoadStore(const std::string& text, PinStore& st)
{
    using namespace detail;
    constexpr size_t kPickCols = 3, kAliasCols = 5, kSeenCols = 3;   // P: letter, profile, time, then one group per alias; S: letter, time, name
    st = {};
    try {
        for (size_t at = 0, end; at < text.size(); at = end + 1) {
            end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            std::vector<std::string> f(1);
            for (size_t i = at; i < end; ++i) if (text[i] == '\t') f.emplace_back(); else f.back() += text[i];
            if (f[0] == "P" && f.size() >= kPickCols && (f.size() - kPickCols) % kAliasCols == 0) {
                Pairing p; p.profile = Unesc(f[1]); p.confirmedAt = std::stoll(f[2]);
                for (size_t i = kPickCols; i < f.size(); i += kAliasCols)
                    p.aliases.push_back({ Unesc(f[i]), Unesc(f[i + 1]), Unesc(f[i + 2]), uint32_t(std::stoul(f[i + 3])), uint16_t(std::stoul(f[i + 4])) });
                st.pairings.push_back(std::move(p));
            } else if (f[0] == "C" && f.size() == 2 && !st.pairings.empty()) {
                st.pairings.back().connection = Unesc(f[1]);
            } else if (f[0] == "R" && f.size() >= 9) {
                PinRecord r; r.instance = Unesc(f[1]); r.lastWritten = Unesc(f[2]); r.lastWrittenAt = std::stoll(f[3]); r.changeBacks = std::stoi(f[4]);
                r.snapshotTaken = f[5] == "1"; r.listPresent = f[6] == "1"; r.prevDefault = Unesc(f[8]);
                if (!UnB64(f[7], r.list)) throw 0;
                for (size_t i = 9; i < f.size(); ++i) r.written.push_back(Unesc(f[i]));
                st.records.push_back(std::move(r));
            } else if (f[0] == "S" && f.size() == kSeenCols && !st.records.empty()) {
                st.records.back().seenAt = std::stoll(f[1]); st.records.back().seen = Unesc(f[2]);
            } else throw 0;
        }
    } catch (...) { st = {}; return false; }
    return true;
}

// ---- one event on all live screens ----------------------------------------------------------------------------------
// What the pin asks of the OS (Windows: hdr_profile.h WinPinOs; a fake in the contract). Screens are indexes into the list.
struct PinOs {
    struct Now { bool api = false, userScope = false; std::string osDefault; };
    std::function<std::vector<Profile>()> profiles;
    std::function<Now(size_t)> now;                                        // read-only
    std::function<bool(size_t, PinRecord&)> snapshot;                      // read-only: listPresent + list
    std::function<bool(const PinRecord&, const std::string&)> listed;      // the snapshot already held this name
    std::function<bool(const PinStore&)> save;                             // the store, now (the caller holds its lock)
    std::function<bool(size_t, const std::string&)> makeDefault;           // the ONE write to the OS
    std::function<int64_t()> clock;                                        // Unix ms
};
inline LiveScreen ToLiveScreen(const display::Display& d, const PinOs::Now& n, const std::vector<PinRecord>& store)
{
    LiveScreen s;
    s.id = d.f.edid; s.api = n.api; s.userScope = n.userScope; s.osDefault = n.osDefault;
    s.clone = !d.f.mirrorGroup.empty(); s.twin = d.id == display::IdState::Ambiguous;
    s.physical = d.kind == display::Kind::Physical && d.id != display::IdState::None;
    s.rec.instance = d.f.attachment;
    for (const auto& r : store) if (SameText(r.instance, d.f.attachment)) s.rec = r;
    return s;
}
// Why a screen may not be pinned, as the page's key (hdrpin.js WHY, the same four keys); null = it may. Identical screens
// may: each pick is kept with its connection (two without distinct connections have no identity: unknown).
inline const char* PinBlocked(const display::Display& d)
{
    if (d.kind == display::Kind::Virtual) return "virtual";
    if (d.kind == display::Kind::Remote) return "remote";
    if (d.kind == display::Kind::Unknown || d.id == display::IdState::None) return "unknown";
    return d.f.mirrorGroup.empty() ? nullptr : "cloned";
}
// The page's pick on a connected screen: PickProfile plus the OS's default at that moment, kept with the connection (DecidePin
// then sees a switch made before our first write). Beside an identical screen the pick holds on this connection only; "None" ends
// the pick this screen follows now. False = the screen may not be pinned, nothing stored.
inline bool PickOnScreen(PinStore& st, const display::Display& d, const PinOs::Now& n, const std::string& profile, int64_t now)
{
    if (PinBlocked(d)) return false;
    const Pairing* had = FindPairing(st.pairings, d.f.edid, d.f.attachment);
    const bool own = (had && !had->connection.empty()) || (d.id == display::IdState::Ambiguous && !profile.empty());
    PickProfile(st, d.f.edid, profile, now, nullptr, own ? d.f.attachment : std::string());
    if (profile.empty() || !n.api || d.f.attachment.empty()) return true;
    auto r = std::find_if(st.records.begin(), st.records.end(), [&](const PinRecord& x) { return SameText(x.instance, d.f.attachment); });
    if (r == st.records.end()) { st.records.emplace_back(); r = st.records.end() - 1; r->instance = d.f.attachment; }
    r->seen = n.osDefault; r->seenAt = now;
    return true;
}
// DecidePin per live screen and at most one write each. The restore record (raw list, previous default, the name about to be
// added) is SAVED before the OS is touched: a crash at any step leaves either nothing changed or a record that undoes it. The
// record is stamped as ours only after the OS took the write, or when the pick was found already set. Returns one decision
// per screen (inPlace = the OS uses the pick now); changed = the caller saves the store once more.
inline std::vector<PinDecision> PinOnEvent(PinMode mode, PinEvent ev, const std::vector<display::Display>& screens, PinStore& st,
                                           const PinOs& os, bool& changed)
{
    std::vector<PinDecision> out(screens.size());
    if (mode == PinMode::Off || st.pairings.empty()) return out;
    const auto profiles = os.profiles();
    for (size_t i = 0; i < screens.size(); ++i) {
        const LiveScreen s = ToLiveScreen(screens[i], os.now(i), st.records);
        PinDecision& d = out[i] = DecidePin(mode, ev, st.pairings, profiles, s);
        if (ev == PinEvent::MidPlay || mode != PinMode::Everywhere || (d.act == PinAct::None && !d.inPlace)) continue;
        if (d.act == PinAct::AskKeepMine && d.changeBacks == s.rec.changeBacks) continue;   // nothing new to keep
        PinRecord r = s.rec;
        auto put = [&] {
            changed = true;
            for (auto& x : st.records) if (SameText(x.instance, r.instance)) { x = r; return; }
            st.records.push_back(r);
        };
        const Pairing& pair = *FindPairing(st.pairings, s.id, s.rec.instance);
        if (d.act == PinAct::Write) {
            if (!r.snapshotTaken) {
                if (!os.snapshot(i, r)) { d.why = "no restore record"; continue; }
                r.prevDefault = s.osDefault; r.snapshotTaken = true;
            }
            bool known = os.listed(r, d.profile);
            for (const auto& w : r.written) known |= SameText(w, d.profile);
            if (!known) r.written.push_back(d.profile);
            r.changeBacks = d.changeBacks;
            put();
            if (!os.save(st)) { d.why = "store not saved"; continue; }
            if (!os.makeDefault(i, d.profile)) { d.why = "the OS refused"; continue; }
            d.inPlace = SameText(os.now(i).osDefault, d.profile);
        } else if (d.inPlace && SameText(r.lastWritten, pair.profile) && r.lastWrittenAt >= pair.confirmedAt) continue;   // known right
        r.changeBacks = d.changeBacks;
        if (d.act != PinAct::AskKeepMine) { r.lastWritten = pair.profile; r.lastWrittenAt = os.clock(); }
        put();
    }
    return out;
}
// The status line's word for the screen the picture is on.
enum class PinWord { None, Pinned, OwnOnly, Changed };
inline PinWord WordOf(const PinDecision& d)
{
    return d.from == NumbersFrom::Os ? PinWord::None : d.act == PinAct::AskKeepMine ? PinWord::Changed : d.inPlace ? PinWord::Pinned : PinWord::OwnOnly;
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
