// The core's pass that lays grain over a finished picture (logic/picture/grain_back.h, engine/shaders/grain_back.hlsl). The egress owns it and records it in its list, as its other
// finishing passes. A tile is made on the processor and copied to the card once for each kind of grain (a scene) and size.
#pragma once
#include "d3d11_built.h"   // the shaders as bytecode (generated, shaders/d3d11.cmake); D3D12 takes the same DXBC
#include "logic/picture/grain_back.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace pushmpc::core {

struct GrainPass {
    static constexpr uint32_t kViews = 3, kConstants = sizeof(pm::grain::LayConsts) / 4, kGroup = 8;   // a pass's descriptors: picture, tile, out; root constants; pixels a thread group covers, each way
    static constexpr size_t kTiles = 4;   // kept before one is written over
    bool make(ID3D12Device* d, uint32_t pairs) {
        const auto& b = pushmpc::shaders::built::CS_GrainBack; const auto* c = static_cast<const uint8_t*>(b.code);
        return cp.create(d, std::vector<uint8_t>(c, c + b.size), kViews * pairs, 2, 1, kConstants);
    }
    // src (as a shader reads it) with its grain into dst (written by one); done: the fence value the card has reached. A tile that cannot be made: the picture as it is
    void record(ID3D12Device* d, ID3D12GraphicsCommandList* list, uint32_t pair, ID3D12Resource* src, ID3D12Resource* dst, DXGI_FORMAT f, uint32_t w, uint32_t h,
                const pm::grain::Back& back, int64_t film, pm::grain::Light shown, uint32_t most, uint64_t done) {
        const pm::grain::Grid grid = pm::grain::GridOf(back, w, h); const Tile* t = tile(d, list, grid, done);
        pm::grain::LayConsts k = pm::grain::MakeLayConsts(back, grid, film, shown, most, w, h); if (!t) std::fill(std::begin(k.amount), std::end(k.amount), 0.0f);
        const uint64_t at = uint64_t(pair) * kViews * cp.increment, gpu = cp.heap->GetGPUDescriptorHandleForHeapStart().ptr + at;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = cp.heap->GetCPUDescriptorHandleForHeapStart(); cpu.ptr += at;
        veyra::pipeline::makeSrv(d, src, f, cpu); cpu.ptr += cp.increment;
        D3D12_SHADER_RESOURCE_VIEW_DESC v{}; v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER; v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Buffer.NumElements = uint32_t(grid.side() * grid.side()); v.Buffer.StructureByteStride = sizeof(float);
        d->CreateShaderResourceView(t ? t->card.Get() : nullptr, &v, cpu); cpu.ptr += cp.increment;
        veyra::pipeline::makeUav(d, dst, f, cpu);
        cp.bind(list, reinterpret_cast<const float*>(&k), gpu, gpu + 2ull * cp.increment);
        list->Dispatch((w + kGroup - 1) / kGroup, (h + kGroup - 1) / kGroup, 1);
    }
    void submitted(uint64_t value) { for (Tile& t : tiles) if (t.value == UINT64_MAX) t.value = value; }
private:
    struct Tile { pm::grain::Grid grid; uint64_t bytes = 0, value = 0; ComPtr<ID3D12Resource> up, card; };   // value: the fence value of its last use, UINT64_MAX = in the list that is being written
    Tile* tile(ID3D12Device* d, ID3D12GraphicsCommandList* list, const pm::grain::Grid& grid, uint64_t done) {
        for (Tile& t : tiles) if (t.grid == grid) { t.value = UINT64_MAX; return &t; }
        const std::vector<float> made = pm::grain::GrainTile(grid); const uint64_t bytes = made.size() * sizeof(float);
        auto t = std::min_element(tiles.begin(), tiles.end(), [](const Tile& a, const Tile& b) { return a.value < b.value; });
        if (tiles.size() < kTiles || t->value > done) { tiles.emplace_back(); t = tiles.end() - 1; }   // none the card is done with: one more
        if (t->bytes != bytes) {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = bytes; bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            t->up = veyra::pipeline::makeUploadBuffer(d, bytes); t->card.Reset();
            if (!t->up || FAILED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&t->card)))) { tiles.erase(t); return nullptr; }
            t->bytes = bytes;
        }
        void* p = nullptr; if (FAILED(t->up->Map(0, nullptr, &p))) { tiles.erase(t); return nullptr; }
        std::memcpy(p, made.data(), bytes); t->up->Unmap(0, nullptr); t->grid = grid; t->value = UINT64_MAX;
        list->CopyBufferRegion(t->card.Get(), 0, t->up.Get(), 0, bytes);   // a buffer is common between lists: it becomes the copy's target by itself
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {t->card.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        list->ResourceBarrier(1, &b); return &*t;
    }
    veyra::pipeline::ComputePass cp; std::vector<Tile> tiles;
};

}  // namespace pushmpc::core
