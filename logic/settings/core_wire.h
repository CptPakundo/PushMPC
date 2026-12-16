// The ONE settings -> core wire (WIRE-A1 design s2): the rows of schema/settings.json with a `core` column, generated into
// core_wire_table.h, carry a setting into pushcore's E-ABI block. Pure (no OS, no filter): Resolve reads pm::Settings (S)
// through the generated member list; Fill writes a PushCoreSettings. Auto (kUnset) sends nothing: the bit stays clear and
// the slice zero, so default settings give the struct every host built before the wire. The core's eabi::Resolve stays the
// one clamp; the contract (tests/contract/core_wire.cpp) proves every word of the table survives it.
#pragma once
#include <atomic>
#include <cstring>
#include <string>
#include <string_view>
#include "core_wire_table.h"
#include "eabi_rules.h"
#include "settings_table.h"

namespace pm { namespace wire {

inline constexpr int kUnset = -1;   // Auto: the row sends nothing
inline constexpr unsigned kAsciiMax = 0x7F;   // words are ASCII: a wider character never matches
inline constexpr size_t kMaxDigits = 9;      // the most decimal digits that always fit an int (2^31 - 1 has 10)
// a run's value per row; its constructor fills kUnset, so a `{}` (Choice{}, Values{}) sends nothing, never 0 (= every bit)
struct Values { int v[kRowCount]; constexpr Values() : v{} { for (int& x : v) x = kUnset; } bool operator==(const Values&) const = default; };

// a value the row's words or range allow (Auto excluded)
inline constexpr bool Legal(const settings::Desc& d, int v) {
    if (v == kUnset) return false;
    for (int i = 0; i < d.nWords; ++i) if (!d.words[i].means && d.words[i].v == v) return true;
    return d.ranged && d.lo <= v && v <= d.hi;
}
inline constexpr bool Legal(const Row& r, int v) { return Legal(settings::kTable[r.desc], v); }

// the word of a generated list (its words and aliases, any case), or null: one lookup for the registry, the plugin options and the harness
template <class C> constexpr const settings::Word* FindWord(const settings::Word* words, int n, std::basic_string_view<C> w) {
    auto same = [&](const char* a) { size_t i = 0; for (; a[i] && i < w.size(); ++i) if (unsigned(w[i]) > kAsciiMax || (a[i] | 0x20) != (char(w[i]) | 0x20)) return false; return !a[i] && i == w.size(); };
    for (int i = 0; i < n; ++i) if (same(words[i].word)) return words + i;
    return nullptr;
}
// a stored / typed word of the row (Auto = kUnset) or an in-range number: true and the value; an unknown word = false (the caller keeps its value)
template <class C> constexpr bool Parse(const settings::Desc& d, std::basic_string_view<C> w, int& out) {
    if (const settings::Word* k = FindWord(d.words, d.nWords, w)) { out = k->v < 0 ? kUnset : int(k->v); return true; }
    int v = 0; if (w.empty() || w.size() > kMaxDigits) return false;
    for (C c : w) { if (c < C('0') || c > C('9')) return false; v = v * 10 + int(c - C('0')); }
    return Legal(d, v) ? (out = v, true) : false;
}
// a listed code (Kodi's saved integers, an engine interface's) as its word's row value: true and v; else false
inline constexpr bool Decode(const settings::Code* c, int n, int row, int code, int& v) {
    for (int i = 0; i < n; ++i) if (c[i].saved == code) { v = kUnset; Parse(settings::kTable[row], std::string_view(c[i].word), v); return true; }
    return false;
}
// an integer from outside (Kodi's saved codes, an engine interface's) as the row's value: a listed code's word, a value the row
// holds as itself; false = not legal (v untouched): the host logs it once (TellOnce) and runs its own default, never silently
inline constexpr bool FromCode(const settings::Code* c, int n, int row, int code, int& v) {
    return Decode(c, n, row, code, v) || (Legal(settings::kTable[row], code) && (v = code, true));
}
// a Kodi row's saved integer (the one way Kodi's add-on codes enter)
inline constexpr bool FromKodi(const settings::KodiRow& k, int saved, int& v) { return FromCode(k.codes, k.nCodes, k.row, saved, v); }
// the engines' C interface integer of a row (the abi column, kAbi_<field>: pm_pc_cfg, pm_engine_cfg, the portable and NVIDIA
// Smoother) both ways: a listed word's code, a number the row holds as itself. ToAbi takes a row value already checked where it
// entered (FromKodi, stored::Parse): Auto goes as Auto's code, any other value without a code as itself
inline constexpr bool FromAbi(const settings::Abi& a, int code, int& v) { return FromCode(a.codes, a.nCodes, a.row, code, v); }
inline constexpr int ToAbi(const settings::Abi& a, int v) {
    for (int i = 0; i < a.nCodes; ++i) if (int w = kUnset; FromAbi(a, a.codes[i].saved, w) && w == v) return a.codes[i].saved;
    return v;
}
// a receiver's setting under an interface integer: the value it names (Auto: the stored setting stays); false = not legal
inline constexpr bool Over(const settings::Abi& a, int code, int& stored) { int v = kUnset; if (!FromAbi(a, code, v)) return false; if (v != kUnset) stored = v; return true; }
// the engine level of a row value (the levels column, kLevels_<field>), the one list for every host. v is a value the row holds (every entry
// checks it: stored::Parse, FromKodi, pm_engine_open); one no word names would get Auto's
template <size_t N> constexpr int Level(const settings::Code (&c)[N], int row, int v) {
    for (const settings::Code& x : c) if (int w = kUnset; Parse(settings::kTable[row], std::string_view(x.word), w) && w == v) return x.saved;
    return v == kUnset ? c[0].saved : Level(c, row, kUnset);
}
// the GPU motion engine's level (gpu::Config::quality: 0 quarter-size, 1 half, 2 full-size vectors) of the PortableQuality setting
// (Auto, Fast, Balanced, High) in every host (user card 12-13: the speed words mean the same motion detail everywhere)
inline constexpr int MotionLevel(int quality) { return Level(settings::kLevels_portableQuality, settings::kRow_portableQuality, quality); }
// the CPU engine's quality (portable::Config::quality: 0 fast, 1 balanced) of a PortableQuality value, from the one levels list: balanced
// where the motion level is full (Auto, Balanced, High), as every host's CPU engine
inline constexpr int CpuLevel(int quality) { return MotionLevel(quality) >= 2 ? 1 : 0; }
// the portable engine interface (pm_engine_cfg): a HUD Lock code or quality the wire does not hold is refused for its row's Auto, rewritten
// in place (D-R1: the video keeps PushMPC; pm_engine_open tells the note once); hud = the HudLock row's value. "" = both held
inline std::string EngineCfgHeld(int& hudLock, int& quality, int& hud) {
    std::string note;
    if (!FromAbi(settings::kAbi_hudLock, hudLock, hud)) { note = "hud_lock " + std::to_string(hudLock); hud = kUnset; hudLock = ToAbi(settings::kAbi_hudLock, kUnset); }
    if (quality != kUnset && !Legal(settings::kTable[settings::kRow_portableQuality], quality)) { note += (note.empty() ? "quality " : ", quality ") + std::to_string(quality); quality = kUnset; }
    return note.empty() ? note : "pm_engine: " + note + " not known: Auto";
}
// a host's report of a value the wire found not legal: once per call site (each lambda its own flag), so it is never silent, never a flood
template <class Log> void TellOnce(bool legal, Log&& log) { static std::atomic<bool> told{false}; if (!legal && !told.exchange(true)) log(); }
// the row's value of an option word of a Kodi row (kKodiCodes_<field>); a word the Kodi row does not offer does not compile
consteval int Value(const settings::KodiRow& k, const char* w) {
    int i = 0;
    for (; i < k.nCodes; ++i) { const char *a = k.codes[i].word, *b = w; while (*a && *a == *b) ++a, ++b; if (*a == *b) break; }
    int v = kUnset; FromKodi(k, k.codes[i].saved, v); return v;
}
template <class C> bool Parse(const Row& r, std::basic_string_view<C> w, int& out) { return Parse(settings::kTable[r.desc], w, out); }
// the row's registry value name / plugin option (the settings table's key, ASCII; Name narrow, Key wide)
inline const char* Name(const Row& r) { return settings::kTable[r.desc].key; }
inline std::wstring Key(const Row& r) { const char* k = Name(r); return std::wstring(k, k + std::strlen(k)); }
// the row's canonical word for a pinned value (a number on a ranged row); empty = Auto or not legal (nothing stored)
inline std::string Word(const Row& r, int v) {
    const settings::Desc& d = settings::kTable[r.desc];
    if (!Legal(r, v)) return {};
    for (int i = 0; i < d.nWords; ++i) if (!d.words[i].means && d.words[i].v == v) return d.words[i].word;
    return std::to_string(v);
}

// the pinned value of each row (a user's word), else kUnset (Auto: the engine default, or the plan's own value by Choose)
template <class S> void Resolve(const S& s, int out[kRowCount]) {
    for (int i = 0; i < kRowCount; ++i) out[i] = Legal(kRows[i], s.*kMembers<S>[i]) ? s.*kMembers<S>[i] : kUnset;
}
// one setting's row: the user's pinned value, else Auto's own (kUnset: the engine default); true = Auto's own runs
template <class S> bool Choose(Values& v, const S& s, int S::* setting, int autoValue) {
    for (int i = 0; i < kRowCount; ++i) if (kMembers<S>[i] == setting) { const bool pin = Legal(kRows[i], s.*setting); v.v[i] = pin ? s.*setting : autoValue; return !pin && autoValue != kUnset; }
    return false;
}

// the run facts a target's gate reads (eabi_rules.h): the host compares under MayOf (uncertain = holding), the core gates on its own
using pushmpc::eabi::Facts; using pushmpc::eabi::MayOf; using pushmpc::eabi::Holds;

// one target's slice, in place (Raw), written (Put), and as compared (Slice: with a bit-set flag; reads 0 = unset when the bit is
// clear, its gate cannot hold in any run of the struct (MayOf), as the core's Resolve gates it, or the slice is at its core
// default def: a part slice sharing its bit with a sibling's pin is sent at def and compares as Auto; contract core_wire (5))
inline uint32_t Raw(const PushCoreSettings& p, const Target& t) { uint32_t v; std::memcpy(&v, reinterpret_cast<const char*>(&p) + t.offset, sizeof v); return v & t.mask; }
inline void Put(PushCoreSettings& p, const Target& t, uint32_t v) {
    uint32_t w;
    std::memcpy(&w, reinterpret_cast<const char*>(&p) + t.offset, sizeof w);
    w = (w & ~t.mask) | ((v << t.shift) & t.mask);
    std::memcpy(reinterpret_cast<char*>(&p) + t.offset, &w, sizeof w);
}
inline bool AtDef(const PushCoreSettings& p, const Target& t) { return t.def >= 0 && Raw(p, t) == ((uint32_t(t.def) << t.shift) & t.mask); }
inline uint64_t Slice(const PushCoreSettings& p, const Target& t) { return (p.extMask & t.bit) && Holds(t.gate, MayOf(p)) && !AtDef(p, t) ? Raw(p, t) | 0x100000000ull : 0u; }

// each row with a value: its bit set, its value in its slice; every other table slice at its def (0 without one) and every table
// bit cleared first. No gate here: a host sends every pin and the core's eabi::Resolve drops what its run does not use (contract
// core_wire (4)), so a host's later rewrite (NR or FG taken off) needs no re-Fill
inline void Fill(PushCoreSettings& p, const int core[kRowCount]) {
    for (const Row& r : kRows) for (int k = 0; k < r.nTargets; ++k) { Put(p, r.targets[k], r.targets[k].def > 0 ? uint32_t(r.targets[k].def) : 0u); p.extMask &= ~r.targets[k].bit; }
    for (int i = 0; i < kRowCount; ++i) if (core[i] != kUnset)
        for (int k = 0; k < kRows[i].nTargets; ++k) { Put(p, kRows[i].targets[k], uint32_t(core[i])); p.extMask |= kRows[i].targets[k].bit; }
}
// the graph part: every target that is not live (a change of one rebuilds); the live part: the rest (setSettings alone)
inline bool SameGraph(const PushCoreSettings& a, const PushCoreSettings& b) {
    for (const Row& r : kRows) for (int k = 0; k < r.nTargets; ++k)
        if (!r.targets[k].live && Slice(a, r.targets[k]) != Slice(b, r.targets[k])) return false;
    return true;
}
inline void CopyLive(PushCoreSettings& to, const PushCoreSettings& from) {   // every live row: its fills, then its core targets
    CopyLiveFills(to, from);
    for (const Row& r : kRows) for (int k = 0; k < r.nTargets; ++k) {
        const Target& t = r.targets[k];
        if (t.live) { Put(to, t, Raw(from, t) >> t.shift); to.extMask = (to.extMask & ~t.bit) | (from.extMask & t.bit); }
    }
}
// the log / graph key's part: " Key=value" per sent row (empty when nothing is pinned)
inline std::wstring KeyPart(const PushCoreSettings& p) {
    std::wstring k;
    for (const Row& r : kRows) {
        const Target& t = r.targets[0];
        if (Slice(p, t)) k += L" " + Key(r) + L"=" + std::to_wstring(Raw(p, t) >> t.shift);
    }
    return k;
}

} }  // namespace pm::wire

