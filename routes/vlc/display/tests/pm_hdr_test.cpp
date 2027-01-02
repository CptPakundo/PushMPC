// SPDX-License-Identifier: GPL-3.0-or-later
// pm_hdr_test: the Direct3D 11 output fork's own pixel shader with PushMPC's SDR to HDR curve, on WARP, without VLC: VLC's shader builder and its quad draw a
// picture, the core's stage (engine/shaders/sdr_curve.hlsl) does the same picture, and the two HDR10 pictures agree to 1 step of 1023. Full range RGB (as
// after the upscaler, and subtitles), studio range RGB and NV12. The same compare with VLC's own conversion must fail, so it can see a wrong picture.
// Then the bright-scene limiter as the output runs it: what it measures against the same sums made here, the extra light falls on a bright scene, stays on
// a dark one, and never moves where the user turned the limiter off. Then the whole output (output_stand.h):
// every way a film's codes take to the window, and a film while its screen and the user's settings change.
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <utility>
#include <string>   // before VLC's headers, as every standard one: under MinGW they make vsnprintf a macro that <string> does not take
#include <vector>

#include "output_film.h"
#include "../vlc3/modules/video_output/win32/pm_hdr_d3d11.h"
extern "C" {
#include "../vlc3/modules/video_output/win32/d3d11_quad.h"
}
#include "pm_pushcore.h"
#include "pm_sdr_curve_hlsli.h"
#include "pm_sdr_curve_hlsl.h"
#include "pm_light_hlsli.h"
#include "pm_colour_vision_hlsli.h"
#include "pm_colour_vision_hlsl.h"
#include "pm_seen_sure_hlsli.h"
#include "pm_stand_pass.h"
#include "../../../../platform/store/setting_seed.h"
#include "../../../../engine/include/pushmpc/pm_data_root.h"   // AnimeSrMarks
#include "../../../../platform/gpu/driver_scaler.h"
#include "sdr_curve_figures.h"
#include "seen_apart.h"

using Microsoft::WRL::ComPtr;

static const dxgi_color_space kHdr10 = { DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, "HDR10", COLOR_AXIS_RGB, COLOR_PRIMARIES_BT2020, TRANSFER_FUNC_SMPTE_ST2084,
                                         COLOR_SPACE_BT2020, true };

struct Include : ID3DInclude {   // the stages' #includes, by their names: the texts that the build took from engine/shaders (CMakeLists.txt); one that is not here stops the compile
    HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID *p, UINT *n) override
    {
        static const struct { const char *name, *text; } kTexts[] = { { "sdr_curve.hlsli", k_pm_sdr_curve_hlsli }, { "light.hlsli", k_pm_light_hlsli }, { "colour_vision.hlsli", k_pm_colour_vision_hlsli }, { "seen_sure.hlsli", k_pm_seen_sure_hlsli } };
        for (const auto &t : kTexts) if (!std::strcmp(name, t.name)) { *p = t.text; *n = UINT(std::strlen(t.text)); return S_OK; }
        return E_FAIL;
    }
    HRESULT __stdcall Close(LPCVOID) override { return S_OK; }
};

static std::vector<uint32_t> Read(ID3D11Texture2D *t)
{
    D3D11_TEXTURE2D_DESC r; t->GetDesc(&r);
    r.Usage = D3D11_USAGE_STAGING; r.BindFlags = 0; r.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> s; d.d3ddevice->CreateTexture2D(&r, nullptr, &s);
    d.d3dcontext->CopyResource(s.Get(), t);
    std::vector<uint32_t> px(size_t(W) * H);
    D3D11_MAPPED_SUBRESOURCE m;
    CHECK(SUCCEEDED(d.d3dcontext->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m)), "read back");
    for (UINT y = 0; y < H; ++y) std::memcpy(&px[size_t(y) * W], static_cast<const uint8_t *>(m.pData) + size_t(y) * m.RowPitch, W * 4);
    d.d3dcontext->Unmap(s.Get(), 0);
    return px;
}

static ComPtr<ID3DBlob> Stage(const char *entry, const char *text = k_pm_sdr_curve_hlsl)   // the core's stage, compiled here
{
    Include inc; ComPtr<ID3DBlob> code, err;
    const HRESULT hr = h3.OurD3DCompile(text, std::strlen(text), nullptr, nullptr, &inc, entry, "cs_5_0", 0, 0, &code, &err);
    CHECK(SUCCEEDED(hr), "the core's stage %s: %s", entry, err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
    if (FAILED(hr)) std::exit(1);
    return code;
}
// the core's stage on an R'G'B' picture, full range
static std::vector<uint32_t> Core(const std::vector<uint16_t> &rgb, const pm::hdr::SdrCurve &c, float gain)
{
    static ComPtr<ID3D11ComputeShader> cs;
    if (!cs) { const auto code = Stage("CS_SdrCurve"); d.d3ddevice->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs); }
    const struct { UINT size[2], pad[2]; pm::hdr::SdrCurve::Numbers n; } k = { { W, H }, {}, c.For(gain) };
    D3D11_BUFFER_DESC bd = { sizeof(k), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA init = { &k, 0, 0 };
    ComPtr<ID3D11Buffer> cb; d.d3ddevice->CreateBuffer(&bd, &init, &cb);
    auto src = Tex(DXGI_FORMAT_R16G16B16A16_UNORM, D3D11_BIND_SHADER_RESOURCE, rgb.data(), W * 8), dst = Tex(DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_UNORDERED_ACCESS, nullptr, 0);
    auto srv = View(src.Get(), DXGI_FORMAT_R16G16B16A16_UNORM);
    ComPtr<ID3D11UnorderedAccessView> uav; d.d3ddevice->CreateUnorderedAccessView(dst.Get(), nullptr, &uav);
    ID3D11DeviceContext *x = d.d3dcontext;
    x->CSSetShader(cs.Get(), nullptr, 0); x->CSSetConstantBuffers(0, 1, cb.GetAddressOf()); x->CSSetShaderResources(0, 1, srv.GetAddressOf());
    x->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
    x->Dispatch((W + 7) / 8, (H + 7) / 8, 1);
    ID3D11UnorderedAccessView *none = nullptr; x->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
    return Read(dst.Get());
}

struct Picture { const char *name; d3d_format_t format; bool fullRange; ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11ShaderResourceView> srv[2]; std::vector<uint16_t> rgb; };

// VLC's own quad as the output makes it, with the pixel shader VLC's builder writes for this picture
struct Quad {
    d3d_quad_t q = {};
    ComPtr<ID3D11PixelShader> ps;
    display_info_t display = { &kHdr10, MAX_PQ_BRIGHTNESS, nullptr };
    video_format_t f = {};
    bool ok = false;
    Quad(const Picture &p, const char *curve)
    {
        static ComPtr<ID3D11VertexShader> vs; static ComPtr<ID3D11InputLayout> layout;
        if (!vs) {
            ID3DBlob *code = (D3D11_CompileShader)(nullptr, &h3, &d, globVertexShaderFlat, false);
            CHECK(code, "VLC's vertex shader"); if (!code) return;
            d.d3ddevice->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs);
            const D3D11_INPUT_ELEMENT_DESC l[] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0 },
                                                   { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
            d.d3ddevice->CreateInputLayout(l, 2, code->GetBufferPointer(), code->GetBufferSize(), &layout);
            code->Release();
        }
        display.pm_curve = curve;
        f.i_width = f.i_visible_width = W; f.i_height = f.i_visible_height = H;
        f.transfer = TRANSFER_FUNC_BT709; f.primaries = COLOR_PRIMARIES_BT709; f.space = COLOR_SPACE_BT709; f.b_color_range_full = p.fullRange;
        q.formatInfo = &p.format; q.i_width = W; q.i_height = H;
        const HRESULT hr = (D3D11_CompilePixelShader)(nullptr, &h3, true, &d, &p.format, &display, f.transfer, f.primaries, f.b_color_range_full, &ps);
        CHECK(SUCCEEDED(hr), "%s: VLC's pixel shader", p.name); if (FAILED(hr)) return;
        const RECT whole = { 0, 0, LONG(W), LONG(H) };
        ok = (D3D11_SetupQuad)(nullptr, &d, &f, &q, &display, &whole, vs.Get(), layout.Get(), PROJECTION_MODE_RECTANGULAR, ORIENT_NORMAL) == VLC_SUCCESS;
        CHECK(ok, "%s: VLC's quad", p.name);
        q.d3dpixelShader = ps.Get();
        q.cropViewport = { 0, 0, float(W), float(H), 0, 1 };
    }
    ~Quad() { if (ok) D3D11_ReleaseQuad(&q); }
    std::vector<uint32_t> Draw(const Picture &p)
    {
        auto out = Tex(DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET, nullptr, 0);
        ComPtr<ID3D11RenderTargetView> rtv; d.d3ddevice->CreateRenderTargetView(out.Get(), nullptr, &rtv);
        ID3D11ShaderResourceView *srv[D3D11_MAX_SHADER_VIEW] = { p.srv[0].Get(), p.srv[1].Get() };
        D3D11_RenderQuad(&d, &q, srv, rtv.Get());
        ID3D11RenderTargetView *none = nullptr; d.d3dcontext->OMSetRenderTargets(1, &none, nullptr);
        return Read(out.Get());
    }
};

static int Worst(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b)
{
    int w = 0;
    for (size_t i = 0; i < a.size(); ++i) for (int s : { 0, 10, 20 }) w = std::max(w, std::abs(int(a[i] >> s & 1023) - int(b[i] >> s & 1023)));
    return w;
}

// the pictures: every 8 bit level in grey, then in saturated and mixed colours
static std::vector<uint16_t> Levels(int lo, int hi)   // full range R'G'B' of 8 bit codes lo..hi
{
    std::vector<uint16_t> v(size_t(W) * H * 4, 65535);
    for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
        const double g = double(std::min(hi, lo + int(x)) - lo) / (hi - lo);
        const UINT band = y * 8 / H;   // grey, red, green, blue, yellow, cyan, magenta, a pale mix
        const double m[8][3] = { { 1, 1, 1 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1, 1, 0 }, { 0, 1, 1 }, { 1, 0, 1 }, { 1, 0.5, 0.25 } };
        for (int c = 0; c < 3; ++c) v[(size_t(y) * W + x) * 4 + c] = uint16_t(std::lround(g * m[band][c] * 65535));
    }
    return v;
}
static Picture Rgb(bool full)
{
    Picture p{ full ? "RGB, full range" : "RGB, studio range", { "R10G10B10A2", DXGI_FORMAT_R10G10B10A2_UNORM, VLC_CODEC_RGBA10, 10, 1, 1, { DXGI_FORMAT_R10G10B10A2_UNORM } }, full, {}, {}, Levels(0, 255) };
    std::vector<uint32_t> px(size_t(W) * H);
    for (size_t i = 0; i < px.size(); ++i) {
        px[i] = 3u << 30;
        for (int c = 0; c < 3; ++c) {   // the 10 bit code, and the exact full range value it stands for
            const double v = p.rgb[i * 4 + c] / 65535.0; const int code = int(std::lround(full ? v * 1023 : 64 + v * 876));
            px[i] |= uint32_t(code) << (10 * c);
            p.rgb[i * 4 + c] = uint16_t(std::lround((full ? code / 1023.0 : (code - 64) / 876.0) * 65535));
        }
    }
    p.tex = Tex(DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_SHADER_RESOURCE, px.data(), W * 4);
    p.srv[0] = View(p.tex.Get(), DXGI_FORMAT_R10G10B10A2_UNORM);
    return p;
}
static Picture Nv12()   // greys: the matrix is VLC's own, so only the levels are compared
{
    Picture p{ "NV12, studio range", { "NV12", DXGI_FORMAT_NV12, VLC_CODEC_NV12, 8, 2, 2, { DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8_UNORM } }, false, {}, {}, std::vector<uint16_t>(size_t(W) * H * 4, 65535) };
    std::vector<uint8_t> px(size_t(W) * H * 3 / 2, 128);
    for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
        const int Y = std::min(235, 16 + int(x)); px[size_t(y) * W + x] = uint8_t(Y);
        for (int c = 0; c < 3; ++c) p.rgb[(size_t(y) * W + x) * 4 + c] = uint16_t(std::lround((Y - 16) / 219.0 * 65535));
    }
    p.tex = Tex(DXGI_FORMAT_NV12, D3D11_BIND_SHADER_RESOURCE, px.data(), W);
    p.srv[0] = View(p.tex.Get(), DXGI_FORMAT_R8_UNORM); p.srv[1] = View(p.tex.Get(), DXGI_FORMAT_R8G8_UNORM);
    return p;
}

