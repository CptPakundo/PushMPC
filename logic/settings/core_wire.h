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

struct Facts { bool fg, vfg, sr, nr; };   // what the run has: frame generation, VFG as its method, an SR stage, NR
// the ONE derivation, for every host: from the graph its ToCore asks (multiplier after the host's ceiling, its FG backend, sr, nr)
inline Facts FactsOf(const PushCoreSettings& p) { const bool fg = p.multiplier > 1; return {fg, fg && p.fgBackend == PUSHCORE_FG_VFG, p.sr != 0, p.nr != 0}; }

// each row with a value whose target's gate holds: its bit set, its value in its slice (other slices of a shared field kept).
// Idempotent: every table slice and bit is cleared first, so Fill(p, core, FactsOf(p)) after a host's rewrite (NR or FG taken
// off a planned graph) IS the re-gate: the struct equals a fresh Fill with the rewritten facts (contract core_wire (5))
inline void Fill(PushCoreSettings& p, const int core[kRowCount], const Facts& f) {
    const bool on[size_t(Gate::Count)] = {true, f.fg, f.vfg, f.sr, f.nr};
    for (const Row& r : kRows) for (int k = 0; k < r.nTargets; ++k) {
        const Target& t = r.targets[k];
        uint32_t v;
        std::memcpy(&v, reinterpret_cast<const char*>(&p) + t.offset, sizeof v);
        v &= ~t.mask;
        std::memcpy(reinterpret_cast<char*>(&p) + t.offset, &v, sizeof v);
        p.extMask &= ~t.bit;
    }
    for (int i = 0; i < kRowCount; ++i) {
        if (core[i] == kUnset) continue;
        for (int k = 0; k < kRows[i].nTargets; ++k) {
            const Target& t = kRows[i].targets[k];
            if (!on[size_t(t.gate)]) continue;
            uint32_t v;
            std::memcpy(&v, reinterpret_cast<const char*>(&p) + t.offset, sizeof v);
            v = (v & ~t.mask) | ((uint32_t(core[i]) << t.shift) & t.mask);
            std::memcpy(reinterpret_cast<char*>(&p) + t.offset, &v, sizeof v);
            p.extMask |= t.bit;
        }
    }
}

// one target's slice, in place (Raw), and as compared: with a bit-set flag (bit clear: reads 0)
inline uint32_t Raw(const PushCoreSettings& p, const Target& t) { uint32_t v; std::memcpy(&v, reinterpret_cast<const char*>(&p) + t.offset, sizeof v); return v & t.mask; }
inline uint64_t Slice(const PushCoreSettings& p, const Target& t) { return (p.extMask & t.bit) ? Raw(p, t) | 0x100000000ull : 0u; }
// the graph part: every target that is not live (a change of one rebuilds); the live part: the rest (setSettings alone)
inline bool SameGraph(const PushCoreSettings& a, const PushCoreSettings& b) {
    for (const Row& r : kRows) for (int k = 0; k < r.nTargets; ++k)
        if (!r.targets[k].live && Slice(a, r.targets[k]) != Slice(b, r.targets[k])) return false;
    return true;
}
inline void CopyLive(PushCoreSettings& to, const PushCoreSettings& from) {
    for (const Row& r : kRows) for (int k = 0; k < r.nTargets; ++k) {
        const Target& t = r.targets[k];
        if (!t.live) continue;
        uint32_t a, b;
        std::memcpy(&a, reinterpret_cast<const char*>(&to) + t.offset, sizeof a);
        std::memcpy(&b, reinterpret_cast<const char*>(&from) + t.offset, sizeof b);
        a = (a & ~t.mask) | (b & t.mask);
        std::memcpy(reinterpret_cast<char*>(&to) + t.offset, &a, sizeof a);
        to.extMask = (to.extMask & ~t.bit) | (from.extMask & t.bit);
    }
}
// the log / graph key's part: " Key=value" per sent row (empty when nothing is pinned)
inline std::wstring KeyPart(const PushCoreSettings& p) {
    std::wstring k;
    for (const Row& r : kRows) {
        const Target& t = r.targets[0];
        if (p.extMask & t.bit) k += std::format(L" {}={}", std::wstring(settings::kTable[r.desc].key, settings::kTable[r.desc].key + std::strlen(settings::kTable[r.desc].key)), Raw(p, t) >> t.shift);
    }
    return k;
}

} }  // namespace pm::wire
