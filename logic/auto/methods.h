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
// Which method is tried is the one search's (pick.h) by the scores (schema/auto/quality.json); a type the scores do not know, and a user's own preset, go by an
// order (schema/auto/types.json "orders"). The facts its rows may read: the GPU's family and what runs on it, the film, the battery.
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
// ... for who asks without a plan: drawn is what the user says of it, else what was measured so far
inline policy::Facts SourceFacts(const policy::Layer& P, const Settings& s, const Source& src)
{
    const bool measured = s.animation == kAuto && src.contentClass == 1;
    return SourceFacts(P, src, measured || (s.animation != kAuto && s.animation != kOff), measured && src.contentCg);
}
// grain removal for this film, the one answer for the core's plan and for each engine that does it itself: 0 off, 1 the user's own On, 2 Auto has it on (the preset's autoOn): while grain is measured
inline int GrainRemovalFor(const Settings& s, const policy::Layer& P, const policy::Facts& film) { return AutoSwitch(s.grainRemoval, false, policy::AutoOn(P, settings::kTable[settings::kRow_grainRemoval].field, film)); }
inline policy::Facts OrderFacts(const Gpu& g, std::optional<bool> animation = std::nullopt, const std::string& battery = "false")
{
    const auto yes = [](bool b) { return std::string(b ? "true" : "false"); };
    policy::Facts f{ { "family", FamilyRow(g.family).id }, { "xess", yes(FamilyRow(g.family).xess) }, { "vfgAvailable", yes(g.has(kCapVfg)) },
                     { "battery", battery }, { "core", yes(g.stages & settings::kStage_core) } };   // core: pushcore's graph runs (else the host's own engine rows)
    if (animation) f["animation"] = yes(*animation);
    return f;
}
// the provider of a choice type whose native word stands for this stored value ("": none)
template <size_t N> std::string ProviderOf(const policy::Types& T, const char* type, int value, const settings::Word (&words)[N])
{
    if (const policy::Type* t = T.find(type)) for (const policy::Impl& i : t->impls) if (const settings::Word* w = wire::FindWord(words, int(N), std::string_view(i.native)); w && int(w->v) == value) return i.provider;
    return {};
}
// an impl's stored value: its native word in the generated word list `words` (none: this build stores no such value)
template <size_t N> const settings::Word* NativeWord(const policy::Impl& i, const settings::Word (&words)[N]) { return wire::FindWord(words, int(N), std::string_view(i.native)); }
// a choice type's providers in Auto's order under the facts (OrderFacts): each impl with its row entry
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
// level tables (Auto too), the anime model's. lastResort: the cheapest one, and the sharpness Auto runs it at (NIS at 0: 0.09 dB closer to the master than a plain cubic resize and closer on 10 of 11 sources;
// at the core's own 25: 0.51 dB further; 24 pictures, median of the sources); -1 = not a last resort.
// twoSteps, above: whether it can run twice in a row, and past the output (PickSrWay); NIS in two steps is the engine's own.
struct UpRow { Upscaler v; const wchar_t *name, *full; uint32_t cap; const wchar_t* dll; bool twoSteps = false, above = false; double Costs::*ms = nullptr; double Costs::*scale = nullptr; bool Costs::*measured = nullptr; int lastResort = -1; costs::Id first = costs::Id::VsrStandard; bool Costs::*learned = nullptr; const char *method = "", *member = ""; };   // first, learned: the figure its cost stands on, and the flag that says this PC measured it; method, member: its name in types.json, which the store of measured costs keeps it under, and the learned ratio's (learned_costs.h Slots)
inline constexpr UpRow kUpRows[] = {
    { Upscaler::Auto, L"", L"upscaling", kCapCount, nullptr },
    { Upscaler::Rtx, L"RTX VSR", L"RTX Video Super Resolution", kCapRtxVsr, L"nvngx_vsr.dll", true, true, nullptr, nullptr, nullptr, -1, costs::Id::VsrStandard, &Costs::learnedVsr, "nvidia.vsr", "VsrScale" },
    { Upscaler::Dlss, L"DLSS SR", L"DLSS Super Resolution", kCapDlssSr, L"nvngx_dlss.dll", true, false, &Costs::dlssSr, &Costs::dlssScale, nullptr, -1, costs::Id::DlssSr, &Costs::learnedDlss, "nvidia.dlss", "DlssScale" },
    { Upscaler::Fsr, L"FSR", L"AMD FSR", kCapFsrSr, L"amd_fidelityfx_upscaler_dx12.dll", true, false, &Costs::fsrSr, &Costs::fsrScale, nullptr, -1, costs::Id::FsrSr, &Costs::learnedFsr, "amd.fsr", "FsrScale" },
    { Upscaler::Nis, L"NIS", L"NVIDIA Image Scaling", kCapNis, nullptr, true, false, &Costs::nisSr, &Costs::nisScale, nullptr, 0, costs::Id::NisSr, &Costs::learnedNis, "pushfps.nis", "NisScale" },
    { Upscaler::Xess, L"XeSS SR", L"Intel XeSS Super Resolution", kCapXessSr, L"libxess.dll", false, false, &Costs::xessSr, &Costs::xessScale, &Costs::xessMeasured, -1, costs::Id::XessSr, &Costs::learnedXess, "intel.xess", "XessScale" },
    { Upscaler::IntelVsr, L"Intel VSR", L"Intel Video Super Resolution", kCapIvsr, nullptr, false, false, &Costs::ivsrSr, &Costs::ivsrScale, &Costs::ivsrMeasured, -1, costs::Id::IntelVsr, &Costs::learnedIvsr, "intel.vsr", "IvsrScale" },
    { Upscaler::Anime, L"anime upscaler", L"Anime upscaler", kCapAnimeSr, nullptr } };
