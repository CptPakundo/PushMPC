// pushmpc.Enhance, backend "nvidia" on Linux: the settings, from ~/.config/pushmpc/settings.ini (platform.h; the same
// names and words as the Windows registry values the MPC-HC filter writes) and then the plugin arguments (the same
// argument names as on Windows; the wire rows by the one table, core_wire.h). Pure C++: nvl_test.cpp checks the parsing.
#pragma once
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>
#include "nvl_auto.h"
#include "../../../pushmpc/include/pushmpc/hud_lock.h"   // hud::kAuto (path-independent: capture and Kodi include this file)
#include "platform.h"

namespace pmvs::nvl {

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
// the options every host of this engine gives (VapourSynth's arguments, mpv's engine options) over the stored settings, by the
// rows' option names (stored.h Over; a wire row's is its registry name). get(name) = the text ("" = not given; mpv's options have
// lower-case keys). Returns " name=text" per option given; a wire row's is marked, as nothing of this engine reads it yet
template <class Get> std::string ApplyArgs(pm::Settings& p, Get&& get)
{
    std::string applied;
    pm::stored::Over(p, get, [&](const pm::settings::Desc& d, const std::string& v) { applied += std::string(" ") + d.option + "=" + v + (d.pin ? " (not used by this engine)" : ""); });
    return applied;
}

} // namespace pmvs::nvl
