// One graph or another: what two settings blocks must share to run in the same pushcore graph (SameGraph: the hosts' reload / swap decision and the
// keep step's), its Neural Rendering part, the live-only class (setSettings alone) and the plan's multiplier. Pure. Moved word for word from the
// filter's NR wiring, its pacing header and the DirectShow route's graph life.
#pragma once
#include <cstdint>
#include <cstring>
#include "../auto/plan_types.h"   // PlanMult
#include "core_wire.h"

namespace pm {
// SameGraph's Neural Rendering part: with NR on, every dial and the extension bit (else Subtle <-> Balanced never reaches pushcore)
inline bool NrSameDials(const PushCoreSettings& a, const PushCoreSettings& b)
{
    if (!a.nr) return true;
    if (a.nrTone != b.nrTone || a.nrStructure != b.nrStructure) return false;
    if ((a.extMask & PUSHCORE_EXT_NR_DIALS) != (b.extMask & PUSHCORE_EXT_NR_DIALS)) return false;
    if (!(a.extMask & PUSHCORE_EXT_NR_DIALS)) return true;
    return a.nrIntensity == b.nrIntensity && a.nrSkin == b.nrSkin && a.nrResidualTotal == b.nrResidualTotal && a.nrStyle == b.nrStyle &&
           a.nrAutoMask == b.nrAutoMask && a.nrTemporal == b.nrTemporal && a.nrSize == b.nrSize && a.nrModel == b.nrModel;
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
template <class S> inline bool SamePlan(const S& a, const S& b) { return PlanMult(a.multiplier, a.plan) == PlanMult(b.multiplier, b.plan); }   // CAD-3b9: two settings run the same plan (SameGraph)
template <class S> inline bool SameGraph(const S& a, const S& b)   // CAD-3b9: S = PlanSettings (+ the plan, SamePlan)
{
    if (a.sr != b.sr || a.multiplier != b.multiplier || a.nr != b.nr || a.videoHdr != b.videoHdr) return false;
    if (a.videoHdr && a.videoHdrPeak != b.videoHdrPeak) return false;
    if (a.multiplier > 1 && (a.cutGuard != b.cutGuard || a.subtitleHold != b.subtitleHold || a.hudLock != b.hudLock || a.heldFrames != b.heldFrames || a.animationMode != b.animationMode || a.holdFlags != b.holdFlags || !SamePlan(a, b))) return false;
    if (a.sr && (a.srQuality != b.srQuality || a.srTarget != b.srTarget || a.srFamily != b.srFamily || a.srMethod != b.srMethod)) return false;
    if (a.multiplier > 1 && (a.vfgQuality != b.vfgQuality || a.fgBackend != b.fgBackend || a.fgTier != b.fgTier || a.fgLite != b.fgLite)) return false;
    // NR on: every dial; the live-only class (GraphPart's one list: Veyra's HDR curve, deband, grain) must still reach pushcore (setSettings)
    return NrSameDials(a, b) && LiveSame(a, b) && wire::SameGraph(a, b);   // + the wire rows' graph targets
}
// P258: the two differ in the hold flags and in nothing else pushcore's live path rebuilds for (PushCoreGpu.cpp
// applySettingsLive's list; plus a higher multiplier or another sr / nr / HDR stage, which rebuild too)
inline bool HoldsOnlyRebuild(const PushCoreSettings& cur, const PushCoreSettings& next)
{
    return next.holdFlags != cur.holdFlags && next.fgBackend == cur.fgBackend && next.srMethod == cur.srMethod && next.fgTier == cur.fgTier &&
           next.animationMode == cur.animationMode && next.animeSrModel == cur.animeSrModel && (next.cutGuard != 0) == (cur.cutGuard != 0) &&
           (next.subtitleHold != 0) == (cur.subtitleHold != 0) && (next.heldFrames != 0) == (cur.heldFrames != 0) && (next.hudLock != 0) == (cur.hudLock != 0) &&
           next.multiplier <= cur.multiplier && next.sr == cur.sr && next.nr == cur.nr && NrSameDials(next, cur) && next.videoHdr == cur.videoHdr && next.srTarget == cur.srTarget && wire::SameGraph(next, cur);
}
}   // namespace pm
