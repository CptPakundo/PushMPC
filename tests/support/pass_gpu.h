// pass_gpu.h: what a test needs to run one of the engine's compute passes on WARP (Windows' software GPU): a queue and a list, a picture on the CPU's side, the copy between it
// and a texture. Used by hud_lock_pass_test and egress_contract_test's module cut_guard
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdint>
#include "../../engine/tools/warp_adapter.h"   // the one WARP pick
#include "veyra/pipeline/GpuPassUtils.h"

namespace pass_gpu {
using Microsoft::WRL::ComPtr;
// one queue, one list; every submit is waited for
struct Gpu {
    ComPtr<ID3D12Device> device; ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list; ComPtr<ID3D12Fence> fence;
    veyra::pipeline::StateTracker states;
    uint64_t value = 0;
    bool create() {
        const D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
        const auto warp = WarpAdapter();
        return warp && SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) && SUCCEEDED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) &&
               SUCCEEDED(device->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&alloc))) &&
               SUCCEEDED(device->CreateCommandList(0, qd.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))) && SUCCEEDED(list->Close()) &&
               SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    }
    bool begin() { return SUCCEEDED(alloc->Reset()) && SUCCEEDED(list->Reset(alloc.Get(), nullptr)); }
    bool run() {
        if (FAILED(list->Close())) return false;
        ID3D12CommandList* l[] = {list.Get()};
        queue->ExecuteCommandLists(1, l);
        return SUCCEEDED(queue->Signal(fence.Get(), ++value)) && SUCCEEDED(fence->SetEventOnCompletion(value, nullptr)) && SUCCEEDED(device->GetDeviceRemovedReason());
    }
};
// a mapped RGBA8 picture of w x h, its rows tight (w * 4 a multiple of D3D12_TEXTURE_DATA_PITCH_ALIGNMENT)
struct Buffer {
    ComPtr<ID3D12Resource> r; uint8_t* mem = nullptr; UINT w = 0, h = 0;
    bool create(ID3D12Device* d, UINT width, UINT height, bool upload) {
        w = width; h = height;
        const D3D12_HEAP_PROPERTIES hp{upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = UINT64(w) * 4 * h; bd.Height = 1; bd.DepthOrArraySize = 1;
        bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return w * 4 % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT == 0 &&
               SUCCEEDED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, upload ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r))) &&
               SUCCEEDED(r->Map(0, nullptr, reinterpret_cast<void**>(&mem)));
    }
};
inline void Copy(Gpu& g, Buffer& b, ID3D12Resource* tex, bool toTexture) {
    D3D12_TEXTURE_COPY_LOCATION t{tex, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}, m{b.r.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    m.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, b.w, b.h, 1, b.w * 4};
    g.states.transition(g.list.Get(), tex, toTexture ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE);
    g.list->CopyTextureRegion(toTexture ? &t : &m, 0, 0, 0, toTexture ? &m : &t, nullptr);
    g.states.transition(g.list.Get(), tex, D3D12_RESOURCE_STATE_COMMON);
}
}  // namespace pass_gpu
