// Module "core_wire": the settings -> core wire (logic/settings/core_wire.h over the generated core_wire_table.h) against the
// core's E-ABI rule (logic/settings/eabi_rules.h Resolve), one pass over every row and word: (1) all Auto = the struct
// every host sent before the wire, byte for byte (a default Values too); (2) each legal value sets exactly its row's bits
// and comes back from eabi::Resolve in its slice, every other byte
// untouched, the graph compare (SameGraph) sees it and the graph key (KeyPart) prints it raw; a value past the row's largest never comes back as itself; (3) an impl row = its core slot (type, shift,
// providers in order); (4) a host sends every pin (Fill takes no facts) and the core's own gate (eabi::Gated in Resolve) drops a target
// whose gate fact is false; (5) a part slice at its def (bit set by a sibling) resolves as
// the bit clear and compares as unset (a pin at def too: (2) counts 4 such words); (6) the flow fact as run (OfRun) and as a host compares it (MayOf: uncertain = holding);
// (7) an outside integer (a Kodi saved code, an engine interface's) decodes when listed and round-trips through ToAbi; one no word, code or range names is not legal and leaves the value alone;
// the Kodi rows whose Auto moved to kAuto still read Kodi's saved 0 as Auto (pages saved by older versions); (8) the quality words'
// motion level, one list for every host (user card 12-13: mpv's, Auto 2, Fast 1, Balanced 2, High 2); (9) the portable engine interface's;
// (10) the core's intake of that struct (eabi::Intake): a short struct, an unknown bit, the HDR curve id, the grain clamp.
#include "logic_test.h"
#include "../../logic/settings/settings.h"
#include "logic/auto/methods.h"   // CoreFg, CoreSrMethod, UpscalerOfCore: pushcore's numbers (0)
#include "logic/settings/core_intake.h"
#include "logic/settings/core_wire.h"
#include "logic/settings/eabi_rules.h"
#include "logic/settings/same_graph.h"   // GraphPart, LiveSame (14)
#include "logic/settings/core_fill.h"   // NrFillCore: an Auto preset's dials as every pushcore host fills them (13)
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

// (0) at compile time: the extension bits have no gap, and the settings start with their size (what a first 1.0 layout holds stays where it is)
static_assert((PUSHCORE_EXT_ALL & (PUSHCORE_EXT_ALL + 1)) == 0 && offsetof(PushCoreSettings, structSize) == 0 && PUSHCORE_NR_SIZE_REALTIME == 0u && PUSHCORE_GRAIN_STRENGTH_DEFAULT == 0.5f, "the extension block");
// ... and pushcore's number of every FgMethod (methods.h CoreFg at 2x) and Upscaler (CoreSrMethod, back through UpscalerOfCore): a wrong row stops the build at its own line
// (VfgEma and Upscaler::Off have no row: only a hand-typed store says them, for the portable engines; neither reaches pushcore)
constexpr bool CoreNumberOk(pm::FgMethod m, uint32_t core, uint32_t abi) { return pm::CoreFg(m, 2) == core && core == abi; }
constexpr bool CoreNumberOk(pm::Upscaler u, uint32_t core, uint32_t abi) {
    return pm::CoreSrMethod(u) == core && core == abi && (u == pm::Upscaler::Auto || pm::UpscalerOfCore(core) == u); }
