// The on-screen status, the DirectShow route's side: the facts it shows about the source, the versions and the methods, its glyph atlas, and
// the constants of one output frame. The text itself is composed in PushMpcOsdText.h; which facts go in is still filled by the Auto loop.
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/version.h"
#include <cmath>

void CPushMpcFilter::NoteOsdSide(IMediaSample* pIn)
{
#if PM_HAVE_LAV
    if (ComPtr<ILAVVideoStatus> st; m_osdSide.decoder < 0) { const ComPtr<ILAVVideoSettings> l = UpstreamLav(); m_osdSide.decoder = l && SUCCEEDED(l.As(&st)) ? pm::OsdLavDecoderIndex(st->GetActiveDecoderName()) : pm::kOsdLavUnlisted; }
#endif
    ComPtr<IMediaSideData> sd;
    if (!pIn || FAILED(pIn->QueryInterface(__uuidof(IMediaSideData), (void**)&sd))) return;
    const BYTE* p = nullptr; size_t n = 0;
    if (!m_osdSide.hdr10Plus && SUCCEEDED(sd->GetSideData(IID_MediaSideDataHDR10Plus, &p, &n)) && p && n) m_osdSide.hdr10Plus = true;
    const auto& m = m_hdrSide.m;
    const auto h = m.find(IID_MediaSideDataHDR); const auto c = m.find(IID_MediaSideDataHDRContentLightLevel);
    const bool hOk = h != m.end() && h->second.size() == sizeof(MediaSideDataHDR), cOk = c != m.end() && c->second.size() == sizeof(MediaSideDataHDRContentLightLevel);
    m_osdSide.masteringNits = hOk ? int(std::lround(reinterpret_cast<const MediaSideDataHDR*>(h->second.data())->max_display_mastering_luminance)) : 0;
    m_osdSide.maxCll = cOk ? int(reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(c->second.data())->MaxCLL) : 0;
    m_osdSide.maxFall = cOk ? int(reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(c->second.data())->MaxFALL) : 0;
    if (hOk || cOk || m_osdSide.hdr10Plus) m_osdSide.sideRead = true;   // HDR side data actually forwarded (an interface alone proves nothing)
}
void CPushMpcFilter::ReadOsdVersions()
{
    if (m_osdVerRead) return;
    m_osdVer.pushmpc = Widen(PUSHMPC_VERSION_STR);
    m_osdVer.engine = m_rt.engineName; m_osdVer.runtime = m_rt.runtimeVersion;
    m_osdVer.pushfpsLayer = m_rt.pushfpsLayer;
    m_osdVer.engineCore.clear();   // pushcore reports no version string of its own beyond the manifest (shown as the engine)
    uint64_t luid = 0; pm::Gpu g; { std::lock_guard<std::mutex> lk(m_autoLock); luid = m_gpuLuid; g = m_gpu; }
    if (!luid) return;             // the adapter is not known yet: the driver on a later tick (once)
    m_osdVerRead = true;
    ComPtr<IDXGIFactory1> f;
    if (luid && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
        ComPtr<IDXGIAdapter1> a;
        for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++, a.Reset()) {
            DXGI_ADAPTER_DESC1 ad{}; a->GetDesc1(&ad);
            if ((uint64_t(uint32_t(ad.AdapterLuid.HighPart)) << 32 | ad.AdapterLuid.LowPart) != luid) continue;
            LARGE_INTEGER umd{};
            if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
                // NVIDIA's own numbering is the last five digits of the Windows driver version (32.0.15.9144 -> 591.44)
                const unsigned v3 = LOWORD(umd.LowPart), v2 = HIWORD(umd.LowPart);
                m_osdVer.driver = ad.VendorId == 0x10DE ? std::format(L"{}.{:02}", (v2 % 10) * 100 + v3 / 100, v3 % 100)
                                                        : std::format(L"{}.{}.{}.{}", HIWORD(umd.HighPart), LOWORD(umd.HighPart), v2, v3);
            }
            m_osdVer.driverVendor = ad.VendorId == 0x10DE ? L"NVIDIA" : ad.VendorId == 0x1002 ? L"AMD" : ad.VendorId == 0x8086 ? L"Intel" : L"";
            break;
        }
    }
    (void)g;
}
std::wstring CPushMpcFilter::LoadedDllVersion(const wchar_t* name)
{
    HMODULE m = name ? GetModuleHandleW(name) : nullptr;
    wchar_t path[MAX_PATH] = {};
    if (!m || !GetModuleFileNameW(m, path, MAX_PATH)) return {};
    return FileVersionString(path, nullptr);
}
void CPushMpcFilter::ReadOsdMethodVersions(const pm::OsdState& st)
{
    const int key = (st.fg ? int(st.fgMethod) + 1 : 0) * 64 + (st.sr ? int(st.srMethod) + 1 : 0);
    if (key != m_osdVerFor) { m_osdVerFor = key; m_osdFgVer.clear(); m_osdSrVer.clear(); }
    if (st.fg && m_osdFgVer.empty())
        m_osdFgVer = LoadedDllVersion(st.fgMethod == pm::FgMethod::Dlssg ? L"nvngx_dlssg.dll" : st.fgMethod == pm::FgMethod::Fsr ? L"amd_fidelityfx_framegeneration_dx12.dll" : nullptr);
    if (st.sr && m_osdSrVer.empty())
        m_osdSrVer = LoadedDllVersion(pm::UpRowOf(st.srMethod).dll);
}
// ------------------------------------------------------------------------------------------------ OSD
// The glyph atlas: Segoe UI Semibold, grayscale antialiased, printable ASCII plus the middle dot and the arrow, one row of
// 48-pixel cells (sampled bilinearly: about 1:1 at 4K, 2:1 at 1080p)
void CPushMpcFilter::BuildOsdAtlas(ID3D11Device* dev)
{
    // P814b: the GDI part lives in PushMpcOsdAtlas.h (the picture tool draws with the same atlas)
    std::vector<uint8_t> r8; int width = 0;
    if (pm::BuildOsdAtlasBits(r8, width, m_osdGlyph)) {
        const int cellH = pm::kOsdAtlasCellH;
        D3D11_TEXTURE2D_DESC td{ UINT(width), UINT(cellH), 1, 1, DXGI_FORMAT_R8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE };
        D3D11_SUBRESOURCE_DATA sd{ r8.data(), UINT(width), 0 };
        ComPtr<ID3D11Texture2D> tex;
        if (SUCCEEDED(dev->CreateTexture2D(&td, &sd, &tex))) dev->CreateShaderResourceView(tex.Get(), nullptr, &m_osdSrv);
        m_osdAtlasW = float(width); m_osdCellH = float(cellH);
    }
    if (!m_osdSrv) Log("OSD: the glyph atlas could not be made: no on-screen status");
}
// the OSD's constants for one output frame of w x h (top-left, text height 2.2 % of the frame)
void CPushMpcFilter::FillOsd(ID3D11DeviceContext* def, UINT w, UINT h, bool draw, bool graph)
{
    if (!m_cbOsd) return;
    OsdCb o{};   // about 10 KB on this thread's stack
    const pm::OsdMode mode = m_cfg.user.osd;
    std::vector<std::wstring> lines;
    if (draw && m_osdSrv && m_facts->mode == Mode::Active && mode != pm::OsdMode::Off) {
        std::lock_guard<std::mutex> lk(m_osdLock);
        // P814b: the width guard runs when the composed lines or the output size change, never per frame
        if (m_osdFitSerial != m_osdSerial || m_osdFitW != w || m_osdFitH != h) {
            const float scale = pm::OsdScale(h, m_osdCellH);
            m_osdFit = pm::FitOsdLines(m_osdSegs, [&](wchar_t ch) { return double(m_osdGlyph[pm::OsdGlyphIndex(ch)][1] * scale); },
                                       pm::OsdMaxAdvance(w, h, m_osdCellH), pm::kOsdCbLines);
            m_osdFitSerial = m_osdSerial; m_osdFitW = w; m_osdFitH = h;
        }
        lines = m_osdFit;
    }
    // no box until the status thread has composed the lines (F-UI3: an empty box for the first second)
    const bool visible = !lines.empty() && (mode == pm::OsdMode::Always || QpcMs(Qpc()) < m_osdUntilMs.load());
    if (visible) {
        // P902 (R4b): one shared body (pm::OsdCbFillLive, osd_picture's live arm and auto_test call it): Stats detail on the SDR draw
        // = G8: the stacked block (stats line + the 4 s per-frame graph + the 90 s line, one throttled ring snapshot in m_osdStack,
        // label runs every draw) and its t3 (graph 1 then graph 2); otherwise the old box exactly and no t3 upload
        const bool showGraph = graph && m_osdGraphSrv && m_cfg.user.osdDetail == pm::OsdDetail::Stats;
        std::vector<OsdGraphGpuCol> t3;
        if (pm::OsdCbFillLive(o, lines, m_osdGlyph, m_osdAtlasW, m_osdCellH, w, h, m_cfg.user.osdCorner == pm::OsdCorner::TopRight, showGraph,
                              m_osdGraph.get(), Qpc(), QpcFreq(), t3, &m_osdWidthLatch, &m_osdStack)) {   // P907: the box only grows per playback
            const D3D11_BOX bx{ 0, 0, 0, UINT(t3.size() * sizeof(OsdGraphGpuCol)), 1, 1 };   // from byte 0 (deferred-context safe)
            def->UpdateSubresource(m_osdGraphBuf.Get(), 0, &bx, t3.data(), 0, 0);
        }
    }
    def->UpdateSubresource(m_cbOsd.Get(), 0, nullptr, &o, 0, 0);
}
