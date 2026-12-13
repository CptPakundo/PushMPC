// The unlocks' names and switch rules, pure (every OS): the value names of the Unlocks group (settings.ini keys off
// Windows), their PUSHMPC_DISABLE_<NAME> environment off switches, and how a switch's text reads as a mode. The readers:
// Windows engine/include/pushmpc/unlocks.h ReadUnlockMode; every system routes/vapoursynth/src/platform.h ReadUnlockSetting.
#pragma once
#include <cwctype>
#include <string>
#include <string_view>

namespace pmu {

enum class Unlock : int { Gtx16Vsr, ZludaVsr, XessFg, VplFi, VplSr, NvofWarp, Fsr4Int8, SubtitleHoldAuto, XessSr, IntelVsr, TuringDlssg, AmpereDlssg, HelixFg, HlxFsr4, DmlVfg, Count };
inline const wchar_t* UnlockName(Unlock u)
{
    static const wchar_t* n[] = { L"Gtx16Vsr", L"ZludaVsr", L"XessFg", L"VplFi", L"VplSr", L"NvofWarp", L"Fsr4Int8", L"SubtitleHoldAuto", L"XessSr", L"IntelVsr", L"TuringDlssg", L"AmpereDlssg", L"HelixFg", L"HlxFsr4", L"DmlVfg" };
    static_assert(std::size(n) == size_t(Unlock::Count), "one name per unlock");
    const int i = int(u);
    return i >= 0 && i < int(Unlock::Count) ? n[i] : L"?";
}
enum class UnlockMode { Auto, Off, On };
inline std::wstring EnvName(Unlock u)
{
    std::wstring s = L"PUSHMPC_DISABLE_";
    for (const wchar_t* p = UnlockName(u); *p; ++p) s += wchar_t(towupper(*p));
    return s;   // e.g. PUSHMPC_DISABLE_GTX16VSR
}
// an environment value that switches on: "1" / "true" / "yes" / "on", any case
inline bool EnvOn(std::wstring_view v)
{
    std::wstring s(v); for (auto& c : s) c = wchar_t(towlower(c));
    return s == L"1" || s == L"true" || s == L"yes" || s == L"on";
}
// a switch stored as text (settings.ini): the environment's off wins; "0" off, "1" forced on, anything else Auto
inline UnlockMode ModeOf(bool envOff, std::string_view stored)
{
    return envOff || stored == "0" ? UnlockMode::Off : stored == "1" ? UnlockMode::On : UnlockMode::Auto;
}

} // namespace pmu