namespace pm {
// what a core without the feature cannot take, taken out (f, f2 = its pushcore_features(), pushcore_features2()): the ONE fit, for ToCore and for the hosts that
// translated before their core was open. The anime deband preset: Medium; HUD Lock: none (such a core composes Auto as On); DLSS SR: RTX VSR;
// P40: Animation Off's flash test alone (heldFrames 3): none
inline void FitCore(PushCoreSettings& p, uint32_t f, uint32_t f2)
{
    if (p.debandStrength == PUSHCORE_DEBAND_ANIME && !(f & PUSHCORE_FEATURE_ANIME_HOLD)) p.debandStrength = PUSHCORE_DEBAND_MEDIUM;
    if (!(f & PUSHCORE_FEATURE_HUD_LOCK)) p.hudLock = 0;
    if (p.srMethod == PUSHCORE_SR_METHOD_DLSS && !(f2 & PUSHCORE_FEATURE2_DLSS_SR)) p.srMethod = PUSHCORE_SR_METHOD_RTX;
    if (!(f2 & PUSHCORE_FEATURE2_SDR_CURVE)) { p.extMask &= ~PUSHCORE_EXT_SDR_CURVE; p.sdrCurveWhite = p.sdrCurveGain = p.sdrCurveGamma = p.sdrCurveAverage = 0; }
    if (p.heldFrames == PUSHCORE_HELD_FLASH_ONLY && !(f & PUSHCORE_FEATURE_FLASH_ONLY)) { p.heldFrames = 0; p.animationMode = 0; p.holdFlags = 0; }
}
}  // namespace pm
