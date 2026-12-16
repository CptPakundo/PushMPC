// The core's intake of a host's settings (pushcore open, settings change, prewarm2): pure, no engine and no OS include, so the
// engine-free tests reach it (contract: tests/contract/core_wire.cpp row (10)). The host side of the same wire is core_wire.h.
#pragma once
#include "eabi_rules.h"
#include "../picture/grain.h"   // the one grain strength rule
#include <algorithm>
#include <cstring>

namespace pushmpc::eabi {

// The defaults of the fields a shorter struct lacks, the caller's bytes up to its size, only the E-ABI bits its struct holds, the
// HDR curve off for an old host or the bit clear and its id terminated before any lookup, grain removal clamped to 0..2 with a sane
// strength. false: a struct older than the base block.
inline bool Intake(const PushCoreSettings* in, PushCoreSettings& out) {
    if (!in || in->structSize < PUSHCORE_SETTINGS_SIZE_BASE) return false;
    PushCoreSettings s{};
    s.srFamily = PUSHCORE_SR_FAMILY_STANDARD; s.deband = 0; s.debandStrength = PUSHCORE_DEBAND_MEDIUM;
    s.fgBackend = PUSHCORE_FG_VFG; s.fgTier = 1; s.srMethod = PUSHCORE_SR_METHOD_RTX; s.cutGuard = 1; s.fgLite = 0; s.heldFrames = 0;
    s.grainRemoval = 0; s.grainStrength = PUSHCORE_GRAIN_STRENGTH_DEFAULT;
    std::memcpy(&s, in, std::min<size_t>(in->structSize, sizeof(PushCoreSettings)));
    s.structSize = sizeof(PushCoreSettings);
    s.extMask = ClampMask(s.extMask, in->structSize);
    if (!(s.extMask & PUSHCORE_EXT_HDR_CURVE)) { std::memset(s.hdrCurve, 0, sizeof(s.hdrCurve)); s.hdrCurvePeakNits = 0; }
    s.hdrCurve[sizeof(s.hdrCurve) - 1] = 0;
    // the SDR curve's numbers as the rule makes them (logic/hdr/sdr_curve.h), else no curve: never a broken picture
    constexpr float kWhiteMost = 1000, kGainMost = 10, kGammaMost = 3;
    if (!(s.sdrCurveWhite >= 1 && s.sdrCurveWhite <= kWhiteMost && s.sdrCurveGain >= 0 && s.sdrCurveGain <= kGainMost && s.sdrCurveGamma >= 1 && s.sdrCurveGamma <= kGammaMost && s.sdrCurveAverage >= 0))
        s.extMask &= ~PUSHCORE_EXT_SDR_CURVE;
    if (!(s.extMask & PUSHCORE_EXT_SDR_CURVE)) s.sdrCurveWhite = s.sdrCurveGain = s.sdrCurveGamma = s.sdrCurveAverage = 0;
    if (s.grainRemoval < 0 || s.grainRemoval > 2) s.grainRemoval = 0;   // engine/src/stages/grain.h grainOn
    s.grainStrength = float(pm::grain::StrengthOf(s.grainStrength));
    out = s;
    return true;
}

}  // namespace pushmpc::eabi
