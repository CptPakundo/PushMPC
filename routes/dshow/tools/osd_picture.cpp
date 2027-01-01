// osd_picture (P814b): the on-screen status box over a picture, as the DirectShow filter shows it, into PNGs. The box is painted by the product's own
// StatusPainter (logic/status/status_box.h) from a fixed sample of facts; the filter's own shaders (VS + PS_RGB, CS_RGB2Y416) and its OsdLayer lay it,
// offscreen on adapter 0 (WARP when there is none): no window. Versions shown are read from files (scripts/engine-pin.json for the engine, the
// DLSS-G / NGX VSR DLL's file version, the adapter's driver), never typed in; an unreadable one shows the name alone.
//   osd_picture <out.png> <width> <height> <change 0|1> [dlssg dll] [vsr dll] [unused] [runtime manifest] [detail 0|1|2]
//               [still.png of width x height, or -] [proof line 0|1] [corner 0|1] [graphs 0|1] [--gpu] [--warp] [--rest] [--table]
// <out>.png: laid on the processor (OsdLaid); <out>-canvas.png: as a player lays it, with the fixed share of black. --gpu: <out>-gpu.png, -gpu-box.png and
// the HDR10 output (-hdr-y416-box.raw, -hdr-sdrview-box.png), each compared with the processor's. Exit 0 = the shader lays it as OsdLaid says and changes
// nothing outside. --warp: on the software adapter, the same on every PC (the suite osd_picture). --rest: the box at rest; --table: the ready-made letters instead of Windows'.
//   osd_picture --letters <font.ttf> <face> <osd_letters_table.h> <where the font comes from>: writes the ready-made letters
#include "../src/osd_layer.h"
#include "../../../base/clock.h"
#include "../../../platform/os/osd_letters_pc.h"
#include "../../../logic/json.h"   // OSD-M2: engine-pin.json, the versions' one home
#include <windows.h>
#include <wincodec.h>
#include "wic_png.h"   // VRR-W7: the tools' one PNG writer
#include "../../../platform/gpu/adapter.h"   // the one adapter read
#include <d3d11.h>
#include "d3d11_built.h"   // the filter's own shader arrays (engine/shaders/d3d11.cmake)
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
    const std::vector<GpuAdapter> all = GpuAdapters();
    if (all.empty()) return;
    const GpuAdapter& a = all.front();   // the primary adapter (the filter reads the one it runs on)
    if (a.driver) {
        LARGE_INTEGER umd{}; umd.QuadPart = LONGLONG(a.driver);
        const unsigned v3 = LOWORD(umd.LowPart), v2 = HIWORD(umd.LowPart);
        ver = a.vendor == 0x10DE ? std::format(L"{}.{:02}", (v2 % 10) * 100 + v3 / 100, v3 % 100)
                                 : std::format(L"{}.{}.{}.{}", HIWORD(umd.HighPart), LOWORD(umd.HighPart), v2, v3);
    }
    vendor = a.vendor == 0x10DE ? L"NVIDIA" : a.vendor == 0x1002 ? L"AMD" : a.vendor == 0x8086 ? L"Intel" : L"";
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