// the bridge's pass for a decoded picture that stands in among HDR10 ones (Kodi): the decoder's planes, then every block's colour against the core's stage on
// the R'G'B' its codes stand for. Blocks of one colour (4:2:0); their edge pixels, where the chroma is in between, are left out
static pmpc::StandPass &Pass(bool ten)
{
    static pmpc::StandPass made[2]; static bool is[2] = {};
    if (!is[ten]) {
        const auto curve = Stage("CS_SdrCurve"), sums = Stage("CS_SdrCurveSums"), vision = Stage("CS_SeenApart", k_pm_colour_vision_hlsl);
        std::string why;
        is[ten] = made[ten].Make(d.d3ddevice, W, H, ten, W, H, why) && made[ten].MakeCurve(d.d3ddevice, { curve->GetBufferPointer(), curve->GetBufferSize() }, { sums->GetBufferPointer(), sums->GetBufferSize() }, why) &&
                  made[ten].MakeVision(d.d3ddevice, { vision->GetBufferPointer(), vision->GetBufferSize() }, why);
        CHECK(is[ten], "the stand-in's pass: %s", why.c_str());
        if (!is[ten]) std::exit(1);
    }
    return made[ten];
}
static ComPtr<ID3D11Texture2D> Yuv(bool ten, const std::vector<uint16_t> &codes)   // luma, then Cb and Cr of each pair of rows
{
    std::vector<uint8_t> px(codes.size() * (ten ? 2 : 1));
    for (size_t i = 0; i < codes.size(); ++i) if (ten) reinterpret_cast<uint16_t *>(px.data())[i] = uint16_t(codes[i] << 6); else px[i] = uint8_t(codes[i]);
    return Tex(ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, D3D11_BIND_SHADER_RESOURCE, px.data(), W * (ten ? 2 : 1));
}
static void TestStand(const pm::hdr::SdrCurve &look)
{
    constexpr UINT kBlock = 8, kEdge = 2;
    const struct { const char *name; bool ten; pm::YuvColour as; } sources[] = { { "NV12, BT.709, limited", false, {} }, { "P010, BT.601, full", true, { pm::YuvColour::kBt601, pm::YuvColour::kFull } } };
    pm::hdr::SdrCurve c = look; c.average = 0;   // the curve's own light: the limiter has its rows below
    const std::vector<uint16_t> want = Levels(0, 255);
    for (const auto &src : sources) {
        const pm::LumaShare k = pm::LumaShareOf(src.as.matrix); const pm::YuvCodes n = pm::CodesOf(src.as.range, src.ten ? 10 : 8);
        std::vector<uint16_t> codes(size_t(W) * H * 3 / 2), rgb(size_t(W) * H * 4, 65535);
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
            const uint16_t *p = &want[(size_t(y / kBlock * kBlock) * W + x / kBlock * kBlock + kBlock - 1) * 4];
            const double r = p[0] / 65535.0, g = p[1] / 65535.0, b = p[2] / 65535.0, l = k.r * r + (1.0 - k.r - k.b) * g + k.b * b;
            const double Y = std::round(n.black + n.luma * l), U = std::round(n.mid + n.chroma * (b - l) / (2 * (1.0 - k.b))), V = std::round(n.mid + n.chroma * (r - l) / (2 * (1.0 - k.r)));
            codes[size_t(y) * W + x] = uint16_t(Y); codes[size_t(W) * (H + y / 2) + (x & ~1u)] = uint16_t(std::min<double>(U, n.most)); codes[size_t(W) * (H + y / 2) + (x | 1u)] = uint16_t(std::min<double>(V, n.most));
            const double yy = (Y - n.black) / n.luma, R = yy + 2 * (1.0 - k.r) * (std::min<double>(V, n.most) - n.mid) / n.chroma, B = yy + 2 * (1.0 - k.b) * (std::min<double>(U, n.most) - n.mid) / n.chroma;
            const double back[3] = { R, (yy - k.r * R - k.b * B) / (1.0 - k.r - k.b), B };
            for (int i = 0; i < 3; ++i) rgb[(size_t(y) * W + x) * 4 + i] = uint16_t(std::lround(std::clamp(back[i], 0.0, 1.0) * 65535));
        }
        const auto tex = Yuv(src.ten, codes);
        const std::vector<uint32_t> core = Core(rgb, c, c.gain);
        const auto off = [&](const pm::YuvColour &told) {
            std::string why;
            CHECK(Pass(src.ten).Draw(d.d3dcontext, tex.Get(), 0, told, &c, {}, pm::Light::Sdr, why), "%s: %s", src.name, why.c_str());
            std::vector<uint32_t> a = Read(Pass(src.ten).Picture()), b = core;
            for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x)
                if (std::min(x % kBlock, kBlock - 1 - x % kBlock) < kEdge || std::min(y % kBlock, kBlock - 1 - y % kBlock) < kEdge) a[size_t(y) * W + x] = b[size_t(y) * W + x] = 0;
            return Worst(a, b);
        };
        const int right = off(src.as), wrong = off({ src.as.matrix, src.as.range == pm::YuvColour::kFull ? pm::YuvColour::kLimited : pm::YuvColour::kFull });
        std::printf("standing in, %s, white %.0f, extra light %.2f, power %.1f: worst %d of 1023 (told the wrong range %d)\n", src.name, c.white, c.gain, c.gamma, right, wrong);
        CHECK(right <= 1, "%s: the stand-in and the core's stage differ", src.name);
        const auto seen16 = [&](ID3D11ShaderResourceView* view) {   // what a stand-in handed out, 16 bits a channel; empty: none
            std::vector<uint16_t> px; ComPtr<ID3D11Resource> of; ComPtr<ID3D11Texture2D> t, st; if (!view) return px;
            view->GetResource(&of); of.As(&t); D3D11_TEXTURE2D_DESC r{}; t->GetDesc(&r); r.Usage = D3D11_USAGE_STAGING; r.BindFlags = 0; r.CPUAccessFlags = D3D11_CPU_ACCESS_READ; D3D11_MAPPED_SUBRESOURCE m{};
            if (r.Format != DXGI_FORMAT_R16G16B16A16_UNORM || FAILED(d.d3ddevice->CreateTexture2D(&r, nullptr, &st))) return px;
            d.d3dcontext->CopyResource(st.Get(), t.Get()); if (FAILED(d.d3dcontext->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return px;
            px.resize(size_t(W) * H * 4); for (UINT y = 0; y < H; ++y) std::memcpy(&px[size_t(y) * W * 4], static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(W) * 8); d.d3dcontext->Unmap(st.Get(), 0); return px; };
        for (const pm::Light how : { pm::Light::Sdr, pm::Light::Pq }) {   // Colour vision assist with no curve (an ordinary film, or HDR10 as it is): the truth of the picture without it
            std::string why; const auto stand = [&](const pm::vision::Wish& eyes) { return seen16(Pass(src.ten).Draw(d.d3dcontext, tex.Get(), 0, src.as, nullptr, eyes, how, why)); };
            const std::vector<uint16_t> plain = stand({}); double off = plain.empty() ? 9 : 0, moved = 0;
            for (const auto kind : { pm::vision::Kind::Red, pm::vision::Kind::Green, pm::vision::Kind::Blue }) { const pm::vision::Wish eyes{ kind, 100 }; const std::vector<uint16_t> is = stand(eyes); if (is.size() != plain.size()) { off = 9; break; }
                for (size_t i = 0; i < plain.size(); i += 4) { const pm::test::Rgb was{ plain[i] / 65535.0, plain[i + 1] / 65535.0, plain[i + 2] / 65535.0 }, want = pm::test::SeenApart(was, eyes, how);
                    for (int k = 0; k < 3; ++k) { const double got = is[i + size_t(k)] / 65535.0, truth = std::clamp(want[k], 0.0, 1.0); moved = std::max(moved, std::fabs(truth - was[k]) * 1023);
                        off = std::max(off, pm::test::CodesOff(got, truth, was, how) * 1023); } } }
            std::printf("stand-in with Colour vision assist and no curve, %s, %s: %.2f codes of 1023 off, moved up to %.0f\n", src.name, how == pm::Light::Pq ? "HDR10" : "ordinary", off, moved);
            CHECK(off < 2 && moved > 20, "%s: the stand-in with Colour vision assist and no curve is %.2f codes off (moved %.0f) %s", src.name, off, moved, why.c_str());
        }
        {   // ... and with the curve: the truth of that very picture; next to black a step of PQ is less light than the shader's arithmetic is sure of
            std::string why; const pm::vision::Wish eyes{ pm::vision::Kind::Green, 100 }; ID3D11ShaderResourceView* const seen = Pass(src.ten).Draw(d.d3dcontext, tex.Get(), 0, src.as, &c, eyes, pm::Light::Sdr, why); const std::vector<uint32_t> lit = Read(Pass(src.ten).Picture());
            ComPtr<ID3D11Resource> of; ComPtr<ID3D11Texture2D> t, st; if (seen) seen->GetResource(&of); of.As(&t); D3D11_TEXTURE2D_DESC r{}; if (t) t->GetDesc(&r); r.Usage = D3D11_USAGE_STAGING; r.BindFlags = 0; r.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            D3D11_MAPPED_SUBRESOURCE m{}; double off = t ? 0 : 9; if (t && SUCCEEDED(d.d3ddevice->CreateTexture2D(&r, nullptr, &st))) { d.d3dcontext->CopyResource(st.Get(), t.Get()); if (SUCCEEDED(d.d3dcontext->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) { const uint32_t p = lit[size_t(y) * W + x]; const pm::test::Rgb want = pm::test::SeenApart({ (p & 1023) / 1023.0, (p >> 10 & 1023) / 1023.0, (p >> 20 & 1023) / 1023.0 }, eyes, pm::Light::Pq);
                    const uint16_t* got = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch) + x * 4; for (int k = 0; k < 3; ++k) off = std::max(off, std::fabs(got[k] / 65535.0 - want[k]) * 1023); }
                d.d3dcontext->Unmap(st.Get(), 0); } else off = 9; }
            std::printf("stand-in with Colour vision assist, %s: %.2f codes of 1023 off\n", src.name, off); CHECK(off < 2, "%s: the stand-in with Colour vision assist is %.2f codes off", src.name, off);
        }
        CHECK(wrong > 20, "the stand-in's compare cannot see a wrong picture");
    }
}

