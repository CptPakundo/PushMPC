// Module "core_wire": the settings -> core wire (logic/settings/core_wire.h over the generated core_wire_table.h) against the
// core's E-ABI rule (pushmpc/eabi_settings.h ClampMask + Resolve), one pass over every row and word: (1) all Auto = the struct
// every host sent before the wire, byte for byte (a default Values too); (2) each legal value sets exactly its row's bits, survives ClampMask (a struct
// ending at a target's field keeps its bit, one byte short drops it) and comes back from eabi::Resolve in its slice, every other byte
// untouched, the graph compare (SameGraph) sees it and the graph key (KeyPart) prints it raw; a value past the row's largest never comes back as itself; (3) an impl row = its core slot (type, shift,
// providers in order); (4) a target whose gate fact is false sends nothing, and the core's own gate (eabi::Gated in Resolve) drops it from
// a struct filled under every fact; (5) a host's rewrite needs no re-gate call.
#include "logic_test.h"
#include "../../filter/src/PushMpcSettings.h"
#include "logic/settings/core_wire.h"
#include "pushmpc/include/pushmpc/eabi_settings.h"
#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

namespace {
namespace ea = pushmpc::eabi;
namespace w = pm::wire;
// what the core resolved, as the field word it read (the one hand list: a reader per E-ABI field)
constexpr ea::Facts kAll{true, true, true, true, true};
uint32_t ReadBack(const PushCoreSettings& p, size_t at, const ea::Facts& f = kAll) {
    const ea::Resolved r = ea::Resolve(p, f, true, false);               // RTX VSR on NVIDIA, no enlargement: every other core gate open
    uint32_t impl = 0;
    for (size_t i = 0; i < size_t(ea::Impl::Count); ++i) impl |= uint32_t(r.impl[i] + 1) << ea::kImplSlots[i].shift;
    const std::pair<size_t, uint32_t> fields[] = {{offsetof(PushCoreSettings, vfgFlowRes), r.vfgFlowRes},
        {offsetof(PushCoreSettings, vfgHighFlowRes), r.vfgHighFlowRes}, {offsetof(PushCoreSettings, vfgMixed), uint32_t(r.vfgQualityCap > 2) | uint32_t(r.fastFallback) << 1},
        {offsetof(PushCoreSettings, vsrStrength), r.vsrStrength}, {offsetof(PushCoreSettings, smartSr), r.smartSr}, {offsetof(PushCoreSettings, deblur), r.deblurTier},
        {offsetof(PushCoreSettings, fsrSharpness), r.fsrSharpness}, {offsetof(PushCoreSettings, nisSharpness), r.nisSharpness},
        {offsetof(PushCoreSettings, fgGuards), uint32_t(r.antiFlicker) | uint32_t(r.borderGuard) << 1}, {offsetof(PushCoreSettings, hudProtect), r.hudProtect},
        {offsetof(PushCoreSettings, videoDenoise), r.videoDenoise}, {offsetof(PushCoreSettings, implPick), impl},
        {offsetof(PushCoreSettings, flowQuality), r.flowQuality}, {offsetof(PushCoreSettings, nvidiaFlowGrid), r.nvidiaFlowGrid},
        {offsetof(PushCoreSettings, amdFlowHalfRes), r.amdFlowHalfRes},
        {offsetof(PushCoreSettings, nrHdrProtect), uint32_t(ea::ResolveNr(ea::Gated(p, f)).hdrProtect)}};   // ResolveNr runs only on an NR graph
    for (auto& [o, v] : fields) if (o == at) return v;
    return ~0u;   // a field without a reader fails every comparison
}
uint32_t Word(const PushCoreSettings& p, size_t at) { uint32_t v; std::memcpy(&v, reinterpret_cast<const char*>(&p) + at, sizeof v); return v; }
}  // namespace

