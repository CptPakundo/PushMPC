// grain_exec.h: runs a grain plan (logic/picture/grain_plan.h) on Direct3D 11. It makes the plan's shaders, pictures, buffers and constants and does its steps;
// what they are for is the plan's. The caller owns the four luma pictures and the state of the context.
#pragma once
#include "logic/picture/grain_plan.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <functional>
#include <vector>

namespace pushmpc::core {

class GrainExec {
public:
    template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    struct Held { Ptr<ID3D11Resource> r; Ptr<ID3D11ShaderResourceView> s; Ptr<ID3D11UnorderedAccessView> u; };
    static constexpr UINT kTextures = 8, kOutputs = 7;   // the registers a step may use: t0.., u0.. (and b0)
    // nullptr, or what the device refused (hr says why)
    const char* shaders(ID3D11Device* d, HRESULT& hr);
    const char* make(ID3D11Device* d, pm::grain::Plan plan, HRESULT& hr);
    // one centre: luma = the caller's pictures in the plan's order (kBefore, kCentre, kAfter, kShown); which of the plan's steps (grain_plan.h StepsOf);
    // after: called behind each step, for who looks at what it left
    using Work = pm::grain::Work;
    void run(ID3D11DeviceContext* c, const std::array<const Held*, pm::grain::kOwn>& luma, const pm::grain::MergeConsts& merge, Work work, const std::function<void(const pm::grain::Step&)>& after = {}) const;
    ID3D11Resource* at(uint16_t id) const { return own_[id].r.Get(); }
    const pm::grain::Plan& plan() const { return plan_; }

private:
    void clear(ID3D11DeviceContext* c, uint16_t data, uint32_t words) const;
    pm::grain::Plan plan_;
    std::array<Ptr<ID3D11ComputeShader>, size_t(pm::grain::Shader::Count)> cs_;
    std::vector<Held> own_; std::vector<Ptr<ID3D11Buffer>> consts_;
};

}  // namespace pushmpc::core
