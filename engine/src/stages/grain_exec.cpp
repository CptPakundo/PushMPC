// grain_exec.cpp: a grain plan on Direct3D 11 (grain_exec.h)
#include "engine/src/stages/grain_exec.h"
#include "engine/src/PushCoreShaderBlobs.h"
#include "d3d11_built.h"

namespace pushmpc::core {

namespace gr = pm::grain;

const char* GrainExec::shaders(ID3D11Device* d, HRESULT& hr)
{
    static constexpr const pushmpc::shaders::Built* kBuilt[] = {
#define PM_GRAIN_SHADER(name, file, entry, define) &pushmpc::shaders::built::name,
#include "logic/picture/grain_shaders.inc"
#undef PM_GRAIN_SHADER
    };
    std::vector<pushmpc::shaders::Want> all; for (size_t k = 0; k < cs_.size(); ++k) all.push_back({&cs_[k], kBuilt[k]});
    return pushmpc::shaders::Create(d, all, hr);
}

const char* GrainExec::make(ID3D11Device* d, gr::Plan plan, HRESULT& hr)
{
    plan_ = std::move(plan); own_.clear(); consts_.clear();
    for (const gr::Resource& r : plan_.res) {
        Held& o = own_.emplace_back(); if (r.form == gr::Form::Luma) continue;   // the caller's
        const bool fixed = r.life == gr::Life::Fixed, data = r.form == gr::Form::Data; const UINT bind = D3D11_BIND_SHADER_RESOURCE | (fixed ? 0 : D3D11_BIND_UNORDERED_ACCESS);
        const UINT texel = r.form == gr::Form::R32F ? sizeof(float) : r.form == gr::Form::RG32F ? sizeof(float[2]) : sizeof(float[4]);
        std::vector<float> first = r.init; if (first.empty() && r.life != gr::Life::Centre) first.resize(size_t(r.w) * r.h * (data ? 1 : texel) / sizeof(float));
        const D3D11_SUBRESOURCE_DATA from{first.data(), r.w * texel, 0};
        if (data) {
            const D3D11_BUFFER_DESC b{r.w * r.h, D3D11_USAGE_DEFAULT, bind, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, r.h}; Ptr<ID3D11Buffer> x;
            if (FAILED(hr = d->CreateBuffer(&b, first.empty() ? nullptr : &from, &x))) return "buffer"; o.r = x;
        } else {
            const DXGI_FORMAT f = r.form == gr::Form::R32F ? DXGI_FORMAT_R32_FLOAT : r.form == gr::Form::RG32F ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
            const D3D11_TEXTURE2D_DESC t{r.w, r.h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, bind}; Ptr<ID3D11Texture2D> x;
            if (FAILED(hr = d->CreateTexture2D(&t, first.empty() ? nullptr : &from, &x))) return "picture"; o.r = x;
        }
        if (FAILED(hr = d->CreateShaderResourceView(o.r.Get(), nullptr, &o.s)) || (!fixed && FAILED(hr = d->CreateUnorderedAccessView(o.r.Get(), nullptr, &o.u)))) return "view";
    }
    for (const auto& c : plan_.consts) {   // the first is written anew for each centre
        const D3D11_BUFFER_DESC b{UINT(c.size()), consts_.empty() ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER}; const D3D11_SUBRESOURCE_DATA from{c.data(), 0, 0};
        if (FAILED(hr = d->CreateBuffer(&b, &from, &consts_.emplace_back()))) return "constants";
    }
    return nullptr;
}

void GrainExec::clear(ID3D11DeviceContext* c, uint16_t data, uint32_t words) const
{
    const std::vector<uint32_t> zero(words); const D3D11_BOX box{0, 0, 0, UINT(words * sizeof(uint32_t)), 1, 1};
    c->UpdateSubresource(own_[data].r.Get(), 0, &box, zero.data(), 0, 0);
}

void GrainExec::run(ID3D11DeviceContext* c, const std::array<const Held*, gr::kOwn>& luma, const gr::MergeConsts& merge, Work work, const std::function<void(const gr::Step&)>& after) const
{
    auto at = [&](uint16_t id) -> const Held& { return id < gr::kOwn ? *luma[id] : own_[id]; };
    ID3D11ShaderResourceView* const unread[kTextures] = {}; ID3D11UnorderedAccessView* const unwritten[kOutputs] = {};
    c->UpdateSubresource(consts_[0].Get(), 0, nullptr, &merge, 0, 0);
    for (const gr::Step& s : gr::StepsOf(plan_, work)) {
        if (s.what == gr::Do::Copy) c->CopySubresourceRegion(at(s.uses[1].id).r.Get(), 0, 0, 0, 0, at(s.uses[0].id).r.Get(), 0, nullptr);
        else if (s.what == gr::Do::Clear) clear(c, s.uses[0].id, s.groups[0]);
        else {
            ID3D11ShaderResourceView* in[kTextures] = {}; ID3D11UnorderedAccessView* out[kOutputs] = {};
            for (const gr::Use& u : s.uses) if (u.how == gr::How::Texture) in[u.slot] = at(u.id).s.Get(); else out[u.slot] = at(u.id).u.Get();
            c->CSSetUnorderedAccessViews(0, kOutputs, unwritten, nullptr);   // first: what the step before wrote may be read now
            c->CSSetShaderResources(0, kTextures, in); c->CSSetUnorderedAccessViews(0, kOutputs, out, nullptr);
            c->CSSetShader(cs_[size_t(s.shader)].Get(), nullptr, 0); c->CSSetConstantBuffers(0, 1, consts_[s.consts].GetAddressOf());
            c->Dispatch(s.groups[0], s.groups[1], s.groups[2]);
        }
        if (s.split) c->Flush();
        if (after) after(s);
    }
    c->CSSetShaderResources(0, kTextures, unread); c->CSSetUnorderedAccessViews(0, kOutputs, unwritten, nullptr);
}

}  // namespace pushmpc::core
