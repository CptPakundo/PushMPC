// platform/gpu/driver_scaler.h - whether the graphics driver's own upscaler (RTX Video Super Resolution, Intel's VSR ...) really draws behind the Direct3D 11 video
// processor. No call tells: the driver takes the wish, and calls itself able, and scales plainly all the same where the user has it switched off in the maker's app, on
// an older driver or another card. So a detailed test picture (fine lines, edges, noise) goes through two processors, one with the wish and one without: the same picture
// twice, and the driver only scales. Asked at a start, never for a film's picture; what it learned holds until the user or a driver changes it.
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "../../logic/number.h"   // Printed

namespace pm {

struct DriverScaling {
    ID3D11Device* device; ID3D11DeviceContext* context; ID3D11VideoProcessorEnumerator* sizes;   // the caller has the context to itself
    DXGI_FORMAT in, out;                                                                       // any the driver scales; NV12, P010, or R'G'B' of 8 or 10 bit
    uint32_t w, h, outW, outH;                                                                 // sizes at which the driver would draw
};

// how a picture lies in memory: the bytes from one pixel to the next, and whether half as many rows of chroma follow
struct PixelLayout { uint32_t bytes; bool planes; };
inline PixelLayout LayoutOf(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_NV12: return { 1, true };
    case DXGI_FORMAT_P010: case DXGI_FORMAT_P016: return { 2, true };
    case DXGI_FORMAT_YUY2: case DXGI_FORMAT_B5G6R5_UNORM: return { 2, false };
    case DXGI_FORMAT_R16G16B16A16_UNORM: return { 8, false };
    default: return { 4, false };   // R'G'B' of 8 or 10 bit, AYUV
    }
}
// a picture's detail as one number of 8 bits: the luma, or green, which has most of it
inline double DetailAt(DXGI_FORMAT f, const uint8_t* row, uint32_t x)
{
    constexpr int kGreen10 = 10, kMost10 = 1023, kBytes = 4; constexpr double kSteps = 256, kMost = 255;
    switch (f) {
    case DXGI_FORMAT_NV12: return row[x];
    case DXGI_FORMAT_P010: { uint16_t v; std::memcpy(&v, row + 2 * size_t(x), 2); return v / kSteps; }
    case DXGI_FORMAT_R10G10B10A2_UNORM: { uint32_t v; std::memcpy(&v, row + kBytes * size_t(x), sizeof(v)); return (v >> kGreen10 & kMost10) * kMost / kMost10; }
    default: return row[kBytes * size_t(x) + 1];   // B8G8R8A8, R8G8B8A8
    }
}

