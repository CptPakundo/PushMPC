// logic/auto/methods.h - what can upscale and what can generate frames on this GPU: one row per upscaler (names, capability, cost),
// the orders Auto tries, the multipliers and quality tiers, pushcore's numbers for them, the visible names. Pure: no OS call or clock.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "../settings/settings.h"   // Upscaler, FgMethod, FgQuality
#include "anime_sr.h"               // the anime models' names
#include "caps.h"
#include "motion.h"                 // activeFg: FG off is no method (CoreFg)
#include "plan_costs.h"
#include "policy.h"                 // Auto's orders (policy::order)

namespace pm {

// ------------------------------------------------------------------------------------------------ Auto's orders (a15/a16: data)
// The GPU facts Auto's orders read (schema/auto/types.json "orders", a policy file's own): the family (schema/gpu.json id), its XeSS
// flag, VPL's default-on gate (discrete Arc: a quality margin over a blend like PushFlow Fast's, <= 20.8 ms per source frame), a weak
// GPU's cold start (PushFlow late until its speed test has measured the card), DirectML VFG's self-test pending or passed (kCapVfg).
// FSR 4's frame generation on an RX 9000 (kCapFsr4Fg). An fg.method entry's "givesWay": 1 = where the multiplier ranks first (the preset's
// start order, or a pinned one) a later method that makes more frames is taken before it; where quality ranks first it never gives way.
// "staysAt2x": 1 = its pick at 2x or more stays: RTX VSR is not lowered to let VFG reach 2x (P832: the RTX 20's DLSS-G, before DirectML VFG).
// The basis of the shipped order: NVOF FG before FSR FG, 30.29 dB against 29.96 (PushFlow Fast 28.82) on held-out frames (synthetic
// pan / zoom, 1080p 30 -> 60, RTX 5090), its flow taking no shader time; DirectML VFG before PushFlow, the order measured on NVIDIA;
// on an RX 9000 FSR 4 FG before PushFlow and HelixFG, after our VFG model (P837, P841: the frontier audit's ranking, not measured here).
// animation (given by the callers that know the content, PlanState.animation): DLSS-G after PushFlow on drawn animation: on a big jump
// between two drawings (a fast pan on twos, RTX 5090, 2026-11-26) DLSS-G with FidelityFX flow doubled and smeared the line art, while
// VFG and PushFlow kept the lines whole
// battery (BatteryFact): "false", or on battery the word of the user's On battery setting (Light, Same)
inline std::string BatteryFact(const Display& d, const Settings& s) { for (const settings::Word& w : settings::kWords_onBattery) if (d.battery && int(w.v) == int(s.onBattery)) return w.word; return "false"; }
// bitrate: "unknown", "low", "medium" or "high" by the preset's two numbers (lowBitrate first)
inline const char* BitrateFact(const policy::Layer& P, double bppEq)
{
    return bppEq < 0 ? "unknown" : bppEq <= policy::NumberOf(P, policy::Num::LowBitrate) ? "low" : bppEq > policy::NumberOf(P, policy::Num::HighBitrate) ? "high" : "medium";
}
// the facts of the source: bitrate (BitrateFact), tenBit, and what the picture is measured as: drawn "hand" (the user's Animation On too), "cg" (rendered) or "no"
inline policy::Facts SourceFacts(const policy::Layer& P, const Source& src, bool animation, bool cg)
{
    return { { "bitrate", BitrateFact(P, src.bppEq) }, { "tenBit", src.tenBit ? "true" : "false" }, { "drawn", !animation ? "no" : cg ? "cg" : "hand" } };
}
inline policy::Facts OrderFacts(const Gpu& g, const Costs& c, std::optional<bool> animation = std::nullopt, const std::string& battery = "false")
{
    const auto yes = [](bool b) { return std::string(b ? "true" : "false"); };
    policy::Facts f{ { "family", FamilyRow(g.family).id }, { "xess", yes(FamilyRow(g.family).xess) }, { "vplGate", yes(g.vplGate) },
                     { "coldStart", yes(IsWeakGpu(g.family, g.name) && !c.pfBenched) }, { "vfgAvailable", yes(g.has(kCapVfg)) }, { "fsr4Fg", yes(g.has(kCapFsr4Fg)) },
                     { "battery", battery }, { "core", yes(g.stages & settings::kStage_core) } };   // core: pushcore's graph runs (else the host's own engine rows)
    if (animation) f["animation"] = yes(*animation);
    return f;
}
// an impl's stored value: its native word in the generated word list `words` (none: this build stores no such value)
template <size_t N> const settings::Word* NativeWord(const policy::Impl& i, const settings::Word (&words)[N]) { return wire::FindWord(words, int(N), std::string_view(i.native)); }
// a choice type's providers in Auto's order under the facts (OrderFacts): each impl with its row entry (the entry's fields: GivesWay's limit, ...)
inline std::vector<std::pair<const policy::Impl*, const policy::OrderEntry*>> OrderImpls(const policy::Types& T, const policy::Policy& P, const char* type, const policy::Facts& f)
{
    std::vector<std::pair<const policy::Impl*, const policy::OrderEntry*>> out;
    if (const policy::Type* t = T.find(type))
        for (const policy::OrderEntry* e : policy::order(P, type, f)) for (const policy::Impl& i : t->impls) if (i.provider == e->provider) out.push_back({ &i, e });
    return out;
}
// ... each as the setting's value (NativeWord; a provider this build has no word for is left out)
template <class E, size_t N>
std::vector<std::pair<E, const policy::OrderEntry*>> AutoOrder(const policy::Types& T, const policy::Policy& P, const char* type, const settings::Word (&words)[N], const policy::Facts& f)
{
    std::vector<std::pair<E, const policy::OrderEntry*>> out;
    for (const auto& [i, e] : OrderImpls(T, P, type, f)) if (const settings::Word* w = NativeWord(*i, words)) out.push_back({ E(int(w->v)), e });
    return out;
}

// ------------------------------------------------------------------------------------------------ the upscalers
// The upscalers in the settings page's order, ONE row each (the page's word: the upscaler row's say, schema/settings.json): the short and the full name, the capability it needs, its DLL
// (version line), and its cost: the ms for a 4K output, the learned ratio, and the flag that makes the ms this GPU's own. No ms: RTX VSR's
// level tables (Auto too), the anime model's. lastResort: the cheapest one, which Auto takes over a better one only for frame
// generation (GivesWay), and the sharpness Auto runs it at (NIS at 0: 0.09 dB closer to the master than a plain cubic resize and closer on 10 of 11 sources;
// at the core's own 25: 0.51 dB further; 24 pictures, median of the sources); -1 = not a last resort.
struct UpRow { Upscaler v; const wchar_t *name, *full; uint32_t cap; const wchar_t* dll; double Costs::*ms = nullptr; double Costs::*scale = nullptr; bool Costs::*measured = nullptr; int lastResort = -1; };
inline constexpr UpRow kUpRows[] = {
    { Upscaler::Auto, L"", L"upscaling", kCapCount, nullptr },
    { Upscaler::Rtx, L"RTX VSR", L"RTX Video Super Resolution", kCapRtxVsr, L"nvngx_vsr.dll" },
    { Upscaler::Dlss, L"DLSS SR", L"DLSS Super Resolution", kCapDlssSr, L"nvngx_dlss.dll", &Costs::dlssSr },
    { Upscaler::Fsr, L"FSR", L"AMD FSR", kCapFsrSr, L"amd_fidelityfx_upscaler_dx12.dll", &Costs::fsrSr },
    { Upscaler::Nis, L"NIS", L"NVIDIA Image Scaling", kCapNis, nullptr, &Costs::nisSr, nullptr, nullptr, 0 },
    { Upscaler::Xess, L"XeSS SR", L"Intel XeSS Super Resolution", kCapXessSr, L"libxess.dll", &Costs::xessSr, &Costs::xessScale, &Costs::xessMeasured },
    { Upscaler::IntelVsr, L"Intel VSR", L"Intel Video Super Resolution", kCapIvsr, nullptr, &Costs::ivsrSr, &Costs::ivsrScale, &Costs::ivsrMeasured },
    { Upscaler::Anime, L"anime upscaler", L"Anime upscaler", kCapAnimeSr, nullptr } };
inline constexpr const UpRow& UpRowOf(Upscaler u) { for (const UpRow& r : kUpRows) if (r.v == u) return r; return kUpRows[0]; }
// what runs when `asked` is picked: itself where this GPU can, else (and for Auto) RTX VSR on NVIDIA RTX, else FSR, else NIS where the
// host runs pushcore's upscaler stage (a shader of that stage, f04 H5), else none (Off)
inline Upscaler UpscalerThatRuns(const Gpu& g, Upscaler asked) { return asked != Upscaler::Auto && g.has(UpRowOf(asked).cap) ? asked : g.has(kCapRtxVsr) ? Upscaler::Rtx : g.has(kCapFsrSr) ? Upscaler::Fsr : g.stages & settings::kStage_sr ? Upscaler::Nis : Upscaler::Off; }
// Auto's upscalers, the best picture first: the policy data's upscale.method order (AutoOrder). Each entry's "visuals": the multiplier up to which
// Prefer visuals lets it give way while its plan fits: 2 = only to have frame generation at all, 0 = never (the user, 12-05: not even from none
// to 2x); "levels": 1 = it gives way by its own levels inside its plan, so nothing is tried after it
// what a plan delivers: its multiplier where it fits its budget (with what the running graph is allowed over it); else (a pinned or held multiplier) 1, and 0
// when the upscaler alone is too slow
inline int Reach(const Running& run, const Choice& p)
{
    const double hold = TierHoldMs(run, p.fgMethod, p.fgQuality, p.multiplier);
    return p.rung2Carried || p.predictedMs <= p.budgetMs + hold ? p.multiplier : p.multiplier >= 2 ? 1 : 0;
}
// The ONE rule for upscaler against frame generation (the user, 12-02 and 12-05): does the better upscaler's plan give way to the next one's? Prefer
// smoothness: for any multiplier more; Prefer visuals (upscalerFirst: its start order takes the upscaler before the multiplier, a16): only up to the better one's own limit above. A late plan gives way in both presets: to one that fits
// (the limit does not protect it), else to a cheaper one
inline bool GivesWay(bool upscalerFirst, const Running& run, int visuals, const Choice& better, const Choice& next)   // visuals: the better one's entry's limit
{
    const int b = Reach(run, better), n = Reach(run, next); const bool late = b < better.multiplier, fits = n == next.multiplier;
    if (late && !fits && b == n) return next.multiplier >= better.multiplier && next.predictedMs < better.predictedMs;
    const int most = !upscalerFirst || (late && fits) ? PUSHCORE_MAX_MULTIPLIER : visuals ? std::max(visuals, run.atLeast) : 0;
    return std::min(n, most) > std::min(b, most);
}
// animeMs: the anime upscaler's cost a frame, absolute (PickAnimeSr; PlanState.animeSrMs)
inline double VsrCost(const Costs& c, int level, bool ar, double pix, int family, Upscaler method, double animeMs)
{
    if (level < 1) return 0;
    const UpRow& u = UpRowOf(method);
    if (u.ms) return c.*u.ms * pix * c.vsrP95 * (u.scale ? c.*u.scale : 1.0) * (u.measured && c.*u.measured ? 1.0 : c.card);
    if (u.v == Upscaler::Anime) return animeMs;
    return costs::vsrMs(c, ar ? c.vsrAr : costs::vsrTable(c, family), level, pix) * c.vsrScale * c.card;
}
// pushcore's numbering of the upscaler (PUSHCORE_SR_METHOD_* = Upscaler - 1; Auto never reaches pushcore: RTX)
constexpr uint32_t CoreSrMethod(Upscaler u) { return u == Upscaler::Auto ? 0u : uint32_t(int(u) - 1); }
// pushcore's upscaler number (PushCoreStats.srMethod): RTX VSR through ZLUDA is RTX VSR; a plain resize and none are no upscaler (Auto)
constexpr Upscaler UpscalerOfCore(uint32_t m) { return m <= PUSHCORE_SR_METHOD_IVSR || m == PUSHCORE_SR_METHOD_DLSS ? Upscaler(int(m) + 1) : m == PUSHCORE_SR_METHOD_ZLUDA_VSR ? Upscaler::Rtx : m == PUSHCORE_SR_METHOD_PMML ? Upscaler::Anime : Upscaler::Auto; }
// from the last resort to a better upscaler (pushcore's numbers): an upgrade, paced and remembered as one, so the two cannot alternate
inline bool LeavesLastResort(uint32_t from, uint32_t to) { return UpRowOf(UpscalerOfCore(from)).lastResort >= 0 && UpRowOf(UpscalerOfCore(to)).lastResort < 0; }
// the upscaler's visible name, the one map (status line, Decide's notes, VLC/Kodi bridge): full names, RTX VSR with its level (> 0), the anime model's label; nothing for none
inline std::wstring UpscalerName(Upscaler u, int rtxLevel = 0, int animeModel = -1) {
    if (u == Upscaler::Rtx) return rtxLevel > 0 ? L"RTX VSR " + std::to_wstring(rtxLevel) : std::wstring(L"RTX VSR");
    if (u == Upscaler::Anime) return animeModel >= 0 ? std::wstring(AnimeSrModel(animeModel).label) : std::wstring();
    return UpRowOf(u).name;
}

// the sharpness of the upscaler this choice runs: the user's, else the last resort's own where Auto runs it, else the engine's; true = the last resort's
inline bool ChooseSharpness(const Settings& s, Choice& c) { return wire::Choose(c.wire, s, &Settings::upscalerSharpness, s.upscaler == Upscaler::Auto && c.sr ? UpRowOf(c.srMethod).lastResort : wire::kUnset); }

// ------------------------------------------------------------------------------------------------ frame generation
// VFG on a GPU known without NVIDIA's own (gpu.json nativeVfg false) is the DirectML port (Experimental)
inline bool DmlVfg(FgMethod m, const Gpu& g) { return m == FgMethod::Vfg && DmlVfgFamily(g.family); }
inline const wchar_t* FgMethodLabel(FgMethod m, const Gpu& g) { return FgMethodLabel(m, FamilyRow(g.family).id); }   // the GPU family's label (needs.json "names")
// on this GPU: DirectML VFG stops at the engine's limit, native NVIDIA VFG (RTX 30+) at the core's
inline int MaxMultiplier(FgMethod m, const Gpu& g) { const int c = MaxMultiplier(m, g.core); return m == FgMethod::Vfg && !g.nativeVfg() ? std::min(c, kDmlVfgMax) : c; }
// the highest k part B may vary live (pushcore liveMultiplierOk: VFG native NVIDIA its ceiling, PushFlow 2..4; VPL, XeFG, DLSS-G, FSR FG,
// DirectML VFG rebuild): the method's own ceiling (a plan row's fact), within Auto's delivery cap; none beside Intel VSR
inline int LiveCeiling(FgMethod m, const Gpu& g) { return m == FgMethod::Vfg && g.nativeVfg() ? MaxMultiplier(m, g) : m == FgMethod::PushFlow ? std::min(4, MaxMultiplier(m, g)) : 0; }
inline int LiveMax(int ceiling, const Gpu& g, bool ivsr, int cap) { return std::min(cap >= 2 ? cap : g.core.Max(), ivsr ? 0 : ceiling); }
// pushcore's frame generation method (PUSHCORE_FG_* = FgMethod - 1; Auto: VFG); FG off (multiplier < 2) is none (motion rule)
constexpr uint32_t CoreFg(FgMethod m, int multiplier) { return motion::activeFg(m == FgMethod::Auto ? PUSHCORE_FG_VFG : uint32_t(int(m) - 1), uint32_t(std::max(multiplier, 0))); }
// ... and back: the method of pushcore's number (PUSHCORE_FG_NONE and unknown ones: none, Auto), and the quality its settings hold for it
inline bool KnownFg(uint32_t coreFg) { return coreFg <= PUSHCORE_FG_VPL || coreFg == PUSHCORE_FG_HELIXFG; }
inline FgMethod MethodOf(uint32_t coreFg) { return KnownFg(coreFg) ? FgMethod(int(coreFg) + 1) : FgMethod::Auto; }
inline int CoreFgQuality(FgMethod m, const PushCoreSettings& a) { return m == FgMethod::PushFlow ? int(a.fgTier) : m == FgMethod::Dlssg ? (a.fgLite ? kDlssgLiteQ : 0) : int(a.vfgQuality); }
// base quality, upgrade, and the fallback when the base cannot reach 2x (VFG: Medium -> High, Low; PushFlow: Balanced -> Quality, Fast);
// the user's FG quality fixes it. lite: the GPU has DLSS-G's FG Lite: Auto takes it where it reaches a higher multiplier, quality Low means it
struct Tiers { int base, upgrade, fallback; };
inline Tiers TiersOf(FgMethod m, FgQuality q, bool lite = false)
{
    if (m == FgMethod::Dlssg && lite) {
        if (q == FgQuality::Auto) return { 0, -1, kDlssgLiteQ };
        return { int(q) <= 0 ? kDlssgLiteQ : 0, -1, -1 };
    }
    if (m != FgMethod::Vfg && m != FgMethod::PushFlow) return { 0, -1, -1 };
    if (q != FgQuality::Auto) return { int(q), -1, -1 };
    return { 1, 2, 0 };
}
// pushcore runs DirectML VFG at quality 1..2 only (pushmpc::dmlvfg::ClampQuality): planned, costed and applied as that
inline int RunQuality(FgMethod m, int q, const Gpu& g) { return DmlVfg(m, g) ? std::clamp(q, 1, 2) : q; }
inline Tiers TiersOf(FgMethod m, FgQuality q, const Gpu& g)
{
    Tiers t = TiersOf(m, q, g.has(kCapDlssgLite));
    t.base = RunQuality(m, t.base, g);
    for (int* tier : { &t.upgrade, &t.fallback }) if (*tier >= 0) *tier = RunQuality(m, *tier, g);
    return t;
}
inline const wchar_t* QualityName(FgMethod m, int q)
{
    if (m == FgMethod::PushFlow) return q <= 0 ? L"Fast" : q >= 2 ? L"Quality" : L"Balanced";
    if (m == FgMethod::Vfg) return q <= 0 ? L"Low" : q >= 2 ? L"High" : L"Medium";
    if (m == FgMethod::Dlssg && q == kDlssgLiteQ) return L"FG Lite";
    return L"";
}

} // namespace pm
