// Veyra's HDR output curve as a core stage (HDRC-2): PushCoreSettings.hdrCurve / hdrCurvePeakNits (PUSHCORE_EXT_HDR_CURVE)
// resolved once per settings change into the shader constants of Veyra's HdrCurve.hlsli; every output producer stamps the
// record in force at its submit (graph + VPL: the Batch; XeFG: its sequence ring) and the egress dispatch reads that stamp.
#pragma once
#include "pushmpc/pushcore_abi.h"
#include "veyra/Log.h"
#include "veyra/engine/HdrOutputTuning.h"
#include <format>

namespace pushmpc::hdrcurve {

struct Constants { bool on = false; float c0[4]{}, c1[4]{}; };   // off = no pass on any path

// s: as copySettings left it (bit clear = fields zeroed, id NUL-terminated). Empty or "standard" = off; unknown id = off + logged
inline Constants Resolve(const PushCoreSettings& s) {
    namespace ve = veyra::engine;
    Constants k;
    if (!s.hdrCurve[0]) return k;
    const ve::HdrTuningPreset* preset = ve::findHdrTuningPreset(s.hdrCurve);
    if (!preset) { veyra::log::info("pushcore", std::format("HDR curve: unknown Veyra preset \"{}\": off", s.hdrCurve)); return k; }
    ve::HdrCurveSettings curve; ve::HdrMetadataSettings meta;
    const unsigned peak = s.hdrCurvePeakNits;
    ve::resolveHdrTuning(*preset, 100, ve::resolveHdrDisplayPeakNits(0, peak, peak > 0), curve, meta);
    k.on = ve::hdrCurveShaderConstants(curve, k.c0, k.c1);
    return k;
}

}  // namespace pushmpc::hdrcurve
