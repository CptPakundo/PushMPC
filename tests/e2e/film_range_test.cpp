// film_range: a film in full range (black 0, white 255) through the two D3D11 passes that turn its codes into colours: the source repair's (engine/src/PushCoreRegion.h)
// and the DirectShow filter's own pictures before the core's come (filter_output.hlsl). Each has to show the same colours as the same film in limited range. WARP, no GPU
#include "../contract/logic_test.h"
#include "engine/src/PushCoreRegion.h"
#include "engine/tools/warp_adapter.h"
#include "logic/picture/out_yuv.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
constexpr uint32_t kW = 64, kH = 32, kField = 8, kFields = kW / kField;
constexpr double kColours[kFields][3] = { { 0, 0, 0 }, { 1, 1, 1 }, { 0.5, 0.5, 0.5 }, { 0.02, 0.02, 0.02 }, { 0.98, 0.98, 0.98 }, { 0.75, 0.25, 0.25 }, { 0.25, 0.7, 0.3 }, { 0.2, 0.3, 0.8 } };

struct Card {
    ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c;
    bool open() { const auto a = WarpAdapter(); const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_1; return a && SUCCEEDED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &d, nullptr, &c)); }
    ComPtr<ID3D11Texture2D> tex(DXGI_FORMAT f, UINT bind, const void* px = nullptr, UINT pitch = 0) {
        const D3D11_TEXTURE2D_DESC t{ kW, kH, 1, 1, f, { 1, 0 }, D3D11_USAGE_DEFAULT, bind }; const D3D11_SUBRESOURCE_DATA s{ px, pitch }; ComPtr<ID3D11Texture2D> r;
        if (FAILED(d->CreateTexture2D(&t, px ? &s : nullptr, &r))) { std::printf("standin FAIL (no picture of format %d on WARP)\n", int(f)); std::exit(2); } return r;
    }
    // the row in the middle of a picture's first plane, `each` bytes a sample; NV12's and P010's second plane behind it where `uv`
    template <class T> std::vector<T> row(ID3D11Texture2D* t, uint32_t n, bool uv = false) {
        D3D11_TEXTURE2D_DESC td{}; t->GetDesc(&td); td.Usage = D3D11_USAGE_STAGING; td.BindFlags = td.MiscFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> back; D3D11_MAPPED_SUBRESOURCE m{}; std::vector<T> px(n);
        if (FAILED(d->CreateTexture2D(&td, nullptr, &back))) return {};
        c->CopyResource(back.Get(), t); if (FAILED(c->Map(back.Get(), 0, D3D11_MAP_READ, 0, &m))) return {};
        std::memcpy(px.data(), static_cast<const char*>(m.pData) + size_t(uv ? kH + kH / 4 : kH / 2) * m.RowPitch, n * sizeof(T)); c->Unmap(back.Get(), 0); return px;
    }
};
// the colours above as a film's NV12 or P010 picture (samples in 16 bits: P010's codes in the high ones)
std::vector<uint8_t> Film(const pm::YuvColour& as, bool ten) {
    const pm::YuvCodes n = pm::CodesOf(as.range, ten ? 10 : 8); const pm::LumaShare s = pm::LumaShareOf(as.matrix); const pm::ChromaShare h = pm::ChromaShareOf(as.matrix);
    std::vector<uint8_t> px(size_t(kW) * kH * 3 / 2 * (ten ? 2 : 1));
    const auto put = [&](size_t i, double v) { const int code = int(std::lround(std::clamp(v, 0.0, double(n.most)))); if (ten) reinterpret_cast<uint16_t*>(px.data())[i] = uint16_t(code << 6); else px[i] = uint8_t(code); };
    for (uint32_t y = 0; y < kH; ++y) for (uint32_t x = 0; x < kW; ++x) {
        const double* c = kColours[x / kField]; const double l = s.r * c[0] + (1 - s.r - s.b) * c[1] + s.b * c[2], u = (c[2] - l) / h.bu, v = (c[0] - l) / h.rv;
        put(size_t(y) * kW + x, n.black + n.luma * l);
        if (!(y & 1)) put(size_t(kH + y / 2) * kW + x, n.mid + n.chroma * (x & 1 ? v : u));
    }
    return px;
}
}

