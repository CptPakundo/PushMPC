// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC: SDR to HDR in the Direct3D 11 video output fork (see pm_hdr_d3d11.h).
#include <vlc_common.h>
#include <vlc_fourcc.h>
#include <vlc_input.h>
#include <vlc_playlist.h>
#include <vlc_url.h>
#include "pm_hdr_d3d11.h"
#undef min                      // windows.h's (the build force-includes winsock2.h)
#undef max
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include "../../../../../src/vlc_owned.h"
#include "pm_bridge_d3d11.h"
#include "pm_sdr_curve_hlsli.h"   // generated from engine/shaders/sdr_curve.hlsli
#include "../../../../../../../base/utf8.h"
#include "../../../../../../../logic/auto/plan_types.h"   // CodecEfficiency
#include "../../../../../../../logic/content/bit_rate.h"
#include "../../../../../../../logic/hdr/mastering.h"
#include "../../../../../../../logic/hdr/sdr_curve.h"
#include "../../../../../../../logic/number.h"
#include "../../../../../../../platform/store/settings_watch.h"   // StoredWatch, ChangeWatch

using Microsoft::WRL::ComPtr;
using pm::hdr::SdrCurve;

// The picture as the limiter sees it: kW x kH samples, averaged to one by the mip chain (powers of two: every sample counts the same); about the
// density of the core's own sums at 1080 lines (one pixel in 8 x 8)
static constexpr unsigned kW = 256, kH = 128, kMips = 9;
static constexpr int kColours = 3;
// the last pass: what lies over the film (t1) over the film as it is in the window (t0). Where nothing lies the film stays, to the bit; no dither: the film has its own
static constexpr char kLay[] = "Texture2D PmFilm : register(t0);\nTexture2D PmOver : register(t1);\n"
    "float4 main(float4 at : SV_POSITION) : SV_TARGET { const int3 p = int3(at.xy, 0); const float4 o = PmOver.Load(p); if (o.a <= 0) discard; return float4(CurveUnder(PmFilm.Load(p).rgb, o, PmA(0)), 1); }\n";
static constexpr int kReads = 3;                         // averages on their way back
// a half float of that small picture (never negative)
static float OfHalf(uint16_t h)
{
    constexpr int kExponent = 31, kMantissa = 1023, kOneMore = 1024, kScale = 25;
    const int e = h >> 10 & kExponent, m = h & kMantissa;
    return h & 0x8000 ? 0.0f : std::ldexp(float(e ? m + kOneMore : m), (e ? e : 1) - kScale);
}

struct pm_hdr {
    SdrCurve c;
    pm::hdr::CurveLimiter limiter;
    std::string curve, sums, overlay;
    ComPtr<ID3D11PixelShader> shader, lay;
    ComPtr<ID3D11Texture2D> tiny, read[kReads];
    ComPtr<ID3D11RenderTargetView> view;
    ComPtr<ID3D11ShaderResourceView> mips;
    mtime_t at[kReads] = {}, last = VLC_TS_INVALID;   // the picture whose average read[i] holds (VLC_TS_INVALID: none)
    int next = 0;
    // what lies over the film, in the window's size, and the film under it; made with the first
    ComPtr<ID3D11Texture2D> under;
    ComPtr<ID3D11ShaderResourceView> underRead, overRead;
    ComPtr<ID3D11RenderTargetView> over;
    ComPtr<ID3D11BlendState> adds, was;   // adds up what is covered; was: VLC's, meanwhile
    bool said = false;
    // the curve's text with its numbers; the gain alone is the shader's constant
    std::string Text(const char *body) const
    {
        const std::string n = pm::Printed("static const float4 kPmB = float4(%.9g, %.9g, 1, 0);\nfloat4 PmA(float gain) { return float4(%.9g, %.9g, gain, %.9g); }\n",
                                          SdrCurve::p, SdrCurve::mix, c.gamma, c.white, SdrCurve::t);
        return std::string(k_pm_sdr_curve_hlsli) + n + "float3 PmCurve(float3 sdr, float2 at, float gain) { " + body + " }\n";
    }
};

