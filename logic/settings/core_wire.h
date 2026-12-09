// The ONE settings -> core wire (WIRE-A1 design s2): the rows of schema/settings.json with a `core` column, generated into
// core_wire_table.h, carry a setting into pushcore's E-ABI block. Pure (no OS, no filter): Resolve reads pm::Settings (S)
// through the generated member list; Fill writes a PushCoreSettings. Auto (kUnset) sends nothing: the bit stays clear and
// the slice zero, so default settings give the struct every host built before the wire. The core's eabi::Resolve stays the
// one clamp; the contract (tests/contract/core_wire.cpp) proves every word of the table survives it.
#pragma once
#include <cstring>
#include <format>
#include <string>
#include "core_wire_table.h"
#include "../../pushmpc/include/pushmpc/eabi_settings.h"
#include "settings_table.h"

namespace pm { namespace wire {

inline constexpr int kUnset = -1;   // Auto: the row sends nothing
// a run's value per row; its constructor fills kUnset, so a `{}` (Choice{}, Values{}) sends nothing, never 0 (= every bit)
struct Values { int v[kRowCount]; constexpr Values() : v{} { for (int& x : v) x = kUnset; } bool operator==(const Values&) const = default; };

// a value the row's words or range allow (Auto excluded)
inline bool Legal(const Row& r, int v) {
    const settings::Desc& d = settings::kTable[r.desc];
    if (v == kUnset) return false;
    for (int i = 0; i < d.nWords; ++i) if (!d.words[i].means && d.words[i].v == v) return true;
    return d.ranged && d.lo <= v && v <= d.hi;
}

// the pinned value of each row (a user's word), else kUnset (Auto: the engine default; policy values join here, round B1)
template <class S> void Resolve(const S& s, int out[kRowCount]) {
    for (int i = 0; i < kRowCount; ++i) out[i] = Legal(kRows[i], s.*kMembers<S>[i]) ? s.*kMembers<S>[i] : kUnset;
}

// the run facts a target's gate reads (eabi_settings.h): the host compares under MayOf (uncertain = holding), the core gates on its own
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
inline void CopyLive(PushCoreSettings& to, const PushCoreSettings& from) {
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
        if (Slice(p, t)) k += std::format(L" {}={}", std::wstring(settings::kTable[r.desc].key, settings::kTable[r.desc].key + std::strlen(settings::kTable[r.desc].key)), Raw(p, t) >> t.shift);
    }
    return k;
}

} }  // namespace pm::wire
