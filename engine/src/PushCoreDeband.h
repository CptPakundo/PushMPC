// PushMPC's deband pass (our own; not part of PushFPS). Runs in pushcore's ingress on the caller's D3D11 device, on the
// 8-bit NV12 source before the graph: banding is a compression artifact of the source, so it is removed where it
// arises, at the source size (a quarter of the pixels of a 4K output), before RTX VSR could sharpen the band edges into
// steps and before frame generation interpolates them. GPU only: copy the source slice into a scratch texture, two
// compute passes (luma, chroma) into a second scratch texture, which then replaces the plain ingress copy. Recorded on
// a deferred context and executed with RestoreContextState, so the immediate context's state (shared with the filter
// and other threads) is left as it was. No CPU wait: the timing comes from D3D11 timestamp queries read back frames
// later with DONOTFLUSH.
//
// Algorithm: the libplacebo / mpv deband (described there as iterative random-offset sampling with a threshold, then
// grain), implemented here from that description: per pixel and iteration i = 1..N, a random direction and a random
// distance up to i x radius; the average of the four samples at quarter turns around the pixel replaces the pixel
// when it differs from it by less than threshold / i (a smooth gradient), else the pixel is kept (an edge or detail).
// Where a pixel was replaced, triangular grain of +-grain code values is added before the 8-bit store, so the
// smoothed gradient is dithered and not quantised back into the same bands. Pixels that kept their value (edges,
// texture, flat areas with no nearby step) are stored unchanged, so clean sources stay bit-exact outside gradients.
// The random numbers are a PCG hash of the pixel, the plane and a seed per 16 x 16 block of the picture that advances
// only where the source changed (anime round 5, "grain seeded per drawing"): a pass compares each block with the frame
// before (mean |change| above 0.75 code or any pixel above 6 codes) and keeps the block's seed where it did not, so a held
// drawing gets the same samples and the same grain on every repeat. With a per-frame seed the grain and the smoothed
// values "boiled" on held drawings, frame generation interpolated the boiling, and the held-frame test saw changes that
// are not in the source.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include "engine/src/gpu_timers.h"
#include "StageCost.h"     // the one ring of times and its rank rules
#include "d3d11_built.h"   // the shaders as bytecode (generated, shaders/d3d11.cmake)
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

