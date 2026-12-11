// pushmpc.Enhance, backend "nvidia" on Linux: the settings, from ~/.config/pushmpc/settings.ini (platform.h; the same
// names and words as the Windows registry values the MPC-HC filter writes) and then the plugin arguments (the same
// argument names as on Windows; the wire rows by the one table, core_wire.h). Pure C++: nvl_test.cpp checks the parsing.
#pragma once
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>
#include "nvl_auto.h"
#include "../../../pushmpc/include/pushmpc/hud_lock.h"   // hud::ParseMode (path-independent: capture and Kodi include this file)
#include "platform.h"

namespace pmvs::nvl {

// FgMethod: VFG -> 0; NVOF / OpticalFlow -> 1 (NVIDIA optical flow + warp); anything else (Auto, the Windows-only methods) -> -1
inline int ParseFgMethod(const std::string& v)
{
    const std::string s = LowerAscii(TrimAscii(v));
    return s == "vfg" ? 0 : (s == "nvof" || s == "opticalflow" || s == "optical-flow") ? 1 : -1;
}
// AutoPreset / auto_preset (lower case): visuals / prefervisuals / balanced (the former third preset) -> 0 Prefer visuals;
// smoothness / prefersmoothness / performance / preferperformance (the old name) -> 2 Prefer smoothness; anything else -> def
inline int ParsePreset(const std::string& pr, int def)
{
    if (pr == "visuals" || pr == "prefervisuals" || pr == "balanced") return 0;
    if (pr == "smoothness" || pr == "prefersmoothness" || pr == "performance" || pr == "preferperformance") return 2;
    return def;
}
// "Auto" / "Off" / "N" (lo..hi) -> 0 Auto, -1 off, N
inline int ParseLevel(const std::string& v, int lo, int hi, int def)
{
    const std::string s = LowerAscii(TrimAscii(v));
    if (s.empty()) return def;
    if (s == "auto") return 0;
    if (s == "off" || s == "0" || s == "false" || s == "no") return -1;
    const int n = std::atoi((s[0] == 'x' ? s.substr(1) : s).c_str());
    return n >= lo && n <= hi ? n : def;
}
// this engine's view of the stored settings (platform.h StoredSettings): its own codes, in this one place
inline Settings FromStored(const pm::Settings& p)
{
    Settings s;
    s.enable = p.enable;
    s.smoother = p.smoother == pm::kAuto ? 0 : p.smoother == pm::kOff ? 1 : p.smoother;   // Settings: 0 Auto, 1 off, 2..16
    s.sharper = p.sharper == pm::kAuto ? 0 : p.sharper == pm::kOff ? -1 : p.sharper;
    s.preset = p.preset == pm::AutoPreset::Smoothness ? 2 : 0;
    s.fgQuality = p.fgQuality == pm::FgQuality::Auto ? -1 : int(p.fgQuality);
    s.fgMethod = p.fgMethod == pm::FgMethod::Vfg ? 0 : p.fgMethod == pm::FgMethod::Nvof ? 1 : -1;   // the methods this route has; any other = Auto
    s.sdrToHdr = p.sdrToHdr == pm::kAuto ? 0 : p.sdrToHdr == pm::kOff ? -1 : 1;
    s.vsrStyle = p.vsrStyle == pm::VsrStyle::Auto ? -1 : int(p.vsrStyle);
    s.targetH = p.target == pm::UpscaleTarget::P1440 ? 1440 : p.target == pm::UpscaleTarget::K5 ? 2880 : 2160;   // Screen: the display's size when mpv reports it, else 4K
    s.targetScreen = p.target == pm::UpscaleTarget::Screen;
    if (p.displayPeak >= 400 && p.displayPeak <= 2000) { s.hdrPeak = p.displayPeak; s.hdrPeakSet = true; }   // RTX Video HDR's limits
    s.hudLock = p.hudLock == pm::kAuto ? pushmpc::hud::kAuto : p.hudLock;
    pm::wire::Resolve(p, s.wire.v);
    return s;
}
// get(name) returns the stored text or "", by the registry's names ("Enable", "Smoother", ...)
template <class Get> Settings LoadSettings(Get&& get) { return FromStored(StoredSettings(get)); }
inline Settings LoadSettings() { return FromStored(StoredSettings()); }
// the wire row an argument names (its registry name, any case), else -1
inline int WireRow(const std::string& key)
{
    for (int i = 0; i < pm::wire::kRowCount; ++i) if (LowerAscii(key) == LowerAscii(pm::wire::Name(pm::wire::kRows[i]))) return i;
    return -1;
}
// the plugin arguments over it (key as the plugin's argument names)
inline bool ApplyArg(Settings& s, const std::string& key, const std::string& v)
{
    if (key == "enable") { s.enable = ParseBool(v, s.enable); return true; }
    if (key == "smoother") { const int sm = ParseLevel(v, 1, 16, s.smoother == 1 ? -1 : s.smoother); s.smoother = sm < 0 ? 1 : sm; return true; }
    if (key == "sharper") { s.sharper = ParseLevel(v, 1, 4, s.sharper); return true; }
    if (key == "fg_method") { s.fgMethod = ParseFgMethod(v); return true; }
    if (key == "auto_preset") { s.preset = ParsePreset(LowerAscii(TrimAscii(v)), s.preset); return true; }
    if (key == "fg_quality") { const std::string q = LowerAscii(v); s.fgQuality = q == "low" ? 0 : q == "medium" ? 1 : q == "high" ? 2 : -1; return true; }
    if (key == "sdr_to_hdr") { const std::string h = LowerAscii(v); s.sdrToHdr = h == "on" || h == "1" ? 1 : h == "off" || h == "0" ? -1 : 0; return true; }
    if (key == "vsr_style") { const std::string st = LowerAscii(v); s.vsrStyle = st == "standard" ? 0 : st == "highbitrate" ? 1 : st == "streaming" ? 2 : -1; return true; }
    if (key == "target") { const std::string t = LowerAscii(v); s.targetH = t == "1440p" ? 1440 : t == "5k" ? 2880 : 2160; s.targetScreen = !(t == "1440p" || t == "4k" || t == "5k"); return true; }
    if (key == "hdr_peak") { const double p = std::atof(v.c_str()); if (p >= 400 && p <= 2000) { s.hdrPeak = p; s.hdrPeakSet = true; } return true; }
    if (key == "hud_lock") { s.hudLock = pushmpc::hud::ParseMode(TrimAscii(v).c_str(), s.hudLock); return true; }
    if (const int i = WireRow(key); i >= 0) { pm::wire::Parse(pm::wire::kRows[i], std::string_view(TrimAscii(v)), s.wire.v[i]); return true; }   // an unknown word keeps the value
    return false;
}
// the arguments every host of this engine reads (VapourSynth, mpv's engines), in order: the named ones, then every wire row by its
// registry name. get(key) = the argument's text ("" = not given; mpv's options have lower-case keys). Returns " key=value" per
// argument applied; a wire row's is marked, as nothing of this engine reads it yet
template <class Get> std::string ApplyArgs(Settings& s, Get&& get)
{
    static const std::vector<std::string> keys = [] {
        std::vector<std::string> k = { "enable", "auto_preset", "smoother", "sharper", "fg_quality", "sdr_to_hdr", "vsr_style", "target", "hdr_peak", "fg_method", "hud_lock" };
        for (const pm::wire::Row& r : pm::wire::kRows) k.push_back(pm::wire::Name(r));
        return k;
    }();
    std::string applied;
    for (const std::string& k : keys)
        if (const std::string v = get(k); !v.empty() && ApplyArg(s, k, v)) applied += " " + k + "=" + v + (WireRow(k) >= 0 ? " (not used by this engine)" : "");
    return applied;
}

} // namespace pmvs::nvl
