// Settings wiring between the plan and pushcore: Neural Rendering's menu, Veyra's HDR curve (pure: the hosts and auto_test use it)
#pragma once
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include "../../../logic/settings/settings.h"
#include "../../../logic/settings/same_graph.h"   // NrSameDials, the live-only class (GraphPart, LiveSame), SameGraph
#include "../../../engine/include/pushmpc/pushcore_abi.h"

namespace pm {
static_assert(kNrSizeNative == int(PUSHCORE_NR_SIZE_NATIVE), "NrDials.size must use the engine's NR size numbering");
// An Auto preset (nrAuto) on a core that takes the dials (PUSHCORE_FEATURE2_NR_DIALS): the extension bit and every dial
// from the preset's table. Custom and Off are left as they are (NrLook's tone / structure, the engine's defaults for the rest).
// W3d: an Auto preset on an older core (no dials): the engine's default look, no bit; tone / structure sent as explicit 1 / 1
// (eabi_settings.h ResolveNr's fallback; an older core's own range check is unread, so no out-of-range value is sent), never
// Custom's look. Decide's note says so (Choice.nrCoreDials).
inline constexpr float kNrEngineTone = 1.0f, kNrEngineStructure = 1.0f;
inline void NrFillCore(PushCoreSettings& p, bool nrAuto, const NrDials& d, bool coreHasDials)   // HDR highlight protection: the wire row NrHdrProtect
{
    if (!p.nr) return;
    if (!nrAuto) return;
    if (!coreHasDials) { p.nrTone = kNrEngineTone; p.nrStructure = kNrEngineStructure; return; }
    p.extMask |= PUSHCORE_EXT_NR_DIALS;
    p.nrTone = d.tone; p.nrStructure = d.structure;
    p.nrIntensity = d.intensity; p.nrSkin = d.skin; p.nrResidualTotal = d.residual;
    p.nrStyle = uint32_t(d.style); p.nrAutoMask = uint32_t(d.autoMask); p.nrTemporal = d.temporal ? 1u : 0u;
    p.nrSize = uint32_t(d.size); p.nrModel = d.modelB ? 0u : 1u;
}
// HDRC-2d5: Veyra's HDR output curve (HdrCurve; empty = Off, no bit): the preset id and the peak it is rescaled to: the user's
// Display peak, else the display's own reading (the host's; 0 where it has none), else 0. A change reaches pushcore live
// (setSettings; the curve is a per-batch constant), so the hosts' compare (LiveSame / the settings bytes) sees id and peak
inline void HdrCurveFillCore(PushCoreSettings& p, const Settings& s, float displayReading)
{
    if (s.hdrCurve.empty()) return;
    p.extMask |= PUSHCORE_EXT_HDR_CURVE;
    std::snprintf(p.hdrCurve, sizeof(p.hdrCurve), "%s", s.hdrCurve.c_str());
    p.hdrCurvePeakNits = s.displayPeak > 0 ? uint32_t(s.displayPeak) : displayReading > 0 ? uint32_t(displayReading + 0.5f) : 0u;
}
// GraphKey's Neural Rendering part (empty with NR off or without the dials): the log and the failed-upgrade map tell presets apart
inline std::wstring NrKeyPart(const PushCoreSettings& p)
{
    if (!p.nr) return std::wstring();
    std::wstring k = std::format(L" nrt{} nrs{}", p.nrTone, p.nrStructure);
    if (p.extMask & PUSHCORE_EXT_NR_DIALS)
        k += std::format(L" nri{} nrk{} nrr{} nrst{} nrm{} nrtp{} nrsz{} nrmd{}", p.nrIntensity, p.nrSkin, p.nrResidualTotal, p.nrStyle,
                         p.nrAutoMask, p.nrTemporal, p.nrSize, p.nrModel);
    return k;
}
}   // namespace pm
