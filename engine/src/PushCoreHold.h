// PushMPC: the hold compose on generated frames (anime round 5; our own, not part of PushFPS). HoldPlan.h decides per
// pair (s-1, s) where a generated frame should show a real frame "as drawn"; this pass lays it in. One D3D11 compute
// pass per generated frame on the caller's device (recorded on a deferred context, executed on the immediate one):
//  - inside the plan's mask (cells, bilinear, feathered with a 9-tap tent) or over the whole picture (a flash, an impact
//    frame): the real frame A camera-warped to the frame's phase t (as drawn: a redrawn object pops to B's drawing at
//    B's own time), or the NEAREST real frame (A for t < 0.5, B from 0.5, also camera-warped: transients);
//  - line-art protection (kHoldLineArt): outside the held mask, the generated frame's line contrast (its high-pass
//    energy over 3 x 3 taps) is matched to the nearest real frame's, camera-warped: a softened line is restored (gain
//    1..1.6), a doubled line (much more line energy than the drawing has: an interpolator's double image) is replaced
//    by the nearest real frame there;
//  - the areas left alone (kAreas, logic/picture/areas.h), last, over everything above: the real frame A as it is, on either side of the split;
//  - the verdict split (PUSHMPC_SPLIT): the compose applies on one side of x = split only; a 2-pixel neutral divider.
// Out: a scratch texture of the frame's format (UAV), copied back over the generated frame. Pixels the pass leaves
// alone are copied unchanged (bit-exact).
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include "d3d11_built.h"   // the shaders as bytecode (generated, shaders/d3d11.cmake)
#include "../../logic/picture/areas.h"
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace pushmpc {

class HoldCompose {
public:
    enum : uint32_t { kWhole = 1, kNearest = 2, kLineArt = 4, kMask = 8, kDivider = 16, kAreas = 32 };
    struct Pass {
        uint32_t flags = 0;
        float camX = 0, camY = 0, camScale = 1.f;   // pixels at the frame's size
        float t = 0.5f;
        float tSwitch = 0.5f;                        // nearest: B from this t (P9 film time)
        float split = -1.f;                          // pixel x, < 0 = whole width
        uint32_t side = 0;                           // 0: x < split, 1: x >= split
        float gainMax = 1.6f, doubled = 0.6f;       // line art: highest gain; energy ratio below which a line is doubled
        pm::areas::List areas{};                     // kAreas
    };
    bool init(ID3D11Device* device)
    {
        dev_ = device;
        HRESULT hr = S_OK;
        if (const char* e = shaders::Create(dev_.Get(), {{&cs_, &shaders::built::CS_Hold}}, hr)) return failWith(shaders::Failed(e, hr));
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(Params); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, &cb_))) return failWith("CreateBuffer(hold)");
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev_->CreateSamplerState(&sd, &sampler_))) return failWith("CreateSamplerState(hold)");
        if (FAILED(dev_->CreateDeferredContext(0, &deferred_))) return failWith("CreateDeferredContext(hold)");
        ready_ = true;
        return true;
    }
    bool ready() const { return ready_; }
    const std::string& why() const { return why_; }
    void forgetViews() { srvs_.clear(); scratch_.Reset(); scratchUav_.Reset(); }
    // the plan's mask (w x h cells, 0 / 255); coverW / coverH: the share of the frame the cell grid covers (grid cells x
    // cell pixels / source size, ~1); feather in cells
    bool setMask(ID3D11DeviceContext* imm, const std::vector<uint8_t>& mask, uint32_t w, uint32_t h, float coverW, float coverH, float featherCells)
    {
        if (!ready_ || !w || !h || mask.size() != size_t(w) * h) return false;
        if (!maskTex_ || w != mw_ || h != mh_) {
            maskTex_.Reset(); maskSrv_.Reset();
            D3D11_TEXTURE2D_DESC d{};
            d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8_UNORM; d.SampleDesc = {1, 0};
            d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev_->CreateTexture2D(&d, nullptr, &maskTex_)) || FAILED(dev_->CreateShaderResourceView(maskTex_.Get(), nullptr, &maskSrv_))) return failWith("hold mask texture");
            mw_ = w; mh_ = h;
        }
        coverW_ = coverW > 0.f ? coverW : 1.f; coverH_ = coverH > 0.f ? coverH : 1.f;
        feather_ = std::clamp(featherCells, 0.25f, 3.0f);
        imm->UpdateSubresource(maskTex_.Get(), 0, nullptr, mask.data(), w, 0);
        return true;
    }
    // g (a generated frame) composed in place from a / b (the pair's real frames; same size and format family)
    bool compose(ID3D11DeviceContext* imm, ID3D11Texture2D* g, ID3D11Texture2D* a, ID3D11Texture2D* b, const Pass& p)
    {
        if (!ready_ || !g || !a || !b) return false;
        D3D11_TEXTURE2D_DESC d{}; g->GetDesc(&d);
        if (!scratch_ || d.Width != sw_ || d.Height != sh_ || d.Format != sf_) {
            scratch_.Reset(); scratchUav_.Reset();
            D3D11_TEXTURE2D_DESC s = d;
            s.MipLevels = 1; s.ArraySize = 1; s.SampleDesc = {1, 0}; s.Usage = D3D11_USAGE_DEFAULT; s.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
            s.CPUAccessFlags = 0; s.MiscFlags = 0;
            if (FAILED(dev_->CreateTexture2D(&s, nullptr, &scratch_)) || FAILED(dev_->CreateUnorderedAccessView(scratch_.Get(), nullptr, &scratchUav_)))
                return failWith("hold scratch texture (format " + std::to_string(int(d.Format)) + ")");
            sw_ = d.Width; sh_ = d.Height; sf_ = d.Format;
        }
        ID3D11ShaderResourceView* sg = srv(g); ID3D11ShaderResourceView* sa = srv(a); ID3D11ShaderResourceView* sb = srv(b);
        if (!sg || !sa || !sb) return false;
        if ((p.flags & kMask) && !maskSrv_) return false;
        Params c{};
        c.w = d.Width; c.h = d.Height;
        c.msx = coverW_ / float(d.Width); c.msy = coverH_ / float(d.Height);
        c.cx = p.camX; c.cy = p.camY; c.cs = p.camScale > 0.f ? p.camScale : 1.f; c.t = p.t;
        c.flags = p.flags; c.split = p.split; c.side = p.side;
        c.feather = feather_;
        c.gainMax = p.gainMax; c.doubled = p.doubled; c.tSwitch = p.tSwitch;
        c.tapX = feather_ / float(std::max(1u, mw_)); c.tapY = feather_ / float(std::max(1u, mh_));
        pm::areas::Cells on{ 0, 0, d.Width, d.Height };   // the pixels the pass covers: all, for the areas alone their bounds
        if (p.flags & kAreas) {
            c.areaFeather = pm::areas::Feather(d.Height);
            pm::areas::Cells all{ d.Width, d.Height, 0, 0 };
            for (size_t i = 0; i < p.areas.size(); ++i) if (const pm::areas::Area& q = p.areas[i]; q.Valid()) {
                const float sides[4] = { float(q.left), float(q.top), float(q.right), float(q.bottom) };
                std::memcpy(c.areas[i], sides, sizeof sides);
                const pm::areas::Cells t = pm::areas::Touched(q, d.Width, d.Height);
                all = { std::min(all.x0, t.x0), std::min(all.y0, t.y0), std::max(all.x1, t.x1), std::max(all.y1, t.y1) };
            }
            if (p.flags == kAreas) on = all;
            if (on.x0 >= on.x1) return true;   // no box
        }
        c.x0 = on.x0; c.y0 = on.y0;
        imm->UpdateSubresource(cb_.Get(), 0, nullptr, &c, 0, 0);
        ID3D11Buffer* cbs[] = { cb_.Get() };
        ID3D11SamplerState* ss[] = { sampler_.Get() };
        ID3D11ShaderResourceView* srvs[] = { sg, sa, sb, maskSrv_ ? maskSrv_.Get() : sg };
        ID3D11UnorderedAccessView* u = scratchUav_.Get();
        deferred_->CSSetConstantBuffers(0, 1, cbs);
        deferred_->CSSetSamplers(0, 1, ss);
        deferred_->CSSetShaderResources(0, 4, srvs);
        deferred_->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
        deferred_->CSSetShader(cs_.Get(), nullptr, 0);
        deferred_->Dispatch((on.x1 - on.x0 + 15) / 16, (on.y1 - on.y0 + 15) / 16, 1);
        ID3D11ShaderResourceView* none[4] = {};
        ID3D11UnorderedAccessView* noU = nullptr;
        deferred_->CSSetShaderResources(0, 4, none);
        deferred_->CSSetUnorderedAccessViews(0, 1, &noU, nullptr);
        const D3D11_BOX made{ on.x0, on.y0, 0, on.x1, on.y1, 1 };
        deferred_->CopySubresourceRegion(g, 0, on.x0, on.y0, 0, scratch_.Get(), 0, &made);
        Microsoft::WRL::ComPtr<ID3D11CommandList> list;
        if (FAILED(deferred_->FinishCommandList(FALSE, &list))) return false;
        imm->ExecuteCommandList(list.Get(), TRUE);
        return true;
    }