using Microsoft::WRL::ComPtr;
using Box = std::shared_ptr<const StatusPicture>;
// the filter's two kinds of output offscreen, bound as its Draw (BGRA) and Dispatch (HDR10, Y416: R = Cb, G = Y', B = Cr) do for an SDR picture of the core's
struct Card {
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; std::string name;
    ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps; ComPtr<ID3D11ComputeShader> cs; ComPtr<ID3D11SamplerState> smp; ComPtr<ID3D11ShaderResourceView> film;
    OsdLayer sdr, hdr; UINT w = 0, h = 0;
    bool Open(const std::vector<uint8_t>& bgr, UINT ww, UINT hh, bool warp)
    {
        w = ww; h = hh; const auto open = [&](D3D_DRIVER_TYPE t) { return D3D11CreateDevice(nullptr, t, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx); };
        if ((warp || FAILED(open(D3D_DRIVER_TYPE_HARDWARE))) && (warp = true, FAILED(open(D3D_DRIVER_TYPE_WARP)))) { name = "no D3D11 device"; return false; }
        name = warp ? "WARP" : "hardware"; HRESULT hr = S_OK; namespace sh = pushmpc::shaders;
        if (const char* bad = sh::Create(dev.Get(), { { &vs, &sh::built::VS }, { &ps, &sh::built::PS_RGB }, { &cs, &sh::built::CS_RGB2Y416 } }, hr)) { name += " (" + sh::Failed(bad, hr) + ")"; return false; }
        std::vector<uint8_t> px(size_t(w) * h * 4, 255); for (size_t i = 0; i < size_t(w) * h; ++i) for (int k = 0; k < 3; ++k) px[i * 4 + k] = bgr[i * 3 + 2 - k];
        const CD3D11_TEXTURE2D_DESC td(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, 1); const D3D11_SUBRESOURCE_DATA sd{ px.data(), w * 4, 0 }; ComPtr<ID3D11Texture2D> t;
        CD3D11_SAMPLER_DESC sm(D3D11_DEFAULT); sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        return SUCCEEDED(dev->CreateTexture2D(&td, &sd, &t)) && SUCCEEDED(dev->CreateShaderResourceView(t.Get(), nullptr, &film)) && SUCCEEDED(dev->CreateSamplerState(&sm, &smp));
    }
    // t's bytes, rows without padding
    std::vector<uint8_t> Read(ID3D11Texture2D* t, UINT pixel)
    {
        D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> back; D3D11_MAPPED_SUBRESOURCE m{}; std::vector<uint8_t> o;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &back))) return o;
        ctx->CopyResource(back.Get(), t);
        if (FAILED(ctx->Map(back.Get(), 0, D3D11_MAP_READ, 0, &m))) return o;
        o.resize(size_t(w) * h * pixel); for (UINT y = 0; y < h; ++y) std::memcpy(&o[size_t(y) * w * pixel], static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * pixel);
        ctx->Unmap(back.Get(), 0); return o;
    }
    std::vector<uint8_t> Sdr(const Box& box)   // BGRA
    {
        const CD3D11_TEXTURE2D_DESC td(DXGI_FORMAT_B8G8R8A8_UNORM, w, h, 1, 1, D3D11_BIND_RENDER_TARGET); ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11RenderTargetView> v;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &t)) || FAILED(dev->CreateRenderTargetView(t.Get(), nullptr, &v)) || !sdr.Take(dev.Get(), ctx.Get(), box)) return {};
        ctx->ClearState(); const CD3D11_VIEWPORT vp(0.0f, 0.0f, float(w), float(h)); ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(1, v.GetAddressOf(), nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, film.GetAddressOf()); ctx->PSSetSamplers(0, 1, smp.GetAddressOf()); sdr.Bind(ctx.Get(), false);
        ctx->Draw(3, 0); return Read(t.Get(), 4);
    }
    std::vector<uint16_t> Hdr(const Box& box)   // four of 16 bits
    {
        // cbuffers C (b1) and S (b2) of filter_output.hlsl: the core's picture is SDR, no curve: PQ with white at 203 cd/m2
        const struct { UINT size[4]; } c{ { w, h } }; struct { UINT w, h; float codeScale, sdrIn, srcSdr, dvP5, dvNorm, itmOn, itm[12]; } s{ w, h, 1020.0f, 1.0f, 0.0f, 0.0f, 1.0f };
        static_assert(sizeof(s) == 80, "cbuffer S: 80 bytes");
        const CD3D11_BUFFER_DESC cd(sizeof c, D3D11_BIND_CONSTANT_BUFFER), sd(sizeof s, D3D11_BIND_CONSTANT_BUFFER); const D3D11_SUBRESOURCE_DATA ci{ &c }, si{ &s }; ComPtr<ID3D11Buffer> b[2];
        const CD3D11_TEXTURE2D_DESC td(DXGI_FORMAT_R16G16B16A16_UNORM, w, h, 1, 1, D3D11_BIND_UNORDERED_ACCESS); ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11UnorderedAccessView> v;
        if (FAILED(dev->CreateBuffer(&cd, &ci, &b[0])) || FAILED(dev->CreateBuffer(&sd, &si, &b[1])) || FAILED(dev->CreateTexture2D(&td, nullptr, &t)) || FAILED(dev->CreateUnorderedAccessView(t.Get(), nullptr, &v)) || !hdr.Take(dev.Get(), ctx.Get(), box)) return {};
        ctx->ClearState(); ctx->CSSetShader(cs.Get(), nullptr, 0); ctx->CSSetConstantBuffers(1, 1, b[0].GetAddressOf()); ctx->CSSetConstantBuffers(2, 1, b[1].GetAddressOf());
        ctx->CSSetShaderResources(0, 1, film.GetAddressOf()); ctx->CSSetSamplers(0, 1, smp.GetAddressOf()); ctx->CSSetUnorderedAccessViews(3, 1, v.GetAddressOf(), nullptr); hdr.Bind(ctx.Get(), true);
        ctx->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        const std::vector<uint8_t> o = Read(t.Get(), 8); std::vector<uint16_t> q(o.size() / 2); std::memcpy(q.data(), o.data(), o.size()); return q;
    }
};
// PQ and the HDR10 output read back (double, the closed form)
static double PqOetfD(double y) { const double p = std::pow(std::max(y, 0.0), 0.1593017578125); return std::pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375); }
static double PqEotfD(double e) { const double p = std::pow(std::clamp(e, 0.0, 1.0), 1.0 / 78.84375); return std::pow(std::max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578125); }
static const double kM2020to709[9] = { 1.6605, -0.5876, -0.0728, -0.1246, 1.1329, -0.0083, -0.0182, -0.1006, 1.1187 };
static void Mul3(const double* m, const double* v, double* o) { for (int r = 0; r < 3; ++r) o[r] = m[r * 3] * v[0] + m[r * 3 + 1] * v[1] + m[r * 3 + 2] * v[2]; }
static void DecodeY416A(const uint16_t* q, float nits[3])   // decode path A: closed form; q = (Cb, Y', Cr, A) 16-bit -> BT.2020 RGB nits
{
    const double Y = (q[1] / 64.0 - 64.0) / 876.0, Cb = (q[0] / 64.0 - 512.0) / 896.0, Cr = (q[2] / 64.0 - 512.0) / 896.0;
    const double R = Y + 1.4746 * Cr, B = Y + 1.8814 * Cb, G = (Y - 0.2627 * R - 0.0593 * B) / 0.6780;
    nits[0] = float(PqEotfD(R) * 10000.0); nits[1] = float(PqEotfD(G) * 10000.0); nits[2] = float(PqEotfD(B) * 10000.0);
}

