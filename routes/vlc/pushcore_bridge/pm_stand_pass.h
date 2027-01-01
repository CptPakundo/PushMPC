// pm_stand_pass.h: one decoded picture as the core's own last steps make theirs, for one the core did not hand out: the decoder's YUV as R'G'B' at the output size (pm_pcsr_draw.h), then the
// core's own stages on it, each only where the others have it: PushMPC's SDR to HDR curve (engine/shaders/sdr_curve.hlsl) and Colour vision assist (logic/picture/colour_vision.h,
// engine/shaders/colour_vision.hlsl). The caller hands in the compiled entries and says when each is made: what nobody asked for is not. Direct3D 11, no core, no player. Compared with those
// stages in routes/vlc/display/tests/pm_hdr_test.cpp.
#pragma once
#include <algorithm>
#include <cstdint>
#include "pm_pcsr_draw.h"
#include "../../../logic/hdr/sdr_curve.h"
#include "../../../logic/picture/colour_vision.h"

namespace pmpc {

class StandPass {
public:
    struct Code { const void* at; size_t size; };
    // what every picture needs. src: the decoder's (NV12, P010 with ten); out: the size it is handed out at
    bool Make(ID3D11Device* dev, uint32_t srcW, uint32_t srcH, bool ten, uint32_t outW, uint32_t outH, std::string& why)
    {
        m_srcW = srcW; m_srcH = srcH; m_w = outW; m_h = outH; m_ten = ten;
        if (!m_draw.Init(dev, why) || !m_state.Make(dev, why)) return false;
        if (Texture(dev, srcW, srcH, ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, 0, m_in) &&
            View(dev, m_in.Get(), ten ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM, m_y) && View(dev, m_in.Get(), ten ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM, m_uv) &&
            Texture(dev, outW, outH, DXGI_FORMAT_R16G16B16A16_UNORM, D3D11_BIND_RENDER_TARGET, m_rgb) && View(dev, m_rgb.Get(), DXGI_FORMAT_R16G16B16A16_UNORM, m_rgbView)) return true;
        why = "a stand-in's textures";
        return false;
    }
    // curve, sums: CS_SdrCurve and CS_SdrCurveSums
    bool MakeCurve(ID3D11Device* dev, Code curve, Code sums, std::string& why)
    {
        D3D11_UNORDERED_ACCESS_VIEW_DESC raw = {};
        raw.Format = DXGI_FORMAT_R32_TYPELESS; raw.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        raw.Buffer.NumElements = kSums; raw.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        constexpr UINT kSumBytes = kSums * sizeof(uint32_t);
        if (Texture(dev, m_w, m_h, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_UNORDERED_ACCESS, m_out) && View(dev, m_out.Get(), DXGI_FORMAT_R10G10B10A2_UNORM, m_outView) &&
            SUCCEEDED(dev->CreateUnorderedAccessView(m_out.Get(), nullptr, &m_outUav)) &&
            Buffer(dev, kSumBytes, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, m_sums) &&
            SUCCEEDED(dev->CreateUnorderedAccessView(m_sums.Get(), &raw, &m_sumsUav)) &&
            Buffer(dev, kSumBytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, m_back) && Buffer(dev, sizeof(Numbers), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, m_cb) &&
            SUCCEEDED(dev->CreateComputeShader(curve.at, curve.size, nullptr, &m_curve)) && SUCCEEDED(dev->CreateComputeShader(sums.at, sums.size, nullptr, &m_sum))) return true;
        why = "the curve's textures or shaders";
        return false;
    }
    // code: CS_SeenApart
    bool MakeVision(ID3D11Device* dev, Code code, std::string& why)
    {
        if (Texture(dev, m_w, m_h, DXGI_FORMAT_R16G16B16A16_UNORM, D3D11_BIND_UNORDERED_ACCESS, m_seen) && View(dev, m_seen.Get(), DXGI_FORMAT_R16G16B16A16_UNORM, m_seenView) &&
            SUCCEEDED(dev->CreateUnorderedAccessView(m_seen.Get(), nullptr, &m_seenUav)) && Buffer(dev, sizeof(Seen), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, m_cbSeen) &&
            SUCCEEDED(dev->CreateComputeShader(code.at, code.size, nullptr, &m_vision))) return true;
        why = "Colour vision assist's textures or shader";
        return false;
    }
    // under the context's lock; src: a texture of any kind that holds the picture at its top left; curve: none: the picture stays in its own light; how: that light, for wish. Either
    // only once it is made. The R'G'B' picture (after the curve PQ, BT.2020), nullptr with the reason
    ID3D11ShaderResourceView* Draw(ID3D11DeviceContext* ctx, ID3D11Texture2D* src, unsigned slice, const pm::YuvColour& as, const pm::hdr::SdrCurve* curve, const pm::vision::Wish& wish, pm::Light how, std::string& why)
    {
        D3D11_TEXTURE2D_DESC sd = {}, in = {};
        src->GetDesc(&sd); m_in->GetDesc(&in);
        if (sd.Format != in.Format || sd.Width < m_srcW || sd.Height < m_srcH || slice >= sd.ArraySize) { why = "the decoder's picture has another size or format"; return nullptr; }
        const D3D11_BOX box = { 0, 0, 0, m_srcW, m_srcH, 1 };
        ctx->CopySubresourceRegion(m_in.Get(), 0, 0, 0, 0, src, D3D11CalcSubresource(0, slice, sd.MipLevels), &box);
        if (!m_draw.Draw(ctx, m_y.Get(), m_uv.Get(), m_ten, as, m_rgb.Get(), 0, 0, m_w, m_h, why)) return nullptr;
        const OwnState::In own(m_state, ctx);
        if (!own.ok) { why = "no ID3D11DeviceContext1"; return nullptr; }
        if (!curve) return Recoloured(ctx, m_rgbView.Get(), wish, how);
        const pm::hdr::SdrCurve& c = *curve;
        m_gain = c.gain;
        if (c.average > 0.0f) {   // the light this picture has by itself: the limiter's answer to its own sums
            constexpr UINT zero[4] = {};
            ctx->ClearUnorderedAccessViewUint(m_sumsUav.Get(), zero);
            Run(ctx, m_sum.Get(), m_sumsUav.Get(), c, kSumGroup);
            ctx->CopyResource(m_back.Get(), m_sums.Get());
            D3D11_MAPPED_SUBRESOURCE m = {};
            if (FAILED(ctx->Map(m_back.Get(), 0, D3D11_MAP_READ, 0, &m))) { why = "the limiter's sums cannot be read"; return nullptr; }
            pm::hdr::CurveLimiter one;
            one.Take(static_cast<const uint32_t*>(m.pData), 0.0, 0, c);
            ctx->Unmap(m_back.Get(), 0);
            m_gain = one.Gain(c);
        }
        Run(ctx, m_curve.Get(), m_outUav.Get(), c, kGroup);
        return Recoloured(ctx, m_outView.Get(), wish, pm::Light::Pq);
    }
    float Gain() const { return m_gain; }   // of the last picture
    ID3D11Texture2D* Picture() const { return m_out.Get(); }   // the curve's

private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    static constexpr uint32_t kSums = 4, kGroup = 8, kSumGroup = 64;   // the limiter's sums; pixels a thread group covers, each way
    struct Numbers { uint32_t w, h, pad[2]; pm::hdr::SdrCurve::Numbers n; };   // the stage's constants
    struct Seen { uint32_t w, h, pad[2]; pm::vision::Numbers n; };             // ... of the assist's
    static bool Texture(ID3D11Device* dev, uint32_t w, uint32_t h, DXGI_FORMAT f, UINT bind, ComPtr<ID3D11Texture2D>& t)
    {
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = w; d.Height = h; d.MipLevels = d.ArraySize = 1; d.Format = f; d.SampleDesc.Count = 1; d.BindFlags = bind | D3D11_BIND_SHADER_RESOURCE;
        return SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &t));
    }
    static bool View(ID3D11Device* dev, ID3D11Texture2D* t, DXGI_FORMAT f, ComPtr<ID3D11ShaderResourceView>& v)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC d = {};
        d.Format = f; d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; d.Texture2D.MipLevels = 1;
        return SUCCEEDED(dev->CreateShaderResourceView(t, &d, &v));
    }
    static bool Buffer(ID3D11Device* dev, UINT bytes, D3D11_USAGE use, UINT bind, UINT cpu, UINT misc, ComPtr<ID3D11Buffer>& b)
    {
        const D3D11_BUFFER_DESC d = { bytes, use, bind, cpu, misc, 0 };
        return SUCCEEDED(dev->CreateBuffer(&d, nullptr, &b));
    }
    ID3D11ShaderResourceView* Recoloured(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* from, const pm::vision::Wish& wish, pm::Light how)
    {
        if (!wish.On()) return from;
        const Seen s = { m_w, m_h, {}, pm::vision::NumbersOf(wish, how) };
        ctx->UpdateSubresource(m_cbSeen.Get(), 0, nullptr, &s, 0, 0);
        Pass(ctx, m_vision.Get(), m_cbSeen.Get(), from, m_seenUav.Get(), kGroup);
        return m_seenView.Get();
    }
    void Run(ID3D11DeviceContext* ctx, ID3D11ComputeShader* cs, ID3D11UnorderedAccessView* to, const pm::hdr::SdrCurve& c, uint32_t group)
    {
        const Numbers n = { m_w, m_h, {}, c.For(m_gain) };
        ctx->UpdateSubresource(m_cb.Get(), 0, nullptr, &n, 0, 0);
        Pass(ctx, cs, m_cb.Get(), m_rgbView.Get(), to, group);
    }
    void Pass(ID3D11DeviceContext* ctx, ID3D11ComputeShader* cs, ID3D11Buffer* numbers, ID3D11ShaderResourceView* from, ID3D11UnorderedAccessView* to, uint32_t group)
    {
        ctx->CSSetShader(cs, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &numbers);
        ctx->CSSetShaderResources(0, 1, &from);
        ctx->CSSetUnorderedAccessViews(0, 1, &to, nullptr);
        ctx->Dispatch((m_w + group - 1) / group, (m_h + group - 1) / group, 1);
        ID3D11UnorderedAccessView* noUav = nullptr; ID3D11ShaderResourceView* noView = nullptr;
        ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
        ctx->CSSetShaderResources(0, 1, &noView);
    }
    PcsrDraw m_draw;
    OwnState m_state;
    ComPtr<ID3D11Texture2D> m_in, m_rgb, m_out, m_seen;
    ComPtr<ID3D11ShaderResourceView> m_y, m_uv, m_rgbView, m_outView, m_seenView;
    ComPtr<ID3D11UnorderedAccessView> m_outUav, m_sumsUav, m_seenUav;
    ComPtr<ID3D11Buffer> m_sums, m_back, m_cb, m_cbSeen;
    ComPtr<ID3D11ComputeShader> m_curve, m_sum, m_vision;
    uint32_t m_srcW = 0, m_srcH = 0, m_w = 0, m_h = 0;
    bool m_ten = false;
    float m_gain = 0.0f;
};

} // namespace pmpc
