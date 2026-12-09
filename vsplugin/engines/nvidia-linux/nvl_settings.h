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
// get(name) returns the stored value or ""; names: the registry's ("Enable", "Smoother", "Sharper", "FgQuality",
// "SdrToHdr", "VsrStyle", "UpscaleTarget", "DisplayPeak", "HudLock")
template <class Get> Settings LoadSettings(Get&& get)
{
    Settings s;
    s.enable = ParseBool(get("Enable"), true);
    const int sm = ParseLevel(get("Smoother"), 2, 16, 0);
    s.smoother = sm < 0 ? 1 : sm;   // Settings: 0 Auto, 1 off, 2..16
    s.sharper = ParseLevel(get("Sharper"), 1, 4, 0);
    const std::string pr = LowerAscii(TrimAscii(get("AutoPreset")));
    s.preset = ParsePreset(pr, 0);
    const std::string q = LowerAscii(TrimAscii(get("FgQuality")));
    s.fgQuality = q == "low" ? 0 : q == "medium" ? 1 : q == "high" ? 2 : -1;
    s.fgMethod = ParseFgMethod(get("FgMethod"));
    const std::string h = LowerAscii(TrimAscii(get("SdrToHdr")));
    s.sdrToHdr = h == "on" || h == "1" ? 1 : h == "off" || h == "0" ? -1 : 0;
    const std::string st = LowerAscii(TrimAscii(get("VsrStyle")));
    s.vsrStyle = st == "standard" ? 0 : st == "highbitrate" ? 1 : st == "streaming" ? 2 : -1;
    const std::string t = LowerAscii(TrimAscii(get("UpscaleTarget")));
    s.targetH = t == "1440p" ? 1440 : t == "5k" ? 2880 : 2160;   // Screen: the display's size when mpv reports it, else 4K
    s.targetScreen = !(t == "1440p" || t == "4k" || t == "5k");
    const double peak = std::atof(get("DisplayPeak").c_str());
    if (peak >= 400 && peak <= 2000) { s.hdrPeak = peak; s.hdrPeakSet = true; }
    // HUD Lock: Auto / On / Off (also -1 / 1 / 0, the registry's words); anything else keeps Auto
    s.hudLock = pushmpc::hud::ParseMode(TrimAscii(get("HudLock")).c_str(), pushmpc::hud::kAuto);
    for (int i = 0; i < pm::wire::kRowCount; ++i) pm::wire::Parse(pm::wire::kRows[i], std::string_view(TrimAscii(get(pm::wire::Name(pm::wire::kRows[i])))), s.wire.v[i]);   // the wire rows (absent / unknown = Auto)
    return s;
}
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
    if (key == "smoother") { const int sm = ParseLevel(v, 2, 16, s.smoother == 1 ? -1 : s.smoother); s.smoother = sm < 0 ? 1 : sm; return true; }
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
