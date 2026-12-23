// SPDX-License-Identifier: GPL-3.0-or-later
// pm_hdr_test: the Direct3D 11 output fork's own pixel shader with PushMPC's SDR to HDR curve, on WARP, without VLC: VLC's shader builder and its quad draw a
// picture, the core's stage (engine/shaders/sdr_curve.hlsl) does the same picture, and the two HDR10 pictures agree to 1 step of 1023. Full range RGB (as
// after the upscaler, and subtitles), studio range RGB and NV12. The same compare with VLC's own conversion must fail, so it can see a wrong picture.
// Then the bright-scene limiter as the output runs it: what it measures against the same sums made here, the extra light falls on a bright scene, stays on
// a dark one, and never moves where the user turned the limiter off.
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>   // before VLC's headers, as every standard one: under MinGW they make vsnprintf a macro that <string> does not take
#include <vector>

#include <vlc_common.h>
#include <vlc_es.h>
#include <vlc_fourcc.h>
#include <vlc_input.h>
#include <vlc_playlist.h>
#include <vlc_url.h>
#include <vlc_variables.h>
#include "../vlc3/modules/video_output/win32/pm_hdr_d3d11.h"
extern "C" {
#include "../vlc3/modules/video_output/win32/d3d11_quad.h"
}
#include "pm_pushcore.h"
#include "pm_sdr_curve_hlsli.h"
#include "pm_sdr_curve_hlsl.h"
#include "pm_curve_pass.h"

using Microsoft::WRL::ComPtr;

// what the output's files call of VLC
const char vlc_module_name[] = "pm_hdr_test";
extern "C" void vlc_Log(vlc_object_t *, int prio, const char *, const char *, unsigned, const char *, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    std::printf("[%d] ", prio); std::vprintf(fmt, ap); std::printf("\n");
    va_end(ap);
}
extern "C" int var_Inherit(vlc_object_t *, const char *, int, vlc_value_t *v) { std::memset(v, 0, sizeof(*v)); return VLC_SUCCESS; }
extern "C" const vlc_chroma_description_t *vlc_fourcc_GetChromaDescription(vlc_fourcc_t) { return nullptr; }
extern "C" input_thread_t *playlist_CurrentInput(playlist_t *) { return nullptr; }   // nothing plays: the bit rate is unknown, the rest is not reached
extern "C" input_item_t *input_GetItem(input_thread_t *) { return nullptr; }
extern "C" mtime_t input_item_GetDuration(input_item_t *) { return 0; }
extern "C" char *input_item_GetURI(input_item_t *) { return nullptr; }
extern "C" char *vlc_uri2path(const char *) { return nullptr; }
extern "C" void libvlc_free(void *p) { std::free(p); }
extern "C" void (vlc_object_release)(vlc_object_t *) {}
extern "C" void vlc_mutex_lock(vlc_mutex_t *) {}
extern "C" void vlc_mutex_unlock(vlc_mutex_t *) {}
extern "C" void ReleasePictureSys(picture_sys_t *p) { if (p->context) p->context->Release(); p->context = nullptr; }

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static d3d11_device_t d;
static d3d11_handle_t h3;
static const UINT W = 256, H = 64;
static const dxgi_color_space kHdr10 = { DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, "HDR10", COLOR_AXIS_RGB, COLOR_PRIMARIES_BT2020, TRANSFER_FUNC_SMPTE_ST2084,
                                         COLOR_SPACE_BT2020, true };

struct Include : ID3DInclude {   // the stage's #include is the same text the output has built in
    HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR, LPCVOID, LPCVOID *p, UINT *n) override { *p = k_pm_sdr_curve_hlsli; *n = UINT(std::strlen(k_pm_sdr_curve_hlsli)); return S_OK; }
    HRESULT __stdcall Close(LPCVOID) override { return S_OK; }
};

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

