// pm_pcsr_draw.h: a decoder's or pushcore's NV12 / P010 picture drawn as R'G'B' (Direct3D 11, no VLC, no core), and the context state every pass of the
// bridge runs in. Users: pushcore's upscaler in VLC's output (pm_pcsr_core.h), the stand-in HDR picture (pm_stand_pass.h), the bridge's own conversion.
#pragma once
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <string>
#include "../../../logic/picture/out_yuv.h"
#include "../../../platform/gpu/shader_kept.h"

namespace pmpc {

// a device context state of our own: the player's pipeline state stays as it was
class OwnState {
public:
    bool Make(ID3D11Device* dev, std::string& why)
    {
        Microsoft::WRL::ComPtr<ID3D11Device1> dev1;
        if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&dev1)))) { why = "no ID3D11Device1 (Direct3D 11.1)"; return false; }
        const D3D_FEATURE_LEVEL fl = dev->GetFeatureLevel();
        if (FAILED(dev1->CreateDeviceContextState(0, &fl, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), nullptr, &m_state))) { why = "CreateDeviceContextState failed"; return false; }
        return true;
    }
    struct In {   // while it lives, the context is in our state
        In(const OwnState& s, ID3D11DeviceContext* ctx) : ok(SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&m_ctx)))) { if (ok) m_ctx->SwapDeviceContextState(s.m_state.Get(), &m_prev); }
        ~In() { if (ok) m_ctx->SwapDeviceContextState(m_prev.Get(), nullptr); }
        In(const In&) = delete;
        In& operator=(const In&) = delete;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext1> m_ctx;
        Microsoft::WRL::ComPtr<ID3DDeviceContextState> m_prev;
        const bool ok;
    };
private:
    Microsoft::WRL::ComPtr<ID3DDeviceContextState> m_state;
};

