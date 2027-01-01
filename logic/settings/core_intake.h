// The core's intake of a host's settings (open, settings change, prewarm): pure, no engine and no OS include, so the
// engine-free tests reach it (contract: tests/contract/core_wire.cpp row (10)). The host side of the same wire is core_wire.h.
#pragma once
#include "eabi_rules.h"
#include "../picture/colour_vision.h"
#include "../picture/grain.h"   // the one grain strength rule
#include <algorithm>
#include <cstring>

namespace pushmpc::eabi {

// The caller's bytes up to its size, the HDR curve off with its bit clear and its id terminated before any lookup, grain removal clamped to 0..2
// with a sane strength. A field that comes after the first 1.0 layout gets its default here before the copy. false: a struct shorter than that one.
inline bool Intake(const PushCoreSettings* in, PushCoreSettings& out) {
    if (!in || in->structSize < offsetof(PushCoreSettings, sdrCurveAverage) + sizeof in->sdrCurveAverage) return false;
    PushCoreSettings s{};
    pmTake(&s, sizeof s, in);
    s.structSize = sizeof(PushCoreSettings);
    s.extMask &= PUSHCORE_EXT_ALL;   // a newer module's bit this core does not know
    if (!(s.extMask & PUSHCORE_EXT_HDR_CURVE)) { std::memset(s.hdrCurve, 0, sizeof(s.hdrCurve)); s.hdrCurvePeakNits = 0; }
    s.hdrCurve[sizeof(s.hdrCurve) - 1] = 0;
    // the SDR curve's numbers as the rule makes them (logic/hdr/sdr_curve.h), else no curve: never a broken picture
    constexpr float kWhiteMost = 1000, kGainMost = 10, kGammaMost = 3;
    if (!(s.sdrCurveWhite >= 1 && s.sdrCurveWhite <= kWhiteMost && s.sdrCurveGain >= 0 && s.sdrCurveGain <= kGainMost && s.sdrCurveGamma >= 1 && s.sdrCurveGamma <= kGammaMost && s.sdrCurveAverage >= 0))
        s.extMask &= ~PUSHCORE_EXT_SDR_CURVE;
    if (!(s.extMask & PUSHCORE_EXT_SDR_CURVE)) s.sdrCurveWhite = s.sdrCurveGain = s.sdrCurveGamma = s.sdrCurveAverage = 0;
    s.colourVision = s.extMask & PUSHCORE_EXT_COLOUR_VISION ? pm::vision::WordOf(pm::vision::WishOf(s.colourVision)) : 0;   // none is no bit
    if (!s.colourVision) s.extMask &= ~PUSHCORE_EXT_COLOUR_VISION;
    if (s.grainRemoval < 0 || s.grainRemoval > 2) s.grainRemoval = 0;   // engine/src/stages/grain.h grainOn
    s.grainStrength = float(pm::grain::StrengthOf(s.grainStrength));
    out = s;
    return true;
}

}  // namespace pushmpc::eabi
