// grain_meter.cpp: the grain stage's meter on D3D11 (grain.h): the copies that the feed (engines/grain/feed.h) asks for go into staging textures and are
// read back without waiting; and the stage's open and close
#include "engine/src/stages/grain.h"
#include "veyra/Log.h"
#include <algorithm>
#include <format>

namespace pushmpc::core {

namespace gm = pushmpc::grainmeter;

bool GrainStage::open(Device11& device) {
    d11 = device.d11; imm = device.imm;
    meterTex_.d11 = d11; meterTex_.imm = imm;
    return !grainOn() || grainShaders();
}

void GrainStage::close() {
    grainReset(); timer = {};
    meterTex_.d11.Reset(); meterTex_.imm.Reset();
    d11.Reset(); imm.Reset();
}

void GrainStage::meterReset() { meter_.Reset(); meterTex_.tex.clear(); }

bool GrainStage::MeterTextures::Make(const gm::Layout& l, int count) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = UINT(l.BufferW()); d.Height = UINT(l.BufferH()); d.MipLevels = 1; d.ArraySize = 1; d.Format = l.fmt == gm::Sample::P010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    tex.clear(); tex.resize(size_t(count));
    for (auto& t : tex) if (FAILED(d11->CreateTexture2D(&d, nullptr, &t))) {
        veyra::log::warn("pushcore", std::format("grain meter: no staging texture for format {}, capture off", int(d.Format))); return false;
    }
    return true;
}

void GrainStage::MeterTextures::Copy(int buffer, const gm::Box* boxes, int n) {
    for (const gm::Box* b = boxes; b != boxes + n; ++b) {
        const D3D11_BOX box{ UINT(b->x), UINT(b->y), 0, UINT(b->x + b->w), UINT(b->y + b->h), 1 };
        imm->CopySubresourceRegion(tex[size_t(buffer)].Get(), 0, UINT(b->toX), UINT(b->toY), 0, src, srcSub, &box);
    }
}

gm::Buffers::Back GrainStage::MeterTextures::Open(int buffer, const uint8_t*& data, size_t& pitch) {
    D3D11_MAPPED_SUBRESOURCE m{};
    const HRESULT hr = imm->Map(tex[size_t(buffer)].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return Back::NotYet;
    if (FAILED(hr)) { veyra::log::warn("pushcore", std::format("grain meter: Map failed 0x{:08x}, capture off", uint32_t(hr))); return Back::Failed; }
    data = static_cast<const uint8_t*>(m.pData); pitch = m.RowPitch;
    return Back::Open;
}

void GrainStage::MeterTextures::Close(int buffer) { imm->Unmap(tex[size_t(buffer)].Get(), 0); }

void GrainStage::grainMeterCapture(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint32_t submitFlags) {
    if (meter_.Broken() || (sd.Format != DXGI_FORMAT_NV12 && sd.Format != DXGI_FORMAT_P010)) return;   // luma = the first plane, 1 or 2 bytes a sample
    gmm.epConsumed = gmm.epSeen;   // P529: the next merge's levels belong to this cut count (merge runs before capture in a submit)
    meterTex_.src = src; meterTex_.srcSub = srcSub;
    // the visible picture (the decoder's texture may be padded, e.g. 2176 rows for 2160): the stream's size, before the driver's VSR
    meter_.Next({ int(std::min<uint32_t>(sd.Width, quick_->active() ? *quickW_ : config_->stream.width)), int(std::min<uint32_t>(sd.Height, quick_->active() ? *quickH_ : config_->stream.height)),
                  sd.Format == DXGI_FORMAT_P010 ? gm::Sample::P010 : gm::Sample::NV12, (submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0, cutsSeen_->load(std::memory_order_relaxed) });
    meterTex_.src = nullptr;
}

}  // namespace pushmpc::core
