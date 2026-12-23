// Windows: what the HDR calibration page asks of this PC (hdrpin_requests.h): the connected screens, the colour calls and the
// pin store, all through the one implementation the players use (platform/display/hdr_profile.h).
#pragma once
#include "../../platform/display/hdr_profile.h"

namespace pm { namespace app {

struct WinPins {
    std::vector<hdr::ActiveDisplay> live = hdr::ReadActiveDisplays();
    hdr::PinOs os = hdr::WinPinOs(live);   // only holds the calls; the colour library loads at the first one
    WinPins() = default; WinPins(const WinPins&) = delete; WinPins& operator=(const WinPins&) = delete;
    std::vector<display::DisplayFacts> Screens() const { std::vector<display::DisplayFacts> f; for (const auto& a : live) f.push_back(a.facts); return f; }
    static bool Load(hdr::PinStore& st) { return hdr::LoadPinStore(st); }
    template <class F> static hdr::PinSave Update(F&& f) { return hdr::UpdatePinStore(f); }
    static hdr::PinSave GiveBack(bool& all) { return hdr::UndoAllPins(all); }
};

} }  // namespace pm::app
