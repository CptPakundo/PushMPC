// player_stand.h: a player for the harness, seen from its Direct3D 11 context: its lock, and what its own threads do there between any two holds of the core's. At the end of every hold it
// binds another whole pipeline of its own, draws and dispatches with it on pictures of its own and leaves it bound; at the next hold's beginning and end that has to be what is bound still.
// So a pass that counts on what it bound in an earlier hold draws something else, and one that leaves the player's state changed is counted. And it keeps the time: how often the lock was
// taken, how long it was held in all, and which one was the longest.
#pragma once
#include "platform/core/locked_core.h"
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#pragma comment(lib, "d3dcompiler.lib")

class PlayerStand {
    template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    using Clock = std::chrono::steady_clock;
    // every slot kind that a pass of the core's, or its state block, could touch
    struct Bound {
        Ptr<ID3D11ComputeShader> cs; Ptr<ID3D11VertexShader> vs; Ptr<ID3D11PixelShader> ps; Ptr<ID3D11Buffer> csB, psB; Ptr<ID3D11SamplerState> csS; Ptr<ID3D11ShaderResourceView> csT[8], psT;
        Ptr<ID3D11UnorderedAccessView> csU[4]; Ptr<ID3D11RenderTargetView> rt; Ptr<ID3D11BlendState> blend; Ptr<ID3D11RasterizerState> raster; Ptr<ID3D11DepthStencilState> depth;
        float factor[4] = {}; UINT mask = 0, ref = 0; D3D11_PRIMITIVE_TOPOLOGY shape = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED; D3D11_VIEWPORT view{}; D3D11_RECT cut{};
        void read(ID3D11DeviceContext* c)
        {
            *this = {}; UINT one = 1;
            c->CSGetShader(&cs, nullptr, nullptr); c->VSGetShader(&vs, nullptr, nullptr); c->PSGetShader(&ps, nullptr, nullptr); c->CSGetConstantBuffers(0, 1, &csB); c->PSGetConstantBuffers(0, 1, &psB);
            c->CSGetSamplers(0, 1, &csS); for (UINT i = 0; i < 8; ++i) c->CSGetShaderResources(i, 1, &csT[i]); c->PSGetShaderResources(0, 1, &psT); for (UINT i = 0; i < 4; ++i) c->CSGetUnorderedAccessViews(i, 1, &csU[i]);
            c->OMGetRenderTargets(1, &rt, nullptr); c->OMGetBlendState(&blend, factor, &mask); c->RSGetState(&raster); c->OMGetDepthStencilState(&depth, &ref);
            c->IAGetPrimitiveTopology(&shape); c->RSGetViewports(&one, &view); one = 1; c->RSGetScissorRects(&one, &cut);
        }
        bool operator==(const Bound& o) const
        {
            for (int i = 0; i < 8; ++i) if (csT[i] != o.csT[i]) return false;
            for (int i = 0; i < 4; ++i) if (csU[i] != o.csU[i]) return false;
            return cs == o.cs && vs == o.vs && ps == o.ps && csB == o.csB && psB == o.psB && csS == o.csS && psT == o.psT && rt == o.rt && blend == o.blend && raster == o.raster && depth == o.depth
                && !std::memcmp(factor, o.factor, sizeof factor) && mask == o.mask && ref == o.ref && shape == o.shape && !std::memcmp(&view, &o.view, sizeof view) && !std::memcmp(&cut, &o.cut, sizeof cut);
        }
    };
    struct Own { Ptr<ID3D11ComputeShader> cs; Ptr<ID3D11VertexShader> vs; Ptr<ID3D11PixelShader> ps; Ptr<ID3D11Buffer> consts; Ptr<ID3D11SamplerState> sampler; Ptr<ID3D11Texture2D> read, write, target;
        Ptr<ID3D11ShaderResourceView> srv; Ptr<ID3D11UnorderedAccessView> uav; Ptr<ID3D11RenderTargetView> rtv; Ptr<ID3D11BlendState> blend; Ptr<ID3D11RasterizerState> raster; Ptr<ID3D11DepthStencilState> depth; };

public:
    bool open(ID3D11Device* d, ID3D11DeviceContext* c)
    {
        static const char code[] = "Texture2D<float4> t:register(t0); RWTexture2D<float4> u:register(u0); cbuffer C:register(b0){float4 k;};\n"
            "[numthreads(8,8,1)] void cs(uint3 i:SV_DispatchThreadID){u[i.xy]=t[i.xy]*N+k;}\n"
            "float4 vs(uint i:SV_VertexID):SV_Position{return float4(i==1?3:-1,i==2?3:-1,0,1);}\nfloat4 ps(float4 p:SV_Position):SV_Target{return t[uint2(p.xy)]*N+k;}\n";
        for (int n = 0; n < 2; ++n) {
            Own& o = own_[n]; const D3D_SHADER_MACRO m[] = { { "N", n ? "0.25" : "0.5" }, {} }; Ptr<ID3DBlob> b;
            const auto make = [&](const char* entry, const char* kind) { b.Reset(); return SUCCEEDED(D3DCompile(code, sizeof code - 1, "player", m, nullptr, entry, kind, 0, 0, &b, nullptr)); };
            if (!make("cs", "cs_5_0") || FAILED(d->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &o.cs))) return false;
            if (!make("vs", "vs_5_0") || FAILED(d->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &o.vs))) return false;
            if (!make("ps", "ps_5_0") || FAILED(d->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &o.ps))) return false;
            const float k[4] = { 0.1f * float(n), 0.2f, 0.3f, 1 }; const D3D11_SUBRESOURCE_DATA kd{ k, 0, 0 }; const D3D11_BUFFER_DESC bd{ sizeof k, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
            const D3D11_TEXTURE2D_DESC td{ kSide, kSide, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET };
            const CD3D11_SAMPLER_DESC sd(n ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_MIRROR, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, 0, 1, D3D11_COMPARISON_NEVER, nullptr, 0, 0);
            CD3D11_BLEND_DESC ld{ CD3D11_DEFAULT() }; ld.RenderTarget[0].BlendEnable = TRUE; ld.RenderTarget[0].RenderTargetWriteMask = n ? 1 : 2;
            CD3D11_RASTERIZER_DESC rd{ CD3D11_DEFAULT() }; rd.ScissorEnable = TRUE; rd.CullMode = n ? D3D11_CULL_FRONT : D3D11_CULL_BACK; CD3D11_DEPTH_STENCIL_DESC dd{ CD3D11_DEFAULT() }; dd.DepthEnable = FALSE; dd.StencilEnable = n != 0;
            if (FAILED(d->CreateBuffer(&bd, &kd, &o.consts)) || FAILED(d->CreateSamplerState(&sd, &o.sampler)) || FAILED(d->CreateBlendState(&ld, &o.blend)) || FAILED(d->CreateRasterizerState(&rd, &o.raster))
                || FAILED(d->CreateDepthStencilState(&dd, &o.depth)) || FAILED(d->CreateTexture2D(&td, nullptr, &o.read)) || FAILED(d->CreateTexture2D(&td, nullptr, &o.write)) || FAILED(d->CreateTexture2D(&td, nullptr, &o.target))
                || FAILED(d->CreateShaderResourceView(o.read.Get(), nullptr, &o.srv)) || FAILED(d->CreateUnorderedAccessView(o.write.Get(), nullptr, &o.uav)) || FAILED(d->CreateRenderTargetView(o.target.Get(), nullptr, &o.rtv))) return false;
        }
        c_ = c; draws(); lock_.Set([](void* p) { static_cast<PlayerStand*>(p)->taken(); }, [](void* p) { static_cast<PlayerStand*>(p)->given(); }, this);
        return true;
    }
    // the core's config and table get the lock as a host gives it: to the core, or, where that does not take it, round each of its calls
    void into(PushCoreConfig& cfg, PushCoreApi& api)
    {
        lock_.Into(cfg);
        api = PushCoreApi(*pm::LockedCore::Round(api, lock_));
    }
    void pictures() { const std::lock_guard<std::mutex> lk(his_); holds_ = longest_ = 0; sumMs_ = longestMs_ = 0; }   // the film begins: the open's holds do not count
    bool right() const { return !changed_; }
    std::string line(uint64_t pictures) const
    {
        const double n = double(std::max<uint64_t>(1, pictures));
        return std::format("PLAYER: {} holds of its lock over {} pictures: {:.2f} a picture, {:.3f} ms a picture, the longest {:.3f} ms (number {}); its state was not as it left it {} times", holds_, pictures, double(holds_) / n, sumMs_ / n, longestMs_, longest_, changed_);
    }