static ComPtr<ID3DBlob> Stage(const char *entry)   // the core's stage, compiled here
{
    Include inc; ComPtr<ID3DBlob> code, err;
    const HRESULT hr = h3.OurD3DCompile(k_pm_sdr_curve_hlsl, std::strlen(k_pm_sdr_curve_hlsl), nullptr, nullptr, &inc, entry, "cs_5_0", 0, 0, &code, &err);
    CHECK(SUCCEEDED(hr), "the core's stage %s: %s", entry, err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
    if (FAILED(hr)) std::exit(1);
    return code;
}
// the core's stage on an R'G'B' picture, full range
static std::vector<uint32_t> Core(const std::vector<uint16_t> &rgb, const pm::hdr::SdrCurve &c, float gain)
{
    static ComPtr<ID3D11ComputeShader> cs;
    if (!cs) { const auto code = Stage("CS_SdrCurve"); d.d3ddevice->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs); }
    const struct { UINT size[2], pad[2]; float a[4], b[4]; } k = { { W, H }, {}, { c.gamma, c.white, gain, c.t }, { c.p, c.mix, 1.0f, 0 } };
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
static pmpc::CurvePass &Pass(bool ten)
{
    static pmpc::CurvePass made[2]; static bool is[2] = {};
    if (!is[ten]) {
        const auto curve = Stage("CS_SdrCurve"), sums = Stage("CS_SdrCurveSums");
        std::string why;
        is[ten] = made[ten].Make(d.d3ddevice, W, H, ten, W, H, { curve->GetBufferPointer(), curve->GetBufferSize() }, { sums->GetBufferPointer(), sums->GetBufferSize() }, why);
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
            CHECK(Pass(src.ten).Draw(d.d3dcontext, tex.Get(), 0, told, c, why), "%s: %s", src.name, why.c_str());
            std::vector<uint32_t> a = Read(Pass(src.ten).Picture()), b = core;
            for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x)
                if (std::min(x % kBlock, kBlock - 1 - x % kBlock) < kEdge || std::min(y % kBlock, kBlock - 1 - y % kBlock) < kEdge) a[size_t(y) * W + x] = b[size_t(y) * W + x] = 0;
            return Worst(a, b);
        };
        const int right = off(src.as), wrong = off({ src.as.matrix, src.as.range == pm::YuvColour::kFull ? pm::YuvColour::kLimited : pm::YuvColour::kFull });
        std::printf("standing in, %s, white %.0f, extra light %.2f, power %.1f: worst %d of 1023 (told the wrong range %d)\n", src.name, c.white, c.gain, c.gamma, right, wrong);
        CHECK(right <= 1, "%s: the stand-in and the core's stage differ", src.name);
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
            const int sub = Worst(q.Draw(p), Core(p.rgb, c, 0));   // as set up: a subtitle's, no extra light
            CHECK(PM_HdrGain(hdr) == c.gain, "the first picture's extra light");
            (D3D11_UpdateQuadLuminanceScale)(nullptr, &d, &q.q, PM_HdrGain(hdr));
            const int pic = Worst(q.Draw(p), Core(p.rgb, c, c.gain));
            std::printf("%s, white %.0f, extra light %.2f, power %.1f: worst %d of 1023 (as a subtitle %d)\n", p.name, c.white, c.gain, c.gamma, pic, sub);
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
        CHECK(Pass(true).Draw(d.d3dcontext, Yuv(true, grey).Get(), 0, { pm::YuvColour::kBt709, pm::YuvColour::kFull }, one, why), "%s: %s", r.name, why.c_str());
        const float alone = Pass(true).Gain();
        CHECK(std::fabs(alone - want) <= 0.01f * c.gain, "%s: extra light standing in %.3f, want %.3f", r.name, alone, want);
        PM_HdrDestroy(hdr);
    }
}

int main()
{
    const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, want, 2, D3D11_SDK_VERSION, &d.d3ddevice, &d.feature_level, &d.d3dcontext);
    if (FAILED(hr)) { std::printf("no WARP device (0x%08lX)\n", hr); return 1; }
    d.context_mutex = INVALID_HANDLE_VALUE;
    h3.OurD3DCompile = reinterpret_cast<pD3DCompile>(reinterpret_cast<void *>(GetProcAddress(LoadLibraryW(L"d3dcompiler_47.dll"), "D3DCompile")));
    D3D11_SAMPLER_DESC s = {};   // as the output sets them up
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; s.ComparisonFunc = D3D11_COMPARISON_ALWAYS; s.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11SamplerState *samplers[2] = {};
    s.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT; d.d3ddevice->CreateSamplerState(&s, &samplers[0]);
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; d.d3ddevice->CreateSamplerState(&s, &samplers[1]);
    d.d3dcontext->PSSetSamplers(0, 2, samplers);
    TestCurve();
    TestLimiter();
    std::printf(fails ? "pm_hdr_test: %d FAILED\n" : "pm_hdr_test: passed\n", fails);
    return fails ? 1 : 0;
}
