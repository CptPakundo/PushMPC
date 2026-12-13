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
inline Settings ToNvl(const pm::Settings& p)
{
    Settings s;
    s.enable = p.enable;
    s.smoother = pm::wire::ToAbi(pm::settings::kAbi_smoother, p.smoother);   // Settings: 0 Auto, 1 off, 2..16
    s.sharper = p.sharper == pm::kAuto ? 0 : p.sharper == pm::kOff ? -1 : p.sharper;
    s.preset = pm::StartsBefore(pm::policy::OrderOf(p.preset), "upscale.level", "fg.multiplier") ? 0 : 2;   // S12: an order query (P5: the Ref itself)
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
template <class Get> Settings LoadSettings(Get&& get) { return ToNvl(StoredSettings(get)); }
inline Settings LoadSettings() { return ToNvl(StoredSettings()); }

} // namespace pmvs::nvl
