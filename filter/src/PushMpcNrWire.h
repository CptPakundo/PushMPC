// Settings wiring between the plan and pushcore: Neural Rendering's menu, Veyra's HDR curve (pure: the hosts and auto_test use it)
#pragma once
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include "PushMpcSettings.h"
#include "../../pushmpc/include/pushmpc/pushcore_abi.h"

namespace pm {
static_assert(kNrSizeNative == int(PUSHCORE_NR_SIZE_NATIVE), "NrDials.size must use the engine's NR size numbering");
// An Auto preset (nrAuto) on a core that takes the dials (PUSHCORE_FEATURE2_NR_DIALS): the extension bit and every dial
// from the preset's table. Custom and Off are left as they are (NrLook's tone / structure, the engine's defaults for the rest).
// W3d: an Auto preset on an older core (no dials): the engine's default look, no bit; tone / structure sent as explicit 1 / 1
// (eabi_settings.h ResolveNr's fallback; an older core's own range check is unread, so no out-of-range value is sent), never
// Custom's look. Decide's note says so (Choice.nrCoreDials).
inline constexpr float kNrEngineTone = 1.0f, kNrEngineStructure = 1.0f;
// HL-1: HDR highlight protection has its own bit and goes with NR on in every mode (Auto presets and Custom).
inline void NrFillCore(PushCoreSettings& p, bool nrAuto, const NrDials& d, bool coreHasDials, bool hdrProtect)
{
    if (!p.nr) return;
    p.extMask |= PUSHCORE_EXT_NR_HDR_PROTECT; p.nrHdrProtect = hdrProtect ? 1u : 0u;
    if (!nrAuto) return;
    if (!coreHasDials) { p.nrTone = kNrEngineTone; p.nrStructure = kNrEngineStructure; return; }
    p.extMask |= PUSHCORE_EXT_NR_DIALS;
    p.nrTone = d.tone; p.nrStructure = d.structure;
    p.nrIntensity = d.intensity; p.nrSkin = d.skin; p.nrResidualTotal = d.residual;
    p.nrStyle = uint32_t(d.style); p.nrAutoMask = uint32_t(d.autoMask); p.nrTemporal = d.temporal ? 1u : 0u;
    p.nrSize = uint32_t(d.size); p.nrModel = d.modelB ? 0u : 1u;
}
// SameGraph's Neural Rendering part: with NR on, every dial and the extension bit (else Subtle <-> Balanced never reaches pushcore)
inline bool NrSameDials(const PushCoreSettings& a, const PushCoreSettings& b)
{
    if (!a.nr) return true;
    if (a.nrTone != b.nrTone || a.nrStructure != b.nrStructure) return false;
    if ((a.extMask & PUSHCORE_EXT_NR_HDR_PROTECT) != (b.extMask & PUSHCORE_EXT_NR_HDR_PROTECT) || a.nrHdrProtect != b.nrHdrProtect) return false;
    if ((a.extMask & PUSHCORE_EXT_NR_DIALS) != (b.extMask & PUSHCORE_EXT_NR_DIALS)) return false;
    if (!(a.extMask & PUSHCORE_EXT_NR_DIALS)) return true;
    return a.nrIntensity == b.nrIntensity && a.nrSkin == b.nrSkin && a.nrResidualTotal == b.nrResidualTotal && a.nrStyle == b.nrStyle &&
           a.nrAutoMask == b.nrAutoMask && a.nrTemporal == b.nrTemporal && a.nrSize == b.nrSize && a.nrModel == b.nrModel;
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
// HDRC-2d6/2d7: the live-only class, defined once (this list): the fields pushcore takes through setSettings alone (PushCoreGpu.cpp
// pushcore_setSettings resolves the curve and publishes the output info: a new generation when its content changed; the deband
// reads its fields per submit; applySettingsLive checks none of them).
// The hosts decide a reopen / reload / measured-cost pacing on GraphPart and a setSettings on LiveSame, so a change of these
// alone (Veyra's HDR curve id or peak, deband, grain removal) never reopens, rebuilds or waits
inline void CopyLivePart(PushCoreSettings& to, const PushCoreSettings& from)
{
    to.deband = from.deband; to.debandStrength = from.debandStrength; to.grainRemoval = from.grainRemoval; to.grainStrength = from.grainStrength;
    to.extMask = (to.extMask & ~uint32_t(PUSHCORE_EXT_HDR_CURVE)) | (from.extMask & PUSHCORE_EXT_HDR_CURVE);
    std::memcpy(to.hdrCurve, from.hdrCurve, sizeof(to.hdrCurve)); to.hdrCurvePeakNits = from.hdrCurvePeakNits;
    wire::CopyLive(to, from);   // + the wire rows marked live (schema/settings.json)
}
template <class S> inline S GraphPart(S p) { CopyLivePart(p, PushCoreSettings{}); return p; }   // S keeps a host's own fields (the filter's PlanSettings: its plan)
inline bool LiveSame(const PushCoreSettings& a, const PushCoreSettings& b) { PushCoreSettings x = a; CopyLivePart(x, b); return std::memcmp(&x, &a, sizeof(a)) == 0; }
// GraphKey's Neural Rendering part (empty with NR off or without the dials): the log and the failed-upgrade map tell presets apart
inline std::wstring NrKeyPart(const PushCoreSettings& p)
{
    if (!p.nr) return std::wstring();
    std::wstring k = std::format(L" nrt{} nrs{}", p.nrTone, p.nrStructure);
    if (p.extMask & PUSHCORE_EXT_NR_HDR_PROTECT) k += std::format(L" nrhp{}", p.nrHdrProtect);
    if (p.extMask & PUSHCORE_EXT_NR_DIALS)
        k += std::format(L" nri{} nrk{} nrr{} nrst{} nrm{} nrtp{} nrsz{} nrmd{}", p.nrIntensity, p.nrSkin, p.nrResidualTotal, p.nrStyle,
                         p.nrAutoMask, p.nrTemporal, p.nrSize, p.nrModel);
    return k;
}
}   // namespace pm