#define CORE_NUMBER(m, core, abi) static_assert(CoreNumberOk(pm::m, core, abi), #m " is pushcore's " #core " (" #abi ")");
CORE_NUMBER(FgMethod::Auto, PUSHCORE_FG_VFG, 0u) CORE_NUMBER(FgMethod::Vfg, PUSHCORE_FG_VFG, 0u) CORE_NUMBER(FgMethod::Dlssg, PUSHCORE_FG_DLSSG, 1u)
CORE_NUMBER(FgMethod::PushFlow, PUSHCORE_FG_PUSHFLOW, 2u) CORE_NUMBER(FgMethod::Fsr, PUSHCORE_FG_FSR, 3u) CORE_NUMBER(FgMethod::AmdFrc, PUSHCORE_FG_AMDFRC, 4u)
CORE_NUMBER(FgMethod::Nvof, PUSHCORE_FG_NVOF, 5u) CORE_NUMBER(FgMethod::XeFg, PUSHCORE_FG_XEFG, 6u) CORE_NUMBER(FgMethod::Vpl, PUSHCORE_FG_VPL, 7u)
CORE_NUMBER(FgMethod::HelixFg, PUSHCORE_FG_HELIXFG, 8u)
CORE_NUMBER(Upscaler::Auto, PUSHCORE_SR_METHOD_RTX, 0u) CORE_NUMBER(Upscaler::Rtx, PUSHCORE_SR_METHOD_RTX, 0u) CORE_NUMBER(Upscaler::Fsr, PUSHCORE_SR_METHOD_FSR, 1u)
CORE_NUMBER(Upscaler::Nis, PUSHCORE_SR_METHOD_NIS, 2u) CORE_NUMBER(Upscaler::Xess, PUSHCORE_SR_METHOD_XESS, 3u) CORE_NUMBER(Upscaler::IntelVsr, PUSHCORE_SR_METHOD_IVSR, 4u)
CORE_NUMBER(Upscaler::Anime, PUSHCORE_SR_METHOD_PMML, 6u) CORE_NUMBER(Upscaler::Dlss, PUSHCORE_SR_METHOD_DLSS, 8u)
#undef CORE_NUMBER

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
        {offsetof(PushCoreSettings, videoDenoise), r.videoDenoise}, {offsetof(PushCoreSettings, implPick), impl}, {offsetof(PushCoreSettings, colorGrade), r.color},
        {offsetof(PushCoreSettings, srExtra), uint32_t(r.twoSteps) * PUSHCORE_SR_EXTRA_TWO_STEPS | uint32_t(r.above) * PUSHCORE_SR_EXTRA_ABOVE},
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
            bool ok = core.v[i] == v && p.extMask == bits && (bits & ~PUSHCORE_EXT_ALL) == 0 && w::SameGraph(p, zero) == (at || r.targets[0].live)   // a pin rebuilds, a live row's never
                      && ((w::KeyPart(p) + L" ").find(L" " + key) != std::wstring::npos) != at;
            for (int k = 0; k < r.nTargets; ++k) {
                const w::Target& t = r.targets[k];
                uint32_t word = uint32_t(v) << t.shift;                           // the sent word: this value, every sibling of the bit at its def
                for (const w::Row& o : w::kRows) for (int j = 0; j < o.nTargets; ++j) if (&o != &r && o.targets[j].bit == t.bit && o.targets[j].def > 0) word |= uint32_t(o.targets[j].def) << o.targets[j].shift;
                ok = ok && Word(p, t.offset) == word && (ReadBack(p, t.offset) & t.mask) == uint32_t(v) << t.shift;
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
    CHECK(atDef == 7);                                                           // Off on the two guards and VfgMixedTiers, 100 % on the four colour rows (a pin on its own bit never is)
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
    for (const uint32_t fgm : {PUSHCORE_FG_XEFG, PUSHCORE_FG_FSR}) {             // XeFG gets the whole real picture: no step on made pictures runs, its flow settings do
        PushCoreSettings g = zero; g.extMask = PUSHCORE_EXT_FG_GUARDS | PUSHCORE_EXT_HUD_PROTECT | PUSHCORE_EXT_FLOW_QUALITY; g.fgGuards = 3; g.hudProtect = 1; g.flowQuality = 2; g.fgBackend = fgm;
        const ea::Resolved r = ea::Resolve(g, ea::OfRun(g, true, fgm, false, 0, false), false, true); const bool here = fgm == PUSHCORE_FG_FSR;
        CHECK(r.antiFlicker == here && r.borderGuard == here && r.hudProtect == uint32_t(here) && r.flowQuality == 2 && !ea::MayOf(g).away);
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
    // the core's own look at Colour vision assist: the bit, a kind there is, a strength in range; else none, and no bit
    for (const auto& [bit, word, is] : { std::array{ PUSHCORE_EXT_COLOUR_VISION, 2u | 100u << 8, 2u | 100u << 8 }, std::array{ 0u, 2u | 100u << 8, 0u }, std::array{ PUSHCORE_EXT_COLOUR_VISION, 9u | 100u << 8, 0u }, std::array{ PUSHCORE_EXT_COLOUR_VISION, 1u | 3u << 8, 1u | 25u << 8 } }) {
        PushCoreSettings from{}, to{}; from.structSize = sizeof from; from.extMask = bit; from.colourVision = word;
        CHECK(ea::Intake(&from, to) && to.colourVision == is && !!(to.extMask & PUSHCORE_EXT_COLOUR_VISION) == (is != 0));
    }
    PushCoreSettings in{}, out{};                                                // (10) the core's intake (eabi::Intake)
    constexpr uint32_t kFirst = offsetof(PushCoreSettings, srExtra);             // the first 1.0 layout ends here
    in.structSize = kFirst - 1;
    CHECK(!ea::Intake(&in, out) && !ea::Intake(nullptr, out));                   // shorter than it: refused
    in = zero; in.structSize = kFirst; in.srExtra = 3; in.areas[0][2] = 9;       // exactly it (an older module's): taken, nothing read past its end
    CHECK(ea::Intake(&in, out) && out.multiplier == zero.multiplier && out.srExtra == 0 && out.areas[0][2] == 0);
    struct { PushCoreSettings s; uint32_t tail; } newer{ zero, 7 }; newer.s.structSize = sizeof newer; newer.s.multiplier = 3;   // a newer module's: its tail and its bit are not read
    newer.s.extMask = PUSHCORE_EXT_VFG_FLOW | 0x80000000u;
    CHECK(ea::Intake(&newer.s, out) && out.structSize == sizeof out && out.multiplier == 3 && out.extMask == PUSHCORE_EXT_VFG_FLOW);
    in = zero; std::memset(in.hdrCurve, 'x', sizeof in.hdrCurve); in.hdrCurvePeakNits = 1000;   // HDR curve id: bit clear = off
    CHECK(ea::Intake(&in, out) && out.hdrCurve[0] == 0 && out.hdrCurvePeakNits == 0);
    in.extMask = PUSHCORE_EXT_HDR_CURVE;                                         // bit set: kept, terminated
    CHECK(ea::Intake(&in, out) && out.hdrCurve[0] == 'x' && out.hdrCurve[sizeof out.hdrCurve - 1] == 0 && out.hdrCurvePeakNits == 1000);
    in = zero; in.extMask = PUSHCORE_EXT_SDR_CURVE; in.sdrCurveWhite = 203; in.sdrCurveGain = 2.2f; in.sdrCurveGamma = 2.2f;   // the SDR curve: kept; a number no rule makes: off
    CHECK(ea::Intake(&in, out) && out.extMask == PUSHCORE_EXT_SDR_CURVE && out.sdrCurveGain == 2.2f);
    in.sdrCurveGamma = std::nanf("");
    CHECK(ea::Intake(&in, out) && out.extMask == 0 && out.sdrCurveWhite == 0);
    in = zero; in.grainRemoval = 3; in.grainStrength = 5.0f;                     // grain: removal 0..2, strength in range else the default
    CHECK(ea::Intake(&in, out));
    CHECK_EQ(out.grainRemoval, 0);
    CHECK(out.grainStrength == PUSHCORE_GRAIN_STRENGTH_DEFAULT);
    in.grainRemoval = 2; in.grainStrength = 1.0f;
    CHECK(ea::Intake(&in, out) && out.grainRemoval == 2 && out.grainStrength == 1.0f);
    // (11) extMask 0 (a zero-init caller, or junk in fields without their bit): nothing applied, every value as before the E-ABI
    PushCoreSettings z{}; z.structSize = sizeof z;
    PushCoreSettings junk = z; junk.vfgFlowRes = 720; junk.vsrStrength = 10; junk.smartSr = 1; junk.deblur = 2; junk.nisSharpness = 90; junk.fgGuards = 3; junk.hudProtect = 1; junk.videoDenoise = 1; junk.vfgMixed = 3; junk.vfgFast = 1; junk.colorGrade = 0xC8C8C8C8u; junk.srExtra = 3; junk.areas[0][2] = junk.areas[0][3] = 500;
    const ea::Resolved r0 = ea::Resolve(z, {true, true, true, true}, true, false), rj = ea::Resolve(junk, {true, true, true, true}, true, false);
    auto today = [](const ea::Resolved& r) { return r.mask == 0 && r.vfgFlowRes == 540 && r.vfgHighFlowRes == 540 && r.vfgQualityCap == 2 && r.fastFallback == -1 && r.vsrStrength == 100
        && !r.smartSr && r.deblurTier == 0 && r.fsrSharpness == 0 && r.nisSharpness == 25 && !r.antiFlicker && !r.borderGuard && r.hudProtect == 0 && !r.videoDenoise && r.color == PUSHCORE_COLOR_UNCHANGED && !r.twoSteps && !r.above && !pm::areas::Any(r.areas); };
    CHECK(today(r0) && today(rj));
    // EXT_AREAS: a box inside the picture is kept, one out of it or turned round is none; without frame generation nothing
    junk = z; junk.extMask = PUSHCORE_EXT_AREAS; const uint16_t boxes[4][4] = { { 0, 0, 200, 150 }, { 500, 0, 400, 100 }, { 900, 0, 1001, 100 }, { 1, 2, 3, 4 } }; std::memcpy(junk.areas, boxes, sizeof boxes);
    const pm::areas::List held{ pm::areas::Area{ 0, 0, 200, 150 }, {}, {}, pm::areas::Area{ 1, 2, 3, 4 } };
    CHECK(ea::Resolve(junk, {true, true, true, true}, true, false).areas == held && ea::Resolve(junk, {false, false, true, true}, true, false).mask == 0);
    // EXT_BUDGET_SHARE: the sent share; no bit, 0 or more than the whole interval: the core's default
    const auto shareOf = [](uint32_t mask, uint32_t v) { PushCoreSettings b{}; b.extMask = mask; b.budgetShare = v; return ea::BudgetShare(b); };
    CHECK(shareOf(PUSHCORE_EXT_BUDGET_SHARE, 3000) == 0.3 && shareOf(PUSHCORE_EXT_BUDGET_SHARE, 10000) == 1.0 && shareOf(0, 3000) == 0.85 && shareOf(PUSHCORE_EXT_BUDGET_SHARE, 0) == 0.85 && shareOf(PUSHCORE_EXT_BUDGET_SHARE, 10001) == 0.85);
    // (12) the gates of Resolve's own arguments: Smart SR / deblur only for RTX VSR on NVIDIA, deblur not when upscaling; mixed tiers VFG
    // only; the fast-model pin (its own bit) read on any method
    PushCoreSettings g = z; g.extMask = PUSHCORE_EXT_SMART_SR | PUSHCORE_EXT_DEBLUR | PUSHCORE_EXT_VFG_MIXED | PUSHCORE_EXT_VFG_FAST; g.smartSr = 1; g.deblur = 2; g.vfgMixed = 3; g.vfgFast = 1;
    const ea::Resolved notRtx = ea::Resolve(g, {true, true, true, true}, false, false), up = ea::Resolve(g, {true, true, true, true}, true, true), pf = ea::Resolve(g, {true, false, true, true}, true, false);
    CHECK(!notRtx.smartSr && notRtx.deblurTier == 0 && (notRtx.mask & (PUSHCORE_EXT_SMART_SR | PUSHCORE_EXT_DEBLUR)) == 0
          && up.smartSr && up.deblurTier == 0 && (up.mask & PUSHCORE_EXT_DEBLUR) == 0 && pf.vfgQualityCap == 2 && notRtx.vfgQualityCap == 5 && pf.fastFallback == 1);
    // (13) Neural Rendering (W2)
    // ResolveNr (what buildFromPushMpc copies into the engine): each Auto preset through the hosts' NrFillCore reaches every engine field exactly
    auto nrFill = [](pm::NrPreset pr, bool dials = true) {   // from Custom's look (tone / structure 0.4 / 0.5)
        PushCoreSettings p{}; p.structSize = sizeof p; p.nr = 1; p.nrTone = 0.4f; p.nrStructure = 0.5f; pm::NrFillCore(p, true, pm::NrPresetDials(pr), dials); return p; };
    for (pm::NrPreset pr : {pm::NrPreset::Subtle, pm::NrPreset::Balanced, pm::NrPreset::Transformative, pm::NrPreset::Maximum}) {
        const pm::NrDials d = pm::NrPresetDials(pr);
        const ea::NrResolved r = ea::ResolveNr(nrFill(pr));
        CHECK(r.dials && r.bad == 0 && r.intensity == d.intensity && r.tone == d.tone && r.structure == d.structure && r.skin == d.skin && r.residual == d.residual
              && r.style == d.style && r.autoMask == d.autoMask && r.temporal == d.temporal && int(r.size) == d.size && r.performance == d.modelB
              && r.size == PUSHCORE_NR_SIZE_NATIVE && r.temporal && r.performance);   // every preset: temporal on, Native, model B
        // W3d: on an older core (no dials) the engine's default look (no bit, tone / structure 1 / 1 = ResolveNr's defaults), never
        // Custom's; one graph and key for every preset, so a preset change is no rebuild there
        const PushCoreSettings old = nrFill(pr, false), sub = nrFill(pm::NrPreset::Subtle, false);
        const ea::NrResolved ro = ea::ResolveNr(old);
        CHECK(old.extMask == 0 && old.nrTone == 1.0f && old.nrStructure == 1.0f && old.nrIntensity == 0.0f && old.nrSize == 0 && !ro.dials && ro.tone == 1 && ro.structure == 1
              && pm::NrSameDials(sub, old) && pm::NrKeyPart(sub) == pm::NrKeyPart(old));
    }
    // W3 NrSameDials / NrKeyPart (SameGraph / GraphKey): each of the 10 dials alone and the extension bit make another graph and key
    const PushCoreSettings base = nrFill(pm::NrPreset::Balanced);
    using Set = void (*)(PushCoreSettings&);
    int alike = 0;
    for (Set set : { +[](PushCoreSettings& b) { b.nrIntensity = 0.5f; }, +[](PushCoreSettings& b) { b.nrTone = 0.85f; }, +[](PushCoreSettings& b) { b.nrStructure = 1.0f; },
                     +[](PushCoreSettings& b) { b.nrSkin = 0.25f; }, +[](PushCoreSettings& b) { b.nrStyle = 1; }, +[](PushCoreSettings& b) { b.nrAutoMask = 0; },
                     +[](PushCoreSettings& b) { b.nrResidualTotal = 1.3f; }, +[](PushCoreSettings& b) { b.nrTemporal = 0; },
                     +[](PushCoreSettings& b) { b.nrSize = PUSHCORE_NR_SIZE_REALTIME; }, +[](PushCoreSettings& b) { b.nrModel = 1; }, +[](PushCoreSettings& b) { b.extMask = 0; } }) {
        PushCoreSettings b = base; set(b);
        alike += pm::NrSameDials(base, b) || pm::NrSameDials(b, base) || pm::NrKeyPart(base) == pm::NrKeyPart(b);
    }
    CHECK(alike == 0 && pm::NrSameDials(base, base));
    // with NR off the dials do not matter and there is no key
    PushCoreSettings offA{}, offB{}; offA.structSize = offB.structSize = sizeof offA; offA.nrTone = 0.4f;
    offB.nrTone = 0.9f;
    CHECK(pm::NrSameDials(offA, offB) && pm::NrKeyPart(offA).empty());
    // W4a: every preset -> preset change is another graph (the change reaches pushcore's live path) and differs only in the look dials:
    // temporal, size, model, style, mask and the bit are equal, so the preset table never asks pushcore for a rebuild (W2d measured
    // Subtle -> Balanced live); Custom (no bit) <-> a preset differs in the bit: pushcore decides (W2d: model B -> A, temporal off rebuild)
    const pm::NrPreset allP[] = { pm::NrPreset::Subtle, pm::NrPreset::Balanced, pm::NrPreset::Transformative, pm::NrPreset::Maximum };
    int live = 0;
    for (pm::NrPreset a : allP)
        for (pm::NrPreset b : allP) {
            if (a == b) continue;
            const PushCoreSettings pa = nrFill(a), pb = nrFill(b);
            live += !(!pm::NrSameDials(pa, pb) && pa.nrTemporal == pb.nrTemporal && pa.nrSize == pb.nrSize && pa.nrModel == pb.nrModel &&
                      pa.nrStyle == pb.nrStyle && pa.nrAutoMask == pb.nrAutoMask && pa.extMask == pb.extMask);
        }
    CHECK(live == 0);
    PushCoreSettings cust{}; cust.structSize = sizeof cust; cust.nr = 1; cust.nrTone = 0.4f; cust.nrStructure = 0.5f;   // Custom: NrFillCore leaves it
    CHECK(!pm::NrSameDials(cust, base) && !pm::NrSameDials(base, cust));
    // extMask 0 (today's callers): tone / structure as before (0..1 else 1), every other engine value the default, whatever the new fields hold
    PushCoreSettings o{}; o.structSize = sizeof(o); o.nr = 1; o.nrTone = 0.4f; o.nrStructure = 0.5f;
    o.nrIntensity = 0.2f; o.nrSkin = 1.5f; o.nrResidualTotal = 3.0f; o.nrStyle = 2; o.nrAutoMask = 1; o.nrTemporal = 1; o.nrSize = 1; o.nrModel = 1;
    PushCoreSettings o2 = o; o2.nrTone = 1.5f; o2.nrStructure = std::nanf("");
    const ea::NrResolved q = ea::ResolveNr(o), q2 = ea::ResolveNr(o2);
    auto defaults = [](const ea::NrResolved& r) { return !r.dials && r.bad == 0 && r.intensity == 1 && r.skin == -1 && r.residual == 1 && r.style == 0
        && r.autoMask == 0 && !r.temporal && r.size == PUSHCORE_NR_SIZE_REALTIME && r.performance; };
    CHECK(defaults(q) && q.tone == 0.4f && q.structure == 0.5f && defaults(q2) && q2.tone == 1 && q2.structure == 1);
    // out of range per field (intensity 1.5 / NaN, skin -0.5 / 2.5, residual 5.5, style 3, mask 2, temporal 2, size 7 / 124, model 2): that field
    // the engine default + its bad bit, the others kept (Maximum's), never a failure; edges -1 / 5 / 150 kept; tone 2 -> 1
    const pm::NrDials mx = pm::NrPresetDials(pm::NrPreset::Maximum);
    auto bad = [&](auto set) { PushCoreSettings p = nrFill(pm::NrPreset::Maximum); set(p); return ea::ResolveNr(p); };
    const ea::NrResolved b1 = bad([](PushCoreSettings& p) { p.nrIntensity = 1.5f; }), b1n = bad([](PushCoreSettings& p) { p.nrIntensity = std::nanf(""); });
    const ea::NrResolved b2 = bad([](PushCoreSettings& p) { p.nrSkin = -0.5f; }), b2h = bad([](PushCoreSettings& p) { p.nrSkin = 2.5f; }), b2off = bad([](PushCoreSettings& p) { p.nrSkin = -1.0f; });
    const ea::NrResolved b3 = bad([](PushCoreSettings& p) { p.nrResidualTotal = 5.5f; }), b3top = bad([](PushCoreSettings& p) { p.nrResidualTotal = 5.0f; });
    const ea::NrResolved b4 = bad([](PushCoreSettings& p) { p.nrStyle = 3; }), b5 = bad([](PushCoreSettings& p) { p.nrAutoMask = 2; });
    const ea::NrResolved b6 = bad([](PushCoreSettings& p) { p.nrTemporal = 2; }), b7 = bad([](PushCoreSettings& p) { p.nrSize = 7; });
    const ea::NrResolved b7m = bad([](PushCoreSettings& p) { p.nrSize = 150; }), b7lo = bad([](PushCoreSettings& p) { p.nrSize = 124; }), b8 = bad([](PushCoreSettings& p) { p.nrModel = 2; });
    const ea::NrResolved bt = bad([](PushCoreSettings& p) { p.nrTone = 2.0f; });
    CHECK(b1.bad == ea::NrBadIntensity && b1.intensity == 1 && b1.skin == mx.skin && b1n.bad == ea::NrBadIntensity && b1n.intensity == 1
          && b2.bad == ea::NrBadSkin && b2.skin == -1 && b2h.bad == ea::NrBadSkin && b2off.bad == 0 && b2off.skin == -1
          && b3.bad == ea::NrBadResidual && b3.residual == 1 && b3top.bad == 0 && b3top.residual == 5
          && b4.bad == ea::NrBadStyle && b4.style == 0 && b5.bad == ea::NrBadAutoMask && b5.autoMask == 0
          && b6.bad == ea::NrBadTemporal && !b6.temporal && b7.bad == ea::NrBadSize && b7.size == PUSHCORE_NR_SIZE_REALTIME
          && b7m.bad == 0 && b7m.size == 150 && b7lo.bad == ea::NrBadSize && b8.bad == ea::NrBadModel && b8.performance
          && bt.bad == 0 && bt.tone == 1 && bt.dials && b8.residual == mx.residual && b8.intensity == mx.intensity);
    // (14) HDR highlight protection is off under Auto. Veyra's HDR curve (HdrCurveFillCore): empty = no bit (the default); the user's Display peak beats the
    // display's reading, the reading alone, neither = 0
    CHECK(pm::Settings{}.nrHdrProtect == pm::kAuto && !pm::NrHdrProtectOn(pm::kAuto) && pm::NrHdrProtectOn(1) && !pm::NrHdrProtectOn(pm::kOff));
    auto curve = [](const char* id, int user, float reading) { PushCoreSettings p{}; pm::Settings s; s.hdrCurve = id; s.displayPeak = user; pm::HdrCurveFillCore(p, s, reading); return p; };
    const PushCoreSettings cu = curve("darkRoom", 600, 1000.0f), cr = curve("darkRoom", 0, 1000.0f), c0 = curve("darkRoom", 0, 0.0f), cx = curve("", 600, 1000.0f), cg = curve("highlightGuard", 600, 0.0f);
    CHECK(pm::Settings{}.hdrCurve.empty() && cx.extMask == 0 && cx.hdrCurvePeakNits == 0 && cu.extMask == PUSHCORE_EXT_HDR_CURVE && std::string(cu.hdrCurve) == "darkRoom"
          && cu.hdrCurvePeakNits == 600 && cr.hdrCurvePeakNits == 1000 && c0.hdrCurvePeakNits == 0);
    // the live-only class: curve, peak (the reading's 0 -> value too), curve on / off and deband are one graph (GraphPart: no reopen, no pacing) yet
    // not LiveSame (they still reach pushcore); an upscaler change is another graph and no live change
    PushCoreSettings sr = cu, db = cu; sr.sr = 1; db.deband = 1;
    CHECK(pm::LiveSame(cu, curve("darkRoom", 600, 0.0f)) && pm::LiveSame(cu, sr));
    for (const PushCoreSettings& other : { cr, cg, cx, db }) CHECK(!pm::LiveSame(cu, other));
    auto graph = [](const PushCoreSettings& p) { const PushCoreSettings g = pm::GraphPart(p); return std::string(reinterpret_cast<const char*>(&g), sizeof g); };
    for (const PushCoreSettings& other : { cr, cg, cx, db, c0 }) CHECK(graph(cu) == graph(other));
    CHECK(graph(cu) != graph(sr) && !pm::LiveSame(c0, cr));
}
