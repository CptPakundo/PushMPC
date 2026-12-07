// osd_picture (P814b): renders the on-screen status box into a PNG on the CPU, exactly as the filter draws it: the same
// composer (PushMpcOsdText.h), the same width guard and box layout (OsdLayoutFor / OsdMaxAdvance), the same GDI glyph atlas
// (PushMpcOsdAtlas.h) and the shader's sampling (pixel centres, bilinear, clamped; box darkens the picture to 40 %, SDR white
// 0.93). No window. Versions shown are read from files (scripts/engine-pin.json for the engine, the DLSS-G / NGX VSR DLL's file
// version, the adapter's driver), never typed in; an unreadable one shows the name alone.
//   osd_picture <out.png> <width> <height> <change 0|1> [dlssg dll] [vsr dll] [unused] [runtime manifest] [detail 0|1|2]
//               [still.png of width x height, or -] [proof line 0|1] [corner 0|1] [graph seq 0|1|2|4] [--gpu=<PushMpcHlsl.h>]
// P882 --gpu: ALSO renders the REAL shader offscreen (kHlsl read from the given source between the filter's markers, compiled as
// the filter compiles it: D3DCompile "pushmpcfilter", after OsdHlslDefines (OSD-M7b), OPTIMIZATION_LEVEL3; VS + PS_RGB; cbuffer O by the filter's own
// OsdCbFill; t3 from OsdGraphGpuCols; adapter 0, WARP fallback; offscreen texture, no window / swap chain), writes <out>-gpu.png,
// <out>-diff.png (max |diff| over channels x 32) and crops, and prints max-abs / count > 2/255 per region (frame, box, graph A).
#include "../src/PushMpcOsdSources.h"   // OSD-M7b: the Detail view's outside facts (includes PushMpcOsdText.h)
#include "../src/PushMpcOsdAtlas.h"
#include "../src/version.h"
#include "../../logic/json.h"   // OSD-M2: engine-pin.json, the versions' one home
#include <windows.h>
#include <wincodec.h>
#include <dxgi.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <fstream>
#include <memory>
#include <sstream>
#include <cmath>
#include <cstdio>
#include <format>
#include <string>
#include <vector>

using namespace pm;

static std::wstring FileVer(const std::wstring& path, const wchar_t* key)
{
    DWORD dummy = 0; const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size) return {};
    std::vector<BYTE> buf(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data())) return {};
    struct LangCp { WORD lang, cp; }; LangCp* tr = nullptr; UINT trLen = 0;
    std::vector<std::wstring> blocks;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&tr), &trLen) && tr)
        for (UINT i = 0; i < trLen / sizeof(LangCp); ++i) blocks.push_back(std::format(L"{:04x}{:04x}", tr[i].lang, tr[i].cp));
    blocks.push_back(L"040904b0");
    for (const auto& b : blocks) {
        wchar_t* v = nullptr; UINT n = 0;
        if (VerQueryValueW(buf.data(), (L"\\StringFileInfo\\" + b + L"\\" + key).c_str(), reinterpret_cast<void**>(&v), &n) && v && n > 1) return std::wstring(v);
    }
    return {};
}
static void Driver(std::wstring& ver, std::wstring& vendor)
{
    IDXGIFactory1* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f)))) return;
    IDXGIAdapter1* a = nullptr;
    if (SUCCEEDED(f->EnumAdapters1(0, &a))) {   // the primary adapter (the filter reads the one it runs on)
        DXGI_ADAPTER_DESC1 ad{}; a->GetDesc1(&ad);
        LARGE_INTEGER umd{};
        if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
            const unsigned v3 = LOWORD(umd.LowPart), v2 = HIWORD(umd.LowPart);
            ver = ad.VendorId == 0x10DE ? std::format(L"{}.{:02}", (v2 % 10) * 100 + v3 / 100, v3 % 100)
                                        : std::format(L"{}.{}.{}.{}", HIWORD(umd.HighPart), LOWORD(umd.HighPart), v2, v3);
        }
        vendor = ad.VendorId == 0x10DE ? L"NVIDIA" : ad.VendorId == 0x1002 ? L"AMD" : ad.VendorId == 0x8086 ? L"Intel" : L"";
        a->Release();
    }
    f->Release();
}
static bool SavePng(const std::wstring& path, const std::vector<uint8_t>& bgr, UINT w, UINT h)
{
    IWICImagingFactory* fac = nullptr; IWICStream* st = nullptr; IWICBitmapEncoder* enc = nullptr; IWICBitmapFrameEncode* fr = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac)))
           && SUCCEEDED(fac->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE))
           && SUCCEEDED(fac->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache))
           && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(w, h));
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    ok = ok && SUCCEEDED(fr->SetPixelFormat(&pf)) && pf == GUID_WICPixelFormat24bppBGR
            && SUCCEEDED(fr->WritePixels(h, w * 3, UINT(bgr.size()), const_cast<BYTE*>(bgr.data()))) && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    if (fr) fr->Release(); if (enc) enc->Release(); if (st) st->Release(); if (fac) fac->Release();
    return ok;
}
// P864: a still to draw on (read only), converted to 24-bit BGR; it must be exactly w x h
static bool LoadPng(const std::wstring& path, std::vector<uint8_t>& bgr, UINT w, UINT h)
{
    IWICImagingFactory* fac = nullptr; IWICBitmapDecoder* dec = nullptr; IWICBitmapFrameDecode* fr = nullptr; IWICFormatConverter* cv = nullptr;
    UINT iw = 0, ih = 0;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac)))
           && SUCCEEDED(fac->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))
           && SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(&iw, &ih)) && iw == w && ih == h
           && SUCCEEDED(fac->CreateFormatConverter(&cv))
           && SUCCEEDED(cv->Initialize(fr, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom));
    if (ok) { bgr.assign(size_t(w) * h * 3, 0); ok = SUCCEEDED(cv->CopyPixels(nullptr, w * 3, UINT(bgr.size()), bgr.data())); }
    if (cv) cv->Release(); if (fr) fr->Release(); if (dec) dec->Release(); if (fac) fac->Release();
    return ok;
}

