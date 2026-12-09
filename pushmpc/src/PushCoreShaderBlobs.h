#pragma once
// PushMPC's D3D11 compute shaders from bytecode that was compiled with the program (shaders/d3d11.cmake lists them, the generated
// d3d11_built.h holds them): nothing compiles on the user's PC. A pass that a device refuses a shader is off and says why (Failed).
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

namespace pushmpc::shaders {

// one shader compiled with the program, and where a pass wants it
struct Built { const char* name; const void* code; size_t size; };
struct Want { Microsoft::WRL::ComPtr<ID3D11ComputeShader>* out; const Built* from; };

// the list's shaders; nullptr, or the name of the one that failed (hr says why)
inline const char* Create(ID3D11Device* dev, const std::vector<Want>& list, HRESULT& hr)
{
    for (const Want& w : list) if (FAILED(hr = dev->CreateComputeShader(w.from->code, w.from->size, nullptr, w.out->ReleaseAndGetAddressOf()))) return w.from->name;
    return nullptr;
}

// the reason a pass is off, for the log and the graph's description
inline std::string Failed(const char* what, HRESULT hr) { return std::format("{} failed 0x{:08x}", what, uint32_t(hr)); }

}  // namespace pushmpc::shaders
