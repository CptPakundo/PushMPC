// SPDX-License-Identifier: GPL-3.0-or-later
// output_film.h: what the output's test programs share: the device they draw on, and a film of eight coloured fields. pm_hdr_test (one film), pm_next_test (one film after another)
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "output_stand.h"
#include "../../../../logic/picture/out_yuv.h"

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static d3d11_device_t d;
static d3d11_handle_t h3;
static const UINT W = 256, H = 64;

// the device a program draws on, set up as the output does it. card, the last argument: on the graphics card, not on WARP
static bool Device(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // a crash hides no line
    const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    const HRESULT hr = D3D11CreateDevice(nullptr, argc > 1 && !std::strcmp(argv[argc - 1], "card") ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, want, 2, D3D11_SDK_VERSION, &d.d3ddevice, &d.feature_level, &d.d3dcontext);
    if (FAILED(hr)) { std::printf("no WARP device (0x%08lX)\n", hr); return false; }
    d.context_mutex = INVALID_HANDLE_VALUE;
    h3.OurD3DCompile = reinterpret_cast<pD3DCompile>(reinterpret_cast<void *>(GetProcAddress(LoadLibraryW(L"d3dcompiler_47.dll"), "D3DCompile")));
    D3D11_SAMPLER_DESC s = {};   // as the output sets them up
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; s.ComparisonFunc = D3D11_COMPARISON_ALWAYS; s.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11SamplerState *samplers[2] = {};
    s.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT; d.d3ddevice->CreateSamplerState(&s, &samplers[0]);
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; d.d3ddevice->CreateSamplerState(&s, &samplers[1]);
    d.d3dcontext->PSSetSamplers(0, 2, samplers);
    stand::Bridge();
    return true;
}

using Microsoft::WRL::ComPtr;
// a texture of a program's own picture (W x H), and the view a shader reads it by
static ComPtr<ID3D11Texture2D> Tex(DXGI_FORMAT f, UINT bind, const void *data, UINT pitch)
{
    D3D11_TEXTURE2D_DESC t = {};
    t.Width = W; t.Height = H; t.MipLevels = t.ArraySize = 1; t.Format = f; t.SampleDesc.Count = 1; t.BindFlags = bind;
    D3D11_SUBRESOURCE_DATA init = { data, pitch, 0 };
    ComPtr<ID3D11Texture2D> x;
    CHECK(SUCCEEDED(d.d3ddevice->CreateTexture2D(&t, data ? &init : nullptr, &x)), "a texture (format %d)", int(f));
    return x;
}
static ComPtr<ID3D11ShaderResourceView> View(ID3D11Texture2D *t, DXGI_FORMAT f)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC v = {};
    v.Format = f; v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = 1;
    ComPtr<ID3D11ShaderResourceView> x;
    CHECK(SUCCEEDED(d.d3ddevice->CreateShaderResourceView(t, &v, &x)), "a view (format %d)", int(f));
    return x;
}

static constexpr UINT kFields = 8;
static constexpr double kColours[kFields][3] = { { 0, 0, 0 }, { 0.04, 0.04, 0.04 }, { 0.3, 0.3, 0.3 }, { 0.9, 0.9, 0.9 }, { 0.8, 0.1, 0.1 }, { 0.1, 0.7, 0.2 }, { 0.15, 0.2, 0.9 }, { 0.85, 0.6, 0.45 } };   // black, near it, greys, red, green, blue, skin
struct Fields { stand::Yuv codes; double rgb[kFields][3]; };   // the film's picture, and the R'G'B' its rounded codes stand for
static Fields Coloured(const stand::Source& s)
{
    const pm::LumaShare k = pm::LumaShareOf(s.space == COLOR_SPACE_BT601 ? pm::YuvColour::kBt601 : s.space == COLOR_SPACE_BT2020 ? pm::YuvColour::kBt2020 : pm::YuvColour::kBt709);
    const pm::YuvCodes n = pm::CodesOf(s.full ? pm::YuvColour::kFull : pm::YuvColour::kLimited, s.ten ? 10 : 8);
    Fields f; uint16_t code[kFields][3];
    for (UINT i = 0; i < kFields; ++i) {
        const double *c = kColours[i], y = k.r * c[0] + (1.0 - k.r - k.b) * c[1] + k.b * c[2];
        const double Y = std::round(n.black + n.luma * y), U = std::round(n.mid + n.chroma * (c[2] - y) / (2 * (1.0 - k.b))), V = std::round(n.mid + n.chroma * (c[0] - y) / (2 * (1.0 - k.r)));
        code[i][0] = uint16_t(Y); code[i][1] = uint16_t(U); code[i][2] = uint16_t(V);
        const double yy = (Y - n.black) / n.luma, R = yy + 2 * (1.0 - k.r) * (V - n.mid) / n.chroma, B = yy + 2 * (1.0 - k.b) * (U - n.mid) / n.chroma, back[3] = { R, (yy - k.r * R - k.b * B) / (1.0 - k.r - k.b), B };
        for (int j = 0; j < 3; ++j) f.rgb[i][j] = std::clamp(back[j], 0.0, 1.0);
    }
    f.codes = { std::vector<uint16_t>(size_t(s.w) * s.h), std::vector<uint16_t>(size_t(s.w) * s.h / 4), std::vector<uint16_t>(size_t(s.w) * s.h / 4) };
    for (UINT y = 0; y < s.h; ++y) for (UINT x = 0; x < s.w; ++x) {
        const uint16_t* c = code[x * kFields / s.w];
        f.codes.y[size_t(y) * s.w + x] = c[0]; f.codes.u[size_t(y / 2) * (s.w / 2) + x / 2] = c[1]; f.codes.v[size_t(y / 2) * (s.w / 2) + x / 2] = c[2];
    }
    return f;
}