// what the bridge takes as h264_bits for the file being played: 0 for anything but a local file, and in a program that embeds VLC (it has no playlist)
static double PlayedBits(vlc_object_t *o)
{
    while (o && std::strcmp(o->obj.object_type, "playlist")) o = o->obj.parent;
    input_thread_t *in = o ? playlist_CurrentInput(reinterpret_cast<playlist_t *>(o)) : nullptr;
    if (!in) return 0;
    input_item_t *item = input_GetItem(in);   // the input's own
    vlc_fourcc_t codec = 0;
    vlc_mutex_lock(&item->lock);
    for (int i = 0; i < item->i_es && !codec; ++i) if (item->es[i]->i_cat == VIDEO_ES) codec = item->es[i]->i_codec;
    vlc_mutex_unlock(&item->lock);
    const double seconds = double(input_item_GetDuration(item)) / CLOCK_FREQ;
    char *uri = input_item_GetURI(item), *path = uri ? vlc_uri2path(uri) : nullptr;
    WIN32_FILE_ATTRIBUTE_DATA a = {};
    const bool file = path && GetFileAttributesExW(pm::stored::Wide(path).c_str(), GetFileExInfoStandard, &a);
    VlcFree(path); VlcFree(uri);
    vlc_object_release(in);
    ULARGE_INTEGER n; n.LowPart = a.nFileSizeLow; n.HighPart = a.nFileSizeHigh;
    return file ? pm::content::FileVideoBits(double(n.QuadPart), seconds) * pm::CodecEfficiency(codec) : 0;
}

static bool IsHdr(const video_format_t *src) { return src->transfer == TRANSFER_FUNC_SMPTE_ST2084 || src->transfer == TRANSFER_FUNC_HLG; }

struct pm_watch {
    struct Screen { std::wstring name; bool hdr = false; uint32_t w = 0, h = 0; bool operator==(const Screen &) const = default; };
    HWND window; bool asks;
    pm::StoredWatch set{ pm::kRoutePcBridgeSr };
    pm::ChangeWatch<Screen> screen;
    Screen Now() const { const pm::ScreenLook l = pmv::LookAt(window); return { l.mi.szDevice, l.d.hdr, l.d.width, l.d.height }; }
};
pm_watch *PM_Watch(const video_format_t *src, HWND window, bool asks)
{
    auto w = std::make_unique<pm_watch>();
    w->window = window; w->asks = asks && !IsHdr(src); w->screen.Start(w->Now());
    return w.release();
}
unsigned PM_News(pm_watch *w)
{
    const pm_watch::Screen was = w->screen.Last(); const bool off = PM_UpscalingOff(w);
    const bool set = w->set.Changed(); (void)w->screen.Look([w] { return w->Now(); }); const pm_watch::Screen &is = w->screen.Last();
    return (w->asks && (set || is.name != was.name || is.hdr != was.hdr) ? PM_NEWS_HDR : 0u) | (is.w != was.w || is.h != was.h ? PM_NEWS_SIZE : 0u) |
           (PM_UpscalingOff(w) != off ? PM_NEWS_UPSCALING : 0u);
}
bool PM_UpscalingOff(const pm_watch *w) { const pm::Settings &s = w->set.Last(); return !s.enable || s.sharper == pm::kOff; }
const pm::Settings &PM_WatchSettings(const pm_watch *w) { return w->set.Last(); }
void PM_WatchEnd(pm_watch *w) { delete w; }

