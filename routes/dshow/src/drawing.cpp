// The filter's own D3D11 device and every pass it draws: the upload of a source frame, the conversions into the output sample's format, SDR to HDR's
// limiter statistics, and the GPU time of the conversion.
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/page_status.h"
#include "platform/store/measured_gpu.h"   // the measured GPU, for the companion app
#include "d3d11_built.h"   // the filter's shaders, compiled with it (pushmpc/shaders/d3d11.cmake, filter_output.hlsl)
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

// constant buffers (filter_output.hlsl)
static constexpr UINT kCbSourceBytes = 80, kCbDvBytes = 112, kCbDvCurveRows = 178, kCbYuvBytes = 48;
static constexpr UINT kCbSlots = 6, kTriangle = 3;         // one triangle covers the target
static constexpr UINT kUavY416 = 3;                        // u3
static constexpr UINT kUp8 = 7;                            // up to whole groups of 8 pixels
static constexpr int kDvCols = 3, kDvLms = 12;             // the Dolby Vision block: 3 rows of 4 for YCbCr -> LMS, then LMS -> RGB
static constexpr int kSpecDeviceMs = 500;                  // the device made at the input connection is waited for this long
static constexpr double kLimDownS = 0.15, kLimUpS = 1.5;   // the limiter's attack and release
static constexpr size_t kConvFrames = 120, kPercent95 = 95;
static constexpr float kSpanY10 = 876, kSpanC10 = 896, kSpanY8 = 219, kSpanC8 = 224;   // video range: codes from black to white, chroma's full swing
// R'G'B' from Y'CbCr, the matrices by DXVA2 / Media Foundation number: r = y + rv v, g = y - gu u - gv v, b = y + bu u. From each standard's Kr and Kb
// (rv = 2 (1 - Kr), bu = 2 (1 - Kb), gu = bu Kb / Kg, gv = rv Kr / Kg): ITU-R BT.601-7 (0.299, 0.114), BT.2020-2 (0.2627, 0.0593), BT.709-6 (0.2126, 0.0722).
struct YuvMatrix { UINT id, id2; float rv, gu, gv, bu; };
static constexpr YuvMatrix kYuv[] = { { 2, 2, 1.402f, 0.344136f, 0.714136f, 1.772f }, { 4, 5, 1.4746f, 0.16455f, 0.57135f, 1.8814f },
                                      { 1, 1, 1.5748f, 0.1873f, 0.4681f, 1.8556f } };   // the last one for every other number

namespace built = pushmpc::shaders::built;
bool CPushMpcFilter::HasHardwareAdapter()
{
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return false;
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++) {
        DXGI_ADAPTER_DESC1 d = {};
        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414) return true;
        a.Reset();
    }
    return false;
}
void CPushMpcFilter::EnsureGpu(uint64_t luid)
{
    if (m_gpuKnown && (luid == 0 || luid == m_gpuLuid)) return;
    if (m_rt.root.empty() && m_rt.error.empty()) m_rt = ResolveRuntime(m_cfg);
    std::wstring log;
    pm::Gpu g = QueryGpu(m_rt, luid, &log);
    { std::lock_guard<std::mutex> lk(m_autoLock); m_gpu = g; m_costs.card = pm::CardFactor(g.name, g.family); }
    m_gpuKnown = g.family != pm::kFamUnknown; m_gpuLuid = luid;
    if (m_gpuKnown) pm::SaveMeasuredGpu({ g.family, g.available, g.hardware, luid, g.name });   // the companion app's GPU (an unknown keeps the last)
    LogW(log);
    { std::lock_guard<std::mutex> lk(g_statusLock); g_gpu = g; g_gpuKnown = m_gpuKnown; }
}

