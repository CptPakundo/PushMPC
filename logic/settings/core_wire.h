// The ONE settings -> core wire (WIRE-A1 design s2): the rows of schema/settings.json with a `core` column, generated into
// core_wire_table.h, carry a setting into pushcore's E-ABI block. Pure (no OS, no filter): Resolve reads pm::Settings (S)
// through the generated member list; Fill writes a PushCoreSettings. Auto (kUnset) sends nothing: the bit stays clear and
// the slice zero, so default settings give the struct every host built before the wire. The core's eabi::Resolve stays the
// one clamp; the contract (tests/contract/core_wire.cpp) proves every word of the table survives it.
#pragma once
#include <cstring>
#include "core_wire_table.h"
#include "settings_table.h"

namespace pm { namespace wire {

inline constexpr int kUnset = -1;   // Auto: the row sends nothing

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

// each row with a value whose target's gate holds: its bit set, its value in its slice (other slices of a shared field kept)
inline void Fill(PushCoreSettings& p, const int core[kRowCount], const Facts& f) {
    const bool on[size_t(Gate::Count)] = {true, f.fg, f.vfg, f.sr, f.nr};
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

} }  // namespace pm::wire