inline constexpr const UpRow& UpRowOf(Upscaler u) { for (const UpRow& r : kUpRows) if (r.v == u) return r; return kUpRows[0]; }
// what runs when `asked` is picked: itself where this GPU can, else (and for Auto) RTX VSR on NVIDIA RTX, else FSR, else NIS where the
// host runs pushcore's upscaler stage (a shader of that stage, f04 H5), else none (Off)
inline Upscaler UpscalerThatRuns(const Gpu& g, Upscaler asked) { return asked != Upscaler::Auto && g.has(UpRowOf(asked).cap) ? asked : g.has(kCapRtxVsr) ? Upscaler::Rtx : g.has(kCapFsrSr) ? Upscaler::Fsr : g.stages & settings::kStage_sr ? Upscaler::Nis : Upscaler::Off; }
// this run's costs as every plan on this GPU counts them: FSR as this card runs it, until this PC has measured it, and the Intel
// self-tests' measurements in place of the priors (absolute: measured on this GPU)
inline Costs PlanCosts(Costs c, const Gpu& g)
{
    if (!c.learnedFsr && g.has(kCapHlxFsr4)) c.fsrSr *= c.hlxFsrShare;
    if (g.ivsrMs4k > 0 && !c.ivsrMeasured) { c.ivsrSr = g.ivsrMs4k; c.ivsrMeasured = true; }
    if (g.vplMs1080 > 0 && !c.vplMeasured) { c.vplFi = g.vplMs1080; c.vplMeasured = true; }
    if (g.xessMs4k > 0 && !c.xessMeasured) { c.xessSr = g.xessMs4k; c.xessMeasured = true; }
    if (g.xefgMs4k > 0 && !c.xefgMeasured) { c.xefgPerFrame = g.xefgMs4k; c.xefgMeasured = true; }
    return c;
}
// animeMs: the anime upscaler's cost a frame, absolute (PickAnimeSr; PlanState.animeSrMs)
inline double VsrCost(const Costs& c, int level, bool ar, double pix, int family, Upscaler method, double animeMs)
{
    if (level < 1) return 0;
    const UpRow& u = UpRowOf(method);
    if (u.ms) return c.*u.ms * pix * c.vsrP95 * c.*u.scale * (u.measured && c.*u.measured ? 1.0 : c.card);
    if (u.v == Upscaler::Anime) return animeMs;
    if (c.vsrWaitMs > 0) return c.vsrWaitMs;
    return costs::vsrMs(c, ar ? c.vsrAr : costs::vsrTable(c, family), level, pix) * RatioAt(c, kSizeVsr, c.vsrScale, pix) * c.card;
}
// The optional way a picture is enlarged by (sizes.h SrWayOf), asked as the two settings ask; the plan and the core read this one answer. A picked Smart upscaling
// wins over both; outside: this upscaler runs beside the engine here (RTX VSR through ZLUDA, HelixSR's FSR); lost: what did not start (PUSHCORE_SRLOST_*).
// note: the sizes it goes through, or why the asked way does not run; "" where nothing was asked, or the core says it (lost)
struct SrWayAsk { bool twoSteps = false, above = false, smart = false, outside = false; uint32_t lost = 0; };
struct SrWayPick { SrWay way = SrWay::Once; Extent via{}; std::wstring note; };
constexpr uint32_t SrWayBit(SrWay w) { return w == SrWay::TwoSteps ? PUSHCORE_SRLOST_TWO_STEPS : w == SrWay::Above ? PUSHCORE_SRLOST_ABOVE : 0u; }
constexpr const wchar_t* SrWayName(SrWay w) { return w == SrWay::TwoSteps ? L"two steps" : L"supersampling"; }
constexpr bool SrOutside(Upscaler u, bool nvidia, uint32_t family) { return (u == Upscaler::Rtx && !nvidia) || (u == Upscaler::Fsr && HlxFsr4Of(family) != 0); }
inline SrWayPick PickSrWay(const UpRow& u, const SrWayAsk& a, Extent src, Extent out)
{
    const SrWay asked = SrWayOf(a.twoSteps, a.above, src, out), way = a.smart || a.outside ? SrWay::Once : SrWayOf(a.twoSteps && u.twoSteps, a.above && u.above, src, out);
    if (!a.twoSteps && !a.above) return {};
    const auto name = [](SrWay w) { return std::wstring(SrWayName(w)); };
    const auto size = [](Extent e) { return std::to_wstring(e.w) + L"x" + std::to_wstring(e.h); };
    if (asked == SrWay::Once) {
        const std::string times = Printed("%.1f", double(out.w) / src.w);
        return { asked, {}, name(a.twoSteps ? SrWay::TwoSteps : SrWay::Above) + L": not needed, " + std::wstring(times.begin(), times.end()) + L"x" };
    }
    if (way == SrWay::Once) return { way, {}, name(asked) + L": not with " + (a.smart ? L"Smart upscaling" : u.name) };
    if (a.lost & SrWayBit(way)) return {};
    const Extent via = way == SrWay::TwoSteps ? Between(src, out) : Above(out);
    return { way, via, name(way) + L": " + size(via) + L", then " + size(out) };
}
// ... and what the upscaler costs by it: two steps are two passes (pixVia: the first one's result), supersampling its share more; each its own learned ratio
inline double SrCost(const Costs& c, SrWay way, double pixVia, int level, bool ar, double pix, int family, Upscaler method, double animeMs)
{
    if (way != SrWay::TwoSteps) return VsrCost(c, level, ar, pix, family, method, animeMs) * (way == SrWay::Above ? c.srAbove * c.srWayScale[1] : 1);
    Costs second = c; second.srcPix = pixVia;
    return (VsrCost(c, level, ar, pixVia, family, method, animeMs) + VsrCost(second, level, ar, pix, family, method, animeMs)) * c.srWayScale[0];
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

// the level's word of a method's quality (types.json's native words; "": it has one level), FSR 4's own frames apart from FSR 3.1's
inline std::string FgLevelWord(FgMethod m, int q, const Gpu& g)
{
    if (m == FgMethod::PushFlow) return q <= 0 ? "fast" : q >= 2 ? "quality" : "balanced";
    if (m == FgMethod::Vfg) return q <= 0 ? "low" : q >= 2 ? "high" : "medium";
    return m == FgMethod::Dlssg && q == kDlssgLiteQ ? "lite" : m == FgMethod::Fsr && g.has(kCapFsr4Fg) ? "4" : "";
}

} // namespace pm
