// Module "core_wire": the settings -> core wire (logic/settings/core_wire.h over the generated core_wire_table.h) against the
// core's E-ABI rule (pushcore_abi.h ClampMask + logic/settings/eabi_rules.h Resolve), one pass over every row and word: (1) all Auto = the struct
// every host sent before the wire, byte for byte (a default Values too); (2) each legal value sets exactly its row's bits, survives ClampMask (a struct
// ending at a target's field keeps its bit, one byte short drops it) and comes back from eabi::Resolve in its slice, every other byte
// untouched, the graph compare (SameGraph) sees it and the graph key (KeyPart) prints it raw; a value past the row's largest never comes back as itself; (3) an impl row = its core slot (type, shift,
// providers in order); (4) a host sends every pin (Fill takes no facts) and the core's own gate (eabi::Gated in Resolve) drops a target
// whose gate fact is false; (5) a part slice at its def (bit set by a sibling) resolves as
// the bit clear and compares as unset (a pin at def too: (2) counts 4 such words); (6) the flow fact as run (OfRun) and as a host compares it (MayOf: uncertain = holding);
// (7) an outside integer (a Kodi saved code, an engine interface's) decodes when listed and round-trips through ToAbi; one no word, code or range names is not legal and leaves the value alone;
// the Kodi rows whose Auto moved to kAuto still read Kodi's saved 0 as Auto (pages saved by older versions); (8) the quality words'
// motion level, one list for every host (user card 12-13: mpv's, Auto 2, Fast 1, Balanced 2, High 2); (9) the portable engine interface's;
// (10) the core's intake of that struct (eabi::Intake): defaults by size, the size copy, the E-ABI clamp, the HDR curve id, the grain clamp.
#include "logic_test.h"
#include "../../logic/settings/settings.h"
#include "logic/settings/core_intake.h"
#include "logic/settings/core_wire.h"
#include "logic/settings/eabi_rules.h"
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
uint32_t ReadBack(const PushCoreSettings& p, size_t at) {
    const ea::Facts& f = kAll;
    const ea::Resolved r = ea::Resolve(p, f, true, false);               // RTX VSR on NVIDIA, no enlargement: every other core gate open
    uint32_t impl = 0;
    for (size_t i = 0; i < size_t(ea::Impl::Count); ++i) impl |= uint32_t(r.impl[i] + 1) << ea::kImplSlots[i].shift;
    const std::pair<size_t, uint32_t> fields[] = {{offsetof(PushCoreSettings, vfgFlowRes), r.vfgFlowRes},
        {offsetof(PushCoreSettings, vfgHighFlowRes), r.vfgHighFlowRes}, {offsetof(PushCoreSettings, vfgMixed), uint32_t(r.vfgQualityCap > 2)}, {offsetof(PushCoreSettings, vfgFast), uint32_t(r.fastFallback)},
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
    zero.multiplier = 2; zero.fgBackend = PUSHCORE_FG_VFG; zero.sr = zero.nr = 1;   // a graph with every fact (MayOf): every gate holds
    w::Values core;                                                              // (1) a default Values (Choice{}) = all Auto
    auto fill = [&]() { p = zero; w::Fill(p, core.v); };
    fill();
    CHECK(std::memcmp(&p, &zero, sizeof p) == 0);
    w::Resolve(pm::Settings{}, core.v);
    CHECK(core == w::Values{});
    int atDef = 0;
    for (int i = 0; i < w::kRowCount; ++i) {
        const w::Row& r = w::kRows[i];
        const pm::settings::Desc& d = pm::settings::kTable[r.desc];
        std::vector<int> values;                                                 // the row's words (not Auto, not aliases), then its range
        for (int j = 0; j < d.nWords; ++j) if (!d.words[j].means && int(d.words[j].v) != w::kUnset) values.push_back(int(d.words[j].v));
        for (int v = int(d.lo); d.ranged && v <= int(d.hi); ++v) values.push_back(v);
        uint32_t bits = 0;
        for (int k = 0; k < r.nTargets; ++k) bits |= r.targets[k].bit;
        for (int v : values) {                                                   // (2) through the settings member and Resolve
            pm::Settings s{};
            s.*w::kMembers<pm::Settings>[i] = v;
            w::Resolve(s, core.v);
            fill();
            PushCoreSettings rest = p;
            rest.extMask = 0;
            const std::wstring key = std::wstring(d.key, d.key + std::strlen(d.key)) + L"=" + std::to_wstring(v) + L" ";   // the key text: the raw value
            bool at = true;                                                      // a pin at its targets' def compares as Auto
            for (int k = 0; k < r.nTargets; ++k) at = at && w::AtDef(p, r.targets[k]);
            atDef += at;
            bool ok = core.v[i] == v && p.extMask == bits && ea::ClampMask(bits, sizeof p) == bits && w::SameGraph(p, zero) == at   // a pin rebuilds
                      && ((w::KeyPart(p) + L" ").find(L" " + key) != std::wstring::npos) != at;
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
            // the host sends it whatever the facts; the core's gate (eabi::Resolve, the one entry; hosts that skip the wire included)
            // under f: its slice reads Auto, its bit dropped unless another row's slice of that bit holds
            fill();
            const PushCoreSettings g = ea::Gated(p, f), every = ea::Gated(p, kAll);
            bool other = false;
            for (const w::Row& o : w::kRows) for (int j = 0; j < o.nTargets; ++j)
                other = other || (&o != &r && o.targets[j].bit == t.bit && ea::Holds(o.targets[j].gate, f));
            // the host's compare (the target's Slice under MayOf, what SameGraph / KeyPart read): nothing on -> the pin does not count;
            // SR alone, asked RTX VSR (may run as FSR) -> SR and flow pins count
            PushCoreSettings x = p, y = zero;
            x.multiplier = y.multiplier = 1; x.sr = y.sr = x.nr = y.nr = 0;
            const bool none = w::Slice(x, t) == w::Slice(y, t);
            x.sr = y.sr = 1; x.srMethod = y.srMethod = PUSHCORE_SR_METHOD_RTX;
            const bool rtx = (w::Slice(x, t) == w::Slice(y, t)) == !(t.gate == w::Gate::Sr || t.gate == w::Gate::Flow);
            CHECK(none && rtx && (p.extMask & t.bit) && w::Raw(p, t) != 0 && std::memcmp(&every, &p, sizeof p) == 0 && w::Raw(g, t) == 0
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
    CHECK(atDef == 3);                                                           // Off on the two guards and VfgMixedTiers (a pin on its own bit never is)
    // (5) a part slice at its def, its bit set by a sibling's pin, resolves as the bit clear (the core's field word, every gate open)
    for (const w::Row& r : w::kRows) for (int k = 0; k < r.nTargets; ++k) {
        const w::Target& t = r.targets[k];
        if (t.def < 0) continue;
        PushCoreSettings a = zero;
        a.extMask = t.bit;
        for (const w::Row& o : w::kRows) for (int j = 0; j < o.nTargets; ++j) if (o.targets[j].bit == t.bit) w::Put(a, o.targets[j], uint32_t(o.targets[j].def));
        CHECK(ReadBack(a, t.offset) == ReadBack(zero, t.offset) && !w::Slice(a, t));
    }
    // (6) the flow fact (OfRun, the engine's flowUsed over what the core sets): fg, FG method, sr, SR method, nr, border guard pinned
    // -> flow as run, and as a host compares the same asked graph (MayOf: any FG may run, every SR but NIS may run as FSR; vfg = fg)
    struct { bool fg; uint32_t fgm; bool sr; uint32_t srm; bool nr, guard, flow, may; } const kFlow[] = {
        {false, PUSHCORE_FG_VFG, false, 0, false, false, false, false}, {true, PUSHCORE_FG_VFG, true, 0, false, false, false, true},
        {false, PUSHCORE_FG_VFG, false, 0, true, false, true, true}, {false, PUSHCORE_FG_VFG, true, PUSHCORE_SR_METHOD_FSR, false, false, true, true},
        {false, PUSHCORE_FG_VFG, true, PUSHCORE_SR_METHOD_XESS, false, false, true, true}, {true, PUSHCORE_FG_DLSSG, false, 0, false, false, true, true},
        {true, PUSHCORE_FG_PUSHFLOW, false, 0, false, false, false, true}, {true, PUSHCORE_FG_VFG, false, 0, false, true, true, true},
        {false, PUSHCORE_FG_DLSSG, false, 0, false, true, false, false}, {false, PUSHCORE_FG_VFG, true, PUSHCORE_SR_METHOD_RTX, false, false, false, true},
        {false, PUSHCORE_FG_VFG, true, PUSHCORE_SR_METHOD_NIS, false, false, false, false}, {false, PUSHCORE_FG_VFG, true, PUSHCORE_SR_METHOD_IVSR, false, false, false, true},
        {false, PUSHCORE_FG_VFG, true, PUSHCORE_SR_METHOD_ZLUDA_VSR, false, false, false, true}, {false, PUSHCORE_FG_VFG, true, PUSHCORE_SR_METHOD_PMML, false, false, false, true}};
    for (const auto& c : kFlow) {
        PushCoreSettings g = zero;
        g.extMask = c.guard ? PUSHCORE_EXT_FG_GUARDS : 0; g.fgGuards = 2;
        g.multiplier = c.fg ? 2 : 1; g.fgBackend = c.fgm; g.sr = c.sr; g.srMethod = c.srm; g.nr = c.nr;
        const ea::Facts may = ea::MayOf(g);
        CHECK(ea::OfRun(g, c.fg, c.fgm, c.sr, c.srm, c.nr).flow == c.flow && may.flow == c.may && may.vfg == c.fg);
    }
    namespace st = pm::settings;                                                 // (7)
    for (const st::KodiRow* k : st::kKodi) {
        for (int x : {-2, 1 << 20}) { int v = -99; CHECK(!w::FromKodi(*k, x, v) && v == -99); }
        for (int i = 0; i < k->nCodes; ++i) { int v = -99; CHECK(w::FromKodi(*k, k->codes[i].saved, v) && v != -99); }
    }
    for (const st::KodiRow* k : {&st::kKodi_kodiUpscale, &st::kKodi_kodiEngine, &st::kKodi_kodiDisplayHz, &st::kKodi_portableThreads}) { int v = -99; CHECK(w::FromKodi(*k, 0, v) && v == w::kUnset); }
    CHECK(w::MotionLevel(w::kUnset) == 2 && w::MotionLevel(0) == 1 && w::MotionLevel(1) == 2 && w::MotionLevel(2) == 2);   // (8)
    for (int q : {7, -2}) { int h = 99, v = q, hud = 3;   // (9) D-R1: an engine interface's unknown HUD Lock code / quality runs as its row's Auto, named
        CHECK(w::EngineCfgHeld(h, v, hud) == "pm_engine: hud_lock 99, quality " + std::to_string(q) + " not known: Auto" && hud == w::kUnset && h == w::ToAbi(st::kAbi_hudLock, w::kUnset) && v == w::kUnset && w::CpuLevel(v) == 1); }
    CHECK(w::CpuLevel(0) == 0 && w::CpuLevel(1) == 1 && w::CpuLevel(2) == 1);   // (9) the CPU engine's quality of the held values
    for (const st::Abi* a : {&st::kAbi_smoother, &st::kAbi_hudLock}) {
        int stored = -99; CHECK(!w::Over(*a, 1 << 20, stored) && stored == -99);
        for (int i = 0; i < a->nCodes; ++i) { int v = -99; CHECK(w::FromAbi(*a, a->codes[i].saved, v) && w::ToAbi(*a, v) == a->codes[i].saved); }
    }
    PushCoreSettings in{}, out{};                                                // (10) the core's intake (eabi::Intake)
    in.structSize = PUSHCORE_SETTINGS_SIZE_BASE - 1;
    CHECK(!ea::Intake(&in, out) && !ea::Intake(nullptr, out));                   // older than the base block: refused
    std::memset(&in, 0xAB, sizeof in); in.structSize = PUSHCORE_SETTINGS_SIZE_BASE;   // bytes past the size never read: defaults
    CHECK(ea::Intake(&in, out) && out.structSize == sizeof out && out.multiplier == in.multiplier && out.srFamily == PUSHCORE_SR_FAMILY_STANDARD
          && out.fgBackend == PUSHCORE_FG_VFG && out.srMethod == PUSHCORE_SR_METHOD_RTX && out.cutGuard == 1 && out.debandStrength == PUSHCORE_DEBAND_MEDIUM
          && out.extMask == 0 && out.hdrCurve[0] == 0 && out.grainStrength == PUSHCORE_GRAIN_STRENGTH_DEFAULT);
    in = zero; in.structSize = PUSHCORE_SETTINGS_SIZE_NR_HDR;                    // E-ABI clamp: a bit past the caller's size dropped
    in.extMask = PUSHCORE_EXT_HDR_CURVE | PUSHCORE_EXT_VFG_FLOW;
    CHECK(ea::Intake(&in, out) && out.extMask == PUSHCORE_EXT_VFG_FLOW);
    in = zero; std::memset(in.hdrCurve, 'x', sizeof in.hdrCurve); in.hdrCurvePeakNits = 1000;   // HDR curve id: bit clear = off
    CHECK(ea::Intake(&in, out) && out.hdrCurve[0] == 0 && out.hdrCurvePeakNits == 0);
    in.extMask = PUSHCORE_EXT_HDR_CURVE;                                         // bit set: kept, terminated
    CHECK(ea::Intake(&in, out) && out.hdrCurve[0] == 'x' && out.hdrCurve[sizeof out.hdrCurve - 1] == 0 && out.hdrCurvePeakNits == 1000);
    in = zero; in.grainRemoval = 3; in.grainStrength = 5.0f;                     // grain: removal 0..2, strength in range else the default
    CHECK(ea::Intake(&in, out));
    CHECK_EQ(out.grainRemoval, 0);
    CHECK(out.grainStrength == PUSHCORE_GRAIN_STRENGTH_DEFAULT);
    in.grainRemoval = 2; in.grainStrength = 1.0f;
    CHECK(ea::Intake(&in, out) && out.grainRemoval == 2 && out.grainStrength == 1.0f);
}