private:
    struct Params {   // hold.hlsl's cbuffer
        uint32_t w, h; float msx, msy; float cx, cy, cs, t; uint32_t flags; float split; uint32_t side; float feather; float gainMax, doubled, tapX, tapY;
        float tSwitch, areaFeather; uint32_t x0, y0; float areas[pm::areas::kMost][4];
    };
    static_assert(sizeof(Params) == 144);
    bool failWith(std::string w) { why_ = std::move(w); ready_ = false; return false; }
    ID3D11ShaderResourceView* srv(ID3D11Texture2D* t)
    {
        if (auto it = srvs_.find(t); it != srvs_.end()) return it->second.Get();
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> v;
        if (FAILED(dev_->CreateShaderResourceView(t, nullptr, &v))) return nullptr;
        if (srvs_.size() > 64) srvs_.clear();
        return (srvs_[t] = v).Get();
    }
    Microsoft::WRL::ComPtr<ID3D11Device> dev_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deferred_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> maskTex_, scratch_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> maskSrv_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> scratchUav_;
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> srvs_;
    uint32_t mw_ = 0, mh_ = 0, sw_ = 0, sh_ = 0;
    DXGI_FORMAT sf_ = DXGI_FORMAT_UNKNOWN;
    float coverW_ = 1.f, coverH_ = 1.f, feather_ = 2.0f;
    bool ready_ = false;
    std::string why_;
};

}  // namespace pushmpc
