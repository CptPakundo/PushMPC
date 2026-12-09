// PushMPC's own settings as stored: HKCU\Software\PushMPC (REG_SZ unless DWORD, absent = the default). The values, words and
// defaults are logic/settings/settings.h; tests/contract/settings_corpus replays every stored value through these two functions.
// Debug and test values stay in HKCU\Software\PushMPC\Filter (see ReadConfig in PushMpcFilter.cpp).
#pragma once
#include <windows.h>
#include "../../logic/settings/settings.h"
#include "../../pushmpc/include/pushmpc/pm_root.h"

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
    s.nrPriority = ParseNrPriority(RegReadStr(k, L"NrPriority"), NrPriority::Visuals);
    for (wchar_t ch : RegReadStr(k, L"HdrCurve")) if (ch > L' ' && ch <= L'~' && s.hdrCurve.size() < kHdrCurveIdMax) s.hdrCurve += char(ch);   // a printable ASCII id, as the core takes it
    if (_stricmp(s.hdrCurve.c_str(), "off") == 0) s.hdrCurve.clear();   // "Off" = absent (one Off item on the page)
    s.nrTone = ParseNrUnit(RegReadStr(k, L"NrTone"));
    s.nrStructure = ParseNrUnit(RegReadStr(k, L"NrStructure"));
    s.sdrToHdr = ParseOnOff(RegReadStr(k, L"SdrToHdr"), kAuto);   // on: SDR video as HDR10 when Windows HDR is on
    s.preset = ParseAutoPreset(RegReadStr(k, L"AutoPreset"), AutoPreset::Visuals);
    const std::wstring q = RegReadStr(k, L"FgQuality");
    s.fgQuality = _wcsicmp(q.c_str(), L"High") == 0 ? FgQuality::High : _wcsicmp(q.c_str(), L"Low") == 0 ? FgQuality::Low
                : _wcsicmp(q.c_str(), L"Medium") == 0 ? FgQuality::Medium : FgQuality::Auto;
    // settings saved before version 2 wrote "Medium" as the default: that is Auto now (Medium, High where it fits)
    const int version = _wtoi(RegReadStr(k, L"SettingsVersion").c_str());
    if (version < 2 && s.fgQuality == FgQuality::Medium) s.fgQuality = FgQuality::Auto;
    const std::wstring fm = RegReadStr(k, L"FgMethod");
    s.fgMethod = _wcsicmp(fm.c_str(), L"VFG") == 0 ? FgMethod::Vfg : (_wcsicmp(fm.c_str(), L"DLSSG") == 0 || _wcsicmp(fm.c_str(), L"DLSS-G") == 0) ? FgMethod::Dlssg
               : _wcsicmp(fm.c_str(), L"PushFlow") == 0 ? FgMethod::PushFlow : _wcsicmp(fm.c_str(), L"FSR") == 0 ? FgMethod::Fsr
               : (_wcsicmp(fm.c_str(), L"AMDFRC") == 0 || _wcsicmp(fm.c_str(), L"FRC") == 0) ? FgMethod::AmdFrc : _wcsicmp(fm.c_str(), L"NVOF") == 0 ? FgMethod::Nvof
               : (_wcsicmp(fm.c_str(), L"XeFG") == 0 || _wcsicmp(fm.c_str(), L"XeSSFG") == 0) ? FgMethod::XeFg : _wcsicmp(fm.c_str(), L"VPL") == 0 ? FgMethod::Vpl
               : _wcsicmp(fm.c_str(), L"HELIXFG") == 0 ? FgMethod::HelixFg : FgMethod::Auto;
    const std::wstring vr = RegReadStr(k, L"Vrr");
    s.vrr = _wcsicmp(vr.c_str(), L"On") == 0 ? VrrMode::On : _wcsicmp(vr.c_str(), L"Off") == 0 ? VrrMode::Off : VrrMode::Auto;
    const std::wstring up = RegReadStr(k, L"Upscaler");
    s.upscaler = ParseUpscaler(up);
    s.animeModel = RegReadStr(k, L"AnimeModel");
    if (_wcsicmp(s.animeModel.c_str(), L"Auto") == 0) s.animeModel.clear();
    const std::wstring t = RegReadStr(k, L"UpscaleTarget");
    s.target = _wcsicmp(t.c_str(), L"1440p") == 0 ? UpscaleTarget::P1440 : _wcsicmp(t.c_str(), L"4K") == 0 ? UpscaleTarget::K4
             : _wcsicmp(t.c_str(), L"5K") == 0 ? UpscaleTarget::K5 : UpscaleTarget::Screen;
    const std::wstring c = RegReadStr(k, L"CleanUpStrength");
    s.strength = ParseStrength(c);
    const std::wstring v = RegReadStr(k, L"VsrStyle");
    s.vsrStyle = (_wcsicmp(v.c_str(), L"HighBitrate") == 0 || _wcsicmp(v.c_str(), L"High bitrate") == 0) ? VsrStyle::HighBitrate
               : _wcsicmp(v.c_str(), L"Streaming") == 0 ? VsrStyle::Streaming : _wcsicmp(v.c_str(), L"Standard") == 0 && version >= 2 ? VsrStyle::Standard : VsrStyle::Auto;
    s.deband = ParseOnOff(RegReadStr(k, L"Deband"), kAuto);
    s.grainRemoval = ParseOnOff(RegReadStr(k, L"GrainRemoval"), kAuto);
    s.grainStrength = ParseGrainStrength(RegReadStr(k, L"GrainStrength"));
    const std::wstring ds = RegReadStr(k, L"DebandStrength");
    s.subtitleHold = ParseOnOff(RegReadStr(k, L"SubtitleHold"), kAuto);
    s.hudLock = ParseOnOff(RegReadStr(k, L"HudLock"), kAuto);
    s.animation = ParseOnOff(RegReadStr(k, L"Animation"), kAuto);
    { const std::wstring am = RegReadStr(k, L"AnimationMode");
      s.animMode = _wcsicmp(am.c_str(), L"Full") == 0 ? 0 : (_wcsicmp(am.c_str(), L"CameraOnly") == 0 || _wcsicmp(am.c_str(), L"Camera only") == 0) ? 1 : _wcsicmp(am.c_str(), L"Off") == 0 ? 2 : kAuto; }
    s.holdTransients = ParseOnOff(RegReadStr(k, L"HoldTransients"), kAuto);
    s.holdUnexplained = ParseOnOff(RegReadStr(k, L"HoldUnexplained"), kAuto);
    s.lineArt = ParseOnOff(RegReadStr(k, L"LineArt"), kAuto);
    s.debandStrength = _wcsicmp(ds.c_str(), L"Low") == 0 ? DebandStrength::Low : _wcsicmp(ds.c_str(), L"High") == 0 ? DebandStrength::High : DebandStrength::Medium;
    const std::wstring hb = RegReadStr(k, L"HdrBoost");
    s.hdrBoost = _wcsicmp(hb.c_str(), L"Off") == 0 ? HdrBoost::Off : _wcsicmp(hb.c_str(), L"Low") == 0 ? HdrBoost::Low
               : _wcsicmp(hb.c_str(), L"Medium") == 0 ? HdrBoost::Medium : _wcsicmp(hb.c_str(), L"High") == 0 ? HdrBoost::High : HdrBoost::Auto;
    const std::wstring hm = RegReadStr(k, L"HdrMethod");
    s.hdrMethod = (_wcsicmp(hm.c_str(), L"RTX") == 0 || _wcsicmp(hm.c_str(), L"RTX Video HDR") == 0) ? HdrMethod::Rtx : HdrMethod::Auto;
    s.sdrGamma24 = RegReadStr(k, L"SdrGamma") == L"2.4";
    { const std::wstring h = RegReadStr(k, L"HdrToSdr");
      s.hdrToSdr = (_wcsicmp(h.c_str(), L"Player") == 0 || _wcsicmp(h.c_str(), L"Renderer") == 0) ? HdrToSdr::Player
                 : _wcsicmp(h.c_str(), L"PushMPC") == 0 ? HdrToSdr::PushMpc : HdrToSdr::Auto; }
    s.hdrLimit = RegReadBool(k, L"HdrLimit", true);
    { const std::wstring h = RegReadStr(k, L"HdrPin"); s.hdrPin = _wcsicmp(h.c_str(), L"Off") == 0 ? 0 : _wcsicmp(h.c_str(), L"PushMPC") == 0 ? 1 : 2; }
    { const int p = _wtoi(RegReadStr(k, L"DisplayPeak").c_str()); s.displayPeak = p >= 100 && p <= 10000 ? p : 0; }
    { const std::wstring o = RegReadStr(k, L"Osd"); s.osd = _wcsicmp(o.c_str(), L"Off") == 0 ? OsdMode::Off : _wcsicmp(o.c_str(), L"Always") == 0 ? OsdMode::Always : OsdMode::Brief; }
    { const std::wstring o = RegReadStr(k, L"OsdDetail"); s.osdDetail = _wcsicmp(o.c_str(), L"Detailed") == 0 ? OsdDetail::Detailed : _wcsicmp(o.c_str(), L"Stats") == 0 ? OsdDetail::Stats : OsdDetail::Basic; }
    s.osdCorner = ParseOsdCorner(RegReadStr(k, L"OsdCorner"));   // P873
    s.onBattery = _wcsicmp(RegReadStr(k, L"OnBattery").c_str(), L"Same") == 0 ? BatteryMode::Same : BatteryMode::Light;
    s.frameLog = RegReadBool(k, L"FrameLog", false);
    for (int i = 0; i < wire::kRowCount; ++i) wire::Parse(wire::kRows[i], std::wstring_view(RegReadStr(k, wire::Key(wire::kRows[i]).c_str())), s.*wire::kMembers<Settings>[i]);   // the wire rows (absent / unknown word = Auto)
    RegCloseKey(k);
    return s;
}

inline bool SaveSettings(const Settings& s)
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

} // namespace pm