// ------------------------------------------------------------------------------------------------ device
HRESULT CPushMpcFilter::CreateDevice(UINT preferredIndex)
{
    ComPtr<IDXGIFactory1> f;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&f));
    if (FAILED(hr)) return hr;
    ComPtr<IDXGIAdapter1> pick, a;
    DXGI_ADAPTER_DESC1 d = {};
    // MPC-VR's adapter (the one it presents on), any vendor; else the first hardware adapter
    auto hardware = [](const DXGI_ADAPTER_DESC1& x) { return !(x.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && x.VendorId != 0x1414; };
    if (SUCCEEDED(f->EnumAdapters1(preferredIndex, &a)) && SUCCEEDED(a->GetDesc1(&d)) && hardware(d)) pick = a;
    for (UINT i = 0; !pick && SUCCEEDED(f->EnumAdapters1(i, &a)); i++) {
        if (SUCCEEDED(a->GetDesc1(&d)) && hardware(d)) pick = a;
    }
    if (!pick) { Log("no hardware adapter"); return E_FAIL; }
    pick->GetDesc1(&d);
    m_gpuName = d.Description;
    EnsureGpu((uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart);
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    const int64_t qDev = Qpc();
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (auto spec = std::move(m_spec)) {
        // fast start: the device made at the input connection, when it is on the adapter MPC-VR presents on
        std::unique_lock<std::mutex> lk(spec->lock);
        spec->cv.wait_for(lk, std::chrono::milliseconds(kSpecDeviceMs), [&] { return spec->done; });
        if (spec->done && spec->dev && spec->luid.LowPart == d.AdapterLuid.LowPart && spec->luid.HighPart == d.AdapterLuid.HighPart) {
            dev = spec->dev; ctx = spec->ctx;
            Log(std::format("fast start: the D3D11 device made at the input connection is used ({:.0f} ms there)", spec->ms));
        }
    }
    hr = dev ? S_OK : D3D11CreateDevice(pick.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        fl, 2, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) { Log(std::format("D3D11CreateDevice failed 0x{:08X}", uint32_t(hr))); return hr; }
    const int64_t qShaders = Qpc();
    ComPtr<ID3D10Multithread> mt;
    ctx.As(&mt);
    if (mt) mt->SetMultithreadProtected(TRUE);
    m_device = dev; m_ctx = ctx;
    ctx.As(&m_ctx4);
    if (const char* bad = pushmpc::shaders::Create(dev.Get(), { { &m_vs, &built::VS }, { &m_psRgb, &built::PS_RGB }, { &m_psYuv, &built::PS_YUV } }, hr)) {
        Log(pushmpc::shaders::Failed(bad, hr)); m_device.Reset(); m_ctx.Reset(); m_ctx4.Reset(); return hr;
    }
    UINT y416 = 0;
    dev->CheckFormatSupport(DXGI_FORMAT_Y416, &y416);
    const bool y416Uav = (y416 & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) != 0;
    Log(std::format("Y416 support 0x{:08X} (typed UAV {})", y416, y416Uav ? "yes" : "no"));
    m_fmtOff = y416Uav ? 0u : 1u << int(Fmt::Y416);
    const std::pair<Fmt, std::vector<pushmpc::shaders::Want>> hdrOut[] = {
        { Fmt::Y410, { { &m_csRgb2Y410, &built::CS_RGB2Y410 }, { &m_csP0102Y410, &built::CS_P0102Y410 } } },
        { Fmt::Y416, { { &m_csRgb2Y416, &built::CS_RGB2Y416 }, { &m_csP0102Y416, &built::CS_P0102Y416 } } },
        { Fmt::P010H, { { &m_csRgb2P010Y, &built::CS_RGB2P010_Y }, { &m_csRgb2P010UV, &built::CS_RGB2P010_UV },
                        { &m_csP0102P010Y, &built::CS_P0102P010_Y }, { &m_csP0102P010UV, &built::CS_P0102P010_UV } } } };
    for (const auto& [fmt, want] : hdrOut)
        if (const char* bad = pushmpc::shaders::Create(dev.Get(), want, hr)) { m_fmtOff |= 1u << int(fmt); Log(std::format("{}: {} output off", pushmpc::shaders::Failed(bad, hr), FmtName(fmt))); }
    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = 16; cbd.Usage = D3D11_USAGE_DEFAULT; cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    dev->CreateBuffer(&cbd, nullptr, &m_cbSize);
    {
        D3D11_BUFFER_DESC sbd = cbd; sbd.ByteWidth = kCbSourceBytes;
        dev->CreateBuffer(&sbd, nullptr, &m_cbSrc);
        D3D11_BUFFER_DESC dbd = cbd; dbd.ByteWidth = kCbDvBytes; // 7 float4: the Dolby Vision profile 5 block
        dev->CreateBuffer(&dbd, nullptr, &m_cbDv);
        D3D11_BUFFER_DESC obd = cbd; obd.ByteWidth = UINT(sizeof(OsdCb));
        dev->CreateBuffer(&obd, nullptr, &m_cbOsd);
        BuildOsdAtlas(dev.Get());
        {   // P902: t3 (graph A columns), the same layout osd_picture binds: R32G32B32A32_FLOAT buffer SRV, 3 float4 per column
            D3D11_BUFFER_DESC gd{}; gd.ByteWidth = UINT(kOsdGraphGpuT3Max * sizeof(OsdGraphGpuCol)); gd.Usage = D3D11_USAGE_DEFAULT; gd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = UINT(kOsdGraphGpuT3Max * (sizeof(OsdGraphGpuCol) / 16));   // G5: two stacked graphs
            if (FAILED(dev->CreateBuffer(&gd, nullptr, &m_osdGraphBuf)) || FAILED(dev->CreateShaderResourceView(m_osdGraphBuf.Get(), &sv, &m_osdGraphSrv))) {
                m_osdGraphBuf.Reset(); m_osdGraphSrv.Reset(); Log("OSD: the graph column buffer could not be made: no graph in the status box");
            }
        }
        D3D11_BUFFER_DESC xbd = cbd; xbd.ByteWidth = kCbDvCurveRows * 16;
        dev->CreateBuffer(&xbd, nullptr, &m_cbDvx);
    }
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, &m_sampler);
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = kCbYuvBytes; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    dev->CreateBuffer(&bd, nullptr, &m_cb);
    UINT y410 = 0;
    dev->CheckFormatSupport(DXGI_FORMAT_Y410, &y410);
    Log(std::format("device setup timing: D3D11CreateDevice {:.0f} ms, shaders and the rest {:.0f} ms", QpcMs(qShaders - qDev), QpcMs(Qpc() - qShaders)));
    LUID l = d.AdapterLuid;
    Log(std::format("own D3D11 device on {} (vendor {:04X}, LUID {:08X}:{:08X}), MPC-VR preferred adapter index {}; Y410 support 0x{:08X} (render target {})",
        Narrow(d.Description), d.VendorId, uint32_t(l.HighPart), l.LowPart, preferredIndex, y410, (y410 & D3D11_FORMAT_SUPPORT_RENDER_TARGET) ? "yes" : "no"));
    return S_OK;
}
HRESULT CPushMpcFilter::EnsureUpload()
{
    if (m_upload) return S_OK;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = m_inW; td.Height = m_inH; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = m_inP010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DYNAMIC; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &m_upload);
    if (FAILED(hr)) { Log(std::format("upload texture failed 0x{:08X}", uint32_t(hr))); return hr; }
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
    sv.Format = m_inP010 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
    m_device->CreateShaderResourceView(m_upload.Get(), &sv, &m_uploadY);
    sv.Format = m_inP010 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
    m_device->CreateShaderResourceView(m_upload.Get(), &sv, &m_uploadUV);
    return S_OK;
}
HRESULT CPushMpcFilter::Upload(IMediaSample* pIn)
{
    if (!m_device || FAILED(EnsureUpload())) return E_FAIL;
    BYTE* src = nullptr;
    if (FAILED(pIn->GetPointer(&src)) || !src) return E_FAIL;
    const LONG len = pIn->GetActualDataLength();
    const UINT rowBytes = m_inW * (m_inP010 ? 2 : 1);
    if (len < LONG(m_inStride * m_inH * kHalfRows420 / 2)) { Log(std::format("short input sample {} bytes", len)); return E_FAIL; }
    const int64_t q0 = Qpc();
    D3D11_MAPPED_SUBRESOURCE m = {};
    HRESULT hr = m_ctx->Map(m_upload.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (FAILED(hr)) return hr;
    BYTE* dst = (BYTE*)m.pData;
    for (UINT y = 0; y < m_inH; y++) memcpy(dst + size_t(y) * m.RowPitch, src + size_t(y) * m_inStride, rowBytes);
    BYTE* dstUV = dst + size_t(m.RowPitch) * m_inH;
    const BYTE* srcUV = src + size_t(m_inStride) * m_inH;
    for (UINT y = 0; y < m_inH / 2; y++) memcpy(dstUV + size_t(y) * m.RowPitch, srcUV + size_t(y) * m_inStride, rowBytes);
    m_ctx->Unmap(m_upload.Get(), 0);
    m_uploadMs += QpcMs(Qpc() - q0);
    m_uploads++;
    return S_OK;
}
// A free output sample with its texture in format f. streaming: called on the streaming thread (Receive).
CD3D11Sample* CPushMpcFilter::GetFree(const OutFmt& f, bool streaming)
{
    auto* pin = Out();
    if (!pin->ours) return nullptr;
    for (;;) {
        if (m_flushing || m_quit || m_stopReq) return nullptr;
        IMediaSample* s = nullptr;
        HRESULT hr = pin->ours->GetBuffer(&s, nullptr, nullptr, AM_GBF_NOWAIT);
        if (SUCCEEDED(hr) && s) {
            auto* d = static_cast<CD3D11Sample*>(s);
            if (FAILED(CD3D11Allocator::EnsureTexture(m_device.Get(), d, f))) { d->Release(); return nullptr; }
            return d;
        }
        if (hr == VFW_E_NOT_COMMITTED) return nullptr;
        WaitForSingleObject(m_hWake, 1);
        (void)streaming;
    }
}
// records a full-target draw on a deferred context and executes it with the immediate context's state restored, so
// MPC-VR's pipeline state on the shared immediate context is untouched
void CPushMpcFilter::Draw(ID3D11DeviceContext* def, CD3D11Sample* s, ID3D11PixelShader* ps, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b)
{
    D3D11_VIEWPORT vp = { 0, 0, float(s->fmt.w), float(s->fmt.h), 0, 1 };
    ID3D11RenderTargetView* rtv = s->rtv.Get();
    def->OMSetRenderTargets(1, &rtv, nullptr);
    def->RSSetViewports(1, &vp);
    def->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    def->IASetInputLayout(nullptr);
    def->VSSetShader(m_vs.Get(), nullptr, 0);
    def->PSSetShader(ps, nullptr, 0);
    ID3D11ShaderResourceView* srv[2] = { a, b };
    def->PSSetShaderResources(0, b ? 2 : 1, srv);
    ID3D11SamplerState* smp = m_sampler.Get();
    def->PSSetSamplers(0, 1, &smp);
    FillOsd(def, s->fmt.w, s->fmt.h, ps == m_psRgb.Get(), ps == m_psRgb.Get());   // P902: graph A only on the SDR draw (PS_RGB)
    ID3D11Buffer* cb[6] = { m_cb.Get(), nullptr, nullptr, m_cbDv.Get(), m_cbDvx.Get(), m_cbOsd.Get() };
    def->PSSetConstantBuffers(0, kCbSlots, cb);
    { ID3D11ShaderResourceView* o[2] = { m_osdSrv.Get(), m_osdGraphSrv.Get() }; def->PSSetShaderResources(2, 2, o); }   // t2 atlas, t3 graph
    def->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    def->RSSetState(nullptr);
    def->Draw(kTriangle, 0);
    ComPtr<ID3D11CommandList> cl;
    def->FinishCommandList(FALSE, &cl);
    m_ctx->ExecuteCommandList(cl.Get(), TRUE);
}
// constants of the HDR10 compute shaders (cbuffer C: output size; cbuffer S: source size, code scale, SDR flags)
void CPushMpcFilter::SetComputeConstants(ID3D11DeviceContext* def, CD3D11Sample* s, bool sdrIn, bool srcSdr, bool graph)
{
    const UINT size[4] = { s->fmt.w, s->fmt.h, 0, 0 };
    def->UpdateSubresource(m_cbSize.Get(), 0, nullptr, size, 0, 0);
    Itm itm; { std::lock_guard<std::mutex> lk(m_itmLock); itm = m_itm; }
    const float k = m_itmK.load() >= 0.0f ? std::min(m_itmK.load(), itm.kUser) : itm.kUser;
    struct { UINT w, h; float codeScale, sdrIn, srcSdr, dvP5, dvNorm, itmOn; float itm0[4], itm1[4], itm2[4]; } src = { m_inW, m_inH, m_inP010 ? 65535.0f / 64.0f : 255.0f * 4.0f,
        sdrIn ? 1.0f : 0.0f, srcSdr ? 1.0f : 0.0f, (m_dvP5 && m_dvCur.active && !sdrIn) ? 1.0f : 0.0f, m_inP010 ? (65535.0f / 64.0f) / 1023.0f : 1.0f,
        itm.on && !m_cfg.itmBypass ? 1.0f : 0.0f, { itm.gamma, itm.pw, k, itm.t }, { itm.p, itm.mix, 1.0f, 0.0f },
        { itm.rtx && !m_cfg.itmBypass ? 1.0f : 0.0f, std::clamp(k, 0.0f, 1.0f), itm.pw, 0.0f } };
    def->UpdateSubresource(m_cbSrc.Get(), 0, nullptr, &src, 0, 0);
    FillOsd(def, s->fmt.w, s->fmt.h, sdrIn || !srcSdr, graph && (sdrIn || !srcSdr));   // P905: graph A on the compute (PQ) paths too
    ID3D11Buffer* cb[6] = { m_cb.Get(), m_cbSize.Get(), m_cbSrc.Get(), m_cbDv.Get(), m_cbDvx.Get(), m_cbOsd.Get() };
    def->CSSetConstantBuffers(0, kCbSlots, cb);
    { ID3D11ShaderResourceView* o[2] = { m_osdSrv.Get(), m_osdGraphSrv.Get() }; def->CSSetShaderResources(2, 2, o); }   // t2 atlas, t3 graph
    ID3D11SamplerState* smp = m_sampler.Get();
    def->CSSetSamplers(0, 1, &smp);
}
// the same for the compute shaders that write Y410 through its UAV
void CPushMpcFilter::Dispatch(ID3D11DeviceContext* def, CD3D11Sample* s, ID3D11ComputeShader* cs, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, bool sdrIn, bool srcSdr)
{
    SetComputeConstants(def, s, sdrIn, srcSdr);
    def->CSSetShader(cs, nullptr, 0);
    ID3D11ShaderResourceView* srv[2] = { a, b };
    def->CSSetShaderResources(0, b ? 2 : 1, srv);
    ID3D11UnorderedAccessView* uav = s->uav.Get();
    def->CSSetUnorderedAccessViews(s->fmt.fmt == Fmt::Y416 ? kUavY416 : 0, 1, &uav, nullptr); // u3: Y416 (R16G16B16A16), u0: Y410 (R32_UINT)
    def->Dispatch((s->fmt.w + kUp8) / 8, (s->fmt.h + kUp8) / 8, 1);
    ComPtr<ID3D11CommandList> cl;
    def->FinishCommandList(FALSE, &cl);
    m_ctx->ExecuteCommandList(cl.Get(), TRUE);
}
HRESULT CPushMpcFilter::EnsureScratch(P010Scratch& s, UINT w, UINT h)
{
    if (s.tex && s.w == w && s.h == h) return S_OK;
    s = {};
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_P010;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &s.tex);
    ComPtr<ID3D11Device3> d3;
    if (SUCCEEDED(hr)) hr = m_device.As(&d3);
    for (int plane = 0; SUCCEEDED(hr) && plane < 2; plane++) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC1 ud = {};
        ud.Format = plane == 0 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R16G16_UNORM;
        ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        ud.Texture2D.MipSlice = 0; ud.Texture2D.PlaneSlice = UINT(plane);
        ComPtr<ID3D11UnorderedAccessView1> v;
        hr = d3->CreateUnorderedAccessView1(s.tex.Get(), &ud, &v);
        if (SUCCEEDED(hr)) (plane == 0 ? s.y : s.uv) = v;
    }
    if (FAILED(hr)) { Log(std::format("P010 scratch {}x{} failed 0x{:08X}", w, h, uint32_t(hr))); s = {}; return hr; }
    s.w = w; s.h = h;
    return S_OK;
}
// The Auto limiter of PushMPC's SDR to HDR curve: a global, slow cap on the expansion
// term only. Each real frame's statistics (CS_ItmStats on pushcore's SDR RGB8) are read back a few frames later; from
// them k_lim = (target / paper white - mean Y) / mean(Y E(s) / s), clamped to 0..k, so the frame-average light stays at
// the target; k follows k_lim with attack 0.15 s (down) and release 1.5 s (up), and snaps at a scene cut (the cut guard's
// count from pushcore, or a jump of the mean signal by more than 0.10 when no guard runs). k changes on real frames only,
// so a real frame and its generated frames get the same curve.
void CPushMpcFilter::ItmLimit(ID3D11ShaderResourceView* srv, CD3D11Sample* s, bool real, bool hdrIn)
{
    if (!real || !srv || m_lim.failed || !m_ctx || !m_device) return;
    if (hdrIn ? !m_rtxLim.load() : !m_itmOn.load()) return;   // RTX Video HDR's output (HDR in) or the curve's input (SDR)
    Itm itm; { std::lock_guard<std::mutex> lk(m_itmLock); itm = m_itm; }
    if (itm.kUser <= 0.0f || !itm.limit) { m_itmK = -1.0f; return; }
    if (!m_lim.acc) {
        HRESULT hr = S_OK; const char* bad = pushmpc::shaders::Create(m_device.Get(), { { &m_lim.cs, &built::CS_ItmStats } }, hr);
        if (bad) Log(pushmpc::shaders::Failed(bad, hr));
        D3D11_BUFFER_DESC d = {}; d.ByteWidth = 16; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_UNORDERED_ACCESS; d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        D3D11_UNORDERED_ACCESS_VIEW_DESC u = {}; u.Format = DXGI_FORMAT_R32_TYPELESS; u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; u.Buffer.NumElements = 4; u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        D3D11_BUFFER_DESC sd = {}; sd.ByteWidth = 16; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        bool ok = !bad && SUCCEEDED(m_device->CreateBuffer(&d, nullptr, &m_lim.acc)) && SUCCEEDED(m_device->CreateUnorderedAccessView(m_lim.acc.Get(), &u, &m_lim.uav));
        for (auto& st : m_lim.staging) ok = ok && SUCCEEDED(m_device->CreateBuffer(&sd, nullptr, &st));
        if (!ok) { m_lim.failed = true; m_lim.acc.Reset(); Log("SDR to HDR limiter: GPU resources failed; the boost runs without the limiter"); return; }
    }
    // results of earlier real frames (blocking only when all four slots are in flight)
    while (m_lim.read < m_lim.written) {
        const uint32_t slot = uint32_t(m_lim.read % 4);
        D3D11_MAPPED_SUBRESOURCE mp = {};
        const HRESULT hr = m_ctx->Map(m_lim.staging[slot].Get(), 0, D3D11_MAP_READ, m_lim.written - m_lim.read >= 4 ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &mp);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) break;
        m_lim.read++;
        if (FAILED(hr)) continue;
        uint32_t v[4] = {};
        std::memcpy(v, mp.pData, sizeof(v));
        m_ctx->Unmap(m_lim.staging[slot].Get(), 0);
        if (!v[3]) continue;
        const float n = float(v[3]) * 1024.0f, extra = float(v[0]) / n, meanY = float(v[1]) / n, mean = float(v[2]) / n;
        const float kLim = std::clamp((itm.target / itm.pw - meanY) / std::max(extra, 1e-5f), 0.0f, itm.kUser);
        uint64_t cuts = m_lim.cuts;
        if ((g_coreFeatures & PUSHCORE_FEATURE_CUT_COUNT) && m_core) { PushCoreStats st = { sizeof(st) }; if (m_api->stats(m_core, &st) == PUSHCORE_OK) cuts = st.cutGuardCuts; }
        const bool cut = cuts != m_lim.cuts || (m_lim.lastMean >= 0.0f && std::fabs(mean - m_lim.lastMean) > 0.10f);
        float k = m_itmK.load();
        if (k < 0.0f || cut) k = kLim;
        else {
            const double dt = std::clamp(QpcMs(m_lim.qpc[slot] - m_lim.lastQpc) / 1000.0, 0.0, 1.0);
            k += float((kLim - k) * (1.0 - std::exp(-dt / (kLim < k ? kLimDownS : kLimUpS))));
        }
        m_itmK = k; m_lim.cuts = cuts; m_lim.lastMean = mean; m_lim.lastQpc = m_lim.qpc[slot];
    }
    // this real frame's statistics
    const UINT zero[4] = {};
    m_ctx->ClearUnorderedAccessViewUint(m_lim.uav.Get(), zero);
    SetComputeConstants(m_ctx.Get(), s, !hdrIn, false, false);   // P905: no graph fill on the statistics pass
    m_ctx->CSSetShader(m_lim.cs.Get(), nullptr, 0);
    m_ctx->CSSetShaderResources(0, 1, &srv);
    ID3D11UnorderedAccessView* uav = m_lim.uav.Get();
    m_ctx->CSSetUnorderedAccessViews(4, 1, &uav, nullptr);
    m_ctx->Dispatch(((s->fmt.w + kUp8) / 8 + kUp8) / 8, ((s->fmt.h + kUp8) / 8 + kUp8) / 8, 1);
    ID3D11UnorderedAccessView* noUav = nullptr; ID3D11ShaderResourceView* noSrv = nullptr;
    m_ctx->CSSetUnorderedAccessViews(4, 1, &noUav, nullptr);
    m_ctx->CSSetShaderResources(0, 1, &noSrv);
    const uint32_t w = uint32_t(m_lim.written % 4);
    m_ctx->CopyResource(m_lim.staging[w].Get(), m_lim.acc.Get());
    m_lim.qpc[w] = Qpc();
    m_lim.written++;
}
// D3D11 timestamps around the HDR10 output conversion of each output frame (four in flight; a frame finding them all
// busy is not timed). Median and p95 of 120 frames go to the log every 10 s (ItmBypass=1 times the same pass without
// the curve, for the A/B).
void CPushMpcFilter::ConvBegin()
{
    m_conv.open = false;
    if (!m_ctx || !m_device) return;
    if (!m_conv.disjoint[0]) {
        D3D11_QUERY_DESC dj = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, ts = { D3D11_QUERY_TIMESTAMP, 0 };
        for (int i = 0; i < 4; i++)
            if (FAILED(m_device->CreateQuery(&dj, &m_conv.disjoint[i])) || FAILED(m_device->CreateQuery(&ts, &m_conv.t0[i])) || FAILED(m_device->CreateQuery(&ts, &m_conv.t1[i])))
                { for (auto& q : m_conv.disjoint) q.Reset(); return; }
    }
    while (m_conv.done < m_conv.issued) {
        const uint32_t sl = uint32_t(m_conv.done % 4);
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {}; UINT64 a = 0, b = 0;
        if (m_ctx->GetData(m_conv.disjoint[sl].Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
        if (m_ctx->GetData(m_conv.t0[sl].Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
        if (m_ctx->GetData(m_conv.t1[sl].Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
        m_conv.done++;
        if (!dj.Disjoint && dj.Frequency && b >= a) m_conv.ms.push_back(float(double(b - a) * 1000.0 / double(dj.Frequency)));
    }
    if (m_conv.ms.size() >= kConvFrames) {
        std::vector<float> v = m_conv.ms; m_conv.ms.clear();
        std::sort(v.begin(), v.end());
        m_convMs = v[v.size() / 2];
        const LONGLONG q = Qpc();
        if (!m_conv.lastLog || QpcMs(q - m_conv.lastLog) >= 10000.0) {
            m_conv.lastLog = q;
            if (m_conv.sdr)   // the SDR draw of each output frame into the renderer's sample (the "show" side of the cost study)
                Log(std::format("SDR output conversion GPU time (pushcore's RGB into the renderer's sample): median {:.3f} ms, p95 {:.3f} ms over {} frames",
                    v[v.size() / 2], v[v.size() * kPercent95 / 100], v.size()));
            else
            Log(std::format("HDR10 output conversion GPU time ({}): median {:.3f} ms, p95 {:.3f} ms over {} frames", !m_itmOn.load() ? "no SDR to HDR curve"
                : m_cfg.itmBypass ? "ItmBypass: the plain 203 cd/m2 mapping" : "with PushMPC's SDR to HDR curve", v[v.size() / 2], v[v.size() * kPercent95 / 100], v.size()));
        }
    }
    if (m_conv.issued - m_conv.done >= 4) return;
    const uint32_t sl = uint32_t(m_conv.issued % 4);
    m_ctx->Begin(m_conv.disjoint[sl].Get());
    m_ctx->End(m_conv.t0[sl].Get());
    m_conv.open = true;
}
void CPushMpcFilter::ConvEnd()
{
    if (!m_conv.open) return;
    const uint32_t sl = uint32_t(m_conv.issued % 4);
    m_ctx->End(m_conv.t1[sl].Get());
    m_ctx->End(m_conv.disjoint[sl].Get());
    m_conv.issued++; m_conv.open = false;
}
// two compute passes (luma at full size, chroma at half size) into the scratch, then one copy into the sample
void CPushMpcFilter::DispatchP010(ID3D11DeviceContext* def, CD3D11Sample* s, P010Scratch& scr, bool fromRgb, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, bool sdrIn, bool srcSdr)
{
    if (FAILED(EnsureScratch(scr, s->fmt.w, s->fmt.h))) return;
    SetComputeConstants(def, s, sdrIn, srcSdr);
    ID3D11ShaderResourceView* srv[2] = { a, b };
    def->CSSetShaderResources(0, b ? 2 : 1, srv);
    ID3D11UnorderedAccessView* uav[2] = { scr.y.Get(), scr.uv.Get() };
    def->CSSetUnorderedAccessViews(1, 2, uav, nullptr);
    def->CSSetShader(fromRgb ? m_csRgb2P010Y.Get() : m_csP0102P010Y.Get(), nullptr, 0);
    def->Dispatch((s->fmt.w + kUp8) / 8, (s->fmt.h + kUp8) / 8, 1);
    def->CSSetShader(fromRgb ? m_csRgb2P010UV.Get() : m_csP0102P010UV.Get(), nullptr, 0);
    def->Dispatch((s->fmt.w / 2 + kUp8) / 8, (s->fmt.h / 2 + kUp8) / 8, 1);
    ComPtr<ID3D11CommandList> cl;
    def->FinishCommandList(FALSE, &cl);
    m_ctx->ExecuteCommandList(cl.Get(), TRUE);
    m_ctx->CopyResource(s->tex.Get(), scr.tex.Get());
}
// the Dolby Vision profile 5 block of the warm-up shaders, in PushFPS's lane layout (DolbyVisionP5.h)
void CPushMpcFilter::SetDvConstants(ID3D11DeviceContext* def)
{
    float c[28] = {};
    for (int row = 0; row < kDvCols; ++row) {
        for (int col = 0; col < kDvCols; ++col) { c[row * 4 + col] = m_dvCur.ycc[row * kDvCols + col]; c[kDvLms + row * 4 + col] = m_dvCur.lms[row * kDvCols + col]; }
        c[row * 4 + kDvCols] = m_dvCur.curve[0][row];
        c[kDvLms + row * 4 + kDvCols] = m_dvCur.curve[1][row];
    }
    c[24] = m_dvCur.curve[2][0]; c[25] = m_dvCur.curve[2][1]; c[26] = m_dvCur.curve[2][2];
    c[27] = m_dvCur.active ? 1.0f : 0.0f;
    def->UpdateSubresource(m_cbDv.Get(), 0, nullptr, c, 0, 0);
    static float x[178][4] = {};
    std::memcpy(x, m_dvCur.exactCurve, sizeof(m_dvCur.exactCurve));
    x[177][0] = m_dvCur.active && m_dvCur.exact ? 1.0f : 0.0f;
    if (m_cbDvx) def->UpdateSubresource(m_cbDvx.Get(), 0, nullptr, x, 0, 0);
}
void CPushMpcFilter::SetYuvConstants(ID3D11DeviceContext* def, bool hdrToSdr)
{
    DXVA2_ExtendedFormat ex; ex.value = m_inCtrl;
    const bool full = m_inCtrl && ex.NominalRange == DXVA2_NominalRange_0_255;
    float c[12] = {};
    if (m_inP010) { // UNORM16 holds the 10-bit code in the high bits
        const float k = 64.0f / 65535.0f;
        c[0] = full ? 0 : 64 * k; c[1] = full ? 1.0f / (1023 * k) : 1.0f / (kSpanY10 * k); c[2] = 512 * k; c[3] = full ? 1.0f / (1023 * k) : 1.0f / (kSpanC10 * k);
    } else {
        c[0] = full ? 0 : 16.0f / 255; c[1] = full ? 1.0f : 255.0f / kSpanY8; c[2] = 128.0f / 255; c[3] = full ? 1.0f : 255.0f / kSpanC8;
    }
    const UINT m = m_inCtrl ? ex.VideoTransferMatrix : (m_visW <= 1024 && m_visH <= 576 ? 2 : 1);
    const YuvMatrix* y = std::begin(kYuv);
    while (y != std::end(kYuv) - 1 && m != y->id && m != y->id2) ++y;
    c[4] = y->rv; c[5] = y->gu; c[6] = y->gv; c[7] = y->bu;
    c[8] = hdrToSdr ? 1.0f : 0.0f;
    c[9] = (m_dvP5 && m_dvCur.active) ? 1.0f : 0.0f;          // Dolby Vision profile 5 warm-up conversion
    c[10] = m_inP010 ? (65535.0f / 64.0f) / 1023.0f : 1.0f;   // sample -> full-range normalised code
    c[11] = (m_inCtrl && ex.VideoTransferFunction == kTransHLG && !(m_dvP5 && m_dvCur.active)) ? 1.0f : 0.0f;   // HLG source -> PQ
    def->UpdateSubresource(m_cb.Get(), 0, nullptr, c, 0, 0);
}
// a source frame (upload texture) into a sample, converted into the output's signal and size (warm-up, reload, fallback)
void CPushMpcFilter::DrawSource(CD3D11Sample* s)
{
    if (s->fmt.fmt == Fmt::NV12 || s->fmt.fmt == Fmt::P010) {
        m_ctx->CopyResource(s->tex.Get(), m_upload.Get());
        return;
    }
    if (!m_defRecv) m_device->CreateDeferredContext(0, &m_defRecv);
    const bool srcHdr = InputHdr();
    SetYuvConstants(m_defRecv.Get(), srcHdr && !IsHdrFmt(s->fmt.fmt));
    if (m_dvP5) SetDvConstants(m_defRecv.Get());
    if (s->fmt.fmt == Fmt::Y410 || s->fmt.fmt == Fmt::Y416) {
        Dispatch(m_defRecv.Get(), s, s->fmt.fmt == Fmt::Y416 ? m_csP0102Y416.Get() : m_csP0102Y410.Get(), m_uploadY.Get(), m_uploadUV.Get(), false, !srcHdr);
    } else if (s->fmt.fmt == Fmt::P010H) {
        DispatchP010(m_defRecv.Get(), s, m_scrRecv, false, m_uploadY.Get(), m_uploadUV.Get(), false, !srcHdr);
    } else {
        Draw(m_defRecv.Get(), s, m_psYuv.Get(), m_uploadY.Get(), m_uploadUV.Get());
    }
}
ID3D11ShaderResourceView* CPushMpcFilter::SrvFor(ID3D11Texture2D* t)
{
    std::lock_guard<std::mutex> lk(m_srvLock);
    auto it = m_srvs.find(t);
    if (it != m_srvs.end()) return it->second.Get();
    ComPtr<ID3D11ShaderResourceView> v;
    if (FAILED(m_device->CreateShaderResourceView(t, nullptr, &v))) return nullptr;
    m_srvs[t] = v;
    return v.Get();
}
