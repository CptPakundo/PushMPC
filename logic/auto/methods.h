// logic/auto/methods.h - what can upscale and what can generate frames on this GPU: one row per upscaler (names, capability, cost),
// the orders Auto tries, the multipliers and quality tiers, pushcore's numbers for them, the visible names. Pure: no OS call or clock.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include "../settings/settings.h"   // Upscaler, FgMethod, FgQuality
#include "anime_sr.h"               // the anime models' names
#include "caps.h"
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

} // namespace pm