LOGIC_MODULE(core_wire) {
    PushCoreSettings zero{}, p;
    zero.structSize = sizeof zero;
    zero.multiplier = 2; zero.fgBackend = PUSHCORE_FG_VFG; zero.sr = zero.nr = 1;   // a graph with every fact (FactsOf): every gate holds
    w::Values core;                                                              // (1) a default Values (Choice{}) = all Auto
    auto fill = [&](const w::Facts& f) { p = zero; w::Fill(p, core.v, f); };
    fill(kAll);
    CHECK(std::memcmp(&p, &zero, sizeof p) == 0);
    w::Resolve(pm::Settings{}, core.v);
    CHECK(core == w::Values{});
    w::Values pin;
    for (int i = 0; i < w::kRowCount; ++i) {
        const w::Row& r = w::kRows[i];
        const pm::settings::Desc& d = pm::settings::kTable[r.desc];
        std::vector<int> values;                                                 // the row's words (not Auto, not aliases), then its range
        for (int j = 0; j < d.nWords; ++j) if (!d.words[j].means && int(d.words[j].v) != w::kUnset) values.push_back(int(d.words[j].v));
        for (int v = int(d.lo); d.ranged && v <= int(d.hi); ++v) values.push_back(v);
        pin.v[i] = values.front();                                               // (5)'s pin: the row's first legal value
        uint32_t bits = 0;
        for (int k = 0; k < r.nTargets; ++k) bits |= r.targets[k].bit;
        for (int v : values) {                                                   // (2) through the settings member and Resolve
            pm::Settings s{};
            s.*w::kMembers<pm::Settings>[i] = v;
            w::Resolve(s, core.v);
            fill(kAll);
            PushCoreSettings rest = p;
            rest.extMask = 0;
            const std::wstring key = std::wstring(d.key, d.key + std::strlen(d.key)) + L"=" + std::to_wstring(v) + L" ";   // the key text: the raw value
            bool ok = core.v[i] == v && p.extMask == bits && ea::ClampMask(bits, sizeof p) == bits && !w::SameGraph(p, zero)   // a pin rebuilds
                      && (w::KeyPart(p) + L" ").find(L" " + key) != std::wstring::npos;
            for (int k = 0; k < r.nTargets; ++k) {
                const w::Target& t = r.targets[k];
                ok = ok && Word(p, t.offset) == uint32_t(v) << t.shift && (ReadBack(p, t.offset) & t.mask) == uint32_t(v) << t.shift
                     && ea::ClampMask(t.bit, uint32_t(t.offset + sizeof(uint32_t))) == t.bit
                     && ea::ClampMask(t.bit, uint32_t(t.offset + sizeof(uint32_t) - 1)) == 0;
                std::memset(reinterpret_cast<char*>(&rest) + t.offset, 0, sizeof(uint32_t));
            }
            CHECK(ok && std::memcmp(&rest, &zero, sizeof rest) == 0);
        }
        const uint32_t over = uint32_t(*std::max_element(values.begin(), values.end()) + 1);
        for (int k = 0; k < r.nTargets; ++k) {
            const w::Target& t = r.targets[k];
            const uint32_t raw = over << t.shift;
            if ((raw & t.mask) == raw) {                                         // fits the slice (else Fill masks it)
                PushCoreSettings bad = zero;
                bad.extMask = t.bit;
                std::memcpy(reinterpret_cast<char*>(&bad) + t.offset, &raw, sizeof raw);
                CHECK((ReadBack(bad, t.offset) & t.mask) != raw);
            }
            if (t.gate == w::Gate::None) continue;                               // (4) core = the row's last value
            bool on[size_t(w::Gate::Count)] = {true, true, true, true, true, true};
            on[size_t(t.gate)] = false;
            const ea::Facts f{on[size_t(w::Gate::Fg)], on[size_t(w::Gate::Vfg)], on[size_t(w::Gate::Sr)], on[size_t(w::Gate::Nr)], on[size_t(w::Gate::Flow)]};
            fill(f);
            bool ok = (p.extMask & t.bit) == 0 && Word(p, t.offset) == 0;
            // the core's gate (eabi::Resolve, the one entry; hosts that skip the wire included): the struct filled under every fact
            // reaches the core under f: its slice reads Auto, its bit dropped unless another row's slice of that bit holds
            fill(kAll);
            const PushCoreSettings g = ea::Gated(p, f), every = ea::Gated(p, kAll);
            bool other = false;
            for (const w::Row& o : w::kRows) for (int j = 0; j < o.nTargets; ++j)
                other = other || (&o != &r && o.targets[j].bit == t.bit && ea::Holds(o.targets[j].gate, f));
            CHECK(ok && w::Raw(p, t) != 0 && std::memcmp(&every, &p, sizeof p) == 0 && w::Raw(g, t) == 0
                  && ((g.extMask & t.bit) != 0) == other && (other || !(ea::Resolve(p, f, true, false).mask & t.bit)));
        }
        if (!r.implType) continue;                                               // (3)
        bool same = false;
        for (const ea::ImplSlot& slot : ea::kImplSlots) {
            if (std::string(slot.type) != r.implType) continue;
            int n = 0;
            while (n < int(std::size(slot.providers)) && slot.providers[n]) ++n;
            same = r.nTargets == 1 && r.targets[0].shift == slot.shift && n == r.nProviders && int(values.size()) == n;
            for (int j = 0; same && j < n; ++j) same = std::string(slot.providers[j]) == r.providers[j] && values[j] == j + 1;
        }
        CHECK(same);
    }
    // (5) no re-gate call in any host: every row pinned (its first legal value), filled under all facts; a host's rewrite takes one
    // fact off the struct itself (FG: multiplier 1; VFG: another backend; SR; NR) and sends it as is. Against a fresh Fill with those
    // facts: the same graph compare, graph key and core resolve (every table slice as read back); FG off -> the core gets no HUD
    // protect bit although the stale struct carries it (IMPL_PICK stays via ImplNis on SR); NR off -> no NR HDR protect bit
    for (int off = 0; off <= 4; ++off) {                                         // off 0: no rewrite
        PushCoreSettings q = zero;
        q.multiplier = off == 1 ? 1 : 2; q.fgBackend = off == 2 ? PUSHCORE_FG_DLSSG : PUSHCORE_FG_VFG; q.sr = off != 3; q.nr = off != 4;
        PushCoreSettings planned = q;
        planned.multiplier = 2; planned.fgBackend = PUSHCORE_FG_VFG; planned.sr = planned.nr = 1;
        w::Fill(planned, pin.v, w::FactsOf(planned));
        planned.multiplier = q.multiplier; planned.fgBackend = q.fgBackend; planned.sr = q.sr; planned.nr = q.nr;   // the rewrite
        w::Fill(q, pin.v, w::FactsOf(q));
        const ea::Facts f = ea::FactsOf(q);
        bool same = w::SameGraph(planned, q) && w::SameGraph(q, planned) && w::KeyPart(planned) == w::KeyPart(q)
                    && ea::Resolve(planned, f, true, false).mask == ea::Resolve(q, f, true, false).mask;
        for (const w::Row& r : w::kRows) for (int k = 0; k < r.nTargets; ++k)
            same = same && ReadBack(planned, r.targets[k].offset, f) == ReadBack(q, r.targets[k].offset, f);
        const uint32_t sent = ea::Gated(planned, f).extMask;
        CHECK(same && (off != 1 || ((planned.extMask & PUSHCORE_EXT_HUD_PROTECT) && !(sent & PUSHCORE_EXT_HUD_PROTECT) && (sent & PUSHCORE_EXT_IMPL_PICK)))
              && (off != 4 || ((planned.extMask & PUSHCORE_EXT_NR_HDR_PROTECT) && !(sent & PUSHCORE_EXT_NR_HDR_PROTECT))));
    }
    // (6) the flow fact (OfRun, the engine's flowUsed over what the core sets): fg, FG method, sr, SR method, nr, border guard pinned -> flow
    struct { bool fg; uint32_t fgm; bool sr; uint32_t srm; bool nr, guard, flow; } const kFlow[] = {
        {false, PUSHCORE_FG_VFG, false, 0, false, false, false}, {true, PUSHCORE_FG_VFG, true, 0, false, false, false},
        {false, PUSHCORE_FG_VFG, false, 0, true, false, true}, {false, PUSHCORE_FG_VFG, true, PUSHCORE_SR_METHOD_FSR, false, false, true},
        {false, PUSHCORE_FG_VFG, true, PUSHCORE_SR_METHOD_XESS, false, false, true}, {true, PUSHCORE_FG_DLSSG, false, 0, false, false, true},
        {true, PUSHCORE_FG_PUSHFLOW, false, 0, false, false, false}, {true, PUSHCORE_FG_VFG, false, 0, false, true, true},
        {false, PUSHCORE_FG_DLSSG, false, 0, false, true, false}};
    for (const auto& c : kFlow) {
        PushCoreSettings g = zero;
        g.extMask = c.guard ? PUSHCORE_EXT_FG_GUARDS : 0; g.fgGuards = 2;
        CHECK(ea::OfRun(g, c.fg, c.fgm, c.sr, c.srm, c.nr).flow == c.flow);
    }
}
