// PushMPC's own settings as stored: HKCU\Software\PushMPC (REG_SZ unless DWORD, absent = the default). The values, words and
// defaults are logic/settings/settings.h; tests/contract/settings_corpus replays every stored value through LoadSettings and the raw writer.
// Debug and test values stay in HKCU\Software\PushMPC\Filter (see ReadConfig in PushMpcFilter.cpp).
#pragma once
#include <windows.h>
#include "../../logic/settings/settings.h"
#include "../../platform/os/writer_lock.h"

namespace pm {

// the settings key is the root itself (pm::Root(), names table kRegRoot)
inline std::wstring SettingsKey() { return Root(); }

inline std::wstring RegReadStr(HKEY k, const wchar_t* name)
{
    wchar_t buf[256] = {};
    DWORD sz = sizeof(buf) - 2, type = 0;
    if (k && RegQueryValueExW(k, name, nullptr, &type, (BYTE*)buf, &sz) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) return buf;
    if (k && RegQueryValueExW(k, name, nullptr, &type, nullptr, nullptr) == ERROR_SUCCESS && type == REG_DWORD) {
        DWORD d = 0; sz = sizeof(d);
        if (RegQueryValueExW(k, name, nullptr, &type, (BYTE*)&d, &sz) == ERROR_SUCCESS) return std::to_wstring(d);
    }
    return {};
}
inline bool RegReadBool(HKEY k, const wchar_t* name, bool def)
{
    DWORD d = 0, sz = sizeof(d), type = 0;
    if (k && RegQueryValueExW(k, name, nullptr, &type, (BYTE*)&d, &sz) == ERROR_SUCCESS && type == REG_DWORD) return d != 0;
    const std::wstring s = RegReadStr(k, name);
    return s.empty() ? def : ParseOnOff(s, def ? 1 : 0) == 1;
}
inline Settings LoadSettings()
{
    Settings s;
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return s;
    s.enable = RegReadBool(k, L"Enable", true);
    s.smoother = ParseChoice(RegReadStr(k, L"Smoother"), 2, kMaxSmoother, kAuto);
    s.sharper = ParseChoice(RegReadStr(k, L"Sharper"), 1, 4, kAuto);
    NrMenuFromStored(RegReadStr(k, L"NeuralRendering"), RegReadStr(k, L"CleanUp"), RegReadStr(k, L"NrAutoPreset"), s.cleanUp, s.nrPreset);
    for (wchar_t ch : RegReadStr(k, L"HdrCurve")) if (ch > L' ' && ch <= L'~' && s.hdrCurve.size() < kHdrCurveIdMax) s.hdrCurve += char(ch);   // a printable ASCII id, as the core takes it
    if (_stricmp(s.hdrCurve.c_str(), "off") == 0) s.hdrCurve.clear();   // "Off" = absent (one Off item on the page)
    s.nrTone = ParseNrUnit(RegReadStr(k, L"NrTone"));
    s.nrStructure = ParseNrUnit(RegReadStr(k, L"NrStructure"));
    auto word = [&](const wchar_t* name, const auto& list, auto& out) { out = FromWord(list, RegReadStr(k, name), out); };   // an absent / unknown word keeps the default
    word(L"SdrToHdr", settings::kWords_sdrToHdr, s.sdrToHdr);   // on: SDR video as HDR10 when Windows HDR is on
    word(L"NrPriority", settings::kWords_nrPriority, s.nrPriority);
    word(L"AutoPreset", settings::kWords_preset, s.preset);
    word(L"FgQuality", settings::kWords_fgQuality, s.fgQuality);
    word(L"VsrStyle", settings::kWords_vsrStyle, s.vsrStyle);
    // settings saved before version 2 wrote "Medium" / "Standard" as the default: that is Auto now (Medium, High where it fits)
    if (_wtoi(RegReadStr(k, L"SettingsVersion").c_str()) < 2) {
        if (s.fgQuality == FgQuality::Medium) s.fgQuality = FgQuality::Auto;
        if (s.vsrStyle == VsrStyle::Standard) s.vsrStyle = VsrStyle::Auto;
    }
    word(L"FgMethod", settings::kWords_fgMethod, s.fgMethod);
    word(L"Vrr", settings::kWords_vrr, s.vrr);
    word(L"Upscaler", settings::kWords_upscaler, s.upscaler);
    s.animeModel = RegReadStr(k, L"AnimeModel");
    if (_wcsicmp(s.animeModel.c_str(), L"Auto") == 0) s.animeModel.clear();
    word(L"UpscaleTarget", settings::kWords_target, s.target);
    word(L"CleanUpStrength", settings::kWords_strength, s.strength);
    word(L"Deband", settings::kWords_deband, s.deband);
    word(L"DebandStrength", settings::kWords_debandStrength, s.debandStrength);
    word(L"GrainRemoval", settings::kWords_grainRemoval, s.grainRemoval);
    s.grainStrength = ParseGrainStrength(RegReadStr(k, L"GrainStrength"));
    word(L"SubtitleHold", settings::kWords_subtitleHold, s.subtitleHold);
    word(L"HudLock", settings::kWords_hudLock, s.hudLock);
    word(L"Animation", settings::kWords_animation, s.animation);
    word(L"AnimationMode", settings::kWords_animMode, s.animMode);
    word(L"HoldTransients", settings::kWords_holdTransients, s.holdTransients);
    word(L"HoldUnexplained", settings::kWords_holdUnexplained, s.holdUnexplained);
    word(L"LineArt", settings::kWords_lineArt, s.lineArt);
    word(L"HdrBoost", settings::kWords_hdrBoost, s.hdrBoost);
    word(L"HdrMethod", settings::kWords_hdrMethod, s.hdrMethod);
    s.sdrGamma24 = RegReadStr(k, L"SdrGamma") == L"2.4";
    word(L"HdrToSdr", settings::kWords_hdrToSdr, s.hdrToSdr);
    s.hdrLimit = RegReadBool(k, L"HdrLimit", true);
    word(L"HdrPin", settings::kWords_hdrPin, s.hdrPin);
    { const int p = _wtoi(RegReadStr(k, L"DisplayPeak").c_str()); s.displayPeak = p >= kDisplayPeakMin && p <= kDisplayPeakMax ? p : 0; }
    word(L"Osd", settings::kWords_osd, s.osd);
    word(L"OsdDetail", settings::kWords_osdDetail, s.osdDetail);
    word(L"OsdCorner", settings::kWords_osdCorner, s.osdCorner);   // P873
    word(L"OnBattery", settings::kWords_onBattery, s.onBattery);
    s.frameLog = RegReadBool(k, L"FrameLog", false);
    for (int i = 0; i < wire::kRowCount; ++i) wire::Parse(wire::kRows[i], std::wstring_view(RegReadStr(k, wire::Key(wire::kRows[i]).c_str())), s.*wire::kMembers<Settings>[i]);   // the wire rows (absent / unknown word = Auto)
    RegCloseKey(k);
    return s;
}

namespace detail {
inline bool SaveAll(const Settings& s)   // the whole set; only UpdateSettings calls it (and the corpus, on its scratch key)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    auto str = [&](const wchar_t* n, const std::wstring& v) { RegSetValueExW(k, n, 0, REG_SZ, (const BYTE*)v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t))); };
    auto dw = [&](const wchar_t* n, bool v) { const DWORD d = v ? 1 : 0; RegSetValueExW(k, n, 0, REG_DWORD, (const BYTE*)&d, sizeof(d)); };
    dw(L"Enable", s.enable);
    str(L"Smoother", ChoiceStr(s.smoother));
    str(L"Sharper", ChoiceStr(s.sharper));
    str(L"NeuralRendering", NrModeStr(s.cleanUp));
    str(L"CleanUp", NrLegacyStr(s.cleanUp));   // legacy mirror: an older build reads only this (Auto there = Off), every preset
    str(L"NrAutoPreset", NrPresetStr(s.nrPreset));   // always written: the preset survives Off and Custom
    str(L"NrPriority", NrPriorityStr(s.nrPriority));   // NRS7: always written, like the preset
    if (!s.hdrCurve.empty()) str(L"HdrCurve", std::wstring(s.hdrCurve.begin(), s.hdrCurve.end())); else RegDeleteValueW(k, L"HdrCurve");   // Off = absent
    str(L"SdrToHdr", OnOffStr(s.sdrToHdr));
    str(L"AutoPreset", AutoPresetStr(s.preset));
    str(L"FgQuality", FgQualityStr(s.fgQuality));
    str(L"FgMethod", FgMethodStr(s.fgMethod));
    str(L"Vrr", VrrStr(s.vrr));
    str(L"Upscaler", UpscalerStr(s.upscaler));
    str(L"AnimeModel", s.animeModel.empty() ? std::wstring(L"Auto") : s.animeModel);
    str(L"SettingsVersion", L"2");
    str(L"UpscaleTarget", TargetStr(s.target));
    str(L"CleanUpStrength", StrengthStr(s.strength));
    if (NrUnit(s.nrTone)) str(L"NrTone", NrUnitStr(s.nrTone)); else RegDeleteValueW(k, L"NrTone");
    if (NrUnit(s.nrStructure)) str(L"NrStructure", NrUnitStr(s.nrStructure)); else RegDeleteValueW(k, L"NrStructure");
    str(L"VsrStyle", VsrStyleStr(s.vsrStyle));
    str(L"Deband", OnOffStr(s.deband));
    str(L"DebandStrength", DebandStrengthStr(s.debandStrength));
    str(L"GrainRemoval", OnOffStr(s.grainRemoval));
    str(L"GrainStrength", GrainStrengthStr(s.grainStrength));
    str(L"SubtitleHold", OnOffStr(s.subtitleHold));
    str(L"HudLock", OnOffStr(s.hudLock));
    str(L"Animation", OnOffStr(s.animation));
    str(L"AnimationMode", s.animMode == 0 ? L"Full" : s.animMode == 1 ? L"CameraOnly" : s.animMode == 2 ? L"Off" : L"Auto");
    str(L"HoldTransients", OnOffStr(s.holdTransients));
    str(L"HoldUnexplained", OnOffStr(s.holdUnexplained));
    str(L"LineArt", OnOffStr(s.lineArt));
    str(L"HdrBoost", HdrBoostStr(s.hdrBoost));
    str(L"HdrMethod", HdrMethodStr(s.hdrMethod));
    dw(L"HdrLimit", s.hdrLimit);
    str(L"HdrPin", s.hdrPin == 0 ? L"Off" : s.hdrPin == 1 ? L"PushMPC" : L"Everywhere");
    str(L"DisplayPeak", s.displayPeak ? std::to_wstring(s.displayPeak) : std::wstring(L"Auto"));
    str(L"Osd", s.osd == OsdMode::Off ? L"Off" : s.osd == OsdMode::Always ? L"Always" : L"Brief");
    str(L"OsdDetail", s.osdDetail == OsdDetail::Stats ? L"Stats" : s.osdDetail == OsdDetail::Detailed ? L"Detailed" : L"Basic");
    str(L"OsdCorner", OsdCornerStr(s.osdCorner));   // P873
    str(L"OnBattery", s.onBattery == BatteryMode::Same ? L"Same" : L"Light");
    // SdrGamma and HdrToSdr are registry-only (never written here, so the page keeps them)
    dw(L"FrameLog", s.frameLog);
    for (int i = 0; i < wire::kRowCount; ++i) if (const std::string w = wire::Word(wire::kRows[i], s.*wire::kMembers<Settings>[i]); !w.empty()) str(wire::Key(wire::kRows[i]).c_str(), std::wstring(w.begin(), w.end())); else RegDeleteValueW(k, wire::Key(wire::kRows[i]).c_str());   // the wire rows: a pin's word; Auto = no value
    RegCloseKey(k);
    return true;
}
}  // namespace detail

// The ONE writer of the settings (the property page, the companion app): fn(Settings&) gets them as stored now, under the lock
template <class F> StoreSave UpdateSettings(F&& fn) { return UpdateStored(names::kSettingsWriteMutexWin, LoadSettings, detail::SaveAll, fn); }

} // namespace pm