// pushcore's NV12 / P010 picture (matrix and range: logic/picture/out_yuv.h) -> RGB in the source's transfer, full range or (to) as
// the player's own pictures lie in that texture, bilinear into place of the target (a render target of any format the
// scaler uses: BGRA8 / RGBA8 / RGB10A2 / RGBA16), in a device context state of its own (the player's state is kept).
class PcsrDraw {
public:
    bool Init(ID3D11Device* dev, std::string& why)
    {
        using Microsoft::WRL::ComPtr;
        if (!m_state.Make(dev, why)) return false;
        typedef HRESULT (WINAPI *Compile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
        static HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll");
        const Compile compile = dc ? reinterpret_cast<Compile>(reinterpret_cast<void*>(GetProcAddress(dc, "D3DCompile"))) : nullptr;
        if (!compile) { why = "d3dcompiler_47.dll is missing"; return false; }
        ComPtr<ID3DBlob> vs, ps, eb;
        const auto once = [&](const char* entry, const char* target, ID3DBlob** code) { return pm::ShadersKept::Get(std::string("pm_pcsr_draw ") + entry, pm::ShadersKept::Text::Fixed, code, [&](ID3DBlob** to) {
            return compile(kHlsl, sizeof(kHlsl) - 1, "pm_pcsr_draw", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, to, &eb); }); };
        if (FAILED(once("vs", "vs_4_0", &vs)) || FAILED(once("ps", "ps_4_0", &ps))) {
            why = std::string("draw shader: ") + (eb ? static_cast<const char*>(eb->GetBufferPointer()) : "compile failed"); return false;
        }
        D3D11_BUFFER_DESC cb = {};
        cb.ByteWidth = sizeof(Consts); cb.Usage = D3D11_USAGE_DEFAULT; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_vs)) ||
            FAILED(dev->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &m_ps)) ||
            FAILED(dev->CreateBuffer(&cb, nullptr, &m_cb)) || FAILED(dev->CreateSamplerState(&sd, &m_smp))) {
            why = "draw objects"; return false;
        }
        return true;
    }
    // srvY / srvUV: the picture's planes (R8 / R8G8, or R16 / R16G16 for P010); target: the scaler's window texture;
    // place: where the picture goes in it; under the player's context lock
    bool Draw(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* srvY, ID3D11ShaderResourceView* srvUV, bool tenBit, const pm::YuvColour& as,
              ID3D11Texture2D* target, unsigned x, unsigned y, unsigned w, unsigned h, std::string& why, int to = pm::YuvColour::kFull)
    {
        using Microsoft::WRL::ComPtr;
        if (!target || !w || !h) { why = "no target"; return false; }
        if (m_target.Get() != target) {
            m_rtv.Reset(); m_target = target;
            D3D11_TEXTURE2D_DESC td = {};
            target->GetDesc(&td);
            m_tw = td.Width; m_th = td.Height; m_tbits = td.Format == DXGI_FORMAT_R10G10B10A2_UNORM ? 10 : 8;
            if (!(td.BindFlags & D3D11_BIND_RENDER_TARGET)) { why = "the scaler's texture is not a render target"; m_target.Reset(); return false; }
            ComPtr<ID3D11Device> dev;
            ctx->GetDevice(&dev);
            if (FAILED(dev->CreateRenderTargetView(target, nullptr, &m_rtv))) { why = "no render target view on the scaler's texture"; m_target.Reset(); return false; }
        }
        if (x + w > m_tw || y + h > m_th) { why = "the place is outside the scaler's texture"; return false; }
        Consts c = {};
        const float kr = pm::LumaShareOf(as.matrix).r, kb = pm::LumaShareOf(as.matrix).b, kg = 1.f - kr - kb;
        c.rowR[0] = 1.f; c.rowR[1] = 0.f;                       c.rowR[2] = 2.f * (1.f - kr);
        c.rowG[0] = 1.f; c.rowG[1] = -2.f * (1.f - kb) * kb / kg; c.rowG[2] = -2.f * (1.f - kr) * kr / kg;
        c.rowB[0] = 1.f; c.rowB[1] = 2.f * (1.f - kb);           c.rowB[2] = 0.f;
        // exactly per bit depth (P010 holds the 10-bit code in the top bits of 16)
        const pm::YuvCodes codes = pm::CodesOf(as.range, tenBit ? 10 : 8);
        const float one = tenBit ? 65535.f : 255.f, step = tenBit ? 64.f : 1.f;
        c.yOff = codes.black * step / one; c.yScale = one / (codes.luma * step);
        c.cOff = codes.mid * step / one;   c.cScale = one / (codes.chroma * step);
        const pm::YuvCodes rgb = pm::CodesOf(to, m_tbits);
        c.out[0] = rgb.luma / rgb.most; c.out[1] = rgb.black / rgb.most;
        c.origin[0] = float(x); c.origin[1] = float(y); c.size[0] = float(w); c.size[1] = float(h);
        const OwnState::In own(m_state, ctx);
        if (!own.ok) { why = "no ID3D11DeviceContext1"; return false; }
        ctx->UpdateSubresource(m_cb.Get(), 0, nullptr, &c, 0, 0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(m_vs.Get(), nullptr, 0);
        ctx->PSSetShader(m_ps.Get(), nullptr, 0);
        ID3D11ShaderResourceView* srv[2] = { srvY, srvUV };
        ctx->PSSetShaderResources(0, 2, srv);
        ID3D11Buffer* cbs[1] = { m_cb.Get() };
        ctx->PSSetConstantBuffers(0, 1, cbs);
        ID3D11SamplerState* smp = m_smp.Get();
        ctx->PSSetSamplers(0, 1, &smp);
        const D3D11_VIEWPORT vp = { float(x), float(y), float(w), float(h), 0.f, 1.f };
        ctx->RSSetViewports(1, &vp);
        ID3D11RenderTargetView* rt = m_rtv.Get();
        ctx->OMSetRenderTargets(1, &rt, nullptr);
        ctx->Draw(kTriangle, 0);
        ID3D11ShaderResourceView* none[2] = {};
        ctx->PSSetShaderResources(0, 2, none);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        return true;
    }

private:
    static constexpr UINT kTriangle = 3;   // one over the whole target
    struct Consts { float rowR[4], rowG[4], rowB[4]; float origin[2], size[2]; float yOff, yScale, cOff, cScale; float out[4]; };
    static constexpr char kHlsl[] = R"(
cbuffer C : register(b0) { float4 rowR; float4 rowG; float4 rowB; float2 origin; float2 size; float yOff; float yScale; float cOff; float cScale; float4 range; };
Texture2D<float> py : register(t0);
Texture2D<float2> puv : register(t1);
SamplerState lin : register(s0);
struct V { float4 pos : SV_Position; };
V vs(uint id : SV_VertexID)
{
    V o;
    const float2 t = float2((id << 1) & 2, id & 2);
    o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 ps(V i) : SV_Target
{
    const float2 uv = (i.pos.xy - origin) / size;
    const float3 yuv = float3((py.SampleLevel(lin, uv, 0) - yOff) * yScale, (puv.SampleLevel(lin, uv, 0) - cOff) * cScale);
    return float4(saturate(float3(dot(rowR.xyz, yuv), dot(rowG.xyz, yuv), dot(rowB.xyz, yuv))) * range.x + range.y, 1.0);
}
)";
    OwnState m_state;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_smp;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_target;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_rtv;
    unsigned m_tw = 0, m_th = 0; int m_tbits = 8;
};

} // namespace pmpc
