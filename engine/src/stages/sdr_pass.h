// The core's SDR to HDR pass: PushMPC's curve (logic/hdr/sdr_curve.h, engine/shaders/sdr_curve.hlsl) on the graph's SDR picture, 10-bit PQ BT.2020 out,
// and the limiter's sums of a real frame, read back once the GPU is done with them. The egress owns it, records it in its copy list, reads the sums.
#pragma once
#include "d3d11_built.h"   // the shaders as bytecode (generated, shaders/d3d11.cmake); D3D12 takes the same DXBC
#include "logic/hdr/sdr_curve.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include <array>
#include <cstring>
#include <vector>

namespace pushmpc::core {

struct SdrPass {
    static constexpr DXGI_FORMAT kOut = DXGI_FORMAT_R10G10B10A2_UNORM;
    static constexpr uint32_t kConstants = 12, kSums = 16, kSumBytes = 16;   // root constants; readbacks in flight, each four sums
    static constexpr uint32_t kGroup = 8, kSumGroup = 64;   // pixels a thread group covers, each way (the sums take every eighth)
    bool make(ID3D12Device* d, uint32_t pairs) {
        using namespace pushmpc::shaders;
        const auto pass = [&](veyra::pipeline::ComputePass& p, const Built& b, uint32_t n) {
            const auto* c = static_cast<const uint8_t*>(b.code); return p.create(d, std::vector<uint8_t>(c, c + b.size), 2 * n, 1, 1, kConstants); };
        const auto buffer = [&](D3D12_HEAP_TYPE heap, uint64_t bytes, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource>& r) {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = heap;
            D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = bytes; bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
            bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; bd.Flags = flags;
            return SUCCEEDED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, state, nullptr, IID_PPV_ARGS(&r))); };
        return pass(curve, built::CS_SdrCurve, pairs) && pass(sums, built::CS_SdrCurveSums, kSums) &&
            buffer(D3D12_HEAP_TYPE_DEFAULT, kSumBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, total) &&
            buffer(D3D12_HEAP_TYPE_READBACK, kSums * kSumBytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, back) &&
            SUCCEEDED(back->Map(0, nullptr, reinterpret_cast<void**>(const_cast<uint32_t**>(&mapped))));
    }
    void record(ID3D12Device* d, ID3D12GraphicsCommandList* list, uint32_t pair, ID3D12Resource* src, DXGI_FORMAT f, ID3D12Resource* dst,
                uint32_t w, uint32_t h, const pm::hdr::SdrCurve& c, float gain) const {
        const auto at = views(d, curve, pair, src, f);
        veyra::pipeline::makeUav(d, dst, kOut, at.uavCpu);
        bind(list, curve, at.gpu, w, h, c, gain);
        list->Dispatch((w + kGroup - 1) / kGroup, (h + kGroup - 1) / kGroup, 1);
    }
    // the sums of one real frame (seconds: its time), copied out; a full readback ring skips the frame
    void recordSums(ID3D12Device* d, ID3D12GraphicsCommandList* list, ID3D12Resource* src, DXGI_FORMAT f, uint32_t w, uint32_t h, const pm::hdr::SdrCurve& c, double seconds) {
        if (written - read >= kSums) return;
        const uint32_t s = uint32_t(written % kSums);
        const auto at = views(d, sums, s, src, f);
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{}; u.Format = DXGI_FORMAT_R32_TYPELESS; u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = kSumBytes / 4; u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        d->CreateUnorderedAccessView(total.Get(), nullptr, &u, at.uavCpu);
        bind(list, sums, at.gpu, w, h, c, c.gain);
        list->Dispatch((w + kSumGroup - 1) / kSumGroup, (h + kSumGroup - 1) / kSumGroup, 1);
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {total.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
        list->ResourceBarrier(1, &b);
        list->CopyBufferRegion(back.Get(), s * kSumBytes, total.Get(), 0, kSumBytes);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
        wait[s] = {UINT64_MAX, seconds}; ++written;
    }
    void submitted(uint64_t value) { for (uint64_t i = read; i < written; ++i) if (auto& x = wait[i % kSums]; x.value == UINT64_MAX) x.value = value; }
    // the frames whose sums are back, oldest first: take(sums, seconds)
    template <class F> void collect(uint64_t done, F&& take) {
        for (; read < written && wait[read % kSums].value <= done; ++read) {
            uint32_t now[4], v[4]; std::memcpy(now, mapped + read % kSums * 4, sizeof now);
            for (int i = 0; i < 4; ++i) v[i] = now[i] - last[i];   // modulo 2^32: one frame's sums stay below it
            std::memcpy(last, now, sizeof last);
            take(v, wait[read % kSums].seconds);
        }
    }
private:
    struct At { uint64_t gpu; D3D12_CPU_DESCRIPTOR_HANDLE uavCpu; };
    static At views(ID3D12Device* d, const veyra::pipeline::ComputePass& p, uint32_t pair, ID3D12Resource* src, DXGI_FORMAT f) {
        const uint64_t at = uint64_t(pair) * 2 * p.increment;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = p.heap->GetCPUDescriptorHandleForHeapStart(); cpu.ptr += at;
        veyra::pipeline::makeSrv(d, src, f, cpu); cpu.ptr += p.increment;
        return {p.heap->GetGPUDescriptorHandleForHeapStart().ptr + at, cpu};
    }
    static void bind(ID3D12GraphicsCommandList* list, const veyra::pipeline::ComputePass& p, uint64_t gpu, uint32_t w, uint32_t h, const pm::hdr::SdrCurve& c, float gain) {
        const struct { uint32_t w, h, pad[2]; float a[4], b[4]; } k = {w, h, {}, {c.gamma, c.white, gain, c.t}, {c.p, c.mix, c.dither ? 1.0f : 0.0f, 0.0f}};
        static_assert(sizeof k == kConstants * 4);
        p.bind(list, reinterpret_cast<const float*>(&k), gpu, gpu + p.increment);
    }
    veyra::pipeline::ComputePass curve, sums;
    ComPtr<ID3D12Resource> total, back; const uint32_t* mapped = nullptr;
    struct Wait { uint64_t value; double seconds; }; std::array<Wait, kSums> wait{};
    uint64_t written = 0, read = 0; uint32_t last[4]{};
};

}  // namespace pushmpc::core
