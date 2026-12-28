// warp_adapter.h: the tools' one pick of Windows' software adapter (WARP): the adapter and its LUID, with the engine's
// PUSHMPC_TEST_WARP=1 set so the D3D12 side may take it by LUID (pushcore_gpu_harness --adapter warp, egress_contract_test)
#pragma once
#include <windows.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstdint>

inline Microsoft::WRL::ComPtr<IDXGIAdapter1> WarpAdapter(uint64_t* luid = nullptr) {
    SetEnvironmentVariableW(L"PUSHMPC_TEST_WARP", L"1");
    Microsoft::WRL::ComPtr<IDXGIFactory4> f; Microsoft::WRL::ComPtr<IDXGIAdapter1> a; DXGI_ADAPTER_DESC1 d{};
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) || FAILED(f->EnumWarpAdapter(IID_PPV_ARGS(&a))) || FAILED(a->GetDesc1(&d))) return nullptr;
    if (luid) *luid = (uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart;
    return a;
}
