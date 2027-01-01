// The core's pass of Colour vision assist (logic/picture/colour_vision.h, engine/shaders/colour_vision.hlsl). The egress owns it and records it in its list, last: what it reads is the picture as
// it would be shown, whatever holds its light.
#pragma once
#include "d3d11_built.h"   // the shaders as bytecode (generated, shaders/d3d11.cmake); D3D12 takes the same DXBC
#include "logic/picture/colour_vision.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include <vector>

namespace pushmpc::core {

struct VisionPass {
    static constexpr uint32_t kViews = 2, kConstants = 4 + sizeof(pm::vision::Numbers) / 4, kGroup = 8;   // a pass's descriptors: picture, out; root constants; pixels a thread group covers, each way
    bool make(ID3D12Device* d, uint32_t pairs) {
        const auto& b = pushmpc::shaders::built::CS_SeenApart; const auto* c = static_cast<const uint8_t*>(b.code);
        return cp.create(d, std::vector<uint8_t>(c, c + b.size), kViews * pairs, 1, 1, kConstants);
    }
    // from (as a shader reads it, in that format) into dst (written by one)
    void record(ID3D12Device* d, ID3D12GraphicsCommandList* list, uint32_t pair, ID3D12Resource* from, DXGI_FORMAT f, ID3D12Resource* dst, uint32_t w, uint32_t h, const pm::vision::Wish& wish, pm::Light shown) const {
        const uint64_t at = uint64_t(pair) * kViews * cp.increment, gpu = cp.heap->GetGPUDescriptorHandleForHeapStart().ptr + at;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = cp.heap->GetCPUDescriptorHandleForHeapStart(); cpu.ptr += at;
        veyra::pipeline::makeSrv(d, from, f, cpu); cpu.ptr += cp.increment;
        veyra::pipeline::makeUav(d, dst, f, cpu);
        const struct { uint32_t w, h, pad[2]; pm::vision::Numbers n; } k = {w, h, {}, pm::vision::NumbersOf(wish, shown)};
        static_assert(sizeof k == kConstants * 4);
        cp.bind(list, reinterpret_cast<const float*>(&k), gpu, gpu + cp.increment);
        list->Dispatch((w + kGroup - 1) / kGroup, (h + kGroup - 1) / kGroup, 1);
    }
private:
    veyra::pipeline::ComputePass cp;
};

}  // namespace pushmpc::core