static void TestCurve()
{
    const Picture pictures[] = { Rgb(true), Rgb(false), Nv12() };
    const struct { float times, peak, full; bool gamma24; } looks[] = { { 1, 1000, 400, false }, { 2, 1000, 400, false }, { 4, 1400, 600, true }, { 3, 300, 250, false } };
    for (const Picture &p : pictures) for (const auto &l : looks) {
        const pm::hdr::SdrCurve c = pm::hdr::SdrCurveFor(l.times, l.peak, l.full, l.gamma24);
        const pm_pc_hdr_info n = { sizeof(n), PM_PC_HDR_CURVE, c.gamma, c.white, c.gain, c.average };
        pm_hdr *hdr = PM_HdrCreate(&n);
        Quad q(p, PM_HdrCurve(hdr));
        if (q.ok) {
            const int sub = Worst(q.Draw(p), Core(p.rgb, c, 0));   // as set up: no extra light
            CHECK(PM_HdrGain(hdr) == c.gain, "the first picture's extra light");
            (D3D11_UpdateQuadLuminanceScale)(nullptr, &d, &q.q, PM_HdrGain(hdr));
            const int pic = Worst(q.Draw(p), Core(p.rgb, c, c.gain));
            std::printf("%s, white %.0f, extra light %.2f, power %.1f: worst %d of 1023 (without extra light %d)\n", p.name, c.white, c.gain, c.gamma, pic, sub);
            CHECK(pic <= 1 && sub <= 1, "%s: the output and the core's stage differ", p.name);
        }
        PM_HdrDestroy(hdr);
    }
    for (const auto &l : looks) TestStand(pm::hdr::SdrCurveFor(l.times, l.peak, l.full, l.gamma24));
    const pm::hdr::SdrCurve c = pm::hdr::SdrCurveFor(2, 1000, 400, false);
    Quad own(pictures[0], nullptr);
    if (own.ok) { const int w = Worst(own.Draw(pictures[0]), Core(pictures[0].rgb, c, c.gain)); std::printf("VLC's own conversion: worst %d of 1023\n", w); CHECK(w > 20, "the compare cannot see a wrong picture"); }
}

// the picture's average as the limiter takes it, made here with the curve's own formulas (grey: the light is the signal's power)
static void TestLimiter()
{
    const pm::hdr::SdrCurve c = pm::hdr::SdrCurveFor(4, 1000, 250, false);   // most extra light, the limiter's average 150 cd/m2
    const struct { const char *name; float level, share, average; bool falls; } rows[] = {   // share: of the picture's width at that level, the rest black
        { "a white picture", 1, 1, c.average, true }, { "a bright picture", 0.8f, 1, c.average, true }, { "a small light", 1, 0.0625f, c.average, false }, { "a dark picture", 0.25f, 1, c.average, false }, { "a white picture, no limiter", 1, 1, 0, false } };
    for (const auto &r : rows) {
        Picture p = Rgb(true);
        std::vector<uint32_t> px(size_t(W) * H, 3u << 30);
        const uint32_t code = uint32_t(std::lround(r.level * 1023));
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < UINT(W * r.share); ++x) px[size_t(y) * W + x] = 3u << 30 | code << 20 | code << 10 | code;
        p.tex = Tex(DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_SHADER_RESOURCE, px.data(), W * 4); p.srv[0] = View(p.tex.Get(), DXGI_FORMAT_R10G10B10A2_UNORM);
        const pm_pc_hdr_info n = { sizeof(n), PM_PC_HDR_CURVE, c.gamma, c.white, c.gain, r.average };
        pm_hdr *hdr = PM_HdrCreate(&n);
        Quad q(p, PM_HdrSums(hdr));
        if (!q.ok) { PM_HdrDestroy(hdr); continue; }
        q.ps.Get()->AddRef(); PM_HdrLimit(nullptr, hdr, &d, q.ps.Get());
        for (int i = 0; i < 12; ++i) {   // half a second of it
            const pm_hdr_target tiny = PM_HdrTarget(hdr);
            CHECK((tiny.shader != nullptr) == (r.average > 0), "%s: the limiter runs", r.name);
            if (!tiny.shader) break;
            d3d_quad_t s = q.q; s.d3dpixelShader = tiny.shader; s.cropViewport = tiny.port;
            ID3D11ShaderResourceView *srv[D3D11_MAX_SHADER_VIEW] = { p.srv[0].Get() };
            D3D11_RenderQuad(&d, &s, srv, tiny.view);
            PM_HdrDrawn(hdr, &d, VLC_TS_0 + i * CLOCK_FREQ / 24);
            ComPtr<ID3D11Query> done; const D3D11_QUERY_DESC e = { D3D11_QUERY_EVENT, 0 };   // WARP's work is done before the next picture, as a screen's frame later
            d.d3ddevice->CreateQuery(&e, &done); d.d3dcontext->End(done.Get());
            for (BOOL ok = FALSE; d.d3dcontext->GetData(done.Get(), &ok, sizeof(ok), 0) != S_OK;) Sleep(1);
        }
        const float light = std::pow(r.level, c.gamma) * r.share, extra = std::pow(std::max(0.0f, (std::pow(r.level, c.gamma) - c.t) / (1 - c.t)), c.p) * r.share;
        const float want = r.average > 0 && extra > 0 ? std::clamp((r.average / c.white - light) / extra, 0.0f, c.gain) : c.gain, got = PM_HdrGain(hdr);
        std::printf("%s: extra light %.3f, want %.3f (the curve's own %.3f)\n", r.name, got, want, c.gain);
        CHECK(std::fabs(got - want) <= 0.01f * c.gain && (got < c.gain) == r.falls, "%s: extra light %.3f, want %.3f", r.name, got, want);
        pm::hdr::SdrCurve one = c; one.average = r.average;   // the picture by itself, standing in
        std::vector<uint16_t> grey(size_t(W) * H * 3 / 2, 512);
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) grey[size_t(y) * W + x] = x < UINT(W * r.share) ? uint16_t(code) : uint16_t(0);
        std::string why;
        CHECK(Pass(true).Draw(d.d3dcontext, Yuv(true, grey).Get(), 0, { pm::YuvColour::kBt709, pm::YuvColour::kFull }, &one, {}, pm::Light::Sdr, why), "%s: %s", r.name, why.c_str());
        const float alone = Pass(true).Gain();
        CHECK(std::fabs(alone - want) <= 0.01f * c.gain, "%s: extra light standing in %.3f, want %.3f", r.name, alone, want);
        PM_HdrDestroy(hdr);
    }
}

// the whole output (output_stand.h): a film in a window nobody sees, and what changes while it plays: the screen, the user's settings. What the window holds is the
// core's stage again, the subtitle too, and a film that was HDR for a while is afterwards what one that never was is
static void Tick() { constexpr int kMoreMs = 100; Sleep(DWORD(pm::step::kParams.settingsReadTicks * 1000 + kMoreMs)); }   // a look at the settings and the screen is due (settings_watch.h)
static ULONG Holders()   // of the device: what a film did not give back shows here
{
    d.d3dcontext->ClearState(); d.d3dcontext->Flush();
    d.d3ddevice->AddRef(); return d.d3ddevice->Release();
}
static std::string lastSpace() { const size_t at = stand::log.rfind("using colorspace "); return at == std::string::npos ? std::string() : stand::log.substr(at, stand::log.find('\n', at) - at); }
static void TestFilm()
{
    constexpr int kSubX = 40, kSubY = 16; constexpr UINT kSubW = 128, kSubH = 32;
    std::vector<uint8_t> luma(size_t(W) * H); std::vector<uint16_t> rgb(size_t(W) * H * 4, 65535), text = rgb;
    stand::Subtitle sub(kSubX, kSubY, kSubW, kSubH);
    const auto inSub = [](UINT x, UINT y) { return x >= UINT(kSubX) && x < kSubX + kSubW && y >= UINT(kSubY) && y < kSubY + kSubH; };
    for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
        const size_t i = size_t(y) * W + x; const int Y = std::min(235, 16 + int(x)); luma[i] = uint8_t(Y);
        for (int c = 0; c < 3; ++c) rgb[i * 4 + c] = text[i * 4 + c] = uint16_t(std::lround((Y - 16) / 219.0 * 65535));
        if (!inSub(x, y)) continue;
        const int level = int(x - kSubX) * 2 + 1; uint8_t* const p = sub.r.p_picture->p[0].p_pixels + ptrdiff_t(y - kSubY) * sub.r.p_picture->p[0].i_pitch + ptrdiff_t(x - kSubX) * 4;
        for (int c = 0; c < 3; ++c) { p[c] = uint8_t(level); text[i * 4 + c] = uint16_t(level * 257); }
        p[3] = 255;
    }
    const stand::Yuv grey = stand::Grey(luma);
    const auto told = [](const pm::hdr::SdrCurve* c, float average = 0) { stand::answer = c ? pm_pc_hdr_info{ sizeof(pm_pc_hdr_info), PM_PC_HDR_CURVE, c->gamma, c->white, c->gain, average } : pm_pc_hdr_info{ sizeof(pm_pc_hdr_info), PM_PC_HDR_OFF, 0, 0, 0, 0 }; };
    const auto store = [](int row, const wchar_t* word) { CHECK(pm::test::SeedSetting(row, word), "store %ls", word); };
    const auto show = [&](stand::Film& f) { return f.Show(grey, sub.Over(W, H)); };
    const auto isHdr = [&](const char* when, const stand::Seen& s, const pm::hdr::SdrCurve& c) {
        CHECK(s.format == DXGI_FORMAT_R10G10B10A2_UNORM, "%s: the window's pictures have format %d, not 10 bit", when, int(s.format));
        if (s.format != DXGI_FORMAT_R10G10B10A2_UNORM) return;
        std::vector<uint32_t> pic = s.px, over = s.px, corePic = Core(rgb, c, c.gain), coreText = Core(text, c, 0);
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) { const size_t i = size_t(y) * W + x; if (inSub(x, y)) pic[i] = corePic[i] = 0; else over[i] = coreText[i] = 0; }
        const int a = Worst(pic, corePic), b = Worst(over, coreText);
        std::printf("%s: worst %d of 1023, the subtitle %d\n", when, a, b);
        CHECK(a <= 1, "%s: the window and the core's stage differ by %d", when, a); CHECK(b <= 1, "%s: the subtitle and the core's stage differ by %d", when, b);
    };
    const pm::hdr::SdrCurve one = pm::hdr::SdrCurveFor(2, 1000, 400, false), two = pm::hdr::SdrCurveFor(4, 1400, 600, false);

    store(pm::settings::kRow_sdrToHdr, L"Auto"); store(pm::settings::kRow_hdrBoost, L"Auto");
    told(nullptr); stand::screenHdr = false; stand::asked = 0; stand::log.clear();
    stand::Seen never; ULONG holders = 0;
    { stand::Film f(d.d3ddevice, W, H, { W, H }); CHECK(f.open, "the output opens: %s", stand::log.c_str()); if (!f.open) return; never = show(f); CHECK(show(f) == never, "the same picture twice"); }
    CHECK(never.format == DXGI_FORMAT_R8G8B8A8_UNORM && stand::asked == 1 && stand::numbers["pushmpc-hdr"] == 0, "a film on a screen without HDR: format %d, asked %d times", int(never.format), stand::asked);
    CHECK(Worst(never.px, Core(rgb, one, one.gain)) > 20, "the compare cannot see a film without HDR");
    holders = Holders();
    {
        stand::Film f(d.d3ddevice, W, H, { W, H }); stand::asked = 0;
        CHECK(show(f) == never, "a second film");
        Tick(); CHECK(show(f) == never && !stand::asked, "nothing changed: asked %d times", stand::asked);
        stand::screenHdr = true; told(&one); Tick(); isHdr("the screen's HDR switched on in the film", show(f), one);
        CHECK(stand::asked == 1 && lastSpace().find("Rec.2020 gamma:2084 range:FULL") != std::string::npos, "asked %d times, %s", stand::asked, lastSpace().c_str());
        CHECK(stand::log.find("declared as HDR10: MaxCLL 406,") != std::string::npos, "the screen is told of the light: %s", stand::log.c_str());
        CHECK(stand::numbers["pushmpc-hdr"] == 1, "the module is told");
        isHdr("the next picture", show(f), one);
        store(pm::settings::kRow_hdrBoost, L"High"); told(&two); Tick(); isHdr("another boost in the film", show(f), two);
        stand::screen = L"screen 2"; Tick(); isHdr("the window on another screen, the same answer", show(f), two); CHECK(stand::asked == 3, "asked %d times", stand::asked);
        store(pm::settings::kRow_sdrToHdr, L"Off"); told(nullptr); Tick();
        CHECK(show(f) == never, "Off in the film: not the picture of a film that never was HDR"); CHECK(show(f) == never, "Off in the film: the next picture");
        CHECK(lastSpace().find("Rec.709 gamma:22 range:FULL") != std::string::npos && stand::numbers["pushmpc-hdr"] == 0, "Off in the film: %s", lastSpace().c_str());
        store(pm::settings::kRow_sdrToHdr, L"Auto"); told(&one, one.average); Tick();
        const std::vector<uint8_t> white(size_t(W) * H, 235); std::vector<uint32_t> last; int tries = 0;
        const std::vector<uint16_t> full(size_t(W) * H * 4, 65535); const auto level = [](const std::vector<uint32_t>& p) { return int(p[0] & 1023); };
        const int most = level(Core(full, one, one.gain)), least = level(Core(full, one, 0));
        do last = f.Show(stand::Grey(white)).px; while (level(last) >= most - 5 && ++tries < 1000);   // it takes a measurement when it is back, never waits for one
        CHECK(level(last) < most - 5 && level(last) >= least - 1, "a bright scene after the switch: %d, the curve's own %d, without extra light %d", level(last), most, least);
        f.Close();
        CHECK(stand::numbers["pushmpc-hdr"] == 0, "the film ended: nothing is HDR");
    }
    CHECK(Holders() == holders, "a film that was switched keeps %lu holders of the device, one that was not %lu", Holders(), holders);
    {   // RTX Video HDR has a stage of its own: a card without it gets the curve, and it can go and come while the film plays
        const stand::Source card{ W, H, true };
        stand::screenHdr = false; told(nullptr); stand::Seen sdr, curve;
        const auto film = [&] { stand::Film f(d.d3ddevice, W, H, card); return f.open ? f.Show(grey) : stand::Seen(); };
        sdr = film(); told(&one); curve = film();
        stand::answer.method = PM_PC_HDR_RTX; stand::screenHdr = true; stand::log.clear();
        stand::Film f(d.d3ddevice, W, H, card); CHECK(f.open, "RTX Video HDR: the output opens: %s", stand::log.c_str()); if (!f.open) return;
        const stand::Seen rtx = f.Show(grey); const bool runs = stand::log.find("Using tonemapper") != std::string::npos, screen = lastSpace().find("gamma:2084 range:FULL") != std::string::npos;
        std::printf("RTX Video HDR: %s, %s\n", runs ? "runs here" : "not on this device", screen ? "HDR" : "no HDR screen here: whether the curve takes over is not seen");
        CHECK(rtx.format == DXGI_FORMAT_R10G10B10A2_UNORM && (runs || !screen || rtx == curve), "RTX Video HDR: neither it nor the curve"); CHECK(stand::numbers["pushmpc-hdr"] == (runs || screen), "RTX Video HDR: the module is told");
        told(nullptr); stand::screenHdr = false; Tick(); const stand::Seen gone = f.Show(grey);
        CHECK((gone == sdr || (!runs && !screen)) && stand::numbers["pushmpc-hdr"] == 0, "RTX Video HDR goes in the film: not the picture of a film that never was HDR");
        stand::answer.method = PM_PC_HDR_RTX; stand::answer.gamma = one.gamma; stand::answer.white = one.white; stand::answer.gain = one.gain; stand::screenHdr = true; Tick(); const stand::Seen again = f.Show(grey);
        CHECK(again == (runs ? rtx : curve) && stand::numbers["pushmpc-hdr"] == 1, "RTX Video HDR comes back in the film: not the picture of a film that began with it");
        told(nullptr); stand::screenHdr = false; stand::Film late(d.d3ddevice, W, H, card); CHECK(late.open && late.Show(grey) == sdr, "a film that begins without HDR");
        stand::answer = { sizeof(pm_pc_hdr_info), PM_PC_HDR_RTX, one.gamma, one.white, one.gain, 0 }; stand::screenHdr = true; stand::log.clear(); Tick(); const stand::Seen comes = late.Show(grey);
        CHECK((comes == (runs ? rtx : curve) || (!runs && !screen)) && stand::numbers["pushmpc-hdr"] == (runs || screen), "RTX Video HDR comes in a film that began without it: %s", stand::log.c_str());
        stand::asked = 0; stand::screen += L"'"; Tick(); CHECK((late.Show(grey) == comes || (!runs && !screen)) && stand::asked == 1, "the same answer again: asked %d times, or another picture", stand::asked); stand::screen = L"screen 2";
    }
    // nobody looks where the user has VLC's own word for it, or the film is HDR
    for (const char* word : { "never", "always", "auto" }) {
        const bool own = std::strcmp(word, "auto") != 0;
        stand::texts["pushmpc-d3d11-hdr"] = word; stand::screenHdr = false; told(nullptr); stand::asked = 0;
        stand::Film f(d.d3ddevice, W, H, own ? stand::Source{ W, H } : stand::Source{ W, H, false, false, false, COLOR_SPACE_BT2020, TRANSFER_FUNC_SMPTE_ST2084 });
        const stand::Seen before = f.Show(grey); stand::screenHdr = true; told(&one); Tick();
        CHECK(f.Show(grey) == before && !stand::asked, "%s: asked %d times, or another picture", own ? word : "an HDR film", stand::asked);
    }
    stand::texts["pushmpc-d3d11-hdr"] = "auto"; store(pm::settings::kRow_hdrBoost, L"Auto");
    CHECK(stand::alive == 1, "%d pictures were not given back", stand::alive - 1);   // the subtitle's own
}