enum pm_hdr_method PM_HdrAsk(vlc_object_t *o, const video_format_t *src, HWND window, bool rtx, pm_hdr **out)
{
    if (IsHdr(src)) return pm_hdr_off;
    std::string why;
    if (pmv::LoadBridge(why) && !pmv::B.fns.hdr) why = "pm_pushcore.dll is older than this output";
    if (!why.empty()) { msg_Info(o, "PushMPC SDR to HDR: not asked for (%s)", why.c_str()); return pm_hdr_off; }
    const vlc_chroma_description_t *chroma = vlc_fourcc_GetChromaDescription(src->i_chroma);
    const int bits = src->i_chroma == VLC_CODEC_D3D11_OPAQUE_10B ? 10 : chroma && chroma->plane_count > 1 ? int(chroma->pixel_bits) : 8;
    pm_pc_cfg cfg = pmv::StreamCfg(o, src, bits);
    cfg.sr = 1; pmv::ScreenOf(window, cfg.out_width, cfg.out_height);   // the output's row of the route data
    cfg.window = window; cfg.rtx_hdr = rtx ? 1 : 0;
    cfg.h264_bits = PlayedBits(o);
    pm_pc_hdr_info i = { sizeof(i), PM_PC_HDR_OFF, 0, 0, 0, 0 };
    char said[256] = "";
    if (pmv::B.fns.hdr(&cfg, &i, said, sizeof(said)) < 0) i.method = PM_PC_HDR_OFF;
    msg_Info(o, "PushMPC SDR to HDR: %s", said);
    if (i.method != PM_PC_HDR_CURVE && i.method != PM_PC_HDR_RTX) return pm_hdr_off;
    if (i.method == PM_PC_HDR_RTX) i.gain = i.average = 0;   // the film's light is RTX Video HDR's own
    *out = PM_HdrCreate(&i);
    return i.method == PM_PC_HDR_RTX ? pm_hdr_rtx : pm_hdr_curve;
}
pm_hdr *PM_HdrCreate(const pm_pc_hdr_info *i)
{
    auto h = std::make_unique<pm_hdr>();
    h->c.gamma = i->gamma; h->c.white = i->white; h->c.gain = i->gain; h->c.average = i->average;
    h->curve = h->Text("return saturate(SdrCurve(sdr, PmA(gain), kPmB) + Dither3(uint2(at)) / 1023.0);");
    h->sums = h->Text("return (SdrCurveSums(saturate(sdr), PmA(1), kPmB) - 0.5) / 1024.0;");
    h->overlay = h->Text("return gain > 0 ? SdrCurve(sdr, PmA(0), kPmB) : sdr;");
    return h.release();
}

void PM_HdrDestroy(pm_hdr *h) { delete h; }
bool PM_HdrSame(const pm_hdr *a, const pm_hdr *b) { return a && b ? a->c == b->c : a == b; }
void PM_HdrDeclare(vlc_object_t *o, const pm_hdr *h, DXGI_HDR_METADATA_HDR10 *m)
{
    const pm::hdr::HdrLight l = pm::hdr::DeclaredLight(h->c.Peak(), h->c.average);
    const auto set = [](UINT16 (&to)[2], const pm::hdr::Xy &at) { constexpr double kUnit = 50000; to[0] = UINT16(std::lround(at.x * kUnit)); to[1] = UINT16(std::lround(at.y * kUnit)); };   // DXGI's units
    constexpr double kMinUnit = 10000;
    const pm::hdr::Primaries &p3 = pm::hdr::kMasterP3;
    set(m->RedPrimary, p3.r); set(m->GreenPrimary, p3.g); set(m->BluePrimary, p3.b); set(m->WhitePoint, pm::hdr::kD65);
    m->MaxMasteringLuminance = l.peak; m->MinMasteringLuminance = UINT(std::lround(pm::hdr::kMinNonZero * kMinUnit));
    m->MaxContentLightLevel = UINT16(l.peak); m->MaxFrameAverageLightLevel = UINT16(l.average);
    msg_Info(o, "PushMPC SDR to HDR: declared as HDR10: MaxCLL %u, MaxFALL %u", l.peak, l.average);
}
const char *PM_HdrCurve(const pm_hdr *h) { return h->curve.c_str(); }
const char *PM_HdrSums(const pm_hdr *h) { return h->sums.c_str(); }
const char *PM_HdrOverlay(const pm_hdr *h) { return h->overlay.c_str(); }
float PM_HdrGain(const pm_hdr *h) { return h->limiter.Gain(h->c); }
pm_hdr_target PM_HdrTarget(const pm_hdr *h) { return { h->shader.Get(), h->view.Get(), { 0, 0, float(kW), float(kH), 0, 1 } }; }

