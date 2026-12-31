// Veyra's HDR output curve as a core stage (HDRC-2): PushCoreSettings.hdrCurve / hdrCurvePeakNits (PUSHCORE_EXT_HDR_CURVE)
// resolved once per settings change into the shader constants of Veyra's HdrCurve.hlsli; every output producer stamps the
// record in force at its submit (graph + VPL: the Batch; XeFG: its sequence ring) and the egress dispatch reads that stamp.
#pragma once
#include "pushmpc/pushcore_abi.h"
#include "PushCoreHdrResolve.h"
#include "veyra/Log.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include <format>
#include <vector>

namespace pushmpc::hdrcurve {

// s: as eabi::Intake left it (bit clear = fields zeroed, id NUL-terminated); an unknown id is logged (once per settings change)
inline Resolved Resolve(const PushCoreSettings& s) {
    Resolved r = ResolveCurve(s.hdrCurve, s.hdrCurvePeakNits);
    if (!r.known) veyra::log::info("pushcore", std::format("HDR curve: unknown Veyra preset \"{}\": off", s.hdrCurve));
    if ((r.k.sdrOn = (s.extMask & PUSHCORE_EXT_SDR_CURVE) != 0)) r.k.sdr = {s.sdrCurveGamma, s.sdrCurveWhite, s.sdrCurveGain, s.sdrCurveAverage};
    r.k.vision = pm::vision::WishOf(s.colourVision);
    return r;
}

inline constexpr int kSdrToPq = 2;   // PushMPC's SDR to HDR curve (stages/sdr_pass.h), on every frame of an egress built for it
// HDRC-2d2b: the pass runs on HDR output only: mode 0 scRGB (FP16), 1 PQ (10-bit); -1 = no pass (off, SDR, another format)
inline int Mode(const Constants* k, bool hdrOut, DXGI_FORMAT f) {
    return !k || !k->on || !hdrOut ? -1 : f == DXGI_FORMAT_R16G16B16A16_FLOAT ? 0 : f == DXGI_FORMAT_R10G10B10A2_UNORM ? 1 : -1;
}
// Veyra's HdrCurveApply, source SRV -> destination UAV (never in place), 12 root constants; one descriptor pair per `pair`,
// which the caller rewrites only once the GPU is done with that pair's last use
inline constexpr uint32_t kConstants = 12, kGroup = 16;   // HdrCurveApply's root constants and thread-group edge
struct Pass {
    veyra::pipeline::ComputePass cp;
    bool make(ID3D12Device* d, uint32_t pairs) { std::vector<uint8_t> cs; return cp.loadShader("HdrCurveApply.dxil", cs) && cp.create(d, cs, 2 * pairs, 1, 1, kConstants); }
    void record(ID3D12Device* d, ID3D12GraphicsCommandList* list, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT f,
                uint32_t w, uint32_t h, int mode, const Constants& k) const {
        const uint64_t at = uint64_t(pair) * 2 * cp.increment, gpu = cp.heap->GetGPUDescriptorHandleForHeapStart().ptr + at;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = cp.heap->GetCPUDescriptorHandleForHeapStart(); cpu.ptr += at;
        veyra::pipeline::makeSrv(d, src, f, cpu); cpu.ptr += cp.increment;
        veyra::pipeline::makeUav(d, dst, f, cpu);
        uint32_t c[kConstants] = {w, h, uint32_t(mode), 0};
        std::memcpy(c + 4, k.c0, sizeof k.c0); std::memcpy(c + 8, k.c1, sizeof k.c1);
        cp.bind(list, reinterpret_cast<const float*>(c), gpu, gpu + cp.increment);
        list->Dispatch((w + kGroup - 1) / kGroup, (h + kGroup - 1) / kGroup, 1);
    }
};

}  // namespace pushmpc::hdrcurve
