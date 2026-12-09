#pragma once
// The core's D3D11 shader bytecode, compiled once per process (SWAP-A0): D3DCompile at O3 took seconds per graph open under
// load (ST-HANG: "hold compose on" -> source repair 2.26 s / 6.93 s), and a seamless swap opens its graph while another plays.
// Keyed by everything that decides the bytecode (source, entry, target, flags); a failure is not stored.
// A pass whose shaders are built into the core (Built, shaders/d3d11.cmake) compiles nothing on the user's PC: Create() below.
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace pushmpc::shaders {

// the bytecode of one entry point (stable for the process), or nullptr with the compiler's message in *err
inline const std::vector<uint8_t>* Compile(const char* src, const char* name, const char* entry,
                                           const char* target, UINT flags, std::string* err = nullptr)
{
    static std::mutex m;
    static std::map<std::string, std::vector<uint8_t>> blobs;
    std::string key = std::string(src) + '\0' + entry + '\0' + target + '\0' + std::to_string(flags);
    {
        std::lock_guard<std::mutex> lk(m);
        if (auto it = blobs.find(key); it != blobs.end()) return &it->second;
    }
    Microsoft::WRL::ComPtr<ID3DBlob> b, e;
    if (FAILED(D3DCompile(src, std::strlen(src), name, nullptr, nullptr, entry, target, flags, 0, &b, &e))) {
        if (err) *err = e ? static_cast<const char*>(e->GetBufferPointer()) : "?";
        return nullptr;
    }
    const auto* p = static_cast<const uint8_t*>(b->GetBufferPointer());
    std::lock_guard<std::mutex> lk(m);
    return &blobs.emplace(std::move(key), std::vector<uint8_t>(p, p + b->GetBufferSize())).first->second;
}

// the bytecode of a core compute pass (cs_5_0 at O3, the one profile every core pass uses)
inline const std::vector<uint8_t>* Cs(const char* src, const char* name, const char* entry, std::string* err = nullptr)
{
    return Compile(src, name, entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, err);
}

// every core pass's compute shader from the store; E_FAIL (compiler message in *err) or CreateComputeShader's result
inline HRESULT ComputeShader(ID3D11Device* dev, const char* src, const char* name, const char* entry, Microsoft::WRL::ComPtr<ID3D11ComputeShader>& out,
                             std::string* err = nullptr)
{
    const auto* b = Cs(src, name, entry, err);
    if (!b) return E_FAIL;
    const HRESULT hr = dev->CreateComputeShader(b->data(), b->size(), nullptr, &out);
    if (FAILED(hr) && err) *err = "CreateComputeShader";
    return hr;
}

// a core pass's fixed shaders, declared once in the pass's header: its init creates them in this order and the prewarm
// (pushcore_prewarm) compiles the same list, so no entry name is written twice
template <size_t N> struct Pass { const char* src; const char* name; const char* entries[N]; };

// the pass's shaders into out... in entries order; false = *err names the entry and the reason
template <size_t N, class... C> bool ComputeShaders(ID3D11Device* dev, const Pass<N>& p, std::string* err, C&... out)
{
    static_assert(sizeof...(C) == N, "one shader per entry");
    size_t i = 0;
    auto one = [&](Microsoft::WRL::ComPtr<ID3D11ComputeShader>& o) {
        const char* e = p.entries[i++];
        if (SUCCEEDED(ComputeShader(dev, p.src, p.name, e, o, err))) return true;
        if (err) *err = std::string(e) + ": " + *err;
        return false;
    };
    return (... && one(out));
}

// the passes' bytecode into the store (no device needed); a failure is left for the pass's init to report
template <size_t... N> void Warm(const Pass<N>&... p) { (..., [&] { for (const char* e : p.entries) Cs(p.src, p.name, e); }()); }

// one shader compiled with the core (the generated d3d11_shaders.h holds them), and where a pass wants it
struct Built { const char* name; const void* code; size_t size; };
struct Want { Microsoft::WRL::ComPtr<ID3D11ComputeShader>* out; const Built* from; };

// the list's shaders from their built-in bytecode (no compiler); nullptr, or the name of the one that failed (hr says why)
inline const char* Create(ID3D11Device* dev, const std::vector<Want>& list, HRESULT& hr)
{
    for (const Want& w : list) if (FAILED(hr = dev->CreateComputeShader(w.from->code, w.from->size, nullptr, w.out->ReleaseAndGetAddressOf()))) return w.from->name;
    return nullptr;
}

}  // namespace pushmpc::shaders