// what VLC lays over a film in HDR darkens it as in the ordinary picture (sdr_curve_figures.h), and the film beside it stays to the bit: whoever made the film's HDR, the curve or RTX Video HDR
static void TestOver()
{
    using pm::test::OverTable;
    constexpr double kMean = 1, kPixel = 3, kPlain = 1.5;   // codes of 10 bits, a field's mean and any pixel of it (the film is dithered before it is mixed); the ordinary picture: steps of 8 bits
    constexpr UINT kX = W / OverTable::kColumns, kY = H / OverTable::kRows, kEdge = 3; constexpr int kSteps = 219, kBlack = 16;
    const pm::hdr::SdrCurve c = pm::hdr::SdrCurveFor(5, 1000, 400, false); const OverTable t(c, kSteps);
    std::vector<uint8_t> luma(size_t(W) * H); for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) luma[size_t(y) * W + x] = uint8_t(kBlack + t.film[std::min(int(y / kY), OverTable::kRows - 1)]);
    const stand::Yuv film = stand::Grey(luma);
    stand::Subtitle under(0, 0, kX * OverTable::kColumns, H), text(int(kX * (OverTable::kColumns - 1)), 0, kX, H); under.r.p_next = &text.r;
    const auto in = [&](UINT x, UINT y) { return x % kX >= kEdge && x % kX < kX - kEdge && y % kY >= kEdge && y % kY < kY - kEdge && x < kX * OverTable::kColumns && y < kY * OverTable::kRows; };
    const auto paint = [&](stand::Subtitle& s, UINT w, const auto& of) { for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < w; ++x) { const pm::test::Overlay& o = of(x / kX); const uint8_t px[4] = { o.r, o.g, o.b, uint8_t(in(x, y) ? o.a : 0) }; std::memcpy(s.r.p_picture->p[0].p_pixels + ptrdiff_t(y) * s.r.p_picture->p[0].i_pitch + ptrdiff_t(x) * 4, px, 4); } };
    paint(under, kX * OverTable::kColumns, [](UINT n) -> const pm::test::Overlay& { return OverTable::kOver[n]; }); paint(text, kX, [](UINT) -> const pm::test::Overlay& { return OverTable::kText; });
    stand::screenHdr = false; stand::answer = { sizeof(pm_pc_hdr_info), PM_PC_HDR_OFF, 0, 0, 0, 0 };
    stand::Seen plain, bare, over, after; { stand::Film f(d.d3ddevice, W, H, { W, H }); plain = f.Show(film, under.Over(W, H)); }
    stand::screenHdr = true;
    for (const bool rtx : { false, true }) {
        const char* const by = rtx ? "RTX Video HDR" : "the curve";
        stand::answer = { sizeof(pm_pc_hdr_info), rtx ? PM_PC_HDR_RTX : PM_PC_HDR_CURVE, c.gamma, c.white, c.gain, 0 };
        if (rtx) { stand::rtx.resize(size_t(W) * H); for (size_t i = 0; i < stand::rtx.size(); ++i) { const uint32_t code = uint32_t(std::lround(pm::hdr::PqOfNits(t.Light(t.film[std::min(int(i / W / kY), OverTable::kRows - 1)])) * 1023)); stand::rtx[i] = 3u << 30 | code << 20 | code << 10 | code; } }   // the same light as the curve's
        stand::log.clear(); { stand::Film f(d.d3ddevice, W, H, { W, H, rtx }); bare = f.Show(film); over = f.Show(film, under.Over(W, H)); after = f.Show(film); }
        stand::rtx.clear();
        if (rtx) CHECK(stand::log.find("Using tonemapper") != std::string::npos || !stand::monitor, "over the film, %s: it does not run: %s", by, stand::log.c_str());
        if (plain.format != DXGI_FORMAT_R8G8B8A8_UNORM || over.format != DXGI_FORMAT_R10G10B10A2_UNORM) { CHECK(false, "over the film, %s: formats %d and %d", by, int(plain.format), int(over.format)); return; }
        const auto mean = [&](const stand::Seen& s, int bits, int row, int column, double v[3]) {
            v[0] = v[1] = v[2] = 0; int n = 0;
            for (UINT y = UINT(row) * kY; y < UINT(row + 1) * kY; ++y) for (UINT x = UINT(column) * kX; x < UINT(column + 1) * kX; ++x) if (in(x, y)) { ++n; for (int i = 0; i < 3; ++i) v[i] += double(s.px[size_t(y) * W + x] >> bits * i & ((1u << bits) - 1)) / ((1 << bits) - 1); }
            for (int i = 0; i < 3; ++i) v[i] /= n;
        };
        double off, plainOff, pixel = 0; std::string where;
        t.Read([&](int r, int n, double v[3]) { mean(over, 10, r, n, v); }, [&](int r, int n, double v[3]) { mean(plain, 8, r, n, v); }, off, where, plainOff);
        constexpr uint32_t kSeen = (1u << 30) - 1;   // without the alpha, which a window does not show
        int moved = 0;
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) {
            const uint32_t p = over.px[size_t(y) * W + x]; if (!in(x, y)) { moved += ((p ^ bare.px[size_t(y) * W + x]) & kSeen) != 0; continue; }
            double s[3], e[3]; t.Signal(int(y / kY), int(x / kX), true, s); for (double& v : s) v = std::pow(v, double(c.gamma)); pm::test::LightAsPq(s, c, e); for (int i = 0; i < 3; ++i) pixel = std::max(pixel, std::fabs(double(p >> 10 * i & 1023) - e[i] * 1023));
        }
        std::printf("over the film, %s: a field's mean at most %.2f codes off (%s), a pixel %.2f; the ordinary picture %.2f steps\n", by, off, where.c_str(), pixel, plainOff);
        CHECK(plainOff <= kPlain, "the ordinary picture is %.2f steps beside what the table says of it", plainOff);
        CHECK(off <= kMean && pixel <= kPixel, "over the film, %s: %.2f codes off (%s), a pixel %.2f", by, off, where.c_str(), pixel);
        CHECK(!moved && after == bare, "%s: %d pixels of the film beside what lies over it moved; the next picture without it is the one before %d", by, moved, after == bare);
    }
    stand::answer.method = PM_PC_HDR_CURVE;
    {   // from 30 % opacity on a black box is darker than the white letter in it, whatever lies behind: the film from black to white, a letter at the right
        constexpr UINT kLetter = 16, kBands = 4, kFull = W - 2 * kLetter; constexpr uint8_t kOpacity[kBands] = { 77, 128, 191, 255 }; std::vector<uint8_t> ramp(size_t(W) * H);
        for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = uint8_t(kBlack + std::min<size_t>(kSteps, i % W * kSteps / kFull));
        stand::Subtitle box(0, 0, W, H); for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) { const bool letter = x >= W - kLetter; const uint8_t v = letter ? 255 : 0, px[4] = { v, v, v, letter ? uint8_t(255) : kOpacity[y * kBands / H] }; std::memcpy(box.r.p_picture->p[0].p_pixels + ptrdiff_t(y) * box.r.p_picture->p[0].i_pitch + ptrdiff_t(x) * 4, px, 4); }
        stand::Film f(d.d3ddevice, W, H, { W, H }); const stand::Seen s = f.Show(stand::Grey(ramp), box.Over(W, H));
        for (UINT b = 0; b < kBands; ++b) {
            uint32_t most = 0; for (UINT y = b * H / kBands; y < (b + 1) * H / kBands; ++y) for (UINT x = 0; x < W - kLetter; ++x) most = std::max(most, s.px[size_t(y) * W + x] >> 10 & 1023);
            const uint32_t letter = s.px[size_t(b * H / kBands) * W + W - 2] >> 10 & 1023; CHECK(most < letter, "a black box of %d %%: up to %.0f cd/m2 beside a letter of %.0f", kOpacity[b] * 100 / 255, pm::test::NitsOfPq(most / 1023.0), pm::test::NitsOfPq(letter / 1023.0));
        }
    }
}