LOGIC_MODULE(film_range) {
    Card card; if (!card.open()) { std::printf("standin FAIL (no WARP D3D11 device)\n"); std::exit(2); }
    // the source repair: the codes there and back, the whole picture taken from the "repaired" one
    for (const bool ten : { false, true }) for (const int range : { pm::YuvColour::kLimited, pm::YuvColour::kFull }) {
        const DXGI_FORMAT yuv = ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12; const std::vector<uint8_t> px = Film({ 1, range }, ten);
        const auto slot = card.tex(yuv, D3D11_BIND_SHADER_RESOURCE, px.data(), kW * (ten ? 2 : 1)), out = card.tex(yuv, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
        const auto rgb = card.tex(ten ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
        pushmpc::RegionRepair pass; const std::vector<uint8_t> all(4, 255); const float still[2] = {}; ID3D11Texture2D* const rep = rgb.Get();
        if (!pass.init(card.d.Get())) { CHECK_MSG(false, "%s", pass.why().c_str()); continue; }
        pass.range(range);
        const bool ran = pass.toRgb(card.c.Get(), slot.Get(), rgb.Get(), kW, kH) && pass.setMasks({ &all }, 2, 2, 1.0f) && pass.repair(card.c.Get(), slot.Get(), &rep, 1, out.Get(), kW, kH, still, false);
        int seen = 0, back = 0; const int most = ten ? 1023 : 255; const auto shown = card.row<uint32_t>(rgb.Get(), kW);
        for (const bool uv : { false, true }) {
            const auto a = ten ? card.row<uint16_t>(slot.Get(), kW, uv) : std::vector<uint16_t>(), b = ten ? card.row<uint16_t>(out.Get(), kW, uv) : std::vector<uint16_t>();
            const auto a8 = ten ? std::vector<uint8_t>() : card.row<uint8_t>(slot.Get(), kW, uv), b8 = ten ? std::vector<uint8_t>() : card.row<uint8_t>(out.Get(), kW, uv);
            for (uint32_t x = 0; ran && x < kW; ++x) if (x % kField > 1 && x % kField < 6) back = std::max(back, ten ? std::abs((a[x] >> 6) - (b[x] >> 6)) : std::abs(a8[x] - b8[x]));
        }
        for (uint32_t f = 0; ran && f < kFields; ++f) for (int c = 0; c < 3; ++c) seen = std::max(seen, std::abs(int(shown[f * kField + 4] >> (ten ? 10 * c : 8 * c) & uint32_t(most)) - int(std::lround(kColours[f][c] * most))));
        // limited range in 10 bits counts with the codes of 8 (16 of 255, not 64 of 1023): up to 7 off since ever, the same there and back
        CHECK_MSG(ran && seen <= (ten ? range == pm::YuvColour::kFull ? 5 : 8 : 2) && back <= 2, "source repair, %d bit, %s range: ran %d, colours off by %d, codes back off by %d of %d", ten ? 10 : 8, range == 2 ? "full" : "limited", ran, seen, back, most);
    }
    // the filter's own pictures into an HDR10 output, as the codes of its Y410
    ComPtr<ID3D11ComputeShader> cs; const auto& code = pushmpc::shaders::built::CS_P0102Y410; CHECK(SUCCEEDED(card.d->CreateComputeShader(code.code, code.size, nullptr, &cs)));
    ComPtr<ID3D11SamplerState> smp; const CD3D11_SAMPLER_DESC sd(D3D11_DEFAULT); card.d->CreateSamplerState(&sd, &smp);
    ComPtr<ID3D11Device3> d3; card.d.As(&d3);
    enum Kind { Ordinary, Pq, Hlg }; const char* const names[] = { "an ordinary film", "PQ", "HLG" };
    for (const Kind kind : { Ordinary, Pq, Hlg }) for (const bool ten : { false, true }) {
        if (kind != Ordinary && !ten) continue;
        std::array<std::vector<uint32_t>, 2> got;
        for (const int range : { pm::YuvColour::kLimited, pm::YuvColour::kFull }) {
            const pm::YuvColour as{ kind == Ordinary ? pm::YuvColour::kBt601 : pm::YuvColour::kBt2020, range }; const std::vector<uint8_t> px = Film(as, ten);
            const auto slot = card.tex(ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, D3D11_BIND_SHADER_RESOURCE, px.data(), kW * (ten ? 2 : 1)), out = card.tex(DXGI_FORMAT_R32_UINT, D3D11_BIND_UNORDERED_ACCESS);
            const pm::ChromaShare h = pm::ChromaShareOf(as.matrix); const pm::YuvCodes n = pm::CodesOf(range, ten ? 10 : 8); const float on10 = ten ? 1.0f : 4.0f;
            const float p[12] = { 0, 0, 0, 0, float(h.rv), -float(h.gu), -float(h.gv), float(h.bu), 0, 0, 0, kind == Hlg ? 1.0f : 0.0f }; const uint32_t size[4] = { kW, kH };
            const struct { uint32_t w, h; float codeScale, sdrIn, srcSdr, dvP5, dvNorm, itmOn, itm[12], film[4]; } s{ kW, kH, ten ? 65535.0f / 64.0f : 1020.0f, 0, kind == Ordinary ? 1.0f : 0.0f, 0, 1, 0, {}, { n.black * on10, n.luma * on10, n.mid * on10, n.chroma * on10 } };
            ComPtr<ID3D11Buffer> cb[3]; const std::pair<const void*, UINT> from[3] = { { p, sizeof p }, { size, sizeof size }, { &s, sizeof s } };
            for (int i = 0; i < 3; ++i) { const D3D11_BUFFER_DESC bd{ from[i].second, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER }; const D3D11_SUBRESOURCE_DATA sub{ from[i].first }; card.d->CreateBuffer(&bd, &sub, &cb[i]); }
            ID3D11Buffer* const cbs[3] = { cb[0].Get(), cb[1].Get(), cb[2].Get() }; ComPtr<ID3D11ShaderResourceView1> srv[2]; ComPtr<ID3D11UnorderedAccessView> uav; card.d->CreateUnorderedAccessView(out.Get(), nullptr, &uav);
            for (UINT plane = 0; plane < 2; ++plane) {
                D3D11_SHADER_RESOURCE_VIEW_DESC1 v{}; v.Format = plane ? (ten ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM) : ten ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
                v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = 1; v.Texture2D.PlaneSlice = plane; d3->CreateShaderResourceView1(slot.Get(), &v, &srv[plane]);
            }
            ID3D11ShaderResourceView* const srvs[2] = { srv[0].Get(), srv[1].Get() };
            card.c->CSSetShader(cs.Get(), nullptr, 0); card.c->CSSetConstantBuffers(0, 3, cbs); card.c->CSSetShaderResources(0, 2, srvs); card.c->CSSetSamplers(0, 1, smp.GetAddressOf());
            card.c->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr); card.c->Dispatch(kW / 8, kH / 8, 1);
            got[range - 1] = card.row<uint32_t>(out.Get(), kW);
        }
        int worst = 0; const int black = int(got[1][4] >> 10 & 1023), white = int(got[1][kField + 4] >> 10 & 1023), wantWhite = int(got[0][kField + 4] >> 10 & 1023);
        for (uint32_t f = 0; f < kFields; ++f) for (int c = 0; c < 30; c += 10) worst = std::max(worst, std::abs(int(got[0][f * kField + 4] >> c & 1023) - int(got[1][f * kField + 4] >> c & 1023)));
        CHECK_MSG(worst <= (ten ? 3 : 8) && black == 64 && std::abs(white - wantWhite) <= 1, "the filter's own pictures, %s, %d bit: full range is %d of 1023 off limited; black %d, white %d (limited's %d)", names[kind], ten ? 10 : 8, worst, black, white, wantWhite);
    }
}
