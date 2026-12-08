// display/identity.h: the pure display model (round DISP-2 of the display module, design notes-disp1 section 2).
// What a platform reader reports per live target (DisplayFacts), the structural kind, the set-level identity, which
// screen a window is on, which features may act on a screen, and the change events between two reads. No OS calls:
// the readers (platform/display, DISP-3+) fill DisplayFacts; tests feed fixture lists (tests/contract/display.cpp).
// Detection keys on structural facts and EDID identity only, never on display, model or maker names.
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pm::display {

// ---- TEMPORARY COPY (allowed for DISP-2 only) ----------------------------------------------------------------------
// ScreenId and SameScreen live in pm::hdr on feat/hdr-pin (logic/hdr/tier.h, logic/hdr/profile_pin.h). Copied here
// unchanged because the base (rel/1.0) does not have them yet. MERGE STEP (hdr-pin merge): the struct becomes
// `using ScreenId = pm::hdr::ScreenId;`; SameText/SameScreen STAY here and profile_pin.h's copy is deleted (it includes this).
struct ScreenId {                  // screen identity from the EDID base block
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
// ---- end of the temporary copy ------------------------------------------------------------------------------------

enum class Transport { Unknown, Internal, Hdmi, Dp, DpMst, UsbTunnel, Wireless, IndirectWired, IndirectVirtual, Remote };
enum class Kind { Physical, Virtual, Remote, Unknown };   // structural facts only, never names
enum class IdState { Unique, Ambiguous, None };            // a property of the whole live set
enum class Tri { Unknown, No, Yes };
struct Rect { int64_t left = 0, top = 0, right = 0, bottom = 0; };   // desktop coordinates, right/bottom exclusive
struct Rational { uint32_t num = 0, den = 1; };                       // num 0 = not read
inline bool operator==(const Rational& a, const Rational& b) { return uint64_t(a.num) * b.den == uint64_t(b.num) * a.den; }

struct DisplayFacts {              // one live target as a platform reader fills it
    std::string session;           // this session's handle (adapter + target, output id, ...): never persisted
    std::string attachment;        // OS device instance / connector path: persisted for restore records only
    ScreenId edid; bool edidValid = false;   // from the one EDID parser (pm::hdr::ParseEdid); raw bytes never logged
    Transport transport = Transport::Unknown;
    bool remoteSession = false;    // the session itself is remote
    std::string mirrorGroup;       // non-empty when its source drives more than one target (clone)
    bool syncSource = false;       // in a clone group: the target the OS syncs presentation to (reader sets it when known)
    Rect desktop; Rational refresh; int bits = 0;
    Tri hdrCapable = Tri::Unknown; bool hdrOn = false; double edidPeak = 0, osPeak = 0, osFullFrame = 0;
    Tri vrrCapable = Tri::Unknown, vrrOn = Tri::Unknown;
};
struct Display { DisplayFacts f; Kind kind = Kind::Unknown; IdState id = IdState::None; std::string key; };   // key "" = none

inline Kind Classify(const DisplayFacts& f)
{
    if (f.remoteSession || f.transport == Transport::Remote) return Kind::Remote;
    if (f.transport == Transport::IndirectVirtual || (f.transport == Transport::Wireless && !f.edidValid)) return Kind::Virtual;
    if (!f.edidValid && f.transport == Transport::Unknown) return Kind::Unknown;
    return Kind::Physical;         // a hardware dummy plug looks like a real sink: never claimed to be detected here
}

// The persistent key of one identity: maker, name and serial, case-folded; the product code only without a name.
inline std::string IdKey(const ScreenId& s)
{
    std::string k = s.maker + "|";
    for (char c : s.name) k += (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    k += "|" + (s.serialText.empty() ? std::to_string(s.serial) : "s:" + s.serialText);
    if (s.name.empty()) k += "|p" + std::to_string(s.product);
    return k;
}
// Set-level identity: no valid EDID -> None; two live targets that are the same screen (SameScreen after alias sets) ->
// both Ambiguous, told apart by their attachment (no distinct attachment -> None: one pick must never pin both); else
// Unique. aliasSets: the stored "same screen" sets (TV inputs, receivers): a member takes the set's first entry.
inline std::vector<Display> Resolve(const std::vector<DisplayFacts>& live, const std::vector<std::vector<ScreenId>>& aliasSets = {})
{
    std::vector<Display> out;
    std::vector<ScreenId> base;
    for (const DisplayFacts& f : live) {
        out.push_back({f, Classify(f), IdState::None, {}});
        base.push_back(f.edid);
        for (const auto& set : aliasSets)
            for (const ScreenId& a : set)
                if (SameScreen(a, f.edid)) base.back() = set.front();
    }
    auto known = [&](size_t i) { return out[i].f.edidValid && !base[i].maker.empty(); };
    for (size_t i = 0; i < out.size(); ++i) {
        if (!known(i)) continue;
        bool twin = false, apart = !out[i].f.attachment.empty();
        for (size_t j = 0; j < out.size(); ++j)
            if (j != i && known(j) && SameScreen(base[j], base[i])) { twin = true; apart = apart && out[j].f.attachment != out[i].f.attachment; }
        if (twin && !apart) continue;
        out[i].id = twin ? IdState::Ambiguous : IdState::Unique;
        out[i].key = IdKey(base[i]) + (twin ? "@" + out[i].f.attachment : std::string());
    }
    return out;
}

// A clone group's sync source (the target the OS syncs presentation to): exactly one marked member, else none.
inline std::optional<size_t> SyncSource(const std::string& group, const std::vector<DisplayFacts>& live)
{
    std::optional<size_t> src; int n = 0;
    for (size_t i = 0; i < live.size(); ++i)
        if (live[i].mirrorGroup == group && live[i].syncSource) { src = i; ++n; }
    return n == 1 ? src : std::nullopt;
}
// The screen a window is on: largest overlap; equal overlaps -> the one holding the window centre; on a clone group ->
// the group's sync source; a window that is unknown, empty or on no screen, or a clone group without a known source ->
// none ("not known": no feature borrows another screen's facts).
inline std::optional<size_t> ScreenOf(const std::optional<Rect>& w, const std::vector<DisplayFacts>& live)
{
    if (!w || w->right <= w->left || w->bottom <= w->top) return std::nullopt;
    auto area = [&](const Rect& r) {
        const int64_t x = std::min(r.right, w->right) - std::max(r.left, w->left);
        const int64_t y = std::min(r.bottom, w->bottom) - std::max(r.top, w->top);
        return x > 0 && y > 0 ? x * y : int64_t(0);
    };
    const int64_t cx = (w->left + w->right) / 2, cy = (w->top + w->bottom) / 2;
    auto holdsCentre = [&](const Rect& r) { return cx >= r.left && cx < r.right && cy >= r.top && cy < r.bottom; };
    std::optional<size_t> best; int64_t bestArea = 0; bool tie = false;
    for (size_t i = 0; i < live.size(); ++i) {
        const int64_t a = area(live[i].desktop);
        if (a > bestArea) { best = i; bestArea = a; tie = false; }
        else if (a == bestArea && a > 0) {
            tie = true;
            if (holdsCentre(live[i].desktop)) { best = i; tie = false; }
        }
    }
    if (best && tie && !holdsCentre(live[*best].desktop)) return std::nullopt;
    return best && !live[*best].mirrorGroup.empty() ? SyncSource(live[*best].mirrorGroup, live) : best;
}

// The rate presentation runs at on a target: its own rate; in a clone group the rate of the group's sync source; not
// read, or a clone group without exactly one known sync source -> none (never the lowest, never a guess).
inline std::optional<Rational> PresentRate(size_t i, const std::vector<DisplayFacts>& live)
{
    if (i >= live.size()) return std::nullopt;
    const auto src = live[i].mirrorGroup.empty() ? std::optional<size_t>(i) : SyncSource(live[i].mirrorGroup, live);
    if (!src || !live[*src].refresh.num || !live[*src].refresh.den) return std::nullopt;
    return live[*src].refresh;
}

// Which features may act on a screen (design table 2.4). Refresh matching uses PresentRate (any kind with a read rate);
// VRR stays with the VRR policy (logic/vrr/policy.h), which reads Kind.
enum class Feature { HdrPin, Peak };
inline bool Eligible(Feature ft, const Display& d)
{
    const bool physical = d.kind == Kind::Physical;
    switch (ft) {
    case Feature::HdrPin: return physical && d.id != IdState::None && d.f.mirrorGroup.empty();
    case Feature::Peak: return physical && (d.f.osPeak > 0 || d.f.edidPeak > 0);
    }
    return false;
}

// Change events between two reads, matched by session handle; player moves are compared by the screen's handle.
enum class Change { Added, Removed, ModeChanged, HdrChanged, MovedScreen };
struct Event { Change what; std::string session; };
inline std::vector<Event> Diff(const std::vector<DisplayFacts>& before, const std::vector<DisplayFacts>& after,
                               const std::string& playerBefore = {}, const std::string& playerAfter = {})
{
    std::vector<Event> ev;
    auto find = [](const std::vector<DisplayFacts>& l, const std::string& s) -> const DisplayFacts* {
        for (const DisplayFacts& f : l) if (f.session == s) return &f;
        return nullptr;
    };
    for (const DisplayFacts& b : before)
        if (!find(after, b.session)) ev.push_back({Change::Removed, b.session});
    for (const DisplayFacts& a : after) {
        const DisplayFacts* b = find(before, a.session);
        if (!b) { ev.push_back({Change::Added, a.session}); continue; }
        const bool mode = !(a.refresh == b->refresh) || a.bits != b->bits || a.desktop.left != b->desktop.left ||
                          a.desktop.top != b->desktop.top || a.desktop.right != b->desktop.right || a.desktop.bottom != b->desktop.bottom;
        if (mode) ev.push_back({Change::ModeChanged, a.session});
        if (a.hdrOn != b->hdrOn) ev.push_back({Change::HdrChanged, a.session});
    }
    if (playerBefore != playerAfter) ev.push_back({Change::MovedScreen, playerAfter});
    return ev;
}

}  // namespace pm::display