// a graphics driver that refuses what a switch needs, once or for good: the film goes on as it was, to the byte, and the next change is taken
namespace refuse {
enum Call { kCreateBuffer = 3, kCreateRenderTargetView = 9, kCreatePixelShader = 15 };   // their places in ID3D11Device
static int left[kCreatePixelShader + 1]; static void* real[kCreatePixelShader + 1];
template <Call k, class... A> static HRESULT STDMETHODCALLTYPE Maybe(ID3D11Device* self, A... a)
{
    if (left[k] > 0) { --left[k]; return E_OUTOFMEMORY; }
    return reinterpret_cast<HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, A...)>(real[k])(self, a...);
}
static void Put(Call k, void* with)
{
    void* const was = stand::Put(d.d3ddevice, k, with); if (!real[k]) real[k] = was;
}
}  // namespace refuse
static void TestRefused()
{
    using namespace refuse;
    Put(kCreatePixelShader, reinterpret_cast<void*>(&Maybe<kCreatePixelShader, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**>));
    Put(kCreateBuffer, reinterpret_cast<void*>(&Maybe<kCreateBuffer, const D3D11_BUFFER_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer**>));
    const pm::hdr::SdrCurve one = pm::hdr::SdrCurveFor(2, 1000, 400, false);
    const stand::Yuv grey = stand::Grey([] { std::vector<uint8_t> v(size_t(W) * H); for (size_t i = 0; i < v.size(); ++i) v[i] = uint8_t(16 + i % W * 219 / (W - 1)); return v; }());
    const auto told = [&](bool hdr) { stand::screenHdr = hdr; stand::answer = { sizeof(pm_pc_hdr_info), hdr ? PM_PC_HDR_CURVE : PM_PC_HDR_OFF, one.gamma, one.white, one.gain, 0 }; };
    constexpr int kGood = 1 << 20;
    ULONG holders = 0;
    for (const auto& r : std::initializer_list<std::pair<Call, int>>{ { kCreatePixelShader, 0 }, { kCreatePixelShader, 1 }, { kCreateBuffer, kGood } }) {   // none; the shader once; the quad for good
        told(false);
        {
            stand::Film f(d.d3ddevice, W, H, { W, H }); CHECK(f.open, "the output opens"); if (!f.open) break;
            const stand::Seen sdr = f.Show(grey); stand::Seen hdr;
            for (const bool to : { true, false }) {   // on, then off again
                const stand::Seen& was = to ? sdr : hdr;
                told(to); Tick(); left[r.first] = r.second; stand::log.clear();
                const stand::Seen now = f.Show(grey), next = f.Show(grey); left[r.first] = 0;
                if (r.second) {
                    CHECK(now == was && next == was, "call %d refused %d times, switched %s: not the picture from before", r.first, r.second, to ? "on" : "off");
                    CHECK(stand::numbers["pushmpc-hdr"] == !to && stand::log.find("not switched") != std::string::npos, "call %d refused %d times: the module is told, the log says so: %s", r.first, r.second, stand::log.c_str());
                    stand::screen += L"'"; Tick();   // another change: it is taken
                }
                (to ? hdr : const_cast<stand::Seen&>(next)) = f.Show(grey);
                CHECK(to ? hdr.format == DXGI_FORMAT_R10G10B10A2_UNORM && !(hdr == sdr) : next == sdr, "call %d refused %d times: the next change, %s, is not taken", r.first, r.second, to ? "on" : "off");
            }
        }
        if (!r.second) holders = Holders(); else CHECK(Holders() == holders, "call %d refused %d times: %lu holders of the device, not %lu", r.first, r.second, Holders(), holders);
    }
    {   // Upscaling: Off in the film is refused, for a while: what ran goes on, and Off is tried again by itself
        constexpr DWORD kApartMs = 5100;   // PM_REFUSED_APART
        const auto store = [](const wchar_t* word) { CHECK(pm::test::SeedSetting(pm::settings::kRow_sharper, word), "store Upscaling %ls", word); }; told(false); const stand::Source half{ W / 2, H / 2, true }; const stand::Yuv film = Coloured(half).codes; stand::Seen own;
        stand::texts["pushmpc-d3d11-upscale"] = "linear"; { stand::Film f(d.d3ddevice, W, H, half); own = f.Show(film); }
        stand::texts["pushmpc-d3d11-upscale"] = "nis"; stand::Film f(d.d3ddevice, W, H, half); f.Show(film); const stand::Seen on = f.Show(film); store(L"Off"); Tick(); left[kCreatePixelShader] = kGood; const bool kept = f.Show(film) == on; left[kCreatePixelShader] = 0;
        const bool soon = f.Show(film) == on; Sleep(kApartMs); const bool off = f.Show(film) == own; CHECK(!(on == own) && kept && soon && off, "Upscaling: Off refused: another picture than VLC's own before %d, the film goes on %d, not tried again at each picture %d, Off by itself later %d", !(on == own), kept, soon, off);
        store(L"Auto"); stand::texts["pushmpc-d3d11-upscale"] = "auto";
    }
    {   // it takes the window's pictures too, for a while: nothing can be drawn, and the film shows again by itself when they are back
        Put(kCreateRenderTargetView, reinterpret_cast<void*>(&Maybe<kCreateRenderTargetView, ID3D11Resource*, const D3D11_RENDER_TARGET_VIEW_DESC*, ID3D11RenderTargetView**>));
        told(false); stand::Film f(d.d3ddevice, W, H, { W, H }); CHECK(f.open, "the output opens"); const stand::Seen sdr = f.Show(grey);
        told(true); Tick(); left[kCreateRenderTargetView] = kGood; stand::log.clear(); f.Show(grey); f.Show(grey); told(false); Tick(); f.Show(grey);
        CHECK(stand::log.find("it took the window's pictures too") != std::string::npos, "the window's pictures are refused: %s", stand::log.c_str());
        left[kCreateRenderTargetView] = 0; Tick(); const bool back = f.Show(grey) == sdr; CHECK(back && f.Show(grey) == sdr, "the window's pictures are there again: the film does not show");
        told(true); Tick(); CHECK(f.Show(grey).format == DXGI_FORMAT_R10G10B10A2_UNORM, "the next change after that is not taken");
    }
    {   // no memory for the subtitles' own picture: they are drawn into the window's, white as paper white, and mixed as ever once there is some
        told(true); stand::Film f(d.d3ddevice, W, H, { W, H }); constexpr UINT kHalf = W / 2; stand::Subtitle sub(0, 0, W, H); const auto over = [&] { return sub.Over(W, H); };
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) { const uint8_t v = x < kHalf ? 255 : 0, px[4] = { v, v, v, uint8_t(x < kHalf ? 255 : 128) }; std::memcpy(sub.r.p_picture->p[0].p_pixels + ptrdiff_t(y) * sub.r.p_picture->p[0].i_pitch + ptrdiff_t(x) * 4, px, 4); }
        const stand::Seen bare = f.Show(grey), good = f.Show(grey, over()); left[kCreateRenderTargetView] = 0; stand::log.clear();
        stand::Film g(d.d3ddevice, W, H, { W, H }); left[kCreateRenderTargetView] = kGood; const stand::Seen none = g.Show(grey, over()), again = g.Show(grey, over()); left[kCreateRenderTargetView] = 0; const stand::Seen back = g.Show(grey, over());
        const auto at = [](const stand::Seen& s, UINT x) { return int(s.px[size_t(H / 2) * W + x] >> 10 & 1023); }; const int paper = int(std::lround(pm::hdr::PqOfNits(one.white) * 1023)), white = at(none, kHalf / 2), box = at(none, W - 2);
        int said = 0; for (size_t i = 0; (i = stand::log.find("no memory", i)) != std::string::npos; ++i) ++said;
        CHECK(std::abs(white - paper) <= 1 && box > 0 && box < at(bare, W - 2) && again == none && said == 1, "no memory for the subtitles' picture: white %d, not %d; a box %d over %d; said %d times", white, paper, box, at(bare, W - 2), said);
        CHECK(back == good, "memory again: not the picture of a film that always had it");
    }
    {   // the next film's colours are refused: said once, not at each of its pictures, and the film after it has its own again
        told(false); stand::texts["pushmpc-d3d11-upscale"] = "linear"; const auto film = [](video_color_space_t space, bool full) { return stand::Source{ W / 2, H / 2, true, false, full, space, TRANSFER_FUNC_BT709, 0 }; };
        const stand::Source a = film(COLOR_SPACE_BT709, false), b = film(COLOR_SPACE_BT709, true), c = film(COLOR_SPACE_BT601, false); const stand::Yuv ca = Coloured(a).codes, cb = Coloured(b).codes, cc = Coloured(c).codes; stand::Seen alone;
        { stand::Film f(d.d3ddevice, W, H, c); f.Show(cc); alone = f.Show(cc); }
        stand::Film f(d.d3ddevice, W, H, a); f.Show(ca); left[kCreatePixelShader] = kGood; stand::log.clear(); f.Next(b); for (int i = 0; i < 3; ++i) f.Show(cb);
        int said = 0; for (size_t at = 0; (at = stand::log.find("not switched", at)) != std::string::npos; ++at) ++said;
        left[kCreatePixelShader] = 0; f.Next(c); const bool own = f.Show(cc) == alone; CHECK(said == 1 && own, "the next film's colours refused: said %d times, the film after it has its own %d", said, own);
        stand::texts["pushmpc-d3d11-upscale"] = "auto";
    }
    told(false); stand::screen = L"screen 1";
    for (const Call k : { kCreatePixelShader, kCreateBuffer, kCreateRenderTargetView }) Put(k, real[k]);
}
// VLC's lock on the device goes back whatever fails between: one that stays taken stops the decoder for ever. The stand's device has none (a null handle), so its takes and gives
// are counted here on their way to Windows
extern "C" { extern void* __imp_WaitForSingleObjectEx; extern void* __imp_ReleaseMutex; }
namespace lock {
static int held; static decltype(&WaitForSingleObjectEx) wait; static decltype(&ReleaseMutex) give;
static DWORD WINAPI Wait(HANDLE h, DWORD ms, BOOL alert) { if (h) return wait(h, ms, alert); ++held; return WAIT_OBJECT_0; }
static BOOL WINAPI Give(HANDLE h) { if (h) return give(h); --held; return TRUE; }
static void* Put(void** at, void* with) { DWORD was; VirtualProtect(at, sizeof(*at), PAGE_READWRITE, &was); void* const old = std::exchange(*at, with); VirtualProtect(at, sizeof(*at), was, &was); return old; }
}  // namespace lock
static void TestLock()
{
    lock::wait = reinterpret_cast<decltype(lock::wait)>(lock::Put(&__imp_WaitForSingleObjectEx, reinterpret_cast<void*>(&lock::Wait)));
    lock::give = reinterpret_cast<decltype(lock::give)>(lock::Put(&__imp_ReleaseMutex, reinterpret_cast<void*>(&lock::Give)));
    stand::answer.method = PM_PC_HDR_OFF; stand::screenHdr = false;
    {
        stand::Film f(d.d3ddevice, W, H, { W / 2, H / 2, true }); CHECK(f.open, "the output opens"); const stand::Yuv grey = stand::Grey(std::vector<uint8_t>(size_t(W / 2) * (H / 2), 126));
        const stand::Seen good = f.Show(grey); const int before = lock::held; f.strange = true; f.Show(grey); const int after = lock::held; f.strange = false; const bool on = f.Show(grey) == good;
        CHECK(before == 0 && after == 0 && on, "a picture the scaler cannot do: the lock is held %d times before, %d after; the next one shows %d", before, after, on);
    }
    CHECK(lock::held == 0, "the film ended: the lock is held %d times", lock::held);
    lock::Put(&__imp_WaitForSingleObjectEx, reinterpret_cast<void*>(lock::wait)); lock::Put(&__imp_ReleaseMutex, reinterpret_cast<void*>(lock::give));
}
// Super Resolution is what the output says only where the driver draws it: then a detailed film is another picture than the driver's plain scaling. Where it
// does not (switched off in the driver, no such card, WARP) NIS draws, on Auto and chosen by hand, and by hand the log says where to switch it on
static void TestScaler()
{
    constexpr UINT kFilmW = 1280, kFilmH = 720, kTimes = 2; constexpr int kPictures = 30;
    const stand::Source film{ kFilmW, kFilmH, true };
    std::vector<uint8_t> luma(size_t(kFilmW) * kFilmH);
    for (UINT y = 0; y < kFilmH; ++y) for (UINT x = 0; x < kFilmW; ++x) luma[size_t(y) * kFilmW + x] = uint8_t(((x / 3 + y / 5) & 1 ? 180 : 60) + (x * 7 + y * 13) % 11);
    const stand::Yuv codes = stand::Grey(luma); stand::Yuv deep = codes; for (auto* const p : { &deep.y, &deep.u, &deep.v }) for (uint16_t& v : *p) v *= 4;   // the same in 10 bit
    struct Shown { stand::Seen seen; std::string log; int64_t told; };
    const auto by = [&](const char* scaler, const stand::Source* of = nullptr) {
        stand::texts["pushmpc-d3d11-upscale"] = scaler; stand::log.clear(); Shown r;
        stand::Film f(d.d3ddevice, kFilmW * kTimes, kFilmH * kTimes, of ? *of : film); CHECK(f.open, "%s: the output opens", scaler); if (!f.open) return r;
        for (int i = 0; i < kPictures; ++i) r.seen = f.Show(of && of->ten ? deep : codes);
        r.log = stand::log; r.told = stand::numbers["pushmpc-scaler"]; return r;
    };
    // the check itself (driver_scaler.h) tells a processor that heeds the wish, here with half of the picture for all of it, from one that does not
    ComPtr<ID3D11VideoDevice> video; ComPtr<ID3D11VideoContext> blt; ComPtr<ID3D11VideoProcessorEnumerator> sizes; std::string note;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC c = {}; c.InputFrameRate = c.OutputFrameRate = { 24, 1 }; c.InputWidth = kFilmW; c.InputHeight = kFilmH; c.OutputWidth = kFilmW * kTimes; c.OutputHeight = kFilmH * kTimes;
    if (SUCCEEDED(d.d3ddevice->QueryInterface(IID_PPV_ARGS(&video))) && SUCCEEDED(d.d3dcontext->QueryInterface(IID_PPV_ARGS(&blt))) && SUCCEEDED(video->CreateVideoProcessorEnumerator(&c, &sizes)))
        for (const DXGI_FORMAT in : { DXGI_FORMAT_NV12, DXGI_FORMAT_P010, DXGI_FORMAT_YUY2, DXGI_FORMAT_B8G8R8A8_UNORM }) for (const bool heeds : { true, false }) {
            const bool draws = pm::DriverScalerDraws({ d.d3ddevice, d.d3dcontext, sizes.Get(), in, in == DXGI_FORMAT_P010 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM, kFilmW, kFilmH, kFilmW * kTimes, kFilmH * kTimes },
                [&](ComPtr<ID3D11VideoProcessor>& p, bool wish) { const HRESULT hr = video->CreateVideoProcessor(sizes.Get(), 0, &p); const RECT half = { 0, 0, LONG(kFilmW / 2), LONG(kFilmH / 2) }; if (SUCCEEDED(hr) && wish && heeds) blt->VideoProcessorSetStreamSourceRect(p.Get(), 0, TRUE, &half); return hr; }, note);
            if (note.find("0x") != std::string::npos && in != DXGI_FORMAT_NV12 && in != DXGI_FORMAT_P010) { std::printf("format %d: no input of this device's processor (%s)\n", int(in), note.c_str()); break; }
            std::printf("format %d, a processor that %s: %s\n", int(in), heeds ? "heeds the wish" : "does not", note.c_str()); CHECK(draws == heeds, "the check of the driver's upscaler: %s", note.c_str());
        }
    const Shown plain = by("processor"), nis = by("nis");
    CHECK(nis.told == 3, "NIS draws, the status text hears %d", int(nis.told));
    for (const char* scaler : { "auto", "super" }) {
        const Shown s = by(scaler); const bool super = s.log.find("Using Super Resolution") != std::string::npos;
        std::printf("%s: %s\n", scaler, s.log.substr(s.log.find("PushMPC: the driver's") == std::string::npos ? s.log.size() : s.log.find("PushMPC: the driver's"), 130).c_str());
        if (super) CHECK(!(s.seen == plain.seen) && (s.told == 1 || s.told == 5), "%s: the log says Super Resolution (told %d), and the picture is the driver's plain scaling", scaler, int(s.told));
        else CHECK(s.seen == nis.seen && s.told == 3, "%s: without Super Resolution not NIS, told %d", scaler, int(s.told));
        CHECK(super || s.log.find("PushMPC: the driver's") == std::string::npos || s.log.find("switch it on in the NVIDIA app") != std::string::npos, "%s: the log does not say where to switch it on", scaler);
    }
    // Upscaling: Off in PushMPC's settings, and PushMPC off as a whole, go before VLC's own option: VLC enlarges by itself, from the open on and in the film; what is VLC's own stays
    enum { Upscaling, All }; static constexpr const char* const kOffs[] = { "Upscaling: Off", "PushMPC off" };
    const auto store = [](int what, bool off) { CHECK(what == All ? pm::test::SeedSwitch(pm::settings::kRow_enable, off ? 0 : 1) : pm::test::SeedSetting(pm::settings::kRow_sharper, off ? L"Off" : L"Auto"), "store %s %d", kOffs[what], off); };
    const Shown own = by("linear");
    for (const int what : { int(Upscaling), int(All) }) {
        store(what, true);
        for (const char* scaler : { "nis", "anime" }) { if (what == All && scaler[0] == 'a') break; const Shown s = by(scaler); CHECK(s.seen == own.seen && !s.told, "%s with %s: told %d, or not VLC's own enlarging", scaler, kOffs[what], int(s.told)); }
        CHECK(what == All || by("processor").seen == plain.seen, "VLC's own processor with %s: another picture", kOffs[what]); store(what, false);
    }
    const stand::Source hdr10{ kFilmW, kFilmH, true, true, false, COLOR_SPACE_BT2020, TRANSFER_FUNC_SMPTE_ST2084 }; const pm::hdr::SdrCurve curve = pm::hdr::SdrCurveFor(2, 1000, 400, false);
    enum { Plain, Hdr10, Lit }; static constexpr const char* const kNames[] = { "an ordinary film", "an HDR film", "an ordinary film shown in HDR" };
    for (const int kind : { int(Plain), int(Hdr10), int(Lit) }) {
        const char* const id = kNames[kind]; const stand::Source& s = kind == Hdr10 ? hdr10 : film; if (kind == Lit) stand::answer = { sizeof(pm_pc_hdr_info), PM_PC_HDR_CURVE, curve.gamma, curve.white, curve.gain, 0 };
        const Shown own = by("linear", &s);
        stand::texts["pushmpc-d3d11-upscale"] = "auto"; stand::Film f(d.d3ddevice, kFilmW * kTimes, kFilmH * kTimes, s); CHECK(f.open, "%s: the output opens", id); if (!f.open) return;
        const auto show = [&] { Shown r; for (int i = 0; i < kPictures; ++i) r.seen = f.Show(s.ten ? deep : codes); r.told = stand::numbers["pushmpc-scaler"]; return r; };
        const Shown first = show(); CHECK(first.told && !(first.seen == own.seen), "%s: Auto enlarges nothing (told %d)", id, int(first.told));
        for (const int what : { int(Upscaling), int(All) }) {
            if (what == All && kind != Plain) continue;   // the same question, whichever film
            store(what, true); Tick(); const Shown off = show(); store(what, false);
            CHECK(off.seen == own.seen && off.told == own.told, "%s, %s in the film: told %d, or not VLC's own enlarging", id, kOffs[what], int(off.told));
            if (what == All) continue;   // back on: by the same look at the settings
            Tick(); const Shown again = show(); CHECK(again.seen == first.seen && again.told == first.told, "%s, %s no more, in the film: told %d and not %d, or another picture", id, kOffs[what], int(again.told), int(first.told));
        }
        stand::answer.method = PM_PC_HDR_OFF;
    }
    stand::texts["pushmpc-d3d11-upscale"] = "auto";
}
// The window on a screen of another size: pushcore's upscaler is made for that one, once, beside the scaler that runs, in any film. Whether it can run is not this row's:
// the stand has no anime model, and the log says which screen it was refused or made for. A setting, or a screen of the same size, makes none
static void TestScreens()
{
    const stand::Yuv grey = stand::Grey(std::vector<uint8_t>(size_t(W) * H, 120));
    const auto made = [] { int n = 0; for (size_t at = 0; (at = stand::log.find("PushMPC anime upscaler", at)) != std::string::npos; ++at) ++n; return n; };
    const char* const small = "the screen is not larger than the video";
    const struct { const char* name; stand::Source film; const char *upscale, *hdr; } rows[] = {
        { "a film", { W, H, true }, "auto", "auto" }, { "an HDR film", { W, H, true, true, false, COLOR_SPACE_BT2020, TRANSFER_FUNC_SMPTE_ST2084 }, "anime", "auto" },
        { "VLC's own word for HDR", { W, H, true }, "auto", "never" } };
    stand::answer = { sizeof(pm_pc_hdr_info), PM_PC_HDR_OFF, 0, 0, 0, 0 }; stand::screenHdr = false;
    for (const auto& r : rows) {
        stand::texts["pushmpc-d3d11-upscale"] = r.upscale; stand::texts["pushmpc-d3d11-hdr"] = r.hdr;
        stand::screenW = W; stand::screenH = H; stand::log.clear();
        stand::Film f(d.d3ddevice, W, H, r.film); CHECK(f.open, "%s: the output opens: %s", r.name, stand::log.c_str()); if (!f.open) return;
        const stand::Seen before = f.Show(grey);
        CHECK(made() == 1 && stand::log.find(small) != std::string::npos, "%s: made %d times for the first screen: %s", r.name, made(), stand::log.c_str());
        const auto then = [&](const char* what, int want) { stand::log.clear(); Tick(); const bool same = f.Show(grey) == before; f.Show(grey); CHECK(same && made() == want, "%s, %s: made %d times and not %d, or another picture: %s", r.name, what, made(), want, stand::log.c_str()); };
        CHECK(pm::test::SeedSetting(pm::settings::kRow_hdrBoost, L"High"), "store"); stand::screen += L"'"; then("a setting, and another screen of the same size", 0);
        stand::screen += L"'"; stand::screenW = W * 4; stand::screenH = H * 4; then("another screen", 1);
        CHECK(stand::log.find(small) == std::string::npos, "%s: another screen, and it still sees the first: %s", r.name, stand::log.c_str());
        stand::screenW = W; stand::screenH = H; then("back on the first", 1);
        CHECK(stand::log.find(small) != std::string::npos, "%s: back on the first screen: %s", r.name, stand::log.c_str());
        CHECK(pm::test::SeedSetting(pm::settings::kRow_hdrBoost, L"Auto"), "store");
    }
    stand::texts["pushmpc-d3d11-upscale"] = stand::texts["pushmpc-d3d11-hdr"] = "auto"; stand::screen = L"screen 1"; stand::screenW = 1920; stand::screenH = 1080;
}
// pushcore's upscaler while it runs, behind a bridge that is a stand-in (its picture is a light one, the film's a grey one) and with the folder of an anime model: the window goes to another
// screen, in the film, in a pause and with a part of the film shown (VLC's crop). The output hands the running one on: it is opened for that size with the next picture, a picture that stands is
// asked for once more, and whatever is not there is the scaler's
namespace up {
static int opens = 0; static uint32_t w = 0, h = 0; static bool ready = true; static int64_t given = INT64_MIN; static int model = -1; static char one;
static pm_pc* Open(const pm_pc_cfg* c, void*, void*, int* k, char*, size_t) { ++opens; w = c->out_width; h = c->out_height; model = c->anime_model; *k = 1; return reinterpret_cast<pm_pc*>(&one); }
static int Push(pm_pc*, void*, unsigned, int64_t pts, int, char*, size_t) { given = pts; return 0; }
static int Poll(pm_pc*, uint32_t, pm_pc_dest_tex_fn dest, pm_pc_done_fn done, void* user, char*, size_t)
{
    if (!ready || given == INT64_MIN) return 0;
    const int64_t pts = std::exchange(given, INT64_MIN); const pm_pc_tex* const t = dest(user, pts); if (!t) return 1;
    std::vector<uint8_t> px(size_t(w) * h * 3 / 2, 200); std::fill(px.begin() + ptrdiff_t(size_t(w) * h), px.end(), uint8_t(128));
    d.d3dcontext->UpdateSubresource(static_cast<ID3D11Texture2D*>(t->texture), 0, nullptr, px.data(), w, 0); done(user, pts); return 1;
}
static int Output(pm_pc*, pm_pc_info* i) { i->width = w; i->height = h; i->sr = 1; i->anime_model = model; return 0; }
}
static void TestHandover()
{
    namespace fs = std::filesystem; const fs::path models = fs::path(pm::DataPath(L"handover")); fs::create_directories(models / pm::AnimeSrMarks()[0].parent_path()); std::ofstream(models / pm::AnimeSrMarks()[0]).put(' ');
    SetEnvironmentVariableW(L"PMML_RUNTIME", models.c_str()); const pmpc::BridgeFns was = pmv::B.fns; pmpc::BridgeFns& b = pmv::B.fns;
    b.open = up::Open; b.push = up::Push; b.pollTex = up::Poll; b.close = [](pm_pc*) {}; b.describe = [](pm_pc*) { return "the stand-in"; }; b.update = [](pm_pc*, const pm_pc_cfg*, char*, size_t) { return 1; }; b.output = up::Output; b.busy = [] { return 0; };
    stand::answer.method = PM_PC_HDR_OFF; stand::screenHdr = false; stand::texts["pushmpc-d3d11-upscale"] = "anime"; stand::screenW = W * 2; stand::screenH = H * 2; stand::log.clear(); up::opens = 0;
    {
        const stand::Yuv grey = stand::Grey(std::vector<uint8_t>(size_t(W / 2) * (H / 2), 60)); stand::Film f(d.d3ddevice, W, H, { W / 2, H / 2, true }); CHECK(f.open, "the output opens"); if (!f.open) return;
        const auto light = [](const stand::Seen& s) { return !s.px.empty() && (s.px[size_t(H / 2) * W + W / 2] & 255) > 140; };
        const auto screen = [&](unsigned times) { stand::screen += L"'"; stand::screenW = W * times; stand::screenH = H * times; stand::log.clear(); Tick(); };
        const bool runs = light(f.Show(grey)); CHECK(runs && up::opens == 1 && up::w == W * 2 && up::h == H * 2, "it runs: %d, opened %d times, for %ux%u: %s", runs, up::opens, up::w, up::h, stand::log.c_str()); if (!runs) return;
        screen(4); const bool on = light(f.Show(grey)); CHECK(on && up::opens == 2 && up::w == W * 4 && stand::log.find("not used") == std::string::npos, "another screen in the film: its picture %d, opened %d times, for %u: %s", on, up::opens, up::w, stand::log.c_str());
        // in a pause the picture that stands is fed again for the new size, and where it was not ready in its time the next drawing of it fetches it
        up::ready = false; screen(3); const bool late = light(f.Again(grey)); up::ready = true; const bool then = light(f.Again(grey)); CHECK(!late && then && up::opens == 3 && up::w == W * 3, "another screen in a pause: at once %d, drawn again %d, opened %d times, for %u", late, then, up::opens, up::w);
        // a part of the film: the scaler's, and the upscaler stays for the whole of it
        f.Crop(4); const bool part = light(f.Show(grey)); screen(2); const bool there = light(f.Show(grey)); f.Crop(0); const bool whole = light(f.Show(grey));
        CHECK(!part && !there && whole && up::w == W * 2 && up::h == H * 2, "another screen while a part of the film is shown: the part's picture %d, there %d, the whole film again %d, for %ux%u: %s", part, there, whole, up::w, up::h, stand::log.c_str());
    }
    pmv::B.fns = was; SetEnvironmentVariableW(L"PMML_RUNTIME", nullptr); stand::texts["pushmpc-d3d11-upscale"] = "auto"; stand::screen = L"screen 1"; stand::screenW = 1920; stand::screenH = 1080;
}
// Every way a film's codes take to the window: decoded on the card or by the processor, through the output's scaler (here NIS, any card's) or not, larger, at 1:1
// and smaller, in each range, depth and matrix: fields of one colour, their middle against what the codes stand for (H.273), with
// SDR to HDR against the core's stage on that: 1 step off at most. One thing is VLC's own and stays: an SDR picture's gamma on its way to the window (kVlcGamma)
static constexpr double kVlcGamma = 1.0 / 0.45 / 2.2;   // VLC's d3d11_shaders.c: BT.709 to linear and on to the window's 2.2
static std::vector<stand::Source> Films()
{
    std::vector<stand::Source> v;
    for (const UINT part : { 2u, 4u, 8u }) for (const bool card : { true, false }) {   // half the window, as large, twice as large
        const UINT w = W * part / 4, h = H * part / 4;
        for (const bool ten : { false, true }) for (const auto space : { COLOR_SPACE_BT709, COLOR_SPACE_BT601, COLOR_SPACE_BT2020 }) for (const bool full : { false, true }) v.push_back({ w, h, card, ten, full, space });
        v.push_back({ w, h, card, true, false, COLOR_SPACE_BT2020, TRANSFER_FUNC_SMPTE_ST2084 });   // an HDR10 film: its own signal
    }
    return v;
}
static std::string Named(const stand::Source& s)
{
    return std::string(s.card ? "card" : "processor") + (s.ten ? ", 10 bit, " : ", 8 bit, ") + (s.space == COLOR_SPACE_BT601 ? "BT.601" : s.space == COLOR_SPACE_BT2020 ? "BT.2020" : "BT.709") + (s.full ? ", full range" : ", limited") + (s.transfer == TRANSFER_FUNC_BT709 ? "" : ", HDR10")
        + (s.w < W ? ", enlarged" : s.w == W ? ", 1:1" : ", smaller window");
}
static void TestWays()
{
    bool toScreen = false;
    const pm::hdr::SdrCurve one = pm::hdr::SdrCurveFor(2, 1000, 400, false);
    for (const char* scaler : { "auto", "linear" }) for (const stand::Source& s : Films()) {   // linear: none, VLC's quad does it all; its colours know no size
        const bool none = !std::strcmp(scaler, "linear");
        if (none && (!s.card || s.w >= W)) continue;
        stand::texts["pushmpc-d3d11-upscale"] = scaler;
        const Fields film = Coloured(s); const auto middle = [](UINT i) { return size_t(H / 2) * W + i * (W / kFields) + W / kFields / 2; };
        std::vector<uint16_t> rgb(size_t(W) * H * 4, 65535);   // what the core's stage gets: whole steps of the scaler's texture where one runs
        const double steps = !s.card || none ? 65535 : s.ten ? 1023 : 255;
        for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) for (int c = 0; c < 3; ++c) rgb[(size_t(y) * W + x) * 4 + c] = uint16_t(std::lround(std::round(film.rgb[x * kFields / W][c] * steps) / steps * 65535));
        for (const bool hdr : { false, true }) {
            if (hdr && (s.transfer != TRANSFER_FUNC_BT709 || (s.w >= W && (s.space != COLOR_SPACE_BT709 || s.full)))) continue;   // the curve comes behind matrix and range, which know no size
            stand::answer = { sizeof(pm_pc_hdr_info), hdr ? PM_PC_HDR_CURVE : PM_PC_HDR_OFF, one.gamma, one.white, one.gain, 0 };
            stand::Film f(d.d3ddevice, W, H, s);
            const std::string name = std::string(none ? "no scaler, " : "") + Named(s) + (hdr ? ", HDR" : ", as it is");
            CHECK(f.open, "%s: the output opens", name.c_str()); if (!f.open) break;
            const stand::Seen seen = f.Show(film.codes);
            if (!hdr && s.space == COLOR_SPACE_BT2020 && lastSpace().find("Rec.2020") == std::string::npos) { toScreen = true; continue; }   // on a card: VLC makes the colours of this PC's SDR screen of them
            const bool ten = seen.format == DXGI_FORMAT_R10G10B10A2_UNORM; const int bits = ten ? 10 : 8, most = (1 << bits) - 1;
            const std::vector<uint32_t> core = hdr ? Core(rgb, one, one.gain) : std::vector<uint32_t>();
            const double allowed = hdr ? 1 : 1.51;   // 1 step, against what is no whole step yet
            const auto shown = [&](double v) { return (s.transfer == TRANSFER_FUNC_BT709 ? std::pow(v, kVlcGamma) : v) * most; };
            double worst = 0; std::string is;
            for (UINT i = 0; i < kFields; ++i) for (int c = 0; c < 3; ++c) {
                const int got = int(seen.px[middle(i)] >> (bits * c) & uint32_t(most)); const double want = hdr ? double(core[middle(i)] >> (10 * c) & 1023) : shown(film.rgb[i][c]);
                worst = std::max(worst, std::fabs(got - want)); if (c == 0 || i > 3) is += (c ? "," : " ") + std::to_string(got) + "/" + std::to_string(int(std::lround(want)));
            }
            if (worst > allowed) std::printf("%s:%s\n", name.c_str(), is.c_str());
            CHECK(worst <= allowed, "%s: off by %.1f of %d", name.c_str(), worst, most);
        }
    }
    if (toScreen) std::printf("BT.2020 films as they are: this screen shows SDR and VLC makes its colours of them, not compared\n");
    stand::texts["pushmpc-d3d11-upscale"] = "auto";
    stand::answer.method = PM_PC_HDR_OFF;
}
// One matrix for a film, whoever draws it: what the bridge is told (the anime upscaler) against what the quad, NIS and the driver's scaler take, also for a film that
// names none (VLC names it before the output opens; another program that brings the output may not)
static void TestMatrix()
{
    const struct { const char* name; unsigned w, h; int bits; video_color_space_t space; int want; } films[] = {
        { "3840x2160, 10 bit, none named", 3840, 2160, 10, COLOR_SPACE_UNDEF, 1 }, { "1024x576, none named", 1024, 576, 8, COLOR_SPACE_UNDEF, 6 }, { "1920x1080, none named", 1920, 1080, 8, COLOR_SPACE_UNDEF, 1 },
        { "720x576, BT.709", 720, 576, 8, COLOR_SPACE_BT709, 1 }, { "3840x2160, BT.2020", 3840, 2160, 10, COLOR_SPACE_BT2020, 9 }, { "1920x1080, BT.601", 1920, 1080, 8, COLOR_SPACE_BT601, 6 } };
    for (const auto& r : films) {
        video_format_t f = {}; f.i_width = f.i_visible_width = r.w; f.i_height = f.i_visible_height = r.h; f.space = r.space;
        const int bridge = pmv::StreamCfg(nullptr, &f, r.bits).matrix, others = PM_YuvMatrix(&f);
        CHECK(bridge == r.want && others == r.want, "%s: the bridge takes matrix %d, the others %d, want %d", r.name, bridge, others, r.want);
    }
}
// The driver's scaler against no scaler, whose colours TestWays holds against H.273: the same film, the same colours, but for what the driver's own arithmetic
// is off (an RTX card: 10 bit films up to 9 of 1023). Told nothing it was 19 of 255 off. Where no driver has one (WARP) nothing is compared. A film no driver can be
// told of is not given to it
static void TestDriver()
{
    constexpr double kOff8 = 3, kOff10 = 11;
    stand::answer.method = PM_PC_HDR_OFF; stand::screenHdr = false;
    for (const stand::Source& s : Films()) {
        if (!s.card) continue;
        const Fields film = Coloured(s); std::vector<uint32_t> px[2]; bool driver = false, ten = false;
        for (const bool with : { false, true }) {
            stand::texts["pushmpc-d3d11-upscale"] = with ? "processor" : "linear"; stand::log.clear();
            stand::Film f(d.d3ddevice, W, H, s); CHECK(f.open, "%s: the output opens", Named(s).c_str()); if (!f.open) return;
            const stand::Seen seen = f.Show(film.codes); px[with] = seen.px; ten = seen.format == DXGI_FORMAT_R10G10B10A2_UNORM; driver = stand::log.find("Using Video Processor") != std::string::npos;
        }
        if (s.space == COLOR_SPACE_BT2020 && s.full) { CHECK(!driver && px[0] == px[1], "%s: the driver's scaler has it (%d), or it is not the picture without one", Named(s).c_str(), driver); continue; }
        if (!driver) { std::printf("the driver's scaler: not on this device\n"); break; }
        const int bits = ten ? 10 : 8, most = (1 << bits) - 1; int worst = 0;
        for (UINT i = 0; i < kFields; ++i) for (int c = 0; c < 3; ++c) { const size_t at = size_t(H / 2) * W + i * (W / kFields) + W / kFields / 2; worst = std::max(worst, std::abs(int(px[0][at] >> (bits * c) & uint32_t(most)) - int(px[1][at] >> (bits * c) & uint32_t(most)))); }
        std::printf("the driver's scaler, %s: worst %d of %d\n", Named(s).c_str(), worst, most);
        CHECK(worst <= (ten ? kOff10 : kOff8), "the driver's scaler, %s: off by %d of %d", Named(s).c_str(), worst, most);
    }
    // RTX Video HDR stands behind the scaler and takes what comes for the full range: a limited film's black must be black there
    const stand::Source s{ W / 2, H / 2, true }; const Fields film = Coloured(s); int black[2] = {}; bool runs = true;
    stand::answer = { sizeof(pm_pc_hdr_info), PM_PC_HDR_RTX, 0, 0, 0, 0 };
    for (const bool with : { false, true }) {
        stand::texts["pushmpc-d3d11-upscale"] = with ? "processor" : "nis"; stand::log.clear();
        stand::Film f(d.d3ddevice, W, H, s); CHECK(f.open, "RTX Video HDR: the output opens"); if (!f.open) return;
        black[with] = int(f.Show(film.codes).px[size_t(H / 2) * W + W / kFields / 2] & 1023); runs = runs && stand::log.find("Using tonemapper") != std::string::npos;
    }
    std::printf("RTX Video HDR %s: black %d of 1023 behind the driver's scaler, %d behind NIS\n", runs ? "runs" : "does not run here", black[1], black[0]);
    CHECK(!runs || std::abs(black[1] - black[0]) <= 1, "RTX Video HDR behind the driver's scaler: black is %d, behind NIS %d", black[1], black[0]);
    stand::answer.method = PM_PC_HDR_OFF;
    stand::texts["pushmpc-d3d11-upscale"] = "auto";
}
// pm_hdr_test hash [card]: the window's pictures as they lie there, one line each, to hold two builds side by side
static int Hashes()
{
    stand::Subtitle sub(40, 16, 128, 32); for (int i = 0; i < 32 * sub.r.p_picture->p[0].i_pitch; ++i) sub.r.p_picture->p[0].p_pixels[i] = uint8_t(i * 7);
    for (const char* scaler : { "auto", "linear" }) {
        stand::texts["pushmpc-d3d11-upscale"] = scaler;
        for (const stand::Source& s : Films()) {
            stand::log.clear(); stand::Film f(d.d3ddevice, W, H, s); if (!f.open) { std::printf("%s, %s: not open\n", scaler, Named(s).c_str()); continue; }
            uint64_t h = 14695981039346656037ull; for (int i = 0; i < 3; ++i) for (const uint32_t p : f.Show(Coloured(s).codes, i == 1 ? sub.Over(W, H) : nullptr).px)   // the second one with a subtitle
                h = (h ^ p) * 1099511628211ull;
            const size_t at = stand::log.find("Using "), by = stand::log.find(" scaler with", at);
            std::printf("%s (%s), %s: %016llx\n", scaler, by == std::string::npos ? "?" : stand::log.substr(at + 6, by - at - 6).c_str(), Named(s).c_str(), static_cast<unsigned long long>(h));
        }
    }
    return 0;
}