namespace pushmpc {

struct DebandPreset { uint32_t iterations; float thresholdCodes, radius, grainCodes; const char* name; };
// Low ~ libplacebo's defaults (1 iteration, threshold ~1 code value, radius 16, grain ~1.5 code values: here grain is
// applied only where a pixel was smoothed); Medium and High add iterations and a wider threshold for the coarse bands
// of low-bitrate web video.
// Anime (round 5, Auto on 8-bit animation): a wider radius for large flat fills, a slightly higher threshold, less grain.
inline constexpr DebandPreset kDebandPresets[4] = {
    { 1, 1.0f, 16.0f, 1.0f, "low" },
    { 2, 1.6f, 16.0f, 1.0f, "medium" },
    { 4, 2.4f, 20.0f, 1.25f, "high" },
    { 2, 2.0f, 24.0f, 0.5f, "anime" },
};

class Deband {
public:
    // Creates the shaders (shaders/deband.hlsl). False = the pass is not available on this device (logged
    // by the caller with why()).
    bool init(ID3D11Device* device)
    {
        using Microsoft::WRL::ComPtr;
        dev_ = device;
        if (FAILED(dev_.As(&dev3_))) return failWith("no ID3D11Device3 (plane views)");
        // NV12 plane UAVs (R8 / R8G8 typed stores) are tried when the textures are made (ensure): that is the real test;
        // CheckFeatureSupport's answer for planar formats differs between drivers.
        HRESULT hr = S_OK;
        if (const char* e = shaders::Create(dev_.Get(), {{&csY_, &shaders::built::CS_DebandY}, {&csUV_, &shaders::built::CS_DebandUV}, {&csSeed_, &shaders::built::CS_Seed}}, hr)) return failWith(shaders::Failed(e, hr));
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev_->CreateSamplerState(&sd, &sampler_))) return failWith("CreateSamplerState");
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, &cbY_)) || FAILED(dev_->CreateBuffer(&bd, nullptr, &cbUV_)) || FAILED(dev_->CreateBuffer(&bd, nullptr, &cbSeed_))) return failWith("CreateBuffer");
        if (FAILED(dev_->CreateDeferredContext(0, &deferred_))) return failWith("CreateDeferredContext");
        if (!timer_.init(dev_.Get())) return failWith("CreateQuery");
        ready_ = true;
        return true;
    }
    bool ready() const { return ready_; }
    const std::string& why() const { return why_; }

    bool sized(UINT width, UINT height) { return ready_ && ensure(width, height); }   // its pictures are made for this size (run makes them too)
    // Records "src[slice] -> deband -> out()" on `imm` (immediate context). out() is valid until the next call. frame: the source frame's
    // number (its GPU time's key); pts: its stream position (100 ns), INT64_MIN = none
    bool run(ID3D11DeviceContext* imm, ID3D11Texture2D* src, UINT subresource, UINT width, UINT height, uint32_t strength, uint64_t frame, int64_t pts)
    {
        if (!ready_ || !ensure(width, height)) return false;
        const int span = timer_.begin(imm, frame);
        imm->CopySubresourceRegion(in_.Get(), 0, 0, 0, 0, src, subresource, nullptr);
        const DebandPreset& p = kDebandPresets[std::min<uint32_t>(strength, 3)];
        // P18: the seed is the frame's stream position (pts, 100 ns), not the pass count: the same frame gets the same grain on every
        // run and after a reload. No pts (INT64_MIN): the frame's number. The first frame's blocks take a fixed seed.
        const uint32_t pos = pts == INT64_MIN ? uint32_t(frame) : uint32_t(uint64_t(pts)) ^ uint32_t(uint64_t(pts) >> 32);
        struct Params { uint32_t w, h; float threshold, radius, grain; uint32_t iterations, seed, plane; };
        const Params py{ w_, h_, p.thresholdCodes / 255.0f, p.radius, p.grainCodes / 255.0f, p.iterations, pos, 0 };
        const Params pc{ w_ / 2, h_ / 2, p.thresholdCodes / 255.0f, p.radius * 0.5f, p.grainCodes / 255.0f, p.iterations, pos, 1 };
        const Params ps{ bw_, bh_, 0, 0, 0, 0, primed_ ? pos : 0x9E3779B9u, primed_ ? 0u : 1u };   // 1: the first frame, every block takes its seed
        imm->UpdateSubresource(cbY_.Get(), 0, nullptr, &py, 0, 0);
        imm->UpdateSubresource(cbUV_.Get(), 0, nullptr, &pc, 0, 0);
        imm->UpdateSubresource(cbSeed_.Get(), 0, nullptr, &ps, 0, 0);
        ID3D11SamplerState* samplers[] = { sampler_.Get() };
        deferred_->CSSetSamplers(0, 1, samplers);
        // the block seeds (per drawing): this frame against the one before
        {
            ID3D11ShaderResourceView* s3[] = { inY_.Get(), nullptr, prevY_.Get() };
            ID3D11UnorderedAccessView* u3[] = { nullptr, nullptr, seedUav_.Get() };
            ID3D11Buffer* cs[] = { cbSeed_.Get() };
            deferred_->CSSetShaderResources(0, 3, s3);
            deferred_->CSSetUnorderedAccessViews(0, 3, u3, nullptr);
            deferred_->CSSetConstantBuffers(0, 1, cs);
            deferred_->CSSetShader(csSeed_.Get(), nullptr, 0);
            deferred_->Dispatch((bw_ + 7) / 8, (bh_ + 7) / 8, 1);
            ID3D11UnorderedAccessView* none[3] = {};
            deferred_->CSSetUnorderedAccessViews(0, 3, none, nullptr);
        }
        primed_ = true;
        // luma
        ID3D11ShaderResourceView* srv[] = { inY_.Get(), seedSrv_.Get() };
        ID3D11UnorderedAccessView* uav[] = { outY_.Get(), outUV_.Get() };
        deferred_->CSSetUnorderedAccessViews(0, 2, uav, nullptr);
        ID3D11Buffer* cb[] = { cbY_.Get() };
        deferred_->CSSetConstantBuffers(0, 1, cb);
        deferred_->CSSetShaderResources(0, 2, srv);
        deferred_->CSSetShader(csY_.Get(), nullptr, 0);
        deferred_->Dispatch((w_ + 7) / 8, (h_ + 7) / 8, 1);
        // chroma (half size)
        srv[0] = inUV_.Get(); cb[0] = cbUV_.Get();
        deferred_->CSSetConstantBuffers(0, 1, cb);
        deferred_->CSSetShaderResources(0, 2, srv);
        deferred_->CSSetShader(csUV_.Get(), nullptr, 0);
        deferred_->Dispatch((w_ / 2 + 7) / 8, (h_ / 2 + 7) / 8, 1);
        {
            ID3D11ShaderResourceView* none[3] = {};
            deferred_->CSSetShaderResources(0, 3, none);
        }
        // this source's luma plane is the next frame's "before"
        deferred_->CopySubresourceRegion(prev_.Get(), 0, 0, 0, 0, in_.Get(), 0, nullptr);
        Microsoft::WRL::ComPtr<ID3D11CommandList> list;
        if (FAILED(deferred_->FinishCommandList(FALSE, &list))) return false;
        imm->ExecuteCommandList(list.Get(), TRUE);
        timer_.end(imm, span);
        return true;
    }
    ID3D11Texture2D* out() const { return out_.Get(); }
    // median of the last 64 measured passes (copy + both dispatches), the q quantile of the same passes (nearest rank), < 0 = none yet;
    // and how many (the stage cost line)
    // the finished passes' times: sink(const core::TickSpan&)
    template <class Sink> void collect(ID3D11DeviceContext* imm, Sink&& sink) { timer_.collect(imm, [&](const core::TickSpan& s) { ms_.add(s.ms(), s.seen); sink(s); }); }
    void timed(bool on) { timer_.timed(on); }
    uint64_t takeMissed() { return timer_.takeMissed(); }
    uint64_t oldest() const { return timer_.oldest(); }
    double medianMs() const { Last::Room x; const size_t n = ms_.since(INT64_MIN, x); return pm::measure::upperMedian(x.data(), n); }
    double pctMs(double q) const { Last::Room x; const size_t n = ms_.since(INT64_MIN, x); return pm::measure::nearestRank(x.data(), n, q); }
    uint32_t samples() const { Last::Room x; return uint32_t(ms_.since(INT64_MIN, x)); }
    void resetTimings() { ms_.clear(); }