private:
    static constexpr UINT kSide = 32;
    void taken() { his_.lock(); look(); from_ = Clock::now(); }
    void given()
    {
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - from_).count();
        ++holds_; sumMs_ += ms; if (ms > longestMs_) longestMs_ = ms, longest_ = holds_;
        look(); draws(); his_.unlock();
    }
    void look() { Bound now; now.read(c_); if (!(now == mine_)) { ++changed_; draws(); } }
    void draws()   // the other pipeline, whole, used, and left bound
    {
        const Own& o = own_[++turn_ & 1]; ID3D11DeviceContext* const c = c_; const bool n = turn_ & 1;
        c->ClearState();
        c->CSSetShader(o.cs.Get(), nullptr, 0); c->CSSetConstantBuffers(0, 1, o.consts.GetAddressOf()); c->CSSetSamplers(0, 1, o.sampler.GetAddressOf());
        for (UINT i = 0; i < 8; ++i) c->CSSetShaderResources(i, 1, o.srv.GetAddressOf());
        c->CSSetUnorderedAccessViews(n ? 1 : 0, 1, o.uav.GetAddressOf(), nullptr); c->Dispatch(kSide / 8, kSide / 8, 1);
        const float factor[4] = { 0.5f, n ? 1.0f : 0.0f, 0.5f, 1 }; const D3D11_VIEWPORT v{ 0, 0, n ? 16.0f : 32.0f, 32, 0, 1 }; const D3D11_RECT cut{ 1, 1, n ? 9 : 17, 17 };
        c->VSSetShader(o.vs.Get(), nullptr, 0); c->PSSetShader(o.ps.Get(), nullptr, 0); c->PSSetConstantBuffers(0, 1, o.consts.GetAddressOf()); c->PSSetShaderResources(0, 1, o.srv.GetAddressOf());
        c->OMSetRenderTargets(1, o.rtv.GetAddressOf(), nullptr); c->OMSetBlendState(o.blend.Get(), factor, n ? 0xffffffff : 0x7fffffff); c->OMSetDepthStencilState(o.depth.Get(), n ? 3 : 5);
        c->RSSetState(o.raster.Get()); c->RSSetViewports(1, &v); c->RSSetScissorRects(1, &cut); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); c->Draw(3, 0);
        mine_.read(c);
    }
    ID3D11DeviceContext* c_ = nullptr; Own own_[2]; Bound mine_; unsigned turn_ = 0;
    pm::PlayerLock lock_; std::mutex his_; Clock::time_point from_{};
    uint64_t holds_ = 0, longest_ = 0, changed_ = 0; double sumMs_ = 0, longestMs_ = 0;
};