// P882: the REAL PS_RGB offscreen. src = PushMpcHlsl.h (kHlsl between its markers, as hlsl_check.py); bg = the BGR
// picture under the box (w x h), out = the BGR result; t3 = the graph columns or nullptr (unbound, as the live filter today).
using Microsoft::WRL::ComPtr;
static bool GpuRender(const std::wstring& src, const OsdCb& cb, const std::vector<uint8_t>& atlas, int aw, const std::vector<OsdGraphGpuCol>* t3,
                      const std::vector<uint8_t>& bg, UINT w, UINT h, std::vector<uint8_t>& out, std::string& dev, const std::wstring& dumpHlsl)
{
    std::ifstream f(src, std::ios::binary); std::stringstream ss; ss << f.rdbuf(); const std::string all = ss.str();
    const std::string m0 = "static const char* kHlsl = R\"(";
    const size_t a = all.find(m0); const size_t b = a == std::string::npos ? a : all.find(")\";", a + m0.size());
    if (a == std::string::npos || b == std::string::npos) { dev = "kHlsl markers not found"; return false; }
    const std::string hlsl = OsdHlslDefines() + all.substr(a + m0.size(), b - a - m0.size());   // OSD-M7b: the size defines, as the filter
    if (!dumpHlsl.empty()) { std::ofstream d(dumpHlsl, std::ios::binary); d << hlsl; }
    ComPtr<ID3D11Device> d3d; ComPtr<ID3D11DeviceContext> ctx;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d3d, nullptr, &ctx);
    bool warp = false;
    if (FAILED(hr)) { warp = true; hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d3d, nullptr, &ctx); }
    if (FAILED(hr)) { dev = "no D3D11 device"; return false; }
    {
        ComPtr<IDXGIDevice> xd; ComPtr<IDXGIAdapter> ad; DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(d3d.As(&xd)) && SUCCEEDED(xd->GetAdapter(&ad)) && SUCCEEDED(ad->GetDesc(&desc))) {
            dev = warp ? "WARP: " : "hardware: ";
            for (const wchar_t* p = desc.Description; *p; ++p) dev += char(*p < 128 ? *p : '?');
        }
    }
    auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& blob) {   // as the filter's Compile / PushMpcFastStart.h
        ComPtr<ID3DBlob> err;
        const HRESULT r = D3DCompile(hlsl.data(), hlsl.size(), "pushmpcfilter", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        if (FAILED(r) && err) printf("shader compile %s: %s\n", entry, (const char*)err->GetBufferPointer());
        return SUCCEEDED(r);
    };
    ComPtr<ID3DBlob> vsb, psb;
    if (!compile("VS", "vs_5_0", vsb) || !compile("PS_RGB", "ps_5_0", psb)) { dev += " (compile failed)"; return false; }
    ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps;
    d3d->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
    d3d->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
    // t0: pushcore's RGBA8 (UNORM, sRGB-encoded values, no _SRGB format), from the BGR still
    std::vector<uint8_t> rgba(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; ++i) { rgba[i * 4] = bg[i * 3 + 2]; rgba[i * 4 + 1] = bg[i * 3 + 1]; rgba[i * 4 + 2] = bg[i * 3]; rgba[i * 4 + 3] = 255; }
    D3D11_TEXTURE2D_DESC td{ w, h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE };
    D3D11_SUBRESOURCE_DATA sd{ rgba.data(), w * 4, 0 };
    ComPtr<ID3D11Texture2D> t0; ComPtr<ID3D11ShaderResourceView> t0v;
    if (FAILED(d3d->CreateTexture2D(&td, &sd, &t0)) || FAILED(d3d->CreateShaderResourceView(t0.Get(), nullptr, &t0v))) { dev += " (t0 failed)"; return false; }
    // t2: the atlas, as the filter's BuildOsdAtlas
    D3D11_TEXTURE2D_DESC ad{ UINT(aw), UINT(kOsdAtlasCellH), 1, 1, DXGI_FORMAT_R8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE };
    D3D11_SUBRESOURCE_DATA asd{ atlas.data(), UINT(aw), 0 };
    ComPtr<ID3D11Texture2D> at; ComPtr<ID3D11ShaderResourceView> atv;
    if (FAILED(d3d->CreateTexture2D(&ad, &asd, &at)) || FAILED(d3d->CreateShaderResourceView(at.Get(), nullptr, &atv))) { dev += " (atlas failed)"; return false; }
    // b5: cbuffer O (the filter: DEFAULT usage, filled by UpdateSubresource)
    D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = UINT(sizeof(OsdCb)); cbd.Usage = D3D11_USAGE_DEFAULT; cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ComPtr<ID3D11Buffer> cbo;
    if (FAILED(d3d->CreateBuffer(&cbd, nullptr, &cbo))) { dev += " (cbuffer failed)"; return false; }
    ctx->UpdateSubresource(cbo.Get(), 0, nullptr, &cb, 0, 0);
    // t3: the graph columns (NEW here: the filter has no upload yet; R4b must match: R32G32B32A32_FLOAT buffer SRV, 3 x cols elements, P901)
    ComPtr<ID3D11Buffer> gb; ComPtr<ID3D11ShaderResourceView> gv;
    if (t3 && !t3->empty()) {
        D3D11_BUFFER_DESC gd{}; gd.ByteWidth = UINT(t3->size() * sizeof(OsdGraphGpuCol)); gd.Usage = D3D11_USAGE_IMMUTABLE; gd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA gsd{ t3->data(), 0, 0 };
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = UINT(t3->size() * (sizeof(OsdGraphGpuCol) / 16));
        if (FAILED(d3d->CreateBuffer(&gd, &gsd, &gb)) || FAILED(d3d->CreateShaderResourceView(gb.Get(), &sv, &gv))) { dev += " (t3 failed)"; return false; }
    }
    // the sampler: the filter's (linear, clamp, MaxLOD max)
    D3D11_SAMPLER_DESC smd{}; smd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smd.AddressU = smd.AddressV = smd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; smd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> smp; d3d->CreateSamplerState(&smd, &smp);
    // the render target: BGRA8 UNORM (the filter's BGRA output), offscreen
    D3D11_TEXTURE2D_DESC rd{ w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET };
    ComPtr<ID3D11Texture2D> rt; ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(d3d->CreateTexture2D(&rd, nullptr, &rt)) || FAILED(d3d->CreateRenderTargetView(rt.Get(), nullptr, &rtv))) { dev += " (target failed)"; return false; }
    // the filter's Draw: viewport w x h, triangle list, no input layout, VS + PS, t0 (+ t2 atlas, t3 graph), s0, b5, default states, Draw(3, 0)
    D3D11_VIEWPORT vp = { 0, 0, float(w), float(h), 0, 1 };
    ID3D11RenderTargetView* r = rtv.Get(); ctx->OMSetRenderTargets(1, &r, nullptr); ctx->RSSetViewports(1, &vp);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->PSSetShader(ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srv[4] = { t0v.Get(), nullptr, atv.Get(), gv.Get() }; ctx->PSSetShaderResources(0, 4, srv);
    ID3D11SamplerState* s = smp.Get(); ctx->PSSetSamplers(0, 1, &s);
    ID3D11Buffer* c = cbo.Get(); ctx->PSSetConstantBuffers(5, 1, &c);
    ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff); ctx->RSSetState(nullptr);
    ctx->Draw(3, 0);
    D3D11_TEXTURE2D_DESC st = rd; st.Usage = D3D11_USAGE_STAGING; st.BindFlags = 0; st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stg;
    if (FAILED(d3d->CreateTexture2D(&st, nullptr, &stg))) { dev += " (staging failed)"; return false; }
    ctx->CopyResource(stg.Get(), rt.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(stg.Get(), 0, D3D11_MAP_READ, 0, &m))) { dev += " (map failed)"; return false; }
    out.assign(size_t(w) * h * 3, 0);
    for (UINT y = 0; y < h; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;   // BGRA -> BGR
        for (UINT x = 0; x < w; ++x) { uint8_t* o = &out[(size_t(y) * w + x) * 3]; o[0] = row[x * 4]; o[1] = row[x * 4 + 1]; o[2] = row[x * 4 + 2]; }
    }
    ctx->Unmap(stg.Get(), 0);
    return true;
}
// P904: the REAL HDR10 output offscreen: CS_RGB2Y416 (kHlsl as GpuRender), bound as the filter's SetComputeConstants / Dispatch for an
// SDR pushcore output (cbuffer S: sdrIn = 1, itmOn = 0, itm2.x = 0 -> PushRgb = SdrToPq): t0 the still as RGBA8, t2 atlas, s0, b1 size,
// b2 S, b5 O (b0 / b3 / b4 unbound: not read on this path), u3 R16G16B16A16_UNORM; out = 4 x uint16 per pixel (R = Cb, G = Y', B = Cr, A)
static bool GpuRenderHdr(const std::wstring& src, const OsdCb& cb, const std::vector<uint8_t>& atlas, int aw, const std::vector<uint8_t>& bg,
                         UINT w, UINT h, std::vector<uint16_t>& out, std::string& dev, const std::vector<OsdGraphGpuCol>* t3 = nullptr)
{
    std::ifstream f(src, std::ios::binary); std::stringstream ss; ss << f.rdbuf(); const std::string all = ss.str();
    const std::string m0 = "static const char* kHlsl = R\"(";
    const size_t a = all.find(m0); const size_t b = a == std::string::npos ? a : all.find(")\";", a + m0.size());
    if (a == std::string::npos || b == std::string::npos) { dev = "kHlsl markers not found"; return false; }
    const std::string hlsl = OsdHlslDefines() + all.substr(a + m0.size(), b - a - m0.size());   // OSD-M7b: the size defines, as the filter
    ComPtr<ID3D11Device> d3d; ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d3d, nullptr, &ctx))) { dev = "no hardware D3D11 device"; return false; }
    ComPtr<ID3DBlob> csb, err;
    if (FAILED(D3DCompile(hlsl.data(), hlsl.size(), "pushmpcfilter", nullptr, nullptr, "CS_RGB2Y416", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &csb, &err))) {
        if (err) printf("shader compile CS_RGB2Y416: %s\n", (const char*)err->GetBufferPointer());
        dev = "CS compile failed"; return false;
    }
    ComPtr<ID3D11ComputeShader> cs; d3d->CreateComputeShader(csb->GetBufferPointer(), csb->GetBufferSize(), nullptr, &cs);
    std::vector<uint8_t> rgba(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; ++i) { rgba[i * 4] = bg[i * 3 + 2]; rgba[i * 4 + 1] = bg[i * 3 + 1]; rgba[i * 4 + 2] = bg[i * 3]; rgba[i * 4 + 3] = 255; }
    D3D11_TEXTURE2D_DESC td{ w, h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE };
    D3D11_SUBRESOURCE_DATA sd{ rgba.data(), w * 4, 0 };
    ComPtr<ID3D11Texture2D> t0; ComPtr<ID3D11ShaderResourceView> t0v;
    if (FAILED(d3d->CreateTexture2D(&td, &sd, &t0)) || FAILED(d3d->CreateShaderResourceView(t0.Get(), nullptr, &t0v))) { dev = "t0 failed"; return false; }
    D3D11_TEXTURE2D_DESC ad{ UINT(aw), UINT(kOsdAtlasCellH), 1, 1, DXGI_FORMAT_R8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE };
    D3D11_SUBRESOURCE_DATA asd{ atlas.data(), UINT(aw), 0 };
    ComPtr<ID3D11Texture2D> at; ComPtr<ID3D11ShaderResourceView> atv;
    if (FAILED(d3d->CreateTexture2D(&ad, &asd, &at)) || FAILED(d3d->CreateShaderResourceView(at.Get(), nullptr, &atv))) { dev = "atlas failed"; return false; }
    auto cbuf = [&](const void* data, UINT bytes, ComPtr<ID3D11Buffer>& o) {
        D3D11_BUFFER_DESC d{}; d.ByteWidth = bytes; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(d3d->CreateBuffer(&d, nullptr, &o))) return false;
        ctx->UpdateSubresource(o.Get(), 0, nullptr, data, 0, 0); return true;
    };
    const UINT size[4] = { w, h, 0, 0 };
    struct { UINT w, h; float codeScale, sdrIn, srcSdr, dvP5, dvNorm, itmOn; float itm0[4], itm1[4], itm2[4]; } s{};
    static_assert(sizeof(s) == 80, "cbuffer S: 80 bytes");
    s.w = w; s.h = h; s.codeScale = 255.0f * 4.0f; s.sdrIn = 1.0f; s.dvNorm = 1.0f;
    ComPtr<ID3D11Buffer> b1, b2, b5;
    if (!cbuf(size, 16, b1) || !cbuf(&s, 80, b2) || !cbuf(&cb, UINT(sizeof(OsdCb)), b5)) { dev = "cbuffer failed"; return false; }
    D3D11_SAMPLER_DESC smd{}; smd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smd.AddressU = smd.AddressV = smd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; smd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> smp; d3d->CreateSamplerState(&smd, &smp);
    D3D11_TEXTURE2D_DESC od{ w, h, 1, 1, DXGI_FORMAT_R16G16B16A16_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS };
    ComPtr<ID3D11Texture2D> ot; ComPtr<ID3D11UnorderedAccessView> ou;
    if (FAILED(d3d->CreateTexture2D(&od, nullptr, &ot)) || FAILED(d3d->CreateUnorderedAccessView(ot.Get(), nullptr, &ou))) { dev = "u3 failed"; return false; }
    ID3D11Buffer* cbs[6] = { nullptr, b1.Get(), b2.Get(), nullptr, nullptr, b5.Get() }; ctx->CSSetConstantBuffers(0, 6, cbs);
    // P905: t3 the graph columns at CS slot 3, as the filter's SetComputeConstants (same buffer layout as GpuRender's t3)
    ComPtr<ID3D11Buffer> gb; ComPtr<ID3D11ShaderResourceView> gv;
    if (t3 && !t3->empty()) {
        D3D11_BUFFER_DESC gd{}; gd.ByteWidth = UINT(t3->size() * sizeof(OsdGraphGpuCol)); gd.Usage = D3D11_USAGE_IMMUTABLE; gd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA gsd{ t3->data(), 0, 0 };
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = UINT(t3->size() * (sizeof(OsdGraphGpuCol) / 16));
        if (FAILED(d3d->CreateBuffer(&gd, &gsd, &gb)) || FAILED(d3d->CreateShaderResourceView(gb.Get(), &sv, &gv))) { dev = "t3 failed"; return false; }
    }
    ID3D11ShaderResourceView* srv[4] = { t0v.Get(), nullptr, atv.Get(), gv.Get() }; ctx->CSSetShaderResources(0, 4, srv);
    ID3D11SamplerState* sp = smp.Get(); ctx->CSSetSamplers(0, 1, &sp);
    ID3D11UnorderedAccessView* u = ou.Get(); ctx->CSSetUnorderedAccessViews(3, 1, &u, nullptr);
    ctx->CSSetShader(cs.Get(), nullptr, 0);
    ctx->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    D3D11_TEXTURE2D_DESC st = od; st.Usage = D3D11_USAGE_STAGING; st.BindFlags = 0; st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stg;
    if (FAILED(d3d->CreateTexture2D(&st, nullptr, &stg))) { dev = "staging failed"; return false; }
    ctx->CopyResource(stg.Get(), ot.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(stg.Get(), 0, D3D11_MAP_READ, 0, &m))) { dev = "map failed"; return false; }
    out.assign(size_t(w) * h * 4, 0);
    for (UINT y = 0; y < h; ++y) std::memcpy(&out[size_t(y) * w * 4], static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 8);
    ctx->Unmap(stg.Get(), 0);
    dev = "hardware";
    return true;
}
// P904: the CPU PQ mirror (double, the shader's literal constants)
static double PqOetfD(double y) { const double p = std::pow(std::max(y, 0.0), 0.1593017578125); return std::pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375); }
static double PqEotfD(double e) { const double p = std::pow(std::clamp(e, 0.0, 1.0), 1.0 / 78.84375); return std::pow(std::max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578125); }
static const double kM709to2020[9] = { 0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956 };
static const double kM2020to709[9] = { 1.6605, -0.5876, -0.0728, -0.1246, 1.1329, -0.0083, -0.0182, -0.1006, 1.1187 };
static void Mul3(const double* m, const double* v, double* o) { for (int r = 0; r < 3; ++r) o[r] = m[r * 3] * v[0] + m[r * 3 + 1] * v[1] + m[r * 3 + 2] * v[2]; }
static void Enc2020D(const double* c, double* codes)   // R'G'B' PQ -> 10-bit studio Y, Cb, Cr (float, unrounded)
{
    const double y = c[0] * 0.2627 + c[1] * 0.6780 + c[2] * 0.0593;
    codes[0] = 64.0 + 876.0 * y; codes[1] = 512.0 + 896.0 * (c[2] - y) / 1.8814; codes[2] = 512.0 + 896.0 * (c[0] - y) / 1.4746;
}
static void DecodeY416A(const uint16_t* q, float nits[3])   // decode path A: closed form; q = (Cb, Y', Cr, A) 16-bit -> BT.2020 RGB nits
{
    const double Y = (q[1] / 64.0 - 64.0) / 876.0, Cb = (q[0] / 64.0 - 512.0) / 896.0, Cr = (q[2] / 64.0 - 512.0) / 896.0;
    const double R = Y + 1.4746 * Cr, B = Y + 1.8814 * Cb, G = (Y - 0.2627 * R - 0.0593 * B) / 0.6780;
    nits[0] = float(PqEotfD(R) * 10000.0); nits[1] = float(PqEotfD(G) * 10000.0); nits[2] = float(PqEotfD(B) * 10000.0);
}