void PM_HdrLimit(vlc_object_t *o, pm_hdr *h, d3d11_device_t *d, ID3D11PixelShader *sums)
{
    ComPtr<ID3D11PixelShader> taken;
    *taken.GetAddressOf() = sums;   // the caller's reference; not Attach: mingw-w64 before 12 takes a second one there, and the device never goes
    h->shader.Reset();
    for (mtime_t &at : h->at) at = VLC_TS_INVALID;
    if (h->c.average <= 0) return;   // the user's: no limiter
    D3D11_TEXTURE2D_DESC t = {};
    t.Width = kW; t.Height = kH; t.MipLevels = kMips; t.ArraySize = 1; t.SampleDesc.Count = 1; t.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE; t.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    D3D11_TEXTURE2D_DESC r = t;
    r.Width = r.Height = r.MipLevels = 1; r.Usage = D3D11_USAGE_STAGING; r.BindFlags = r.MiscFlags = 0; r.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device *dev = d->d3ddevice;
    bool ok = taken && SUCCEEDED(dev->CreateTexture2D(&t, nullptr, h->tiny.ReleaseAndGetAddressOf())) &&
              SUCCEEDED(dev->CreateRenderTargetView(h->tiny.Get(), nullptr, h->view.ReleaseAndGetAddressOf())) &&
              SUCCEEDED(dev->CreateShaderResourceView(h->tiny.Get(), nullptr, h->mips.ReleaseAndGetAddressOf()));
    for (auto &x : h->read) ok = ok && SUCCEEDED(dev->CreateTexture2D(&r, nullptr, x.ReleaseAndGetAddressOf()));
    if (ok) {
        constexpr float kNothing[4] = {};   // new memory may hold anything, and VLC's blending keeps a NaN of it for the whole film
        d->d3dcontext->ClearRenderTargetView(h->view.Get(), kNothing);
        h->shader = taken;
    }
    else msg_Warn(o, "PushMPC SDR to HDR: bright scenes are not limited (the measurement could not be set up)");
}

void PM_HdrDrawn(pm_hdr *h, d3d11_device_t *d, mtime_t date)
{
    ID3D11DeviceContext *ctx = d->d3dcontext;
    mtime_t &at = h->at[h->next];
    ID3D11Texture2D *slot = h->read[h->next].Get();
    if (at != VLC_TS_INVALID) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(slot, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) return;   // not back yet: this picture goes unmeasured
        float mean[kColours];
        for (int i = 0; i < kColours; ++i) mean[i] = OfHalf(static_cast<const uint16_t *>(m.pData)[i]);
        ctx->Unmap(slot, 0);
        h->limiter.TakeAverage(mean, double(at) / CLOCK_FREQ, h->c);
        at = VLC_TS_INVALID;
    }
    if (date == h->last) return;   // the same picture drawn again
    h->last = date;
    ctx->GenerateMips(h->mips.Get());
    ctx->CopySubresourceRegion(slot, 0, 0, 0, 0, h->tiny.Get(), kMips - 1, nullptr);
    at = date;
    h->next = (h->next + 1) % kReads;
}