private:
    bool failWith(std::string w) { why_ = std::move(w); ready_ = false; return false; }
    bool ensure(UINT w, UINT h)
    {
        w &= ~1u; h &= ~1u;
        if (out_ && w == w_ && h == h_) return true;
        in_.Reset(); out_.Reset(); inY_.Reset(); inUV_.Reset(); outY_.Reset(); outUV_.Reset();
        prev_.Reset(); prevY_.Reset(); seed_.Reset(); seedSrv_.Reset(); seedUav_.Reset(); primed_ = false;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc = {1, 0}; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &in_))) return failWith("deband input texture");
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &out_))) return failWith("deband output texture");
        for (UINT plane = 0; plane < 2; ++plane) {
            D3D11_SHADER_RESOURCE_VIEW_DESC1 sv{};
            sv.Format = plane ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1; sv.Texture2D.PlaneSlice = plane;
            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView1> s;
            if (FAILED(dev3_->CreateShaderResourceView1(in_.Get(), &sv, &s))) return failWith("deband plane SRV");
            (plane ? inUV_ : inY_) = s;
            D3D11_UNORDERED_ACCESS_VIEW_DESC1 ud{};
            ud.Format = sv.Format;
            ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            ud.Texture2D.PlaneSlice = plane;
            Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView1> u;
            if (FAILED(dev3_->CreateUnorderedAccessView1(out_.Get(), &ud, &u))) return failWith("deband plane UAV");
            (plane ? outUV_ : outY_) = u;
        }
        // the frame before (luma as R8: the NV12 luma plane copies into it) and the block seeds
        bw_ = (w + 15) / 16; bh_ = (h + 15) / 16;
        D3D11_TEXTURE2D_DESC pd{};
        pd.Width = w; pd.Height = h; pd.MipLevels = 1; pd.ArraySize = 1; pd.Format = DXGI_FORMAT_R8_UNORM;
        pd.SampleDesc = {1, 0}; pd.Usage = D3D11_USAGE_DEFAULT; pd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev_->CreateTexture2D(&pd, nullptr, &prev_)) || FAILED(dev_->CreateShaderResourceView(prev_.Get(), nullptr, &prevY_))) return failWith("deband previous-frame texture");
        pd.Width = bw_; pd.Height = bh_; pd.Format = DXGI_FORMAT_R32_UINT; pd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(dev_->CreateTexture2D(&pd, nullptr, &seed_)) || FAILED(dev_->CreateShaderResourceView(seed_.Get(), nullptr, &seedSrv_)) ||
            FAILED(dev_->CreateUnorderedAccessView(seed_.Get(), nullptr, &seedUav_))) return failWith("deband seed texture");
        w_ = w; h_ = h;
        return true;
    }

    Microsoft::WRL::ComPtr<ID3D11Device> dev_;
    Microsoft::WRL::ComPtr<ID3D11Device3> dev3_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deferred_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> csY_, csUV_, csSeed_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbY_, cbUV_, cbSeed_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> in_, out_, prev_, seed_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> prevY_, seedSrv_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> seedUav_;
    UINT bw_ = 0, bh_ = 0;
    bool primed_ = false;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> inY_, inUV_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> outY_, outUV_;
    core::GpuTimer11 timer_;
    using Last = pm::measure::Times<64>;
    Last ms_;   // the last 64 passes, whatever their age
    UINT w_ = 0, h_ = 0;
    bool ready_ = false;
    std::string why_;
};

}  // namespace pushmpc