// the graphs' sample: 95 s of 23.976 fps made three, the last 4 s with frame generation off for two of them and one missed frame, some missed ones before.
// The single pictures (38 s of them) and the seconds have clocks of their own, as the ring and the buckets have; returns now
static int64_t FeedGraphs(OsdGraphLive<>& live)
{
    constexpr double F = 1e7, src = 24000.0 / 1001.0; constexpr int64_t B0 = 1000000000;
    const auto run = [&](double end, auto&& missed, auto&& off, auto&& add) {
        std::vector<double> real; int lastS = -1, j = 0;
        for (int k = 0; ; ++k) {
            const double t = (k + 0.5) / src + 0.00015 * std::sin(k * 2.39996); if (t >= end) break;
            const int s = int(t); j = s == lastS ? j + 1 : 0; lastS = s; if (!missed(s, j)) real.push_back(t);
        }
        for (size_t r = 0; r < real.size(); ++r) {
            const bool alone = off(int(real[r])); add(real[r], alone ? 41708u : 13903u, true);
            if (!alone && r + 1 < real.size()) for (int g = 1; g <= 2; ++g) add(real[r] + g / (src * 3.0), 13903u, false);
        }
    };
    run(38.0, [](int s, int j) { return s == 36 && j == 5; }, [](int s) { return s == 33 || s == 34; }, [&](double t, uint32_t target, bool real) {
        if (t > 37.0) return; OsdFrameSample s; s.qpc = s.presentQpc = B0 + std::llround(t * F); s.targetUs = target; s.kind = real ? kOsdFrReal : kOsdFrGen; live.Feed(s, F, true); });
    live.secs.Restart(); live.secBase.store(live.secs.count.load());
    run(95.0, [](int s, int j) { return ((s == 25 || s == 41 || s == 52 || s == 76) && j == 5) || ((s == 35 || s == 93) && (j == 12 || j == 13)); }, [](int s) { return s == 65 || s == 66; },
        [&](double t, uint32_t target, bool real) { live.secs.Feed(B0 + std::llround(t * F), real, F, target); });
    return B0 + std::llround(37.0 * F);
}