// Colour vision assist in VLC's window: chosen, changed and given up while a film plays, as an ordinary picture and as the curve's HDR10: every colour of the film is the truth's of the picture without
// it, a grey the same to the bit, what lies over the film untouched; Off is the picture of a film that never had it
static void TestVision()
{
    using pm::vision::Kind; using pm::vision::Wish;
    const stand::Source src{ W, H }; const Fields film = Coloured(src); constexpr int kAt = 8; constexpr UINT kSub = 16; stand::Subtitle sub(kAt, kAt, kSub, kSub);   // white, over the first field
    for (UINT y = 0; y < kSub; ++y) std::memset(sub.r.p_picture->p[0].p_pixels + ptrdiff_t(y) * sub.r.p_picture->p[0].i_pitch, 200, kSub * 4);
    const auto store = [](int row, const wchar_t* word) { CHECK(pm::test::SeedSetting(row, word), "store %ls", word); };
    const auto middle = [](UINT i) { return size_t(H / 2) * W + i * (W / kFields) + W / kFields / 2; }; const size_t over = size_t(kAt + kSub / 2) * W + kAt + kSub / 2;
    const pm::hdr::SdrCurve one = pm::hdr::SdrCurveFor(2, 1000, 400, false);
    for (const bool hdr : { false, true }) {
        stand::answer = hdr ? pm_pc_hdr_info{ sizeof(pm_pc_hdr_info), PM_PC_HDR_CURVE, one.gamma, one.white, one.gain, 0 } : pm_pc_hdr_info{ sizeof(pm_pc_hdr_info), PM_PC_HDR_OFF, 0, 0, 0, 0 }; stand::screenHdr = hdr; stand::log.clear();
        const int bits = hdr ? 10 : 8; const uint32_t top = (1u << bits) - 1;
        const auto part = [&](const stand::Seen& p, size_t i, int c) { const int at = !hdr && p.format == DXGI_FORMAT_B8G8R8A8_UNORM ? 2 - c : c; return int(p.px[i] >> at * bits & top); };
        stand::Film f(d.d3ddevice, W, H, { W, H }); CHECK(f.open, "the output opens: %s", stand::log.c_str()); if (!f.open) return;
        const stand::Seen never = f.Show(film.codes, sub.Over(W, H));
        const auto is = [&](const char* when, const Wish& w) {
            const stand::Seen now = f.Show(film.codes, sub.Over(W, H)); int worst = 0, moved = 0; bool grey = true;
            for (UINT i = 0; i < kFields; ++i) { pm::test::Rgb v; for (int c = 0; c < 3; ++c) v[c] = double(part(never, middle(i), c)) / top; const pm::test::Rgb want = pm::test::SeenApart(v, w, hdr ? pm::Light::Pq : pm::Light::Sdr);
                for (int c = 0; c < 3; ++c) { const int got = part(now, middle(i), c), was = part(never, middle(i), c); worst = std::max(worst, std::abs(got - int(std::lround(want[c] * top)))); moved = std::max(moved, std::abs(got - was)); if (v[0] == v[1] && v[1] == v[2]) grey &= std::abs(got - was) <= int(hdr); } }   // the curve is dithered: a step
            std::printf("vision, %s, %s: worst %d of %u, moved up to %d\n", hdr ? "HDR10" : "SDR", when, worst, top, moved);
            CHECK(worst <= 2 && moved > 8 && grey && now.px[over] == never.px[over], "%s, %s: worst %d, moved %d, greys kept %d, the subtitle %x, was %x", hdr ? "HDR10" : "SDR", when, worst, moved, grey, now.px[over], never.px[over]);
        };
        store(pm::settings::kRow_colourVision, L"GreenWeak"); Tick(); is("switched on in the film", { Kind::Green, 100 });
        store(pm::settings::kRow_colourVisionStrength, L"50"); Tick(); is("half of it", { Kind::Green, 50 });
        store(pm::settings::kRow_colourVision, L"BlueWeak"); Tick(); is("another kind", { Kind::Blue, 50 });
        store(pm::settings::kRow_colourVision, L"Off"); Tick(); CHECK(f.Show(film.codes, sub.Over(W, H)) == never, "Off in the film: not the picture of a film that never had it");
        store(pm::settings::kRow_colourVisionStrength, L"100");
    }
    stand::screenHdr = false; stand::answer = { sizeof(pm_pc_hdr_info), PM_PC_HDR_OFF, 0, 0, 0, 0 };
}

int main(int argc, char** argv)   // card: on the graphics card, not on WARP
{
    if (!Device(argc, argv)) return 1;
    if (argc > 1 && !std::strcmp(argv[1], "hash")) return Hashes();
    TestCurve();
    TestMatrix();
    TestLimiter();
    TestWays();
    TestFilm();
    TestVision();
    TestOver();
    TestDriver();
    TestScaler();
    TestScreens();
    TestHandover();
    TestRefused();
    TestLock();
    std::printf(fails ? "pm_hdr_test: %d FAILED\n" : "pm_hdr_test: passed\n", fails);
    return fails ? 1 : 0;
}