int wmain(int argc, wchar_t** argv)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    if (argc < 5) { wprintf(L"usage: osd_picture <out.png> <width> <height> <change 0|1> [dlssg dll] [vsr dll] [pushcore dll]\n"); return 2; }
    const std::wstring out = argv[1];
    const UINT w = UINT(_wtoi(argv[2])), h = UINT(_wtoi(argv[3]));
    const bool withChange = _wtoi(argv[4]) != 0;
    const std::wstring dlssg = argc > 5 ? argv[5] : L"", vsr = argc > 6 ? argv[6] : L"";   // argument 7 (pushcore dll) is no longer read: the engine comes from engine-pin.json
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // what runs: 3x DLSS Frame Generation + RTX Video Super Resolution level 4 on a 23.976 fps film (72 fps out), SDR to HDR
    Gpu nv; nv.family = kRtx50;
    OsdState now; now.fg = true; now.fgMethod = FgMethod::Dlssg; now.multiplier = 3; now.fgQuality = 0;
    // the filter's FileVersionString(path, nullptr) order: ProductVersion, then FileVersion
    auto anyVer = [](const std::wstring& p) { if (p.empty()) return std::wstring(); std::wstring v = FileVer(p, L"ProductVersion"); return v.empty() ? FileVer(p, L"FileVersion") : v; };
    now.fgVersion = anyVer(dlssg);
    now.sr = true; now.srMethod = Upscaler::Rtx; now.srLevel = 4; now.srVersion = anyVer(vsr);
    now.hdr = true;
    OsdVersions ver; ver.pushmpc = L"" PUSHMPC_VERSION_STR;
    // OSD-M2: the engine name and the PushFPS layer come from their one home, scripts/engine-pin.json (the installer writes the
    // same two values into the core manifest the filter reads), so the sample cannot go stale; the runtime: its manifest's
    // version= (argument 8)
    auto manifestKey = [](const std::wstring& file, const std::wstring& key) {
        FILE* f = nullptr; std::wstring v;
        if (_wfopen_s(&f, file.c_str(), L"rt") || !f) return v;
        char line[1024];
        while (fgets(line, sizeof line, f)) {
            std::string s(line); while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            const std::string k(key.begin(), key.end());
            if (s.rfind(k + "=", 0) == 0) { const std::string x = s.substr(k.size() + 1); v.assign(x.begin(), x.end()); break; }
        }
        fclose(f); return v;
    };
    {
        std::ifstream pf(PM_ENGINE_PIN, std::ios::binary); std::stringstream ss; ss << pf.rdbuf();
        pm::JValue pin; std::string err;
        if (pm::JsonParse(ss.str(), pin, err)) {
            // the PushFPS layer's version = pushfpsLayer.tag without its "v" (as scripts/pushmpc-install.ps1 writes pushfps-layer=)
            const JValue* pl = pin.get("pushfpsLayer");
            std::string pv = pl ? pl->str("tag") : std::string(); if (pv.starts_with("v")) pv.erase(0, 1);
            const std::string en = pin.str("engineName");
            ver.engine.assign(en.begin(), en.end()); ver.pushfpsLayer.assign(pv.begin(), pv.end());
        } else wprintf(L"engine-pin.json not read (%hs): the engine shows no version\n", err.c_str());
    }
    if (argc > 8) ver.runtime = manifestKey(argv[8], L"version");
    Driver(ver.driver, ver.driverVendor);
    // P846: ONE story feeds every line: a 1080p 23.976 fps SDR film at 3x to 4K, HDR out -> output 71.9 fps (line 1 "72 fps")
    const double srcFps = 23.976, outFps = srcFps * now.multiplier;
    // P836: argument 9 = Detail (0 Basic, 1 Detailed, 2 Detailed + stats). No playback here: the Auto now / video / stats inputs
    // below are FIXED SAMPLES (a 1080p 23.976 fps SDR film at 3x to 4K, HDR out); the versions and the driver above are real reads.
    const int detailArg = argc > 9 ? _wtoi(argv[9]) : 0;
    const OsdDetail detail = detailArg >= 2 ? OsdDetail::Stats : detailArg == 1 ? OsdDetail::Detailed : OsdDetail::Basic;
    // P867: the stats sample through the redesign's rows (named windows, no Display row); the same 3 late + 2 dropped feed the
    // Detailed drops row, the amber dot and the measured rate
    std::vector<std::vector<OsdSeg>> statsRows;
    {
        OsdStats st; st.inFps = srcFps; st.cadence = OsdCadence(srcFps, false, false); st.format = L"NV12"; st.outFps = outFps; st.queue = 2; st.gpuMs = 9.4;
        st.intervalMs = 1000.0 / srcFps; st.targetMs = 1000.0 / outFps;
        for (int i = 0; i < 143; ++i) st.intervalsMs.push_back(i == 60 ? 27.8 : i == 110 ? 20.9 : 13.9);
        st.late = 3; st.dropGen = 2; st.dropReal = 0; st.skippedIn = 0; st.rdrDrawn = 41210; st.rdrDropped = 1;
        ProbeStats ps; ps.frames = 24;   // OSD-M7f: the renderer's present timing at its widest real words (all three values, n of N)
        for (int i = 0; i < 24; ++i) { ps.interval.Add(41.7f); ps.draw.Add(2.7f); if (i < 23) ps.offset.Add(10.3f); }
        st.rdrTiming = OsdRendererTiming(ps);
        statsRows = OsdStatsRows(st);
    }
    if (detail != OsdDetail::Basic) printf("detail %d: the Auto now / video / stats values are fixed samples; versions and driver are real reads\n", int(detail));

    std::vector<uint8_t> atlas; int aw = 0; float glyph[kOsdAtlasGlyphs][2] = {};
    if (!BuildOsdAtlasBits(atlas, aw, glyph)) { wprintf(L"FAIL: no atlas\n"); return 3; }
    const float cellH = float(kOsdAtlasCellH), scale = OsdScale(h, cellH);
    // P865: the redesign's composer (headline, label / value rows, change row last). Same fixed sample story; the 10 s window had
    // 2 dropped frames (the facts sample), so the status dot and the measured rate show amber. Basic: Versions shown (the first 5 s).
    OsdLinesV2In v2;
    {
        OsdHeadIn hi; hi.st = now; hi.srcFps = srcFps; hi.outFps = outFps; hi.measuredFps = 71.9; hi.late10s = true;
        hi.st.hdr = OsdSdrToHdrOn(true, true, now.hdr);   // P871: the sample is an HDR source into HDR -> no SDR->HDR in the headline (the filter's rule)
        v2.head = OsdHeadlineSegments(hi, nv);
        if (withChange) { OsdState was = now; was.multiplier = 4; v2.change = OsdChangeRowSegments(was, now, nv, OsdWhy::GpuOver); }
        v2.versions = OsdVersionsRow(ver); v2.versionsInBasic = true;
        OsdFacts f; f.srcW = 1920; f.srcH = 1080; f.srcFps = srcFps; f.cadence = OsdCadence(srcFps, false, false);
        f.outW = 3840; f.outH = 2160; f.picture = L"live action";
        f.hdrIn = true; f.hdrOut = true; f.format = L"P010";   // P869: sample HDR pass-through (Picture row), decoder format (Video row); OSD-M7b: no peak (no source yet)
        f.sdrToHdr = hi.st.hdr;   // P871: the same bool as the headline
        // P867: no "measuring the GPU time" next to a measured GPU row (advisor on P865); the picture check names the verdict
        const std::vector<std::wstring> ph = OsdNowPhrases({ { OsdNow::UpgradeCheck }, { OsdNow::PictureCheck, 3, 5, L"live action" } });
        // OSD-M7b: the outside facts, sample values at their widest (the widest decoder word of the LAV table)
        // OSD-M7e: the display's brightness (peak 1000, full-frame 250, min 0.0005 nits) and a 4000-nit master: the display tone-maps;
        // argument 11 = 2: MPC-VR's tone map runs (Spline at 1000 nits), so both mapping wordings can be pictured
        OsdSources os; os.refreshHz = 240; os.displayBits = 10; os.hdrKnown = os.displayHdr = true; os.vrrKnown = true; os.vrr = true;
        os.destW = 2560; os.destH = 1440; os.decoding = L"software decoding"; os.matrix = 4; os.range = 2; os.transfer = 15; os.sideRead = true;
        os.dvProfile = 8; os.masteringNits = 4000; os.maxCll = 4000; os.maxFall = 400; os.peakNits = 1000; os.fullFrameNits = 250; os.minNits = 0.0005f;
        if (argc > 11 && _wtoi(argv[11]) == 2) { os.vrToneMapType = 7; os.vrToneMapNits = 1000; }
        v2.hdr = OsdHdrRow(os, true); v2.display = OsdDisplayRow(os);
        v2.video = OsdVideoRow(f, os); v2.gpu = OsdGpuRow(9.4, 1000.0 / srcFps); v2.autoNow = OsdAutoNowRow(ph); v2.picture = OsdPictureRow(f.picture, ph, OsdHdrText(f, os));
        v2.drops = OsdDropsRow(3, 2, 0, 0);
        v2.stats = statsRows;
    }
    std::vector<std::vector<OsdSeg>> segLines = OsdLinesV2(detail, v2);
    for (const wchar_t* name : { L"PushMPC GPU", L"Auto now", L"Versions", L"Delivery", L"Frames", L"Renderer" }) {   // every label ends before the label column
        const float lab = [&] { float x = 0; for (wchar_t ch : std::wstring(name)) x += glyph[OsdGlyphIndex(ch)][1]; return x; }();
        printf("label check: '%ls' %.1f < column %.1f atlas px: %s\n", name, lab, float(kOsdLabelCol) * glyph[OsdGlyphIndex(L'M')][1],
               lab < float(kOsdLabelCol) * glyph[OsdGlyphIndex(L'M')][1] ? "OK" : "FAIL");
    }
    // P864 argument 11 = 1: a PLUMBING PROOF line (not the redesign's layout): every new glyph in every palette colour, so the
    // picture shows the atlas marks and the colour path end to end
    if (argc > 11 && _wtoi(argv[11]) == 1)
        segLines.insert(segLines.begin(), std::vector<OsdSeg>{
            { std::wstring(1, kOsdDot) + L" fine", L"", L"" }, { std::wstring(1, kOsdDown) + L" stepped down", L"", L"", false, OsdCol::Warn },
            { L"! error", L"", L"", false, OsdCol::Bad }, { std::wstring(1, kOsdBusy) + L" checking", L"", L"", false, OsdCol::Busy },
            { std::wstring(1, kOsdUp) + L" up", L"", L"" }, { L"label", L"", L"", false, OsdCol::Dim }, { L"off", L"", L"", false, OsdCol::Off },
            { L"graph line", L"", L"", false, OsdCol::Line }, { L"red second", L"", L"", false, OsdCol::Mark },   // G2: the graph inks
            { L"3840" + std::wstring(1, kOsdTimes) + L"2160", L"", L"" } });
    const std::vector<std::wstring> lines = FitOsdLines(segLines, [&](wchar_t ch) { return double(glyph[OsdGlyphIndex(ch)][1] * scale); },
                                                        OsdMaxAdvance(w, h, cellH), kOsdCbLines);
    const bool rightCorner = argc > 12 && _wtoi(argv[12]) == 1;   // P873 argument 12: 1 = the top-right corner setting (0 / none = top-left)
    // P879 argument 13: graph A sequence (design-graphs.md section 4): 0 / none = no graph; 1 steady 72 fps +-0.2 ms; 2 = 1 + three
    // 27.8 ms spikes + one dropped generated + one dropped real frame (each drop also leaves a 27.8 ms interval: the frame is not
    // delivered); 4 = 240 fps with one 12.5 ms spike. Window 4 s, QPC 1e7, now = 4 s, display refresh 240 Hz (the amber rule).
    // Deterministic jitter (sin), frames from before the window so the pre-window value is held into the left edge.
    const int graphSeq = argc > 13 ? _wtoi(argv[13]) : 0;
    // P907: PM_P907_LATCH=1 (graph on, non-live arms): the box width latch (OsdWidthLatch, as the filter's FillOsd runs it): the
    // Auto now row replaced by a short text, then a long one, then the real lines (shorter); the third layout is drawn (GPU and CPU
    // mirror alike) and must keep the second's width
    float latchMin = 0.0f, latchNatH = 0.0f, latchW2 = 0.0f;
    // G5: seq 10 = the stacked Stats box: seq 9's per-frame line (mode 2) in the top graph + seq 8's 90 s line (mode 1) below it
    const bool stacked = graphSeq == 10;
    // G4: layout C's per-frame frame-time line (mode 2), the P910 mock's data: real frames at (k + 0.5) / 23.976 + 0.15 ms x sin, two
    // generated between (targetUs 13903); FG off (real only, targetUs 41708) after real frames in s 33 / 34; one missed real frame
    // (slot j 5) in s 36 (its output slots stay empty: one 55.6 ms interval); now = 37 s, window 33 .. 37 s. OSD-M5: built before the
    // layout (seq 10's box width follows its stats line, OsdStatsMinW, as OsdCbFillLive); PM_OSD_SMOOTH=1 = no FG-off, no missed frame
    // OSD-M6: wideMin = the full data's stats minimum (seq 10): the latch arm keeps it first, so smooth data shows the box staying wide
    std::vector<OsdFrameSample> fr9; float statsMin = 0.0f, wideMin = 0.0f;
    if (graphSeq == 9 || stacked) {
        char pv[8] = {}; size_t pn = 0; const bool smooth0 = getenv_s(&pn, pv, sizeof pv, "PM_OSD_SMOOTH") == 0 && pn > 1 && pv[0] == '1';
        const double F = 1e7, src = 24000.0 / 1001.0; const int64_t B0 = 1000000000;
        for (const bool smooth : { false, smooth0 }) {
        fr9.clear();
        std::vector<double> real; int lastS = -1, j = 0;
        for (int k = 0; ; ++k) {
            const double t = (k + 0.5) / src + 0.00015 * std::sin(k * 2.39996);
            if (t >= 38.0) break;
            const int S = int(t); j = S == lastS ? j + 1 : 0; lastS = S;
            if (!smooth && S == 36 && j == 5) continue;
            real.push_back(t);
        }
        auto add = [&](double t, uint32_t tgtUs, uint8_t kind) { if (t > 37.0) return; OsdFrameSample s; s.qpc = B0 + std::llround(t * F); s.targetUs = tgtUs; s.kind = kind; fr9.push_back(s); };
        for (size_t r = 0; r < real.size(); ++r) {
            const double a = real[r]; const bool fgOff = !smooth && (int(a) == 33 || int(a) == 34);
            add(a, fgOff ? 41708u : 13903u, kOsdFrReal);
            if (fgOff || r + 1 == real.size()) continue;
            for (int g = 1; g <= 2; ++g) add(a + g / (src * 3.0), 13903u, kOsdFrGen);
        }
        if (stacked) statsMin = OsdStatsMinW(OsdPaceStatsFor(fr9, B0 + std::llround(37.0 * F), F), glyph, cellH, w, h);
        if (!smooth) wideMin = statsMin;
        }
        if (stacked) printf("stats min width (gutter + stats line) %.4f px%s; full data %.4f px\n", statsMin, smooth0 ? " (smooth data)" : "", wideMin);
    }
    {
        char pv[8] = {}; size_t pn = 0;
        if (graphSeq > 0 && getenv_s(&pn, pv, sizeof pv, "PM_P907_LATCH") == 0 && pn > 1 && pv[0] == '1') {
            size_t row = lines.size();
            for (size_t i = 0; i < lines.size(); ++i) if (lines[i].find(L"Auto now") != std::wstring::npos) { row = i; break; }
            if (row == lines.size()) printf("LATCH arm: no Auto now row (FAIL)\n");
            else {
                // G11: the latch's own calls use the drawn layout's graph height + stacked flag (seq 10: the stacked block, as the
                // filter's OsdCbFillLive passes them), so call1 / call2 mirror the live stacked layout
                OsdWidthLatch wl; std::vector<std::wstring> v = lines; const float gh = stacked ? OsdGraphStackH(h) : OsdGraphBlockH(h);
                wl.Min(0, w, h); wl.Keep(std::max(statsMin, wideMin));   // OSD-M5/M6: the stats minimum (the full data first: wider numbers earlier)
                v[row] = L"Auto now: short"; const OsdLayout l1 = OsdLayoutFor(v, glyph, cellH, w, h, rightCorner, gh, wl.Min(0, w, h), stacked); wl.Keep(l1.contentW);
                // P908: call 2 = the real lines with a long but realistic Auto now row (two phrases, the row's own cap), passed
                // through the real width guard (FitOsdLines at OsdMaxAdvance), so the latched width stays inside the output
                OsdLinesV2In v2b = v2;
                v2b.autoNow = OsdAutoNowRow({ OsdNowText({ OsdNow::FgLevel2 }), L"checking the picture again: live action, 3 of 5 windows measured, film grain kept" });
                const double maxAdv = OsdMaxAdvance(w, h, cellH);
                const std::vector<std::wstring> v2l = FitOsdLines(OsdLinesV2(detail, v2b), [&](wchar_t ch) { return double(glyph[OsdGlyphIndex(ch)][1] * scale); }, maxAdv, kOsdCbLines);
                float lineMax = 0.0f; for (const auto& s : v2l) lineMax = std::max(lineMax, OsdLayoutFor({ s }, glyph, cellH, w, h).contentW);
                const OsdLayout l2 = OsdLayoutFor(v2l, glyph, cellH, w, h, rightCorner, gh, wl.Min(0, w, h), stacked); wl.Keep(l2.contentW);
                latchMin = wl.Min(0, w, h); latchW2 = l2.box[2] - l2.box[0];
                const OsdLayout nat = OsdLayoutFor(lines, glyph, cellH, w, h, rightCorner, gh, 0.0f, stacked); latchNatH = nat.box[3] - nat.box[1];
                printf("LATCH arm: box width call1 %.4f call2 %.4f (call2 > call1: %s); call3 natural %.4f, latched min %.4f; graph cols %d %d %d\n",
                       l1.box[2] - l1.box[0], l2.box[2] - l2.box[0], l2.box[2] - l2.box[0] > l1.box[2] - l1.box[0] ? "yes" : "NO",
                       nat.box[2] - nat.box[0], latchMin, l1.graphCols, l2.graphCols, nat.graphCols);
                printf("LATCH arm P908: guarded lines %zu, widest line %.4f <= max advance %.4f: %s; call2 contentW %.4f > graph block %.4f: %s; call2 box right %.4f <= output %u: %s\n",
                       v2l.size(), lineMax, maxAdv, double(lineMax) <= maxAdv ? "yes" : "NO", l2.contentW, l1.contentW, l2.contentW > l1.contentW ? "yes" : "NO",
                       l2.box[2], w, l2.box[2] <= float(w) ? "yes" : "NO");
                for (const auto& s : v2l) if (s.find(L"Auto now") != std::wstring::npos) printf("LATCH arm P908: call2 Auto now row: %ls\n", s.c_str());
            }
        }
    }
    OsdLayout lo = OsdLayoutFor(lines, glyph, cellH, w, h, rightCorner, graphSeq > 0 ? (stacked ? OsdGraphStackH(h) : OsdGraphBlockH(h)) : 0.0f, std::max(latchMin, statsMin), stacked);   // G6: seq 10 adds label runs
    if (stacked) {   // G5: every rect of the stacked block (reserved label room included), pairwise overlap + inside-the-box check
        const std::pair<const char*, const float*> rs[8] = { { "block", lo.graph }, { "stats row", lo.stackStats }, { "top graph", lo.graphA }, { "top time row", lo.stackTopT },
                                                            { "top value col", lo.stackTopV }, { "bottom graph", lo.stackBot }, { "bottom time row", lo.stackBotT }, { "bottom value col", lo.stackBotV } };
        int bad = 0;
        for (int i = 0; i < 8; ++i) {
            const float* r = rs[i].second;
            const bool in = r[0] >= lo.box[0] && r[1] >= lo.box[1] && r[2] <= lo.box[2] && r[3] <= lo.box[3] && r[2] > r[0] && r[3] > r[1];
            bad += in ? 0 : 1;
            printf("stack rect %s: %.0f,%.0f - %.0f,%.0f (%.0f x %.0f px)%s\n", rs[i].first, r[0], r[1], r[2], r[3], r[2] - r[0], r[3] - r[1], in ? "" : "  [NOT inside the box]");
            for (int k = 1; k < i; ++k) {
                const float* q = rs[k].second;
                if (i > 0 && std::min(r[2], q[2]) > std::max(r[0], q[0]) && std::min(r[3], q[3]) > std::max(r[1], q[1])) { ++bad; printf("stack OVERLAP: %s x %s\n", rs[i].first, rs[k].first); }
            }
        }
        printf("stack rects: %s\n", bad ? "FAIL" : "PASS (inside the box, no overlap)");
    }
    if (latchMin > 0.0f) printf("LATCH arm: call3 drawn box width %.4f (== call2: %s), graph cols %d\n", lo.box[2] - lo.box[0],
                                std::fabs((lo.box[2] - lo.box[0]) - latchW2) < 1e-3f ? "yes" : "NO", lo.graphCols);
    if (latchMin > 0.0f) printf("LATCH arm G11: natural box height %.4f == drawn box height %.4f (stacked %d): %s\n", latchNatH, lo.box[3] - lo.box[1],
                                int(stacked), std::fabs(latchNatH - (lo.box[3] - lo.box[1])) < 1e-3f ? "yes" : "NO");
    std::vector<OsdGraphGpuCol> gcols; OsdGraphGeom ggeom;
    // P902: PM_P902_LIVE=1 = the filter's live path: an OsdGraphLive fed in order from the UNSTAMPED frames (Feed: floor latch at
    // Push), the GPU cbuffer + t3 from OsdCbFillLive (the filter's FillOsd body); the CPU mirror stays OsdGraphBuildA(stamped frames)
    bool liveArm = false;
    { char pv[8] = {}; size_t pn = 0; liveArm = getenv_s(&pn, pv, sizeof pv, "PM_P902_LIVE") == 0 && pn > 1 && pv[0] == '1'; }
    std::unique_ptr<OsdGraphLive<>> liveG; int64_t liveNow = 0; double liveF = 0.0;
    std::vector<OsdGraphGpuCol> gcols2; OsdGraphGeom ggeom2;   // G5: the stacked box's graph 2 (scale[3] = 0 = none)
    struct SecFeed { int64_t q; bool real; uint32_t tgt; }; std::vector<SecFeed> secFeeds;   // G8: seq 8's bucket feeds (the live arm replays them)
    std::vector<OsdSecBucket> sb2;   // G8: seq 8's hand-built seconds (the live arm compares)
    if ((graphSeq == 8 || stacked) && lo.graphCols > 0) {
        // G3: layout A's 90 s line (mode 1) from OsdSecBuckets fed 95 s of 23.976 x3: real frames at (k + 0.5) / 23.976 + 0.15 ms x sin,
        // two generated between; single missed source frames (slot j 5) in s 25 / 41 / 52 / 76, two in a row (slots 12, 13) in s 35 /
        // 93 (red), FG off (no generated frames, output nominal 23.976) in s 65 / 66; a missed real frame's output slots stay empty
        const double F = 1e7, src = 24000.0 / 1001.0; const int64_t B0 = 1000000000;
        OsdSecBuckets sb; std::vector<double> real;
        int lastS = -1, j = 0;
        for (int k = 0; ; ++k) {
            const double t = (k + 0.5) / src + 0.00015 * std::sin(k * 2.39996);
            if (t >= 95.0) break;
            const int S = int(t); j = S == lastS ? j + 1 : 0; lastS = S;
            if ((S == 25 || S == 41 || S == 52 || S == 76) && j == 5) continue;
            if ((S == 35 || S == 93) && (j == 12 || j == 13)) continue;
            real.push_back(t);
        }
        for (size_t r = 0; r < real.size(); ++r) {
            const double a = real[r]; const bool fgOff = int(a) == 65 || int(a) == 66;
            const uint32_t tgt = fgOff ? 41708u : 13903u;
            sb.Feed(B0 + std::llround(a * F), true, F, tgt); secFeeds.push_back({ B0 + std::llround(a * F), true, tgt });
            if (fgOff || r + 1 == real.size()) continue;
            for (int g = 1; g <= 2; ++g) { sb.Feed(B0 + std::llround((a + g / (src * 3.0)) * F), false, F, tgt); secFeeds.push_back({ B0 + std::llround((a + g / (src * 3.0)) * F), false, tgt }); }
        }
        const auto secs = sb.Snapshot(); sb2 = secs;
        const float* ra = stacked ? lo.stackBot : lo.graphA;   // G5: stacked = the bottom graph
        const OsdGraphBuiltSec bs = OsdGraphBuildSec(secs, ra, h, stacked);   // G10: seq 10 = the live stack's baseline = true; seq 8 off
        std::vector<OsdGraphGpuCol>& gc = stacked ? gcols2 : gcols; OsdGraphGeom& gg = stacked ? ggeom2 : ggeom;
        gc = bs.t3; gg = bs.geom;
        std::string redIdx; float mn = 1e9f, mx = 0.0f;
        for (size_t i = 0; i < bs.t3.size(); ++i) { if (bs.t3[i].c0[1] > 0.5f) redIdx += std::to_string(i) + " "; mn = std::min(mn, bs.t3[i].c0[0]); mx = std::max(mx, bs.t3[i].c0[0]); }
        printf("graph: seq 8 (90 s line, mode %.0f), A %.0f,%.0f - %.0f,%.0f, buckets fed %llu, shown n %zu, top %.0f fps, plotted min %.3f max %.3f, red %u at: %s, line %.2f px\n",
               gg.style[3], ra[0], ra[1], ra[2], ra[3], (unsigned long long)sb.count.load(), bs.t3.size(), bs.topFps, mn, mx, bs.red,
               redIdx.c_str(), gg.style[0]);
    }
    if ((graphSeq == 9 || stacked) && lo.graphCols > 0) {
        const double F = 1e7; const int64_t B0 = 1000000000; const std::vector<OsdFrameSample>& fr = fr9;
        const OsdGraphBuiltFrm bf = OsdGraphBuildFrm(fr, B0 + std::llround(37.0 * F), F, lo.graphA, h);
        if (liveArm && stacked) {   // G8: the filter's live stacked path: the ring fed with seq 9's frames (Feed), its 90 s buckets restarted
            // (as Reset's bucket part, the ring base kept) and fed seq 8's bucket calls; now = 37 s
            liveG = std::make_unique<OsdGraphLive<>>();
            for (const OsdFrameSample& s : fr) liveG->Feed(s, F, 240.0, true);
            liveG->secs.Restart(); liveG->secBase.store(liveG->secs.count.load());
            for (const SecFeed& e : secFeeds) liveG->secs.Feed(e.q, e.real, F, e.tgt);
            liveNow = B0 + std::llround(37.0 * F); liveF = F;
            const auto ls = liveG->Seconds();
            bool secEq = ls.size() == sb2.size();   // field by field (OsdSecBucket has padding after `red`)
            for (size_t i = 0; secEq && i < ls.size(); ++i) {
                const OsdSecBucket& x = ls[i]; const OsdSecBucket& y = sb2[i];
                secEq = x.outFps == y.outFps && x.realFps == y.realFps && x.realMinFps == y.realMinFps && x.realMaxFps == y.realMaxFps
                        && x.nominalFps == y.nominalFps && x.outN == y.outN && x.realN == y.realN && x.red == y.red;
            }
            printf("LIVE stack: live seconds %zu == hand-built %zu, fields equal: %s\n", ls.size(), sb2.size(), secEq ? "yes" : "NO");
        }
        gcols = bf.t3; ggeom = bf.geom;
        printf("graph: seq 9 (per-frame line, mode %.0f), A %.0f,%.0f - %.0f,%.0f, frames %zu, points n %zu, target %.3f ms, top %.3f ms, max %.3f ms, "
               "amber points %u, clamped %u, cut %u, first x %.3f, last x %.3f, inset %.3f px, line %.2f px\n",
               ggeom.style[3], lo.graphA[0], lo.graphA[1], lo.graphA[2], lo.graphA[3], fr.size(), bf.t3.size(), bf.targetMs, bf.topMs, bf.maxMs,
               bf.amber, bf.clamped, bf.cut, bf.t3.empty() ? 0.0f : bf.t3.front().c0[1], bf.t3.empty() ? 0.0f : bf.t3.back().c0[1], ggeom.style[1], ggeom.style[0]);
        if (stacked) printf("stack: graph 1 n (scale.z) %.0f == t3 points %zu: %s; graph 2 t3 offset %zu elements, t3 total %zu points (max %u)\n", ggeom.scale[2],
                            gcols.size(), size_t(ggeom.scale[2]) == gcols.size() ? "yes" : "NO", 3 * gcols.size(), gcols.size() + gcols2.size(), kOsdGraphGpuT3Max);
        if (stacked) {   // G6: the stats line (OsdPaceStatsFor, 5 s window, the same frames, now 37 s) + both graphs' axis labels as label runs
            const OsdPaceStats ps = OsdPaceStatsFor(fr, B0 + std::llround(37.0 * F), F);
            printf("stats: n %u, n1s %u, fps %.4f, 1%% low %.4f, 0.1%% low %.4f, frame %.4f ms, jitter %.6f level %d, hitches %u, pending %u\n",
                   ps.n, ps.n1s, ps.fps, ps.low1Fps, ps.low01Fps, ps.frameMs, ps.jitter, ps.jitterLevel, ps.hitches, ps.pending);
            const size_t g0 = lo.glyphs.size();
            const std::vector<std::wstring> lt = OsdStackLabels(lo, glyph, cellH, h, ps, ggeom, ggeom2);
            printf("labels: %zu runs, %zu label glyphs after %zu text glyphs (cap %d)\n", lo.runs.size(), lo.glyphs.size() - g0, g0, kOsdCbLines * kOsdLineChars);
            for (size_t i = 0; i < lt.size(); ++i)
                printf("label run %zu: x %.2f y %.2f right %.2f first %d count %d: %ls\n", i, lo.runs[i].x, lo.runs[i].y, lo.runs[i].right, lo.runs[i].first, lo.runs[i].count, lt[i].c_str());
        }
    } else if (graphSeq > 0 && graphSeq != 8 && lo.graphCols > 0) {
        const double F = 1e7; const int64_t B0 = 1000000000;
        auto Q = [&](double t) { return B0 + int64_t(std::llround(t * F)); };
        std::vector<OsdFrameSample> fr;
        auto add = [&](double t, uint32_t tgtUs, uint8_t kind, uint8_t fl) { OsdFrameSample s; s.qpc = Q(t); s.targetUs = tgtUs; s.kind = kind; s.flags = fl; fr.push_back(s); };
        const bool dense = graphSeq == 4 || graphSeq == 5;   // P890: 5 = 240 fps, times jittered 0.5 ms (intervals 4.167 +-1 ms), no spike
        // P899: 6 = 72 fps with a sustained amber run (frames 144..215: odd ones missing -> 27.8 ms = 2x the target for 1 s);
        // 7 = 72 fps, target 27.8 ms (line at HALF the target), one 55.6 ms spike (72..74 missing) and a 1 s run at 41.7 ms (160..231:
        // only every third frame) = amber run starting BELOW the target (shows the fill floor past the 64-column walk)
        const double fps = dense ? 240.0 : 72.0; const uint32_t tgt = dense ? 4167u : graphSeq == 7 ? 27778u : 13889u;
        const int n = int(4.0 * fps);
        for (int k = -3; k <= n; ++k) {
            const double t = k / fps + (graphSeq == 5 ? 0.0005 : dense ? 0.0 : 0.0001) * std::sin(k * 2.39996);   // +-0.1 ms on the times -> intervals within +-0.2 ms
            const uint8_t kind = dense ? uint8_t(k % 4 == 0 ? kOsdFrReal : kOsdFrGen) : uint8_t(k % 3 == 0 ? kOsdFrReal : kOsdFrGen);
            if (graphSeq == 2 && (k == 60 || k == 150 || k == 230)) continue;                          // three 27.8 ms spikes
            if (graphSeq == 2 && (k == 100 || k == 201)) { add(t, tgt, kind, kOsdFlDropped); continue; }   // dropped generated (100), real (201)
            if (graphSeq == 4 && (k == 499 || k == 500)) continue;                                            // one 12.5 ms spike at 240 fps
            if (graphSeq == 6 && k >= 144 && k < 216 && (k & 1)) continue;                                    // P899: 1 s at 2x the target
            if (graphSeq == 7 && ((k >= 72 && k <= 74) || (k >= 160 && k < 232 && k % 3 != 0))) continue;     // P899: spike + 1 s run
            add(t, tgt, kind, 0);
        }
        // P896: `--now=<columns>` (any argument after 13) moves now by that many column widths (scroll check); frames past 4 s are
        // added only when they are at / before the new now. PM_P896_NOGRID=1 = control arm: no fixed grid (shift 0, re-binning).
        double nowCols = 0.0;
        for (int a = 14; a < argc; ++a) if (wcsncmp(argv[a], L"--now=", 6) == 0) nowCols = _wtof(argv[a] + 6);
        const double nowT = 4.0 + nowCols * 4.0 / double(lo.graphCols);
        for (int k = n + 1; k <= n + 64; ++k) {
            const double t = k / fps + (graphSeq == 5 ? 0.0005 : dense ? 0.0 : 0.0001) * std::sin(k * 2.39996);
            if (t > nowT) break;
            add(t, tgt, dense ? uint8_t(k % 4 == 0 ? kOsdFrReal : kOsdFrGen) : uint8_t(k % 3 == 0 ? kOsdFrReal : kOsdFrGen), 0);
        }
        if (liveArm) {   // P902: fed before the stamping below (Feed clears flags / floor itself anyway)
            liveG = std::make_unique<OsdGraphLive<>>();
            for (const OsdFrameSample& s : fr) liveG->Feed(s, F, 240.0, true);
            liveNow = Q(nowT); liveF = F;
        }
        OsdGraphStampFloors(fr, F, 240.0);   // P901: the fill floor latched in feed order (R4b's feeder does it at Push)
        bool noGrid = false;
        { char pv[8] = {}; size_t pn = 0; noGrid = getenv_s(&pn, pv, sizeof pv, "PM_P896_NOGRID") == 0 && pn > 1 && pv[0] == '1'; }
        const double gshift = noGrid ? 0.0 : OsdGraphGridShift(Q(nowT), F, 4.0, unsigned(lo.graphCols));
        printf("grid: now %.7f s (%+.3f cols), ceil(u) %.0f, shift %.6f cols%s\n", nowT, nowCols,
               std::ceil(double(Q(nowT)) * lo.graphCols / (4.0 * F)), gshift, noGrid ? " (NOGRID control)" : "");
        // P899: the grid arm draws through the product's one-call builder OsdGraphBuildA (the filter's live path); the NOGRID control
        // arm keeps the window-relative columns by hand
        OsdGraphBuiltA ba;
        if (!noGrid) ba = OsdGraphBuildA(fr, Q(nowT), F, 4.0, lo.graphA, unsigned(lo.graphCols), h, 240.0);
        else {
            OsdGraphPoint enter;
            const auto pts = OsdGraphPoints(fr, Q(nowT), F, 4.0, OsdGraphTime::Handed, &enter);
            auto cols = OsdGraphColumns(pts, 4.0, unsigned(lo.graphCols), &enter, nullptr);
            ba.scale = OsdGraphScaleFor(cols, tgt / 1000.0);
            ba.t3 = OsdGraphGpuCols(cols, OsdGraphStyles(cols, 240.0));
            ba.geom = OsdGraphGeomFor(lo.graphA, ba.scale.topMs, ba.scale.targetMs, unsigned(ba.t3.size()), h);
            ba.points = pts.size(); ba.enterMs = enter.ms;
            for (const auto& c : ba.t3) { const unsigned b = unsigned(c.c1[3]); ba.amber += (b & kOsdGpuAmber) ? 1 : 0; ba.noData += (b & kOsdGpuData) ? 0 : 1; ba.dense += (b & kOsdGpuTwo) ? 1 : 0; }
        }
        gcols = ba.t3; ggeom = ba.geom; const OsdGraphScale& sc = ba.scale;
        printf("graph: seq %d, A %.0f,%.0f - %.0f,%.0f (%d cols), %zu points, enter %.3f ms, top %.3f ms (%.1fx target %.3f), line %.2f px, "
               "amber cols %u, no-data cols %u, dense cols %u\n", graphSeq, lo.graphA[0], lo.graphA[1], lo.graphA[2], lo.graphA[3], lo.graphCols,
               ba.points, ba.enterMs, sc.topMs, sc.mult, sc.targetMs, ggeom.style[0], ba.amber, ba.noData, ba.dense);
    }
    printf("corner: %s\n", rightCorner ? "top-right" : "top-left");
    for (const auto& l : lines) {
        std::string a;
        for (wchar_t ch : l)
            a += ch == 0x00B7 ? std::string("|") : ch == 0x2192 ? std::string("->") : OsdIsColMark(ch) ? std::format("<c{}>", int(ch - kOsdColMark))
               : ch == kOsdTimes ? std::string("x") : ch == kOsdDot ? std::string("(dot)") : ch == kOsdUp ? std::string("(up)") : ch == kOsdDown ? std::string("(down)")
               : ch == kOsdBusy ? std::string("(busy)") : ch == kOsdTab ? std::string("<tab>") : std::string(1, char(ch));
        printf("line: %s%s\n", a.c_str(), OsdGlyphsOk(l) ? "" : "  [glyph outside the atlas]");
    }
    printf("box: %.1f,%.1f - %.1f,%.1f (output %ux%u, scale %.4f, max line %.1f px)\n", lo.box[0], lo.box[1], lo.box[2], lo.box[3], w, h, scale, OsdMaxAdvance(w, h, cellH));
    printf("style: headline pitch %.3f, row pitch %.3f atlas px (%.2f / %.2f output px), corner radius %.1f px\n", lo.style[0], lo.style[1],
           lo.style[0] * scale, lo.style[1] * scale, lo.style[2]);   // P871

    // the picture under the box: a plain dusk gradient with a soft horizon (no media read)
    std::vector<uint8_t> img(size_t(w) * h * 3);
    // P864 argument 10: a still of exactly w x h to draw on (read only); "-" or none = the gradient below
    const std::wstring bgPath = argc > 10 ? argv[10] : L"-";
    if (bgPath != L"-") { if (!LoadPng(bgPath, img, w, h)) { wprintf(L"FAIL: the still is not a readable %ux%u PNG\n", w, h); return 5; } printf("background: a still, read only\n"); }
    else
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            const float fy = float(y) / h, fx = float(x) / w;
            float r = 0.20f + 0.55f * fy, g = 0.25f + 0.30f * fy, b = 0.55f - 0.25f * fy;
            if (fy > 0.62f) { r *= 0.35f; g *= 0.40f; b *= 0.45f; }
            const float sun = std::exp(-((fx - 0.7f) * (fx - 0.7f) + (fy - 0.58f) * (fy - 0.58f)) * 60.0f);
            r += 0.6f * sun; g += 0.45f * sun; b += 0.2f * sun;
            uint8_t* p = &img[(size_t(y) * w + x) * 3];
            p[2] = uint8_t(std::min(255.0f, r * 255.0f)); p[1] = uint8_t(std::min(255.0f, g * 255.0f)); p[0] = uint8_t(std::min(255.0f, b * 255.0f));
        }
    // the shader (OsdApply), per pixel inside the box
    auto atlasAt = [&](float u, float v) {   // bilinear, clamped, texel centres at +0.5
        const float x = u - 0.5f, y = v - 0.5f;
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y)); const float fx = x - x0, fy = y - y0;
        auto t = [&](int xx, int yy) { xx = std::clamp(xx, 0, aw - 1); yy = std::clamp(yy, 0, kOsdAtlasCellH - 1); return atlas[size_t(yy) * aw + xx] / 255.0f; };
        return (t(x0, y0) * (1 - fx) + t(x0 + 1, y0) * fx) * (1 - fy) + (t(x0, y0 + 1) * (1 - fx) + t(x0 + 1, y0 + 1) * fx) * fy;
    };
    // P869: the panel is OsdPanelSdr (linear x0.10 + cap, as the shader's OsdPanel); the contrast instrument compares the OLD panel
    // (x0.4 encoded) and the NEW one on the same uncovered pixels: linear BT.709 Y (gamma 2.2), ratio (L1 + 0.05) / (L2 + 0.05)
    auto yLin = [](float b, float g, float r) { return 0.2126f * std::pow(r, 2.2f) + 0.7152f * std::pow(g, 2.2f) + 0.0722f * std::pow(b, 2.2f); };
    auto ratio = [](float a, float b) { return (std::max(a, b) + 0.05f) / (std::min(a, b) + 0.05f); };
    const float labelColX = lo.text[0] + float(kOsdLabelCol) * glyph[OsdGlyphIndex(L'M')][1] * lo.text[2];
    // P882: the picture under the box, kept for the GPU path; PM_P882_PERTURB=1 = the comparator's known-answer arm (CPU line +1 px)
    const std::vector<uint8_t> bg = img;
    OsdGraphGeom gcpu = ggeom, gcpu2 = ggeom2;
    { char pv[8] = {}; size_t pn = 0; if (getenv_s(&pn, pv, sizeof pv, "PM_P882_PERTURB") == 0 && pn > 1 && pv[0] == '1') { gcpu.style[0] += 1.0f; gcpu2.style[0] += 1.0f; printf("PERTURB: CPU graph line +1 px (known-answer arm)\n"); } }
    float gpal[int(OsdCol::Count)][3];   // P884: osdPal in this buffer's BGR order, for OsdGraphDraw
    for (int i = 0; i < int(OsdCol::Count); ++i) for (int k = 0; k < 3; ++k) gpal[i][k] = kOsdPalette[i][2 - k];
    std::vector<float> oldLab, newLab; size_t boxPx = 0, capHits = 0;
    std::vector<size_t> runInk(size_t(kOsdLabelRuns), 0);   // G6: CPU-mirror ink pixels per label run (every run must draw)
    // P904: recorded for the HDR mirror (no SDR value depends on them): in the rounded box, text coverage, colour index
    std::vector<uint8_t> hIn(size_t(w) * h, 0), hCol(size_t(w) * h, 0); std::vector<float> hCov(size_t(w) * h, 0.0f);
    if (!lo.lines.empty())
        for (UINT y = UINT(lo.box[1]); y < h && float(y) + 0.5f < lo.box[3]; ++y)
            for (UINT x = UINT(lo.box[0]); x < w && float(x) + 0.5f < lo.box[2]; ++x) {
                const float px = x + 0.5f, py = y + 0.5f;
                if (!OsdInRoundedBox(lo.box, lo.style[2], px, py)) continue;   // P871: rounded corners (outside = the still, untouched, not counted)
                hIn[size_t(y) * w + x] = 1;   // P904 (graph pixels keep cov 0: no text row there; P905: the PQ OsdApply draws the graph after the panel, marked hIn = 2 below)
                uint8_t* p = &img[(size_t(y) * w + x) * 3];
                float c[3] = { p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f };
                const float oldY = yLin(c[0] * 0.4f, c[1] * 0.4f, c[2] * 0.4f);
                ++boxPx; capHits += OsdPanelSdr(c) ? 1 : 0;
                // P879: graph A, as the shader's OsdApply (after the panel, before the text; SDR): CPU mirror OsdGraphLine
                const bool in1 = ggeom.scale[3] > 0.5f && px >= ggeom.a[0] && px < ggeom.a[2] && py >= ggeom.a[1] && py < ggeom.a[3];
                const bool in2 = !in1 && ggeom2.scale[3] > 0.5f && px >= ggeom2.a[0] && px < ggeom2.a[2] && py >= ggeom2.a[1] && py < ggeom2.a[3];   // G5
                if (in1 || in2) {
                    OsdGraphDraw(in1 ? gcpu : gcpu2, in1 ? gcols : gcols2, gpal, px, py, c);   // P884: the whole graph pixel (2x / 3x, fill, band, target, line)
                    hIn[size_t(y) * w + x] = in1 ? 2 : 3;   // P905: a graph pixel (class G of the HDR mirror; no SDR value depends on it); G5: 3 = graph 2
                    p[0] = uint8_t(c[0] * 255.0f + 0.5f); p[1] = uint8_t(c[1] * 255.0f + 0.5f); p[2] = uint8_t(c[2] * 255.0f + 0.5f);
                    continue;
                }
                const float lx = (px - lo.text[0]) / lo.text[2], lyAll = (py - lo.text[1]) / lo.text[2];
                float cov = 0.0f; int col = 0;
                // G6: label runs, as the shader: the run whose cell holds the pixel and whose cell centre is nearest in y
                const float cellPx = cellH * lo.text[2]; float rd = 1e9f; int rsel = -1;
                for (int r = 0; r < int(lo.runs.size()) && r < kOsdLabelRuns; ++r) {
                    const OsdLayout::Run& ru = lo.runs[size_t(r)];
                    const float dy = std::fabs(py - ru.y - 0.5f * cellPx);
                    if (ru.right > ru.x && px >= ru.x && px < ru.right && py >= ru.y && py < ru.y + cellPx && dy < rd) { rd = dy; rsel = r; }
                }
                if (rsel >= 0) {
                    const OsdLayout::Run& ru = lo.runs[size_t(rsel)];
                    const float rx = (px - ru.x) / lo.text[2], ry = (py - ru.y) / lo.text[2];
                    for (int i = ru.first; i < ru.first + ru.count; ++i) {
                        const auto& gp = lo.glyphs[size_t(i)];
                        const int gi = std::min(gp.glyph & 255, kOsdAtlasGlyphs - 1);
                        if (rx >= gp.x && rx < gp.x + glyph[gi][1]) { cov = atlasAt(glyph[gi][0] + rx - gp.x, ry); col = std::min(gp.glyph >> 8, int(OsdCol::Count) - 1); break; }
                    }
                    if (cov > 0.0f) ++runInk[size_t(rsel)];
                } else
                if (lx >= 0.0f && lyAll >= 0.0f) {
                    int lineI = 0; float ly = 0.0f;   // P871: the pitch split, as the shader (OsdRowAt)
                    const bool inCell = OsdRowAt(lyAll, lo.style[0], lo.style[1], cellH, lineI, ly);
                    const size_t line = size_t(lineI);
                    if (inCell && line < lo.lines.size()) {
                        for (int i = lo.lines[line].first; i < lo.lines[line].first + lo.lines[line].second; ++i) {
                            const auto& gp = lo.glyphs[size_t(i)];
                            const int gi = std::min(gp.glyph & 255, kOsdAtlasGlyphs - 1);   // P864: glyph + 256 x colour, as the shader splits it
                            if (lx >= gp.x && lx < gp.x + glyph[gi][1]) { cov = atlasAt(glyph[gi][0] + lx - gp.x, ly); col = std::min(gp.glyph >> 8, int(OsdCol::Count) - 1); break; }
                        }
                    }
                }
                hCov[size_t(y) * w + x] = cov; hCol[size_t(y) * w + x] = uint8_t(col);   // P904
                if (cov == 0.0f && px < labelColX) { oldLab.push_back(oldY); newLab.push_back(yLin(c[0], c[1], c[2])); }
                // BGR order here; colour 0 = the 0.93 white, as before
                const float ink[3] = { kOsdPalette[col][2], kOsdPalette[col][1], kOsdPalette[col][0] };
                for (int k = 0; k < 3; ++k) c[k] = c[k] + (ink[k] - c[k]) * cov;
                p[0] = uint8_t(c[0] * 255.0f + 0.5f); p[1] = uint8_t(c[1] * 255.0f + 0.5f); p[2] = uint8_t(c[2] * 255.0f + 0.5f);
            }
    if (!lo.runs.empty()) {   // G6
        std::string s; bool all = true;
        for (size_t i = 0; i < lo.runs.size(); ++i) { s += std::to_string(runInk[i]) + " "; all = all && runInk[i] > 0; }
        printf("label ink px per run: %s-> %s\n", s.c_str(), all ? "PASS (every run draws)" : "FAIL (a run draws nothing)");
    }
    {   // P869: contrast report (dim label ink at full coverage vs the panel under the label column)
        const float inkY = yLin(kOsdPalette[int(OsdCol::Dim)][2], kOsdPalette[int(OsdCol::Dim)][1], kOsdPalette[int(OsdCol::Dim)][0]);
        // known-answer self-test: flat white 1.0 -> old panel 0.4 encoded (Y = 0.4^2.2), new = the cap (Y = cap); analytic ratios
        float wc[3] = { 1.0f, 1.0f, 1.0f }; OsdPanelSdr(wc);
        const float capY = OsdPanelCapSdrLin();
        printf("contrast self-test: white in -> new panel Y %.5f (cap %.5f, |d| %.1e), old Y %.5f (0.4^2.2 %.5f); ratio vs dim ink new %.3f old %.3f\n",
               yLin(wc[0], wc[1], wc[2]), capY, std::fabs(yLin(wc[0], wc[1], wc[2]) - capY), yLin(0.4f, 0.4f, 0.4f), std::pow(0.4f, 2.2f),
               ratio(inkY, capY), ratio(inkY, std::pow(0.4f, 2.2f)));
        auto stat = [&](std::vector<float> v, const char* name) {
            if (v.empty()) { printf("contrast %s: no pixels\n", name); return; }
            std::sort(v.begin(), v.end());
            const float med = v[v.size() / 2], worst = v.back();
            printf("contrast %s: panel Y median %.4f worst %.4f -> dim label ratio median %.2f worst %.2f (%zu px under the label column)\n",
                   name, med, worst, ratio(inkY, med), ratio(inkY, worst), v.size());
        };
        stat(oldLab, "OLD x0.4 encoded"); stat(newLab, "NEW x0.10 linear + cap");
        printf("contrast floor (dim ink vs the cap, any content): %.2f; cap hit rate %.1f %% of %zu box pixels (by design on bright frames)\n",
               ratio(inkY, capY), boxPx ? 100.0 * double(capHits) / double(boxPx) : 0.0, boxPx);
    }
    const bool ok = SavePng(out, img, w, h);
    printf("%s\n", ok ? "PNG-OK" : "FAIL: PNG not written");
    if (ok && ggeom.scale[3] > 0.5f) {   // P879: a 100 % crop of the graph block (+ 8 px) next to the PNG: <out>-graph.png
        const int x0 = std::max(0, int(lo.graph[0]) - 8), y0 = std::max(0, int(lo.graph[1]) - 8);
        const int x1 = std::min(int(w), int(lo.graph[2]) + 8), y1 = std::min(int(h), int(lo.graph[3]) + 8);
        std::vector<uint8_t> crop(size_t(x1 - x0) * size_t(y1 - y0) * 3);
        for (int y = y0; y < y1; ++y) std::copy_n(&img[(size_t(y) * w + x0) * 3], size_t(x1 - x0) * 3, &crop[size_t(y - y0) * size_t(x1 - x0) * 3]);
        std::wstring co = out; const size_t dot = co.rfind(L'.'); co.insert(dot == std::wstring::npos ? co.size() : dot, L"-graph");
        printf("graph crop %dx%d at %d,%d: %s\n", x1 - x0, y1 - y0, x0, y0, SavePng(co, crop, UINT(x1 - x0), UINT(y1 - y0)) ? "PNG-OK" : "FAIL");
    }
    bool gpuOk = true;
    if (argc > 14 && wcsncmp(argv[14], L"--gpu=", 6) == 0) {   // P882: the REAL shader, offscreen, vs the CPU copy above
        const std::wstring src = argv[14] + 6;
        auto named = [&](const wchar_t* suffix, const wchar_t* ext) { std::wstring co = out; const size_t dot = co.rfind(L'.'); co = co.substr(0, dot) + suffix + ext; return co; };
        auto cropSave = [&](const std::vector<uint8_t>& im, const float r[4], int pad, const wchar_t* suffix) {
            const int x0 = std::max(0, int(r[0]) - pad), y0 = std::max(0, int(r[1]) - pad), x1 = std::min(int(w), int(r[2]) + pad), y1 = std::min(int(h), int(r[3]) + pad);
            if (x1 <= x0 || y1 <= y0) return;
            std::vector<uint8_t> c(size_t(x1 - x0) * size_t(y1 - y0) * 3);
            for (int y = y0; y < y1; ++y) std::copy_n(&im[(size_t(y) * w + x0) * 3], size_t(x1 - x0) * 3, &c[size_t(y - y0) * size_t(x1 - x0) * 3]);
            printf("crop %ls %dx%d at %d,%d: %s\n", suffix, x1 - x0, y1 - y0, x0, y0, SavePng(named(suffix, L".png"), c, UINT(x1 - x0), UINT(y1 - y0)) ? "PNG-OK" : "FAIL");
        };
        // self-test 1 (pass-through): a zero cbuffer (osdText.w = 0) -> the GPU output must be the still exactly
        auto zero = std::make_unique<OsdCb>();
        std::vector<uint8_t> pass; std::string dev;
        if (!GpuRender(src, *zero, atlas, aw, nullptr, bg, w, h, pass, dev, named(L"-khlsl", L".hlsl"))) { printf("GPU FAIL: %s\n", dev.c_str()); return 6; }
        int passMax = 0; for (size_t i = 0; i < bg.size(); ++i) passMax = std::max(passMax, std::abs(int(pass[i]) - int(bg[i])));
        printf("gpu device: %s\nself-test pass-through (zero cbuffer): max-abs %d -> %s\n", dev.c_str(), passMax, passMax == 0 ? "PASS" : "FAIL");
        gpuOk = passMax == 0;
        // the real draw: cbuffer O by the filter's own OsdCbFill (graph params when a sequence is drawn), t3 from OsdGraphGpuCols
        auto cb = std::make_unique<OsdCb>();
        std::vector<OsdGraphGpuCol> t3live; bool upload = false;
        OsdStackSnap liveStack;   // G8
        if (liveArm && stacked) {   // G8: OsdCbFillLive's stacked path (the filter's FillOsd) vs the hand-built seq 10 cbuffer + t3
            if (!lo.lines.empty()) upload = OsdCbFillLive(*cb, lines, glyph, float(aw), cellH, w, h, rightCorner, true, liveG.get(), liveNow, liveF, t3live, nullptr, &liveStack);
            auto ref = std::make_unique<OsdCb>();
            if (!lo.lines.empty()) OsdCbFill(*ref, lo, glyph, float(aw), cellH, &ggeom, &ggeom2);
            std::vector<OsdGraphGpuCol> hand = gcols; hand.insert(hand.end(), gcols2.begin(), gcols2.end());
            const bool t3eq = t3live.size() == hand.size() && (hand.empty() || std::memcmp(t3live.data(), hand.data(), hand.size() * sizeof(OsdGraphGpuCol)) == 0);
            const bool cbeq = std::memcmp(cb.get(), ref.get(), sizeof(OsdCb)) == 0;
            printf("LIVE stack arm (OsdCbFillLive + OsdStackSnap): upload %s, builds %u, t3 %zu (hand %zu), t3 bytes == hand-built g1 + g2: %s, cbuffer bytes (runs included) == hand-built: %s\n",
                   upload ? "yes" : "no", liveStack.builds, t3live.size(), hand.size(), t3eq ? "yes" : "NO", cbeq ? "yes" : "NO");
        } else if (liveArm) {
            if (!lo.lines.empty()) upload = OsdCbFillLive(*cb, lines, glyph, float(aw), cellH, w, h, rightCorner, graphSeq > 0, liveG.get(), liveNow, liveF, t3live);
            const bool t3eq = t3live.size() == gcols.size() && (t3live.empty() || std::memcmp(t3live.data(), gcols.data(), t3live.size() * sizeof(OsdGraphGpuCol)) == 0);
            const bool geq = std::memcmp(cb->graphA, ggeom.a, 16) == 0 && std::memcmp(cb->graphScale, ggeom.scale, 16) == 0 && std::memcmp(cb->graphStyle, ggeom.style, 16) == 0;
            printf("LIVE arm (OsdCbFillLive): graph %s, upload %s, t3 %zu cols, live t3 bytes == BuildA t3: %s, geom == BuildA geom: %s\n",
                   graphSeq > 0 ? "on" : "off", upload ? "yes" : "no", t3live.size(), t3eq ? "yes" : "NO", geq ? "yes" : "NO");
        } else if (!lo.lines.empty()) OsdCbFill(*cb, lo, glyph, float(aw), cellH, ggeom.scale[3] > 0.5f ? &ggeom : nullptr, ggeom2.scale[3] > 0.5f ? &ggeom2 : nullptr);
        std::vector<uint8_t> gpu;
        std::vector<OsdGraphGpuCol> gpuT3 = liveArm ? t3live : gcols;
        if (!(liveArm && stacked)) gpuT3.insert(gpuT3.end(), gcols2.begin(), gcols2.end());   // G5: graph 2's points after graph 1's (G8: the live stack's t3 has them)
        if (!GpuRender(src, *cb, atlas, aw, gpuT3.empty() ? nullptr : &gpuT3, bg, w, h, gpu, dev, L"")) { printf("GPU FAIL: %s\n", dev.c_str()); return 6; }
        SavePng(named(L"-gpu", L".png"), gpu, w, h);
        // the comparison: per pixel max |diff| over channels; heat = x32 (gain), red; regions: frame, box rect, graph A rect
        std::vector<uint8_t> heat(size_t(w) * h * 3, 0);
        struct Reg { const char* name; float r[4]; int maxAbs = 0; size_t over2 = 0, n = 0; std::vector<size_t> hist = std::vector<size_t>(8, 0); };
        Reg regs[4] = { { "frame", { 0, 0, float(w), float(h) } }, { "box", { lo.box[0], lo.box[1], lo.box[2], lo.box[3] } },
                        { "graphA", { ggeom.a[0], ggeom.a[1], ggeom.a[2], ggeom.a[3] } }, { "graph2", { ggeom2.a[0], ggeom2.a[1], ggeom2.a[2], ggeom2.a[3] } } };
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < w; ++x) {
                const size_t i = (size_t(y) * w + x) * 3; int d = 0;
                for (int k = 0; k < 3; ++k) d = std::max(d, std::abs(int(gpu[i + k]) - int(img[i + k])));
                heat[i + 2] = uint8_t(std::min(255, d * 32));
                const float px = x + 0.5f, py = y + 0.5f;
                for (Reg& g : regs)
                    if (px >= g.r[0] && px < g.r[2] && py >= g.r[1] && py < g.r[3]) { ++g.n; g.maxAbs = std::max(g.maxAbs, d); g.over2 += d > 2 ? 1 : 0; ++g.hist[size_t(std::min(d, 7))]; }
            }
        for (const Reg& g : regs) {
            if (!g.n) { printf("diff %s: no pixels\n", g.name); continue; }
            printf("diff %s (%zu px): max-abs %d, count > 2/255 %zu, |d| histogram 0..7+: %zu %zu %zu %zu %zu %zu %zu %zu\n", g.name, g.n, g.maxAbs, g.over2,
                   g.hist[0], g.hist[1], g.hist[2], g.hist[3], g.hist[4], g.hist[5], g.hist[6], g.hist[7]);
        }
        SavePng(named(L"-diff", L".png"), heat, w, h);
        cropSave(gpu, lo.box, 8, L"-gpu-box"); cropSave(heat, lo.box, 8, L"-diff-box");
        if (ggeom.scale[3] > 0.5f) { cropSave(gpu, lo.graph, 8, L"-gpu-graph"); cropSave(heat, lo.graph, 8, L"-diff-graph"); }
        // P904: the HDR arm (PM_P904_HDR=1): CS_RGB2Y416 vs the CPU PQ mirror; PM_P904_HDRPERTURB=1 = known-answer (mirror white 209 nits)
        bool hdrArm = false, hdrPerturb = false;
        { char pv[8] = {}; size_t pn = 0; hdrArm = getenv_s(&pn, pv, sizeof pv, "PM_P904_HDR") == 0 && pn > 1 && pv[0] == '1'; }
        { char pv[8] = {}; size_t pn = 0; hdrPerturb = getenv_s(&pn, pv, sizeof pv, "PM_P904_HDRPERTURB") == 0 && pn > 1 && pv[0] == '1'; }
        if (hdrArm) {
            std::vector<uint16_t> hz, ho; std::string hd;
            if (!GpuRenderHdr(src, *zero, atlas, aw, bg, w, h, hz, hd) || !GpuRenderHdr(src, *cb, atlas, aw, bg, w, h, ho, hd, &gpuT3)) { printf("HDR GPU FAIL: %s\n", hd.c_str()); return 7; }
            if (hdrPerturb) printf("HDR PERTURB: CPU mirror white 209 nits (known-answer arm)\n");
            // S1 identity: outside the box rect the OSD render == the zero-cbuffer render, exactly
            int s1 = 0;
            for (UINT y = 0; y < h; ++y)
                for (UINT x = 0; x < w; ++x) {
                    const float px = x + 0.5f, py = y + 0.5f;
                    if (px >= lo.box[0] && px < lo.box[2] && py >= lo.box[1] && py < lo.box[3]) continue;
                    for (int k = 0; k < 4; ++k) { const size_t i = (size_t(y) * w + x) * 4 + k; s1 = std::max(s1, std::abs(int(ho[i]) - int(hz[i]))); }
                }
            // the CPU mirror inks (RGB, PQ): colour 0 = the white; others as OsdApply
            const double white = PqOetfD((hdrPerturb ? 209.0 : 203.0) / 10000.0);
            double ink[int(OsdCol::Count)][3];
            for (int c = 0; c < int(OsdCol::Count); ++c) {
                if (c == 0) { ink[c][0] = ink[c][1] = ink[c][2] = white; continue; }
                double v[3], l[3];
                for (int k = 0; k < 3; ++k) v[k] = std::pow(std::clamp(double(kOsdPalette[c][k]) / 0.93, 0.0, 1.0), 2.2);
                Mul3(kM709to2020, v, l);
                for (int k = 0; k < 3; ++k) ink[c][k] = PqOetfD(l[k] * 203.0 / 10000.0);
            }
            const double cap = 0.03 * 203.0 / 10000.0;
            double s2 = 0.0;                                   // pass-through floor, 10-bit codes
            double cls[4][3] = {}, clsN[4] = {}; size_t clsC[4] = {};   // per class (A cov 0, B cov 1, C edge, P905 G graph): max |d| codes Y/Cb/Cr, max |d| nits
            float inkF[int(OsdCol::Count)][3];   // P905: the PQ inks (RGB, float) for the graph mirror
            for (int c = 0; c < int(OsdCol::Count); ++c) for (int k = 0; k < 3; ++k) inkF[c][k] = float(ink[c][k]);
            double gWhiteY = -1.0, gWhiteRef = -1.0;   // P905 anchor: a full-coverage graph white pixel's Y code vs the text white's code
            double gAmb[3] = { -1.0, -1.0, -1.0 }, gAmbRef[3] = { -1.0, -1.0, -1.0 };   // P906 amber anchor (Y, Cb, Cr codes)
            const int qc[3] = { 1, 0, 2 };                     // Y416 channel of Y, Cb, Cr
            for (size_t i = 0; i < size_t(w) * h; ++i) {
                double c[3] = { bg[i * 3 + 2] / 255.0, bg[i * 3 + 1] / 255.0, bg[i * 3] / 255.0 }, l[3], e[3], codes[3];
                for (int k = 0; k < 3; ++k) c[k] = std::pow(c[k], 2.4);
                Mul3(kM709to2020, c, l);
                for (int k = 0; k < 3; ++k) e[k] = PqOetfD(l[k] * 203.0 / 10000.0);
                Enc2020D(e, codes);
                for (int k = 0; k < 3; ++k) s2 = std::max(s2, std::fabs(hz[i * 4 + qc[k]] / 64.0 - codes[k]));
                if (!hIn[i]) continue;
                double lin[3]; for (int k = 0; k < 3; ++k) lin[k] = PqEotfD(e[k]) * 0.10;
                const double m = std::max(std::max(lin[0], lin[1]), lin[2]);
                if (m > cap) for (int k = 0; k < 3; ++k) lin[k] *= cap / m;
                const double cov = hCov[i]; const int col = hCol[i];
                for (int k = 0; k < 3; ++k) { e[k] = PqOetfD(lin[k]); e[k] = e[k] + (ink[col][k] - e[k]) * cov; }
                if (hIn[i] >= 2) {   // P905: class G, the graph pixel as OsdGraphDrawPq (after the panel, no text); G5: 3 = graph 2
                    float gc[3] = { float(e[0]), float(e[1]), float(e[2]) };
                    OsdGraphDrawPq(hIn[i] == 2 ? gcpu : gcpu2, hIn[i] == 2 ? gcols : gcols2, inkF, float(i % w) + 0.5f, float(i / w) + 0.5f, gc);
                    for (int k = 0; k < 3; ++k) e[k] = gc[k];
                }
                Enc2020D(e, codes);
                const int cl = hIn[i] >= 2 ? 3 : cov <= 0.0 ? 0 : cov > 0.999 ? 1 : 2; ++clsC[cl];
                if (cl == 3 && std::fabs(e[0] - ink[0][0]) < 1e-6 && std::fabs(e[1] - ink[0][1]) < 1e-6 && std::fabs(e[2] - ink[0][2]) < 1e-6) gWhiteY = ho[i * 4 + 1] / 64.0;
                if (cl == 1 && col == 0) gWhiteRef = ho[i * 4 + 1] / 64.0;
                {   // P906 amber anchor: a full-coverage graph amber pixel's Y / Cb / Cr codes vs a full-coverage text amber pixel's
                    const int wa = int(OsdCol::Warn);
                    if (cl == 3 && std::fabs(e[0] - ink[wa][0]) < 1e-6 && std::fabs(e[1] - ink[wa][1]) < 1e-6 && std::fabs(e[2] - ink[wa][2]) < 1e-6)
                        for (int k = 0; k < 3; ++k) gAmb[k] = ho[i * 4 + qc[k]] / 64.0;
                    if (cl == 1 && col == wa) for (int k = 0; k < 3; ++k) gAmbRef[k] = ho[i * 4 + qc[k]] / 64.0;
                }
                float gn[3]; DecodeY416A(&ho[i * 4], gn);
                for (int k = 0; k < 3; ++k) {
                    cls[cl][k] = std::max(cls[cl][k], std::fabs(ho[i * 4 + qc[k]] / 64.0 - codes[k]));
                    clsN[cl] = std::max(clsN[cl], std::fabs(double(gn[k]) - PqEotfD(e[k]) * 10000.0));
                }
            }
            printf("HDR device: %s; S1 identity (outside the box rect, OSD vs zero cbuffer, 16-bit): max-abs %d -> %s\n", hd.c_str(), s1, s1 == 0 ? "PASS" : "FAIL");
            printf("HDR S2 pass-through floor (zero cbuffer GPU vs CPU SdrToPq, whole frame): max |d| %.4f 10-bit codes -> %s\n", s2, s2 <= 0.5 ? "PASS" : "FAIL");
            const char* cn[4] = { "A panel (cov 0)", "B full ink (cov 1)", "C glyph edge (0<cov<1)", "G graph (P905)" };
            printf("HDR anchor (P905): GPU Y code of a full-coverage graph white pixel %.4f, of a full-coverage text white pixel %.4f\n", gWhiteY, gWhiteRef);
            printf("HDR amber anchor (P906): graph amber full-coverage Y/Cb/Cr %.4f %.4f %.4f; text amber full-coverage %.4f %.4f %.4f (-1 = none)\n",
                   gAmb[0], gAmb[1], gAmb[2], gAmbRef[0], gAmbRef[1], gAmbRef[2]);
            for (int c = 0; c < 4; ++c)
                printf("HDR box class %s: %zu px, max |d| 10-bit codes Y %.4f Cb %.4f Cr %.4f, max |d| nits (BT.2020 RGB, decode A) %.4f\n",
                       cn[c], clsC[c], cls[c][0], cls[c][1], cls[c][2], clsN[c]);
            for (double T : { 0.25, 0.5, 1.0, 2.0, 4.0 })
                printf("HDR ladder T %.2f codes = %.3f nits on the 203-nit white (Y step)\n", T, PqEotfD(PqOetfD(0.0203) + T / 876.0) * 10000.0 - 203.0);
            gpuOk = gpuOk && s1 == 0 && s2 <= 0.5;
            // dumps for the decode cross-check (box crop + 8 px): raw Y416 (uint16 x4) + decode-A nits (float32 x3); the SDR view + heat
            const int x0 = std::max(0, int(lo.box[0]) - 8), y0 = std::max(0, int(lo.box[1]) - 8), x1 = std::min(int(w), int(lo.box[2]) + 8), y1 = std::min(int(h), int(lo.box[3]) + 8);
            if (x1 > x0 && y1 > y0) {
                const size_t cw = size_t(x1 - x0), ch = size_t(y1 - y0);
                std::vector<uint16_t> rq(cw * ch * 4); std::vector<float> rn(cw * ch * 3); std::vector<uint8_t> view(cw * ch * 3);
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x) {
                        const size_t si = size_t(y) * w + x, di = size_t(y - y0) * cw + size_t(x - x0);
                        std::copy_n(&ho[si * 4], 4, &rq[di * 4]);
                        float n[3]; DecodeY416A(&ho[si * 4], n); std::copy_n(n, 3, &rn[di * 3]);
                        double n2[3] = { n[0], n[1], n[2] }, v[3]; Mul3(kM2020to709, n2, v);
                        for (int k = 0; k < 3; ++k) view[di * 3 + 2 - k] = uint8_t(std::pow(std::clamp(v[k] / 203.0, 0.0, 1.0), 1.0 / 2.2) * 255.0 + 0.5);
                    }
                const std::wstring rqp = named(L"-hdr-y416-box", L".raw"), rnp = named(L"-hdr-nitsA-box", L".f32");
                { std::ofstream o(rqp, std::ios::binary); o.write(reinterpret_cast<const char*>(rq.data()), std::streamsize(rq.size() * 2)); }
                { std::ofstream o(rnp, std::ios::binary); o.write(reinterpret_cast<const char*>(rn.data()), std::streamsize(rn.size() * 4)); }
                printf("HDR box crop %zux%zu at %d,%d: raw + nitsA written; SDR view (2020->709, /203, clip 1, pow 1/2.2): %s\n", cw, ch, x0, y0,
                       SavePng(named(L"-hdr-sdrview-box", L".png"), view, UINT(cw), UINT(ch)) ? "PNG-OK" : "FAIL");
            }
        }
    }
    CoUninitialize();
    return ok && gpuOk ? 0 : 4;
}
