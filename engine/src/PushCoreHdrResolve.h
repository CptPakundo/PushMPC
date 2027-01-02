// The pure half of Veyra's HDR output curve stage (HDRC-4): preset id + display peak -> Veyra's resolved curve and the
// shader constants of HdrCurve.hlsli. No log, D3D12 or ABI include, so logic_test's hdr_curve table runs the very code
// the core uses (PushCoreHdrCurve.h wraps it with the log line and the GPU pass).
#pragma once
#include "veyra/engine/HdrOutputTuning.h"
#include "../../logic/hdr/sdr_curve.h"
#include "../../logic/picture/colour_vision.h"
#include <cstdint>
#include <cstring>
#include <string>

namespace pushmpc::hdrcurve {

// off = no pass on any path; sdrOn: PushMPC's SDR to HDR curve (sdr) on an SDR graph, whatever Veyra's curve says
struct Constants { bool on = false; float c0[4]{}, c1[4]{}; bool sdrOn = false; pm::hdr::SdrCurve sdr;
    pm::vision::Wish vision; };   // vision: Colour vision assist, over whatever leaves
// base = Veyra's input (preset curve, strength 100, display peak): clampMetadataToCurve takes it (it resolves its input itself);
// meta = the preset's metadata block as Veyra resolves it for its present path (VideoPresenter.cpp:560, scaled to the peak)
struct Resolved { bool known = true; veyra::engine::HdrCurveSettings base, curve; veyra::engine::HdrMetadataSettings meta; Constants k; };

// id: empty or "standard" = off; unknown id = off + known false. peak 0 = Veyra's reference peak (1000 nits)
inline Resolved ResolveCurve(const char* id, unsigned peak) {
    namespace ve = veyra::engine;
    Resolved r;
    if (!id || !id[0]) return r;
    const ve::HdrTuningPreset* preset = ve::findHdrTuningPreset(id);
    if (!preset) { r.known = false; return r; }
    r.base = preset->curve; r.base.strengthPercent = 100; r.base.displayPeakNits = ve::resolveHdrDisplayPeakNits(0, peak, peak > 0);
    ve::resolveHdrTuning(r.base, preset->metadata, r.curve, r.meta);
    r.k.on = ve::hdrCurveShaderConstants(r.curve, r.k.c0, r.k.c1);
    return r;
}

// pushcore_hdrCurvePresets: Veyra's preset ids with a curve (kHdrTuningPresets is the one list; "standard" = off is not listed)
inline uint32_t Presets(char* out, uint32_t size) {
    std::string ids;
    for (const auto& p : veyra::engine::kHdrTuningPresets) if (p.curve.enabled) ids += (ids.empty() ? "" : ",") + std::string(p.id);
    if (out && size) out[0] = 0;
    if (out && size > ids.size()) std::memcpy(out, ids.c_str(), ids.size() + 1);
    return uint32_t(ids.size() + 1);
}

}  // namespace pushmpc::hdrcurve