bool PM_HdrOverlays(vlc_object_t *o, pm_hdr *h, const d3d11_handle_t *compiler, d3d11_device_t *d)
{
    ComPtr<ID3DBlob> code;
    *code.GetAddressOf() = (D3D11_CompileShader)(o, compiler, d, (h->overlay + kLay).c_str(), true);
    D3D11_BLEND_DESC b = {};
    D3D11_RENDER_TARGET_BLEND_DESC &t = b.RenderTarget[0];
    t.BlendEnable = TRUE; t.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL; t.BlendOp = t.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    t.SrcBlend = D3D11_BLEND_SRC_ALPHA; t.SrcBlendAlpha = D3D11_BLEND_ONE; t.DestBlend = t.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    return code && SUCCEEDED(d->d3ddevice->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, h->lay.ReleaseAndGetAddressOf())) &&
           SUCCEEDED(d->d3ddevice->CreateBlendState(&b, h->adds.ReleaseAndGetAddressOf()));
}

ID3D11RenderTargetView *PM_HdrOver(vlc_object_t *o, pm_hdr *h, d3d11_device_t *d, ID3D11RenderTargetView *window)
{
    ComPtr<ID3D11Resource> at; ComPtr<ID3D11Texture2D> picture;
    window->GetResource(&at);
    if (FAILED(at.As(&picture))) return window;
    D3D11_TEXTURE2D_DESC is, had = {};
    picture->GetDesc(&is);
    if (h->under) h->under->GetDesc(&had);
    if (is.Width != had.Width || is.Height != had.Height || is.Format != had.Format) {
        D3D11_TEXTURE2D_DESC t = {};
        t.Width = is.Width; t.Height = is.Height; t.MipLevels = t.ArraySize = 1; t.SampleDesc.Count = 1; t.Format = is.Format; t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ID3D11Device *dev = d->d3ddevice;
        ComPtr<ID3D11Texture2D> over;
        bool ok = SUCCEEDED(dev->CreateTexture2D(&t, nullptr, h->under.ReleaseAndGetAddressOf())) && SUCCEEDED(dev->CreateShaderResourceView(h->under.Get(), nullptr, h->underRead.ReleaseAndGetAddressOf()));
        t.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; t.BindFlags |= D3D11_BIND_RENDER_TARGET;
        ok = ok && SUCCEEDED(dev->CreateTexture2D(&t, nullptr, &over)) && SUCCEEDED(dev->CreateShaderResourceView(over.Get(), nullptr, h->overRead.ReleaseAndGetAddressOf())) &&
             SUCCEEDED(dev->CreateRenderTargetView(over.Get(), nullptr, h->over.ReleaseAndGetAddressOf()));
        if (!ok) {
            h->under.Reset();   // asked for again with the next picture
            if (!h->said) msg_Err(o, "PushMPC SDR to HDR: no memory for the subtitles' own picture: their boxes are too dark");
            h->said = true;
            return window;
        }
    }
    constexpr float kNothing[4] = {};
    FLOAT factor[4]; UINT mask;
    d->d3dcontext->OMGetBlendState(h->was.ReleaseAndGetAddressOf(), factor, &mask);
    d->d3dcontext->OMSetBlendState(h->adds.Get(), nullptr, ~0u);
    d->d3dcontext->ClearRenderTargetView(h->over.Get(), kNothing);
    return h->over.Get();
}

void PM_HdrLay(pm_hdr *h, d3d11_device_t *d, const d3d_quad_t *film, ID3D11RenderTargetView *window)
{
    d->d3dcontext->OMSetBlendState(h->was.Get(), nullptr, ~0u);
    h->was.Reset();
    ComPtr<ID3D11Resource> at;
    window->GetResource(&at);
    d->d3dcontext->CopyResource(h->under.Get(), at.Get());
    D3D11_TEXTURE2D_DESC is;
    h->under->GetDesc(&is);
    d3d_quad_t quad = *film;
    quad.d3dpixelShader = h->lay.Get();
    quad.cropViewport = { 0, 0, float(is.Width), float(is.Height), 0, 1 };
    ID3D11ShaderResourceView *from[D3D11_MAX_SHADER_VIEW] = { h->underRead.Get(), h->overRead.Get() };
    quad.resourceCount = 2;
    D3D11_RenderQuad(d, &quad, from, window);
}