// the ready-made letters: the font is opened for this process alone (not installed), drawn by the product's own GDI code, packed as text
static int MakeLetters(const wchar_t* font, const wchar_t* face, const wchar_t* out, const wchar_t* from)
{
    OsdLetters l; l.cellH = kOsdAtlasCellH;
    if (!AddFontResourceExW(font, FR_PRIVATE, nullptr)) { printf("FAIL: the font does not open\n"); return 3; }
    const bool ok = BuildOsdAtlasBits(l.cov, l.width, l.glyph, face);
    RemoveFontResourceExW(font, FR_PRIVATE, nullptr);
    if (!ok) { printf("FAIL: that face is not there, or lacks a character\n"); return 3; }
    std::ofstream o(out, std::ios::binary);
    o << "// GENERATED by routes/dshow/tools/osd_picture.cpp (osd_picture --letters), not edited by hand: the status box's letters for systems without\n"
         "// Segoe UI, one string per character in OsdGlyphIndex order, packed as osd_letters.h says.\n// From " << std::string(from, from + wcslen(from))
      << "\n#pragma once\nnamespace pm {\ninline constexpr const char* kOsdLetterTable =";
    std::istringstream all(OsdLetterPack(l));
    for (std::string one; std::getline(all, one, ';');) o << "\n    \"" << one << ";\"";
    o << ";\n}   // namespace pm\n";
    printf("letters: %d characters, strip %d x %d\n", kOsdAtlasGlyphs, l.width, l.cellH);
    return o.good() ? 0 : 4;
}

