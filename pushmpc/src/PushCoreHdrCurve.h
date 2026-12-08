// Veyra's HDR output curve as a core stage (HDRC-2): PushCoreSettings.hdrCurve / hdrCurvePeakNits (PUSHCORE_EXT_HDR_CURVE)
// resolved once per settings change into the shader constants of Veyra's HdrCurve.hlsli; every output producer stamps the
// record in force at its submit (graph + VPL: the Batch; XeFG: its sequence ring) and the egress dispatch reads that stamp.
#pragma once
#include "pushmpc/pushcore_abi.h"
#include "veyra/Log.h"
#include "veyra/engine/HdrOutputTuning.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include <cstring>
#include <format>
#include <string>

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

// pushcore_hdrCurvePresets: Veyra's preset ids with a curve (kHdrTuningPresets is the one list; "standard" = off is not listed)
inline uint32_t Presets(char* out, uint32_t size) {
    std::string ids;
    for (const auto& p : veyra::engine::kHdrTuningPresets) if (p.curve.enabled) ids += (ids.empty() ? "" : ",") + std::string(p.id);
    if (out && size) out[0] = 0;
    if (out && size > ids.size()) std::memcpy(out, ids.c_str(), ids.size() + 1);
    return uint32_t(ids.size() + 1);
}

// HDRC-2d2b: the pass runs on HDR output only: mode 0 scRGB (FP16), 1 PQ (10-bit); -1 = no pass (off, SDR, another format)
inline int Mode(const Constants* k, bool hdrOut, DXGI_FORMAT f) {
    return !k || !k->on || !hdrOut ? -1 : f == DXGI_FORMAT_R16G16B16A16_FLOAT ? 0 : f == DXGI_FORMAT_R10G10B10A2_UNORM ? 1 : -1;
}
// Veyra's HdrCurveApply, source SRV -> destination UAV (never in place), 12 root constants; one descriptor pair per `pair`,
// which the caller rewrites only once the GPU is done with that pair's last use
struct Pass {
    veyra::pipeline::ComputePass cp;
    bool make(ID3D12Device* d, uint32_t pairs) { std::vector<uint8_t> cs; return cp.loadShader("HdrCurveApply.dxil", cs) && cp.create(d, cs, 2 * pairs, 1, 1, 12); }
    void record(ID3D12Device* d, ID3D12GraphicsCommandList* list, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT f,
                uint32_t w, uint32_t h, int mode, const Constants& k) const {
        const uint64_t at = uint64_t(pair) * 2 * cp.increment, gpu = cp.heap->GetGPUDescriptorHandleForHeapStart().ptr + at;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = cp.heap->GetCPUDescriptorHandleForHeapStart(); cpu.ptr += at;
        veyra::pipeline::makeSrv(d, src, f, cpu); cpu.ptr += cp.increment;
        veyra::pipeline::makeUav(d, dst, f, cpu);
        uint32_t c[12] = {w, h, uint32_t(mode), 0};
        std::memcpy(c + 4, k.c0, sizeof k.c0); std::memcpy(c + 8, k.c1, sizeof k.c1);
        cp.bind(list, reinterpret_cast<const float*>(c), gpu, gpu + cp.increment);
        list->Dispatch((w + 15) / 16, (h + 15) / 16, 1);
    }
};

}  // namespace pushmpc::hdrcurve
