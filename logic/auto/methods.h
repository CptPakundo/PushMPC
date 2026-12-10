// logic/auto/methods.h - what can upscale and what can generate frames on this GPU: one row per upscaler (names, capability, cost),
// the orders Auto tries, the multipliers and quality tiers, pushcore's numbers for them, the visible names. Pure: no OS call or clock.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include "../settings/settings.h"   // Upscaler, FgMethod, FgQuality
#include "anime_sr.h"               // the anime models' names
#include "caps.h"
#include "motion.h"                 // activeFg: FG off is no method (CoreFg)
#include "plan_costs.h"

namespace pm {

// ------------------------------------------------------------------------------------------------ the upscalers
// The upscalers in the settings page's order, ONE row each: the page's text, the short and the full name, the capability it needs, its DLL
// (version line), and its cost: whose law it counts (itself, or a stand-in's: DLSS SR has NO MEASURED COST of its own, RTX VSR's is counted),
// that law's ms for a 4K output, the learned ratio, and the flag that makes the ms this GPU's own. No ms: RTX VSR's level tables, the anime model's.
struct UpRow { Upscaler v; const wchar_t *text, *name, *full; uint32_t cap; const wchar_t* dll; Upscaler cost; double Costs::*ms = nullptr; double Costs::*scale = nullptr; bool Costs::*measured = nullptr; };
inline constexpr UpRow kUpRows[] = {
    { Upscaler::Auto, L"Auto", L"", L"upscaling", kCapCount, nullptr, Upscaler::Rtx },
    { Upscaler::Rtx, L"RTX VSR", L"RTX VSR", L"RTX Video Super Resolution", kCapRtxVsr, L"nvngx_vsr.dll", Upscaler::Rtx },
    { Upscaler::Dlss, L"DLSS SR", L"DLSS SR", L"DLSS Super Resolution", kCapDlssSr, L"nvngx_dlss.dll", Upscaler::Rtx },
    { Upscaler::Fsr, L"FSR", L"FSR", L"AMD FSR", kCapFsrSr, L"amd_fidelityfx_upscaler_dx12.dll", Upscaler::Fsr, &Costs::fsrSr },
    { Upscaler::Nis, L"NIS", L"NIS", L"NVIDIA Image Scaling", kCapNis, nullptr, Upscaler::Nis, &Costs::nisSr },
    { Upscaler::Xess, L"XeSS SR (Intel)", L"XeSS SR", L"Intel XeSS Super Resolution", kCapXessSr, L"libxess.dll", Upscaler::Xess, &Costs::xessSr, &Costs::xessScale, &Costs::xessMeasured },
    { Upscaler::IntelVsr, L"Intel VSR", L"Intel VSR", L"Intel Video Super Resolution", kCapIvsr, nullptr, Upscaler::IntelVsr, &Costs::ivsrSr, &Costs::ivsrScale, &Costs::ivsrMeasured },
    { Upscaler::Anime, L"Anime upscaler", L"anime upscaler", L"Anime upscaler", kCapAnimeSr, nullptr, Upscaler::Anime } };
inline constexpr const UpRow& UpRowOf(Upscaler u) { for (const UpRow& r : kUpRows) if (r.v == u) return r; return kUpRows[0]; }
// what runs when `asked` is picked: itself where this GPU can, else (and for Auto) RTX VSR on NVIDIA RTX, else FSR, else NIS
inline Upscaler UpscalerThatRuns(const Gpu& g, Upscaler asked) { return asked != Upscaler::Auto && g.has(UpRowOf(asked).cap) ? asked : g.has(kCapRtxVsr) ? Upscaler::Rtx : g.has(kCapFsrSr) ? Upscaler::Fsr : Upscaler::Nis; }
inline double VsrCost(const Costs& c, int level, bool ar, double pix, int family = 0, Upscaler method = Upscaler::Rtx)
{
    if (level < 1) return 0;
    const UpRow& u = UpRowOf(UpRowOf(method).cost);
    if (u.ms) return c.*u.ms * pix * c.vsrP95 * (u.scale ? c.*u.scale : 1.0) * (u.measured && c.*u.measured ? 1.0 : c.card);
    if (u.v == Upscaler::Anime) return c.animeSrMs;   // absolute (PickAnimeSr)
    return costs::vsrMs(c, ar ? c.vsrAr : costs::vsrTable(c, family), level, pix) * c.vsrScale * c.card;
}
// pushcore's numbering of the upscaler (PUSHCORE_SR_METHOD_* = Upscaler - 1; Auto never reaches pushcore: RTX)
inline uint32_t CoreSrMethod(Upscaler u) { return u == Upscaler::Auto ? 0u : uint32_t(int(u) - 1); }
// pushcore's upscaler number (PushCoreStats.srMethod): RTX VSR through ZLUDA is RTX VSR; a plain resize and none are no upscaler (Auto)
inline Upscaler UpscalerOfCore(uint32_t m) { return m <= PUSHCORE_SR_METHOD_IVSR || m == PUSHCORE_SR_METHOD_DLSS ? Upscaler(int(m) + 1) : m == PUSHCORE_SR_METHOD_ZLUDA_VSR ? Upscaler::Rtx : m == PUSHCORE_SR_METHOD_PMML ? Upscaler::Anime : Upscaler::Auto; }
// the upscaler's visible name, the one map (status line, Decide's notes, VLC/Kodi bridge): full names, RTX VSR with its level (> 0), the anime model's label; nothing for none
inline std::wstring UpscalerName(Upscaler u, int rtxLevel = 0, int animeModel = -1) {
    if (u == Upscaler::Rtx) return rtxLevel > 0 ? L"RTX VSR " + std::to_wstring(rtxLevel) : std::wstring(L"RTX VSR");
    if (u == Upscaler::Anime) return animeModel >= 0 ? std::wstring(AnimeSrModel(animeModel).label) : std::wstring();
    return UpRowOf(u).name;
}

// ------------------------------------------------------------------------------------------------ frame generation
// VFG on a known GPU without NVIDIA's own (AMD, Intel, other GPUs, RTX 20, GTX) is the DirectML port (Experimental)
inline bool DmlVfg(FgMethod m, const Gpu& g) { return m == FgMethod::Vfg && g.family != kFamUnknown && !g.nativeVfg(); }
inline const wchar_t* FgMethodLabel(FgMethod m, const Gpu& g) { return DmlVfg(m, g) ? L"DirectML VFG (Experimental)" : FgMethodLabel(m); }
// The order Auto tries the methods in, by GPU family; Decide takes the first that reaches 2x within the budget.
inline std::vector<FgMethod> FgOrder(const Gpu& g)
{
    using M = FgMethod;
    // HelixSR FG (2x to 6x, the same FidelityFX interpolation) stands before FSR FG, XeSS FG (2x to 4x, any Shader Model 6.4 GPU) before the 2x-only methods
    std::vector<M> o;
    switch (g.family) {
    // NVOF FG (NVIDIA's optical-flow engine + FSR 3.1 interpolation) before FSR FG: 30.29 dB against 29.96 (PushFlow Fast 28.82) on
    // held-out frames (synthetic pan / zoom, 1080p 30 -> 60, RTX 5090), and its flow takes no shader time
    case kRtx50: case kRtx40: case kRtx30: o = { M::Vfg, M::Dlssg, M::PushFlow, M::Nvof, M::Fsr }; break;
    case kRtx20: o = { M::Dlssg, M::PushFlow, M::Nvof, M::Fsr }; break;
    case kGtx: o = { M::Dlssg, M::PushFlow, M::XeFg, M::HelixFg, M::Nvof, M::Fsr }; break;   // DLSS-G: GTX 16 with the port only (kCapDlssg)
    // VPL first only where it passed its default-on gate (discrete Arc: a quality margin over a blend like PushFlow Fast's, <= 20.8 ms per source frame)
    case kIntel: if (g.vplGate) o = { M::Vpl, M::XeFg, M::PushFlow, M::HelixFg, M::Fsr }; else o = { M::XeFg, M::PushFlow, M::Vpl, M::HelixFg, M::Fsr }; break;
    case kOtherGpu: o = { M::PushFlow, M::XeFg, M::HelixFg, M::Fsr }; break;
    case kRdna1: case kAmdOther: o = { M::PushFlow, M::XeFg, M::HelixFg, M::Fsr, M::AmdFrc }; break;
    default: o = { M::PushFlow, M::HelixFg, M::Fsr, M::AmdFrc };   // Radeon RX 6000+
    }
    // DirectML VFG, where its self-test is pending or passed (kCapVfg), right before PushFlow: the order measured on NVIDIA; off NVIDIA its cost is learned live
    if (!g.nativeVfg() && g.has(kCapVfg)) o.insert(std::find(o.begin(), o.end(), M::PushFlow), M::Vfg);
    return o;
}
// ... and a weak GPU's cold start: PushFlow late until its speed test has measured the card, then the measured cost decides
inline std::vector<FgMethod> FgOrder(const Gpu& g, const Costs& c)
{
    if (IsWeakGpu(g.family, g.name) && !c.pfBenched) return { FgMethod::Nvof, FgMethod::HelixFg, FgMethod::Fsr, FgMethod::Vpl, FgMethod::XeFg, FgMethod::PushFlow, FgMethod::AmdFrc };
    return FgOrder(g);
}
// on this GPU: DirectML VFG stops at the engine's limit, native NVIDIA VFG (RTX 30+) at the core's
inline int MaxMultiplier(FgMethod m, const Gpu& g) { const int c = MaxMultiplier(m, g.core); return m == FgMethod::Vfg && !g.nativeVfg() ? std::min(c, kDmlVfgMax) : c; }
inline int LiveMax(FgMethod m, const Gpu& g, bool ivsr, int cap) { return std::min(cap >= 2 ? cap : g.core.Max(), ivsr ? 0 : m == FgMethod::Vfg && g.nativeVfg() ? MaxMultiplier(m, g) : m == FgMethod::PushFlow ? std::min(4, MaxMultiplier(m, g)) : 0); }   // the highest k part B may vary live (pushcore liveMultiplierOk: VFG native NVIDIA its ceiling, PushFlow 2..4; Intel VSR, VPL, XeFG, DLSS-G, FSR FG, DirectML VFG rebuild), within Auto's delivery cap
// pushcore's frame generation method (PUSHCORE_FG_* = FgMethod - 1; Auto: VFG); FG off (multiplier < 2) is none (motion rule)
inline uint32_t CoreFg(FgMethod m, int multiplier) { return motion::activeFg(m == FgMethod::Auto ? PUSHCORE_FG_VFG : uint32_t(int(m) - 1), uint32_t(std::max(multiplier, 0))); }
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
