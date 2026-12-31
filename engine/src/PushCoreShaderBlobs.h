#pragma once
// PushMPC's D3D11 shaders from bytecode that was compiled with the program (shaders/d3d11.cmake lists them, the generated
// d3d11_built.h holds them): nothing compiles on the user's PC. A pass that a device refuses a shader is off and says why (Failed).
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <format>
#include <string>
#include <variant>
#include <vector>

namespace pushmpc::shaders {

// one shader compiled with the program, and where a pass wants it
struct Built { const char* name; const void* code; size_t size; };
template <class T> using Out = Microsoft::WRL::ComPtr<T>*;
struct Want { std::variant<Out<ID3D11ComputeShader>, Out<ID3D11VertexShader>, Out<ID3D11PixelShader>> out; const Built* from; };

inline HRESULT Make(ID3D11Device* d, const Built& b, ID3D11ComputeShader** o) { return d->CreateComputeShader(b.code, b.size, nullptr, o); }
inline HRESULT Make(ID3D11Device* d, const Built& b, ID3D11VertexShader** o) { return d->CreateVertexShader(b.code, b.size, nullptr, o); }
inline HRESULT Make(ID3D11Device* d, const Built& b, ID3D11PixelShader** o) { return d->CreatePixelShader(b.code, b.size, nullptr, o); }
// the list's shaders; nullptr, or the name of the one that failed (hr says why)
inline const char* Create(ID3D11Device* dev, const std::vector<Want>& list, HRESULT& hr)
{
    for (const Want& w : list) if (FAILED(hr = std::visit([&](auto* p) { return Make(dev, *w.from, p->ReleaseAndGetAddressOf()); }, w.out))) return w.from->name;
    return nullptr;
}

// the reason a pass is off, for the log and the graph's description
inline std::string Failed(const char* what, HRESULT hr) { return std::format("{} failed 0x{:08x}", what, uint32_t(hr)); }

}  // namespace pushmpc::shaders
