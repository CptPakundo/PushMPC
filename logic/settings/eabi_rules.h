// E-ABI rules (PushCoreSettings.extMask block): which engine values the newer switches resolve to. Engine-free, so logic_test
// checks the same rule pushcore applies (buildFromPushMpc / buildGraphOnce assign an engine field only when its bit is
// in `mask` below; mask 0 leaves every engine value as before the block).
#pragma once
#include "eabi_gates.h"
#include "../../engine/include/pushmpc/pushcore_abi.h"
#include "../picture/areas.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

namespace pushmpc::eabi {

// EXT_IMPL_PICK: the switch rows of patches/engine/sources.json (one feature, a Veyra and a PushFPS implementation) and the motion source. Each slot
// lists its choice type's providers in schema/auto/types.json order, the one home of that order: Auto (0) = the first = the
// shipped pick; the contract (tests/contract/policy.cpp) checks this table against the built-in types.json.
// setting: the on/off/Auto setting that gates the slot (null: none). Its Auto (2) is pushcore's measured gate, which reads
// and switches only a provider marked gated (PushFPS's passes: pixel count + compose switch; Veyra's HudLock and
// SubtitleHold have neither), so under Auto any other pick resolves to provider 0: one gate, never an ungated "on".
enum class Impl : uint8_t { Hud, Subtitle, Rife, Nis, Motion, Count };
struct ImplSlot { const char* type; uint32_t shift; const char* providers[4]; int32_t PushCoreSettings::* setting; bool gated[4]; };
inline constexpr ImplSlot kImplSlots[size_t(Impl::Count)] = {
    {"hud.lock", PUSHCORE_IMPL_HUD_SHIFT, {"pushfps.hudlock", "veyra.hudlock", "veyra.hudlock-dynamic"}, &PushCoreSettings::hudLock, {true, false, false}},
    {"subtitle.hold", PUSHCORE_IMPL_SUBTITLE_SHIFT, {"pushfps.overlay", "veyra.subtitlehold", nullptr}, &PushCoreSettings::subtitleHold, {true, false, false}},
    {"fg.method", PUSHCORE_IMPL_RIFE_SHIFT, {"push.flow", "veyra.rife", nullptr}, nullptr, {}},
    {"upscale.method", PUSHCORE_IMPL_NIS_SHIFT, {"pushfps.nis", "veyra.nis", nullptr}, nullptr, {}},
    {"motion.source", PUSHCORE_IMPL_MOTION_SHIFT, {"push.motion-same", "push.motion-fastest", "nvidia.of", "amd.fidelityfx"}, nullptr, {}}};   // = logic/auto/motion.h Source, in order

struct Resolved {
    uint32_t mask = 0;               // the bits that set an engine field (input bits that are valid and allowed here)
    uint32_t vfgFlowRes = 540, vfgHighFlowRes = 540;
    uint32_t vfgQualityCap = 2;      // VFG: 2 (today) or 5 (mixed tiers)
    int8_t fastFallback = -1;        // EXT_VFG_FAST: -1 Auto (the core's default asker), 0 Off, 1 On (pmvfgfast::FastAsked)
    uint32_t vsrStrength = 100;
    bool smartSr = false;
    uint32_t deblurTier = 0;         // 1..4 -> engine videoSrQuality 11 + tier (VideoSrFamily::Deblur)
    uint32_t fsrSharpness = 0, nisSharpness = 25;
    bool antiFlicker = false, borderGuard = false;
    uint32_t hudProtect = 0;
    bool videoDenoise = false;
    uint32_t flowQuality = 1, nvidiaFlowGrid = 4;   // the engine's FlowQuality (Balanced) and NVIDIA grid defaults
    bool amdFlowHalfRes = false;
    uint32_t color = PUSHCORE_COLOR_UNCHANGED;   // EXT_COLOR_GRADE: colorGrade, each figure in range
    bool twoSteps = false, above = false;   // EXT_SR_EXTRA: asked for; whether one runs: logic/auto/sizes.h SrWayOf
    pm::areas::List areas{};         // EXT_AREAS: the boxes with frame generation; one out of the picture is none
    uint8_t impl[size_t(Impl::Count)] = {};   // EXT_IMPL_PICK: index into kImplSlots[slot].providers (0 = Auto = shipped)
    uint8_t pick(Impl i) const { return impl[size_t(i)]; }
    uint32_t implKey() const { uint32_t k = 0; for (size_t i = 0; i < size_t(Impl::Count); ++i) k |= uint32_t(impl[i]) << (4 * i); return k; }   // graph rebuild key
};

// What the graph has: frame generation in the graph, VFG as its method, an SR stage, NR, an optical-flow pass. The one derivation
// (OfRun: the run's fg / FG method / sr / SR method / nr) serves the compares (MayOf: every run the asked graph may become) and the
// core (its graph's own: VPL on the present path, an FG fallback, the ceiling: the graph makes no frames = no fg).
// flow = the engine's flowUsed (EnhancementSettings::active()) over what the core sets: NR (its motion = optical flow), a temporal
// SR as run (FSR / XeSS, srMotion = optical flow; RTX, ZLUDA VSR, the anime SR and Intel VSR run at the engine's videoSrQuality
// 1..4, NIS at 24 / 100: temporalVideoSr false, no flow), an FG that reads flow (all but VFG / AMD VFG / PushFlow / AMD FRC / VPL: errs to true
// for XeFG), the border guard pinned on in-graph FG. DLAA: the core never enables it.
// away = the frame generation makes its pictures behind the graph, from the whole real picture (XeFG; VPL's graph has no fg at all): no step on made pictures
struct Facts { bool fg, vfg, sr, nr, flow, away = false; };
inline Facts OfRun(const PushCoreSettings& p, bool fg, uint32_t fgm, bool sr, uint32_t srm, bool nr) {
    const bool fgFlow = fg && fgm != PUSHCORE_FG_VFG && fgm != PUSHCORE_FG_PUSHFLOW && fgm != PUSHCORE_FG_AMDFRC && fgm != PUSHCORE_FG_VPL;
    const bool guard = fg && (p.extMask & PUSHCORE_EXT_FG_GUARDS) && (p.fgGuards & 2u);
    return {fg, fg && fgm == PUSHCORE_FG_VFG, sr, nr, nr || (sr && (srm == PUSHCORE_SR_METHOD_FSR || srm == PUSHCORE_SR_METHOD_XESS)) || fgFlow || guard, fg && fgm == PUSHCORE_FG_XEFG};
}
// A host's compare facts (wire Slice: SameGraph, KeyPart). A host knows the ASKED methods; the core may run others: any FG method
// (fallbackChain), and FSR for every SR method but NIS (RTX / ZLUDA VSR / the anime SR off NVIDIA, Intel VSR and XeSS when they do
// not start). A gate holds when it holds for the asked methods or a substitute: uncertain = holding (a compare may rebuild
// needlessly, never miss a change). Hosts send every pin (wire::Fill); only the core (Gated, on its run facts) drops one.
inline Facts MayOf(const PushCoreSettings& p) {
    const bool fg = p.multiplier > 1, sr = p.sr != 0, nr = p.nr != 0;
    const uint32_t srAlt = p.srMethod == PUSHCORE_SR_METHOD_NIS ? p.srMethod : PUSHCORE_SR_METHOD_FSR;
    Facts f = OfRun(p, fg, p.fgBackend, sr, p.srMethod, nr);
    f.away = false;   // another method may run
    const uint32_t fgAlt[] = {PUSHCORE_FG_VFG, PUSHCORE_FG_FSR};   // a non-flow and a flow FG
    for (const uint32_t fgm : fgAlt) { const Facts g = OfRun(p, fg, fgm, sr, srAlt, nr); f.vfg |= g.vfg; f.flow |= g.flow; }
    return f;
}
inline bool Holds(Gate g, const Facts& f) { const bool on[size_t(Gate::Count)] = {true, f.fg, f.vfg, f.sr, f.nr, f.flow}; return on[size_t(g)]; }
// The gate (schema/settings.json's gate column, generated as kGateSlices): a slice whose gate fails reads 0 (Auto); an E-ABI bit
// none of whose slices holds is dropped. One rule for every host (the GPU harness included): a graph without FG carries no HUD bits.
inline PushCoreSettings Gated(const PushCoreSettings& s, const Facts& f) {
    PushCoreSettings g = s;
    uint32_t keep = 0, all = 0;
    for (const GateSlice& x : kGateSlices) {
        all |= x.bit;
        if (Holds(x.gate, f)) keep |= x.bit; else *reinterpret_cast<uint32_t*>(reinterpret_cast<char*>(&g) + x.offset) &= ~x.mask;
    }
    g.extMask &= ~(all & ~keep);
    return g;
}

// f: the graph's facts (Gated; f.vfg also lifts the mixed tiers: VFG only, PushFlow keeps its tier clamp).
// rtxOnRealNvidia: the run's upscaler is RTX VSR on an NVIDIA adapter (not ZLUDA, not the anime route).
// enlarges: the SR stage must upscale (deblur runs at the source size only).
inline Resolved Resolve(const PushCoreSettings& in, const Facts& f, bool rtxOnRealNvidia, bool enlarges) {
    Resolved r;
    const PushCoreSettings s = Gated(in, f);
    const uint32_t m = s.extMask;
    const bool vfg = f.vfg;
    auto medium = [](uint32_t v) { return v == 540 || v == 720 || v == 864 || v == 1080; };
    auto high = [](uint32_t v) { return v == 540 || v == 480 || v == 448 || v == 416 || v == 384; };
    if ((m & PUSHCORE_EXT_VFG_FLOW) && medium(s.vfgFlowRes)) { r.vfgFlowRes = s.vfgFlowRes; r.mask |= PUSHCORE_EXT_VFG_FLOW; }
    if ((m & PUSHCORE_EXT_VFG_HIGH_FLOW) && high(s.vfgHighFlowRes)) { r.vfgHighFlowRes = s.vfgHighFlowRes; r.mask |= PUSHCORE_EXT_VFG_HIGH_FLOW; }
    if (m & PUSHCORE_EXT_VFG_MIXED) {
        if (vfg && (s.vfgMixed & 1u)) r.vfgQualityCap = 5;
        r.mask |= PUSHCORE_EXT_VFG_MIXED;
    }
    if ((m & PUSHCORE_EXT_VFG_FAST) && s.vfgFast <= 1) { r.fastFallback = int8_t(s.vfgFast); r.mask |= PUSHCORE_EXT_VFG_FAST; }
    if (m & PUSHCORE_EXT_VSR_STRENGTH) { r.vsrStrength = s.vsrStrength > 100 ? 100 : s.vsrStrength; r.mask |= PUSHCORE_EXT_VSR_STRENGTH; }
    if ((m & PUSHCORE_EXT_SMART_SR) && rtxOnRealNvidia) { r.smartSr = s.smartSr != 0; r.mask |= PUSHCORE_EXT_SMART_SR; }
    if ((m & PUSHCORE_EXT_DEBLUR) && rtxOnRealNvidia && !enlarges && s.deblur >= 1 && s.deblur <= 4) { r.deblurTier = uint32_t(s.deblur); r.mask |= PUSHCORE_EXT_DEBLUR; }
    if (m & PUSHCORE_EXT_FSR_RCAS) { r.fsrSharpness = s.fsrSharpness > 100 ? 100 : s.fsrSharpness; r.mask |= PUSHCORE_EXT_FSR_RCAS; }
    if (m & PUSHCORE_EXT_NIS_SHARP) { r.nisSharpness = s.nisSharpness > 100 ? 100 : s.nisSharpness; r.mask |= PUSHCORE_EXT_NIS_SHARP; }
    if ((m & PUSHCORE_EXT_FG_GUARDS) && !f.away) { r.antiFlicker = (s.fgGuards & 1u) != 0; r.borderGuard = (s.fgGuards & 2u) != 0; r.mask |= PUSHCORE_EXT_FG_GUARDS; }
    if ((m & PUSHCORE_EXT_HUD_PROTECT) && !f.away && s.hudProtect <= 1) { r.hudProtect = s.hudProtect; r.mask |= PUSHCORE_EXT_HUD_PROTECT; }
    if (m & PUSHCORE_EXT_VIDEO_DENOISE) { r.videoDenoise = s.videoDenoise != 0; r.mask |= PUSHCORE_EXT_VIDEO_DENOISE; }
    if ((m & PUSHCORE_EXT_FLOW_QUALITY) && s.flowQuality <= 2) { r.flowQuality = s.flowQuality; r.mask |= PUSHCORE_EXT_FLOW_QUALITY; }
    if ((m & PUSHCORE_EXT_FLOW_GRID) && (s.nvidiaFlowGrid == 1 || s.nvidiaFlowGrid == 2 || s.nvidiaFlowGrid == 4)) { r.nvidiaFlowGrid = s.nvidiaFlowGrid; r.mask |= PUSHCORE_EXT_FLOW_GRID; }
    if ((m & PUSHCORE_EXT_FLOW_HALF) && s.amdFlowHalfRes <= 1) { r.amdFlowHalfRes = s.amdFlowHalfRes != 0; r.mask |= PUSHCORE_EXT_FLOW_HALF; }
    if (m & PUSHCORE_EXT_COLOR_GRADE) {
        for (uint32_t shift = 0; shift < 32; shift += 8) {
            const uint32_t v = (s.colorGrade >> shift) & 255u;
            if (v <= 200 && (shift != PUSHCORE_COLOR_BRIGHTNESS_SHIFT || v >= 50)) r.color = (r.color & ~(255u << shift)) | v << shift;
        }
        r.mask |= PUSHCORE_EXT_COLOR_GRADE;
    }
    if (m & PUSHCORE_EXT_SR_EXTRA) { r.twoSteps = (s.srExtra & PUSHCORE_SR_EXTRA_TWO_STEPS) != 0; r.above = (s.srExtra & PUSHCORE_SR_EXTRA_ABOVE) != 0; r.mask |= PUSHCORE_EXT_SR_EXTRA; }
    if ((m & PUSHCORE_EXT_AREAS) && f.fg) {
        std::memcpy(&r.areas, s.areas, sizeof r.areas);
        for (pm::areas::Area& a : r.areas) if (!a.Valid()) a = {};
        if (pm::areas::Any(r.areas)) r.mask |= PUSHCORE_EXT_AREAS;
    }
    if (m & PUSHCORE_EXT_IMPL_PICK) {
        for (size_t i = 0; i < size_t(Impl::Count); ++i) {
            const uint32_t v = (s.implPick >> kImplSlots[i].shift) & 15u;
            const ImplSlot& k = kImplSlots[i];
            if (v >= 1 && v <= std::size(k.providers) && k.providers[v - 1] && (!k.setting || s.*k.setting != 2 || k.gated[v - 1])) r.impl[i] = uint8_t(v - 1);
        }
        r.mask |= PUSHCORE_EXT_IMPL_PICK;
    }
    return r;
}

// EXT_BUDGET_SHARE: the part of a source frame interval the core's stages hold their cost against (no bit or out of range: the default)
inline double BudgetShare(const PushCoreSettings& s) {
    const bool sent = (s.extMask & PUSHCORE_EXT_BUDGET_SHARE) && s.budgetShare >= 1 && s.budgetShare <= PUSHCORE_BUDGET_SHARE_ONE;
    return double(sent ? s.budgetShare : PUSHCORE_BUDGET_SHARE_DEFAULT) / PUSHCORE_BUDGET_SHARE_ONE;
}

// Neural Rendering values for the engine (buildFromPushMpc copies them into EnhancementSettings when NR is on). Without
// PUSHCORE_EXT_NR_DIALS: tone / structure as before the dials (0..1, else 1) and every other field the engine default.
// With it: each field in the engine's validate range (EnhancementSettings::validate), else its engine default and its bit
// in `bad` (logged by the caller; never a failed graph). size: the engine's NrSizePolicy number (0..6, or 125..200).
struct NrResolved {
    bool dials = false;              // PUSHCORE_EXT_NR_DIALS applied
    float intensity = 1, tone = 1, structure = 1, skin = -1, residual = 1;
    int32_t style = 0, autoMask = 0;
    bool temporal = false;
    uint32_t size = PUSHCORE_NR_SIZE_REALTIME;
    bool performance = true;         // model B
    int32_t hdrProtect = -1;         // PUSHCORE_EXT_NR_HDR_PROTECT: 0 / 1; -1 = the engine default (no bit, or out of range)
    uint32_t bad = 0;                // NrBad* bits: fields out of range (engine default used)
};
enum : uint32_t { NrBadIntensity = 1, NrBadSkin = 2, NrBadResidual = 4, NrBadStyle = 8, NrBadAutoMask = 16, NrBadTemporal = 32,
                  NrBadSize = 64, NrBadModel = 128, NrBadHdrProtect = 256 };
inline bool NrSizeValid(uint32_t v) { return v <= PUSHCORE_NR_SIZE_AUTO || (v >= 125 && v <= 200); }
inline NrResolved ResolveNr(const PushCoreSettings& s) {
    NrResolved r;
    auto in = [](float v, float hi) { return v == v && v >= 0 && v <= hi; };   // v == v: not NaN
    r.tone = in(s.nrTone, 1) ? s.nrTone : 1.0f;
    r.structure = in(s.nrStructure, 1) ? s.nrStructure : 1.0f;
    if (s.extMask & PUSHCORE_EXT_NR_HDR_PROTECT) { if (s.nrHdrProtect <= 1) r.hdrProtect = int32_t(s.nrHdrProtect); else r.bad |= NrBadHdrProtect; }
    if (!(s.extMask & PUSHCORE_EXT_NR_DIALS)) return r;
    r.dials = true;
    if (in(s.nrIntensity, 1)) r.intensity = s.nrIntensity; else r.bad |= NrBadIntensity;
    if (s.nrSkin == -1.0f || in(s.nrSkin, 2)) r.skin = s.nrSkin; else r.bad |= NrBadSkin;
    if (in(s.nrResidualTotal, 5)) r.residual = s.nrResidualTotal; else r.bad |= NrBadResidual;
    if (s.nrStyle <= 2) r.style = int32_t(s.nrStyle); else r.bad |= NrBadStyle;
    if (s.nrAutoMask <= 1) r.autoMask = int32_t(s.nrAutoMask); else r.bad |= NrBadAutoMask;
    if (s.nrTemporal <= 1) r.temporal = s.nrTemporal == 1; else r.bad |= NrBadTemporal;
    if (NrSizeValid(s.nrSize)) r.size = s.nrSize; else r.bad |= NrBadSize;
    if (s.nrModel <= 1) r.performance = s.nrModel == 0; else r.bad |= NrBadModel;
    return r;
}

// Graph time: what each slot runs (PushCoreStats.implRun: implPick's encoding, provider + 1, 0 = slot not in this graph) and
// which valid asks were replaced (bit n = slot n; pushcore logs them: no silent override; RIFE's own line has its reason).
// One subtitle pass per graph (EnhanceGraph D2): when the engine described PushFPS's pass (the sign hold serves signs and
// subtitles in it), a Veyra subtitle pick yields to it. pushSubtitlesWanted: the engine's subtitlesWanted() input.
inline bool PushSubtitlesWanted(const Resolved& r, bool subtitleOn, bool signHold) { return (subtitleOn && r.pick(Impl::Subtitle) == 0) || signHold; }
// the band part of that pass (pushoverlay::Rule::kBand) follows Subtitle Hold alone: On, or Auto while its gate found text; Off holds
// nothing even when the sign hold made the pass (a Veyra subtitle pick yields to the pass, so the pick does not enter)
inline bool PushBandOn(int32_t subtitleHold, bool found) { return subtitleHold != 0 && (subtitleHold != 2 || found); }   // any nonzero != 2 = On (as the core's other reads)
struct GraphFacts { bool hudOn, subtitleOn, pushSubtitle, fg, rife, nis, veyraNis, flow; };   // settings on; what the engine described; flow: the motion rule serves a consumer
struct GraphPicks { bool pushHudLock, hudLock, dynamicHud, subtitleHold, yielded; uint32_t run, replaced; };
inline GraphPicks PicksRun(const Resolved& r, uint32_t asked, const GraphFacts& f) {
    const uint32_t hud = r.pick(Impl::Hud); const bool veyraSub = f.subtitleOn && r.pick(Impl::Subtitle) == 1;
    GraphPicks g{f.hudOn && hud == 0, f.hudOn && hud != 0, f.hudOn && hud == 2, veyraSub && !f.pushSubtitle, veyraSub && f.pushSubtitle, 0, 0};
    const uint32_t run[] = {f.hudOn ? hud + 1 : 0, !f.subtitleOn ? 0u : g.subtitleHold ? 2u : f.pushSubtitle ? 1u : 0u, !f.fg ? 0u : f.rife ? 2u : 1u, !f.nis ? 0u : f.veyraNis ? 2u : 1u,
        !f.flow ? 0u : r.pick(Impl::Motion) + 1u};
    for (size_t i = 0; i < size_t(Impl::Count); ++i) {
        const uint32_t a = (asked >> kImplSlots[i].shift) & 15u;
        g.run |= run[i] << kImplSlots[i].shift;
        if (Impl(i) != Impl::Rife && a >= 2 && a <= std::size(kImplSlots[i].providers) && kImplSlots[i].providers[a - 1] && run[i] && run[i] != a) g.replaced |= 1u << i;
    }
    return g;
}

}  // namespace pushmpc::eabi