int wmain(int argc, wchar_t** argv)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    if (argc == 6 && std::wstring(argv[1]) == L"--letters") return MakeLetters(argv[2], argv[3], argv[4], argv[5]);
    bool gpu = false, warp = false, rest = false, table = false; int checks = 0, failed = 0;
    for (bool more = true; more && argc > 5;) { const std::wstring a = argv[argc - 1]; more = (a == L"--gpu" && (gpu = true)) || (a == L"--warp" && (warp = true)) || (a == L"--rest" && (rest = true)) || (a == L"--table" && (table = true)); argc -= more; }
    if (argc < 5) { wprintf(L"usage: osd_picture <out.png> <width> <height> <change 0|1> [...], see the head of osd_picture.cpp\n"); return 2; }
    const std::wstring out = argv[1];
    const UINT w = UINT(_wtoi(argv[2])), h = UINT(_wtoi(argv[3]));
    const bool withChange = _wtoi(argv[4]) != 0;
    const std::wstring dlssg = argc > 5 ? argv[5] : L"", vsr = argc > 6 ? argv[6] : L"";   // argument 7 is not read: the engine comes from engine-pin.json
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // what runs: 3x DLSS Frame Generation + RTX Video Super Resolution level 4 on a 23.976 fps film (72 fps out), SDR to HDR
    Gpu nv; nv.family = kRtx50;
    OsdState now; now.fg = true; now.fgMethod = FgMethod::Dlssg; now.multiplier = 3; now.fgQuality = 0;
    // the filter's FileVersionString(path, nullptr) order: ProductVersion, then FileVersion
    auto anyVer = [](const std::wstring& p) { if (p.empty()) return std::wstring(); std::wstring v = FileVer(p, L"ProductVersion"); return v.empty() ? FileVer(p, L"FileVersion") : v; };
    now.fgVersion = anyVer(dlssg);
    now.sr = true; now.srMethod = Upscaler::Rtx; now.srLevel = 4; now.srVersion = anyVer(vsr);
    now.hdr = true;
    OsdVersions ver; ver.pushmpc = L"1.0.0";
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
        OsdStats st; st.queue = 2;
        for (int i = 0; i < 143; ++i) st.intervalsMs.push_back(i == 60 ? 27.8 : i == 110 ? 20.9 : 13.9);
        st.late = 3; st.dropGen = 2; st.dropReal = 0; st.skippedIn = 0; st.rdrDrawn = 41210; st.rdrDropped = 1;
        ProbeStats ps; ps.frames = 24;   // OSD-M7f: the renderer's present timing at its widest real words (all three values, n of N)
        for (int i = 0; i < 24; ++i) { ps.interval.Add(41.7f); ps.draw.Add(2.7f); if (i < 23) ps.offset.Add(10.3f); }
        st.rdrTiming = OsdRendererTiming(ps);
        statsRows = OsdStatsRows(st);
    }
    if (detail != OsdDetail::Basic) printf("detail %d: the Auto now / video / stats values are fixed samples; versions and driver are real reads\n", int(detail));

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
        OsdSources os; os.refreshHz = 240; os.displayBits = 10; os.hdrKnown = os.displayHdr = true; os.vrrKnown = true; os.vrr = true; os.vrrReach = 2;
        os.destW = 2560; os.destH = 1440; os.decoding = L"software decoding"; os.matrix = 4; os.range = 2; os.transfer = 15; os.sideRead = true;
        os.dvProfile = 8; os.masteringNits = 4000; os.maxCll = 4000; os.maxFall = 400; os.peakNits = 1000; os.fullFrameNits = 250; os.minNits = 0.0005f;
        if (argc > 11 && _wtoi(argv[11]) == 2) { os.vrToneMapType = 7; os.vrToneMapNits = 1000; }
        v2.hdr = OsdHdrRow(os, true); v2.display = OsdDisplayRow(os);
        v2.video = OsdVideoRow(f, os); v2.gpu = OsdGpuRow(9.4, 1000.0 / srcFps); v2.autoNow = OsdAutoNowRow(ph); v2.picture = OsdPictureRow(f.picture, ph, OsdHdrText(f, os));
        v2.drops = OsdDropsRow(3, 2, 0, 0);
        v2.stats = statsRows;
    }
    std::vector<std::vector<OsdSeg>> segLines = OsdLinesV2(detail, v2);
    // P864 argument 11 = 1: a PLUMBING PROOF line (not the redesign's layout): every new glyph in every palette colour, so the
    // picture shows the atlas marks and the colour path end to end
    if (argc > 11 && _wtoi(argv[11]) == 1)
        segLines.insert(segLines.begin(), std::vector<OsdSeg>{
            { std::wstring(1, kOsdDot) + L" fine", L"", L"" }, { std::wstring(1, kOsdDown) + L" stepped down", L"", L"", false, OsdCol::Warn },
            { L"! error", L"", L"", false, OsdCol::Bad }, { std::wstring(1, kOsdBusy) + L" checking", L"", L"", false, OsdCol::Busy },
            { std::wstring(1, kOsdUp) + L" up", L"", L"" }, { L"label", L"", L"", false, OsdCol::Dim }, { L"off", L"", L"", false, OsdCol::Off },
            { L"graph line", L"", L"", false, OsdCol::Line }, { L"red second", L"", L"", false, OsdCol::Mark },   // G2: the graph inks
            { L"3840" + std::wstring(1, kOsdTimes) + L"2160", L"", L"" } });
    const OsdLetters letters = table ? OsdLettersFrom(kOsdLetterTable) : OsdLettersHere();
    for (const auto& line : segLines) for (const OsdSeg& s : line) if (!OsdGlyphsOk(OsdSegText(s, false))) printf("line: %ls  [glyph outside the letters]\n", OsdSegText(s, false).c_str());
    const bool graphs = argc > 13 && _wtoi(argv[13]) != 0; OsdGraphLive<> live; const int64_t now100 = graphs ? FeedGraphs(live) : 0;
    const OsdLook look{ true, true, graphs, argc > 12 && _wtoi(argv[12]) == 1 }; const float light = rest ? kStatusRest : 1.0f;
    const auto paint = [&](OsdInk ink, float strong) { StatusPainter p({ kOsdStackThrottleMs, false }); return std::make_shared<const StatusPicture>(p.Paint(segLines, look, { w, h, ink }, letters, graphs ? &live : nullptr, now100, strong)); };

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
    const auto named = [&](const wchar_t* suffix) { std::wstring o = out; return o.insert(o.rfind(L'.'), suffix); };
    const Box box = paint(OsdInk::Srgb, light);
    if (!box->text) { printf("FAIL: no box\n"); return 3; }
    {   // what a painting takes: whole, and the graphs alone after new pictures
        const auto time = [](auto&& f) { std::vector<double> ms; for (int i = 0; i < 9; ++i) { const double a = MonoMs(); f(i); ms.push_back(MonoMs() - a); } std::sort(ms.begin(), ms.end()); return std::pair(ms[4], ms[0]); };
        const auto whole = time([&](int) { paint(OsdInk::Srgb, 1.0f); }); StatusPainter p({ kOsdStackThrottleMs, false });
        const auto again = [&](int i) { p.Paint(segLines, look, { w, h, OsdInk::Srgb }, letters, graphs ? &live : nullptr, now100 + (graphs ? i * 2000000LL : 0), 1.0f); }; again(-1);
        const auto part = time(again);
        printf("painted in %.2f ms (median of 9, least %.2f); once more %s %.2f ms (least %.2f)\n", whole.first, whole.second, graphs ? "with the graphs moved" : "unchanged", part.first, part.second);
    }
    // each part's pixels: f(the picture's index, the canvas' bytes, the part)
    const auto each = [&](const Box& b, auto&& f) { for (const auto& s : { b->text, b->graphs }) if (s) for (int y = 0; y < s->canvas.h; ++y) for (int x = 0; x < s->canvas.w; ++x)
        f(size_t(s->canvas.y + y) * w + size_t(s->canvas.x + x), &s->canvas.bgra[(size_t(y) * size_t(s->canvas.w) + size_t(x)) * 4], *s); };
    const std::vector<uint8_t> film = img; std::vector<uint8_t> player = img;
    each(box, [&](size_t i, const uint8_t* q, const StatusPart& s) {
        float c[3]; for (int k = 0; k < 3; ++k) c[k] = film[i * 3 + 2 - k] / 255.0f;
        OsdLaid(s.under, OsdInk::Srgb, q, c);
        for (int k = 0; k < 3; ++k) { img[i * 3 + 2 - k] = uint8_t(OsdSat(c[k]) * 255.0f + 0.5f); player[i * 3 + k] = uint8_t(std::min(255.0f, q[k] + (255 - q[3]) / 255.0f * film[i * 3 + k] + 0.5f)); }
    });
    bool ok = SavePng(out, img, w, h) && SavePng(named(L"-canvas"), player, w, h);
    if (!ok) printf("FAIL: PNG not written\n");
    if (gpu && ok) {
        Card card;
        if (!card.Open(film, w, h, warp)) { printf("GPU FAIL: %s\n", card.name.c_str()); return 6; }
        // the box as cut out of the pictures, 8 px of film around it
        const OsdCanvas &a = box->text->canvas, &z = box->graphs ? box->graphs->canvas : a;
        const int x0 = std::max(0, a.x - 8), y0 = std::max(0, a.y - 8), x1 = std::min(int(w), a.x + a.w + 7), y1 = std::min(int(h), z.y + z.h + 7); const size_t cw = size_t(x1 - x0), ch = size_t(y1 - y0);
        const auto cut = [&](const auto& f) { for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) f(size_t(y) * w + size_t(x), size_t(y - y0) * cw + size_t(x - x0)); };
        const auto say = [&](const char* what, double most, double limit, size_t outside) { const bool good = most <= limit && outside == 0; ok = ok && good; ++checks; failed += !good;
            printf("%s, %s: the shader against the processor at most %.3f / 255 (limit %.2f), changed outside the box %zu: %s\n", what, card.name.c_str(), most, limit, outside, good ? "PASS" : "FAIL"); };
        std::vector<uint8_t> in(size_t(w) * h); each(box, [&](size_t i, const uint8_t* q, const StatusPart&) { in[i] = q[3] ? 1 : 0; });
        {   // another box before it, so that what stands is what was copied last
            const std::vector<uint8_t> none = card.Sdr(nullptr); card.Sdr(paint(OsdInk::Srgb, 0.7f)); const std::vector<uint8_t> got = card.Sdr(box);
            if (none.empty() || got.empty()) { printf("GPU FAIL: no picture\n"); return 6; }
            int most = 0; size_t outside = 0; std::vector<uint8_t> shot(film.size()), crop(cw * ch * 3);
            for (size_t i = 0; i < size_t(w) * h; ++i) for (int k = 0; k < 3; ++k) { shot[i * 3 + k] = got[i * 4 + k]; most = std::max(most, std::abs(int(got[i * 4 + k]) - int(img[i * 3 + k]))); outside += !in[i] && got[i * 4 + k] != none[i * 4 + k]; outside += none[i * 4 + k] != film[i * 3 + k]; }
            cut([&](size_t i, size_t o) { std::copy_n(&shot[i * 3], 3, &crop[o * 3]); });
            SavePng(named(L"-gpu"), shot, w, h); SavePng(named(L"-gpu-box"), crop, UINT(cw), UINT(ch)); say("SDR", most, 1.0, outside);
        }
        {   // HDR10: in the PQ signal, the film as the shader itself gives it without a box
            const Box pqBox = paint(OsdInk::Pq, light); const std::vector<uint16_t> none = card.Hdr(nullptr); card.Hdr(paint(OsdInk::Pq, 0.7f)); const std::vector<uint16_t> got = card.Hdr(pqBox);
            if (none.empty() || got.empty()) { printf("GPU FAIL: no HDR10 picture\n"); return 7; }
            const auto signal = [](const uint16_t* q, float o[3]) { float n[3]; DecodeY416A(q, n); for (int k = 0; k < 3; ++k) o[k] = float(PqOetfD(n[k] / 10000.0)); };
            double most = 0; size_t outside = 0;
            each(pqBox, [&](size_t i, const uint8_t* q, const StatusPart& s) { float want[3], is[3]; signal(&none[i * 4], want); signal(&got[i * 4], is); OsdLaid(s.under, OsdInk::Pq, q, want); for (int k = 0; k < 3; ++k) most = std::max(most, std::fabs(double(is[k]) - want[k]) * 255.0); });
            for (size_t i = 0; i < in.size(); ++i) if (!in[i]) outside += std::memcmp(&none[i * 4], &got[i * 4], 8) != 0;
            std::vector<uint16_t> raw(cw * ch * 4); std::vector<uint8_t> view(cw * ch * 3);
            cut([&](size_t i, size_t o) {
                std::copy_n(&got[i * 4], 4, &raw[o * 4]); float n[3]; DecodeY416A(&got[i * 4], n); const double n2[3] = { n[0], n[1], n[2] }; double v[3]; Mul3(kM2020to709, n2, v);
                for (int k = 0; k < 3; ++k) view[o * 3 + 2 - k] = uint8_t(std::pow(std::clamp(v[k] / 203.0, 0.0, 1.0), 1.0 / 2.2) * 255.0 + 0.5);
            });
            std::wstring dump = named(L"-hdr-y416-box"); dump = dump.substr(0, dump.rfind(L'.')) + L".raw"; std::ofstream(dump, std::ios::binary).write(reinterpret_cast<const char*>(raw.data()), std::streamsize(raw.size() * 2));
            SavePng(named(L"-hdr-sdrview-box"), view, UINT(cw), UINT(ch)); say("HDR10", most, 0.25, outside);
        }
    }
    if (checks) printf("osd_picture: %d checks, %d failed\n", checks, failed);
    CoUninitialize();
    return ok ? 0 : 4;
}
