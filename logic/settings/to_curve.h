// PushMPC's own SDR to HDR curve for a film, a screen and a user's settings: its numbers (CurveOf; the core's settings carry them, to_core.h), and for a host's own engine the whole question
// (CurveFor). Apart from to_core.h, whose words the engines for old systems cannot have. Pure. The curve itself: logic/hdr/sdr_curve.h
#pragma once
#include <algorithm>
#include <optional>
#include "../auto/decide.h"
#include "../hdr/sdr_curve.h"
#include "settings_table.h"

namespace pm {

// PushMPC's SDR to HDR curve in numbers for a verdict on a screen: the user's Display peak wins over the screen's, as everywhere; average 0 = no limiter
inline hdr::SdrCurve CurveOf(const Settings& s, const Choice& c, float displayPeak, float displayFull)
{
    const float peak = s.displayPeak > 0 ? float(s.displayPeak) : displayPeak;
    hdr::SdrCurve k = hdr::SdrCurveFor(BoostTimes(c.hdrBoost), peak, std::min(displayFull, peak), s.sdrGamma24);
    if (!c.hdrLimit) k.average = 0.0f;
    return k;
}
// ... and whether a host's own engine, to which the curve is all there is for it, shows this film in HDR (none: it does not): the one plan's rule, as on the core. s: with the host's own word on
// SDR to HDR in it; d: hdr and hdrRead as the host knows them; the screen's light, cd/m2 (0: not known)
inline std::optional<hdr::SdrCurve> CurveFor(const Settings& s, const Source& src, const Display& d, float displayPeak, float displayFull)
{
    Gpu g; g.stages = settings::kStage_hdr;
    Settings alone = s; alone.grainRemoval = kOff;   // whether it has the time beside grain removal is asked with real figures, where the engine is planned (engines/gpu/gpu_engine_curve.cpp)
    const Choice c = Decide<NoText>(alone, src, d, Costs{}, g);
    return c.hdr ? std::optional(CurveOf(s, c, displayPeak, displayFull)) : std::nullopt;
}

} // namespace pm