// make(processor, wish): a video processor set up as the caller's own, with the driver's upscaler asked for or not
template <class Make> bool DriverScalerDraws(const DriverScaling& s, Make make, std::string& note)
{
    using Microsoft::WRL::ComPtr;
    constexpr uint32_t kStripeW = 3, kStripeH = 5, kLineX = 97, kLineY = 61, kLine = 2, kNoise = 24, kChroma = 8;   // the test picture
    constexpr uint8_t kLight = 180, kDark = 60, kWhite = 235, kBlack = 16, kGrey = 128, kTint = 20;
    constexpr double kDraws = 1.0;   // mean difference, steps of 255: plain scaling gives the same bytes twice
    const auto refused = [&](const char* what, HRESULT hr) { note = Printed("%s 0x%08X", what, unsigned(hr)); return false; };
    const PixelLayout lies = LayoutOf(s.in);
    const uint32_t h = (s.h + 1) & ~1u, bytes = lies.bytes, pitch = s.w * bytes;
    std::vector<uint8_t> pic(size_t(pitch) * (lies.planes ? h + h / 2 : h));
    uint32_t seed = 0x9E3779B9u;
    static constexpr int kXor[] = { 13, 17, 5 };   // Marsaglia's xorshift; static, or GCC wants the lambda to take it along
    const auto random = [&seed] { seed ^= seed << kXor[0]; seed ^= seed >> kXor[1]; seed ^= seed << kXor[2]; return seed; };
    // P010: the code's upper byte; one plane: every byte of the pixel, a grey one
    const auto put = [&](size_t at, uint32_t v) { for (uint32_t i = lies.planes ? bytes - 1 : 0; i < bytes; ++i) pic[at * bytes + i] = uint8_t(v); };
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < s.w; ++x) {
        const uint32_t v = x % kLineX < kLine || y % kLineY < kLine ? kWhite : (x / kStripeW + y / kStripeH) & 1 ? kLight : kDark;
        put(size_t(y) * s.w + x, std::clamp<uint32_t>(v + random() % kNoise - kNoise / 2, kBlack, kWhite));
    }
    if (lies.planes) for (uint32_t y = 0; y < h / 2; ++y) for (uint32_t x = 0; x < s.w; ++x) put(size_t(h + y) * s.w + x, kGrey + ((x / kChroma + y / kChroma) & 1) * kTint);
    ComPtr<ID3D11VideoDevice> video; ComPtr<ID3D11VideoContext> blt;
    HRESULT hr = s.device->QueryInterface(IID_PPV_ARGS(&video));
    if (FAILED(hr) || FAILED(hr = s.context->QueryInterface(IID_PPV_ARGS(&blt)))) return refused("no video processor", hr);
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = s.w; d.Height = h; d.MipLevels = d.ArraySize = 1; d.Format = s.in; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_DECODER;
    const D3D11_SUBRESOURCE_DATA init = { pic.data(), pitch, 0 };
    ComPtr<ID3D11Texture2D> in;
    // a video processor's input is bound to a decoder or a render target; a shader's alone is refused by strict drivers
    if (FAILED(hr = s.device->CreateTexture2D(&d, &init, &in))) { d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE; hr = s.device->CreateTexture2D(&d, &init, &in); }
    if (FAILED(hr)) return refused("test picture", hr);
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv = {}; iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> from;
    if (FAILED(hr = video->CreateVideoProcessorInputView(in.Get(), s.sizes, &iv, &from))) return refused("test picture's view", hr);
    std::vector<double> seen[2];
    for (const bool wish : { true, false }) {
        ComPtr<ID3D11VideoProcessor> by;
        if (FAILED(hr = make(by, wish))) return refused(wish ? "the driver refused its upscaler" : "video processor", hr);
        D3D11_TEXTURE2D_DESC o = d; o.Width = s.outW; o.Height = s.outH; o.Format = s.out; o.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> out, read; D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov = {}; ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11VideoProcessorOutputView> to;
        if (FAILED(hr = s.device->CreateTexture2D(&o, nullptr, &out)) || FAILED(hr = video->CreateVideoProcessorOutputView(out.Get(), s.sizes, &ov, &to))) return refused("test output", hr);
        o.Usage = D3D11_USAGE_STAGING; o.BindFlags = 0; o.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(hr = s.device->CreateTexture2D(&o, nullptr, &read))) return refused("test readback", hr);
        D3D11_VIDEO_PROCESSOR_STREAM st = {}; st.Enable = TRUE; st.pInputSurface = from.Get();
        for (int i = 0; i < 2; ++i) if (FAILED(hr = blt->VideoProcessorBlt(by.Get(), to.Get(), 0, 1, &st))) return refused("VideoProcessorBlt", hr);   // twice: a driver may begin with the second
        s.context->CopyResource(read.Get(), out.Get());
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(hr = s.context->Map(read.Get(), 0, D3D11_MAP_READ, 0, &m))) return refused("Map", hr);
        for (uint32_t y = 0; y < s.outH; y += 2) for (uint32_t x = 0; x < s.outW; x += 2) seen[wish].push_back(DetailAt(s.out, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, x));
        s.context->Unmap(read.Get(), 0);
    }
    double sum = 0;
    for (size_t i = 0; i < seen[0].size(); ++i) sum += std::fabs(seen[0][i] - seen[1][i]);
    const double mean = seen[0].empty() ? 0 : sum / double(seen[0].size());
    note = Printed("a test picture with and without it differs by %.2f of 255", mean);
    return mean > kDraws;
}

}  // namespace pm
