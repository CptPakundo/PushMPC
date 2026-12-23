// The on-screen status, the DirectShow route's side: the facts it shows about the source, the versions and the methods, its glyph atlas, and
// the constants of one output frame. The text itself is composed in osd_text.h; which facts go in: ComposeOsd, called by the Auto loop.
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/page_status.h"   // g_page: why the filter is off
#include "platform/gpu/adapter.h"   // the one adapter read
#include <algorithm>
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
    std::lock_guard<std::mutex> sl(m_sideLock);   // the copier copies m_hdrSide under it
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
    m_osdVer.pushmpc = pm::ReleaseText();
    m_osdVer.engine = m_rt.engineName; m_osdVer.runtime = m_rt.runtimeVersion;
    m_osdVer.pushfpsLayer = m_rt.pushfpsLayer;
    m_osdVer.engineCore.clear();   // pushcore reports no version string of its own beyond the manifest (shown as the engine)
    uint64_t luid = 0; pm::Gpu g; { std::lock_guard<std::mutex> lk(m_autoLock); luid = m_gpuLuid; g = m_gpu; }
    if (!luid) return;             // the adapter is not known yet: the driver on a later tick (once)
    m_osdVerRead = true;
    for (const pm::GpuAdapter& a : pm::GpuAdapters()) {
        if (a.luid != luid) continue;
        if (a.driver) {
            // NVIDIA's own numbering is the last five digits of the Windows driver version (32.0.15.9144 -> 591.44)
            LARGE_INTEGER umd{}; umd.QuadPart = LONGLONG(a.driver);
            const unsigned v3 = LOWORD(umd.LowPart), v2 = HIWORD(umd.LowPart);
            m_osdVer.driver = a.vendor == 0x10DE ? std::format(L"{}.{:02}", (v2 % 10) * 100 + v3 / 100, v3 % 100)
                                                 : std::format(L"{}.{}.{}.{}", HIWORD(umd.HighPart), LOWORD(umd.HighPart), v2, v3);
        }
        m_osdVer.driverVendor = a.vendor == 0x10DE ? L"NVIDIA" : a.vendor == 0x1002 ? L"AMD" : a.vendor == 0x8086 ? L"Intel" : L"";
        break;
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
    const pm::OsdLook look = m_appliedSettings.Read(pm::OsdLookOf);   // S36: the settings in play (a mid-video change shows at the next frame)
    std::vector<std::wstring> lines;
    if (draw && m_osdSrv && m_facts->mode == Mode::Active && look.on) {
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
    const bool visible = !lines.empty() && (look.always || QpcMs(Qpc()) < m_osdUntilMs.load());
    if (visible) {
        // P902 (R4b): one shared body (pm::OsdCbFillLive, osd_picture's live arm and the osd contract call it): Stats detail on the SDR draw
        // = G8: the stacked block (stats line + the 4 s per-frame graph + the 90 s line, one throttled ring snapshot in m_osdStack,
        // label runs every draw) and its t3 (graph 1 then graph 2); otherwise the old box exactly and no t3 upload
        const bool showGraph = graph && m_osdGraphSrv && look.stats;
        std::vector<OsdGraphGpuCol> t3;
        if (pm::OsdCbFillLive(o, lines, m_osdGlyph, m_osdAtlasW, m_osdCellH, w, h, look.right, showGraph,
                              m_osdGraph.get(), Qpc(), QpcFreq(), t3, &m_osdWidthLatch, &m_osdStack)) {   // P907: the box only grows per playback
            const D3D11_BOX bx{ 0, 0, 0, UINT(t3.size() * sizeof(OsdGraphGpuCol)), 1, 1 };   // from byte 0 (deferred-context safe)
            def->UpdateSubresource(m_osdGraphBuf.Get(), 0, &bx, t3.data(), 0, 0);
        }
    }
    def->UpdateSubresource(m_cbOsd.Get(), 0, nullptr, &o, 0, 0);
}
// What this route knows goes into the facts; the change and its reason, the rows and the app's record come from them (logic/status/status_now.h)
void CPushMpcFilter::ComposeOsd(const pm::Settings& s, const pm::Choice& c, const pm::Display& d, const pm::Source& src, const PushCoreSettings& applied,
                                const pm::Gpu& labelGpu, int64_t q, double fps, const pm::OsdNowItem& osdPicture)
{
    ReadOsdVersions();
    const bool active = s.enable && m_facts->mode == Mode::Active;
    pm::live::Facts f; pm::OsdState& st = f.st;
    if (active) {
        st = pm::OsdCoreState(m_fgRun, m_srRun, m_animeSrModelNow.load(), applied);
        // P871: the conversion that RUNS, not the setting; P873: fed the OUTPUT FORMAT (SetItm's input), not the display's HDR flag
        st.hdr = pm::OsdSdrToHdrOn(src.hdr, IsHdrFmt(OutFmtNow().fmt), c.hdr); st.vrr = pm::OsdVrrOn(d.vrr, d.vrrReach); st.battery = d.battery;
        st.fgLevel = st.fg ? std::clamp(m_fgLevel.load(), 0, 2) : 0;   // P851: the step-down level for the change line
        ReadOsdMethodVersions(st);
        st.fgVersion = st.fg ? m_osdFgVer : std::wstring(); st.srVersion = st.sr ? m_osdSrVer : std::wstring();
    }
    if (const uint32_t fs = m_osdFileSerial.load(); fs != m_osdFileSeen) {   // a new file = the graph started from Stopped: the counts begin at 0
        m_live.New(); m_osdFileSeen = fs; m_osdFtBase = m_ftN.load(std::memory_order_acquire);
    }
    const int lv = st.fgLevel, k = st.fg ? (lv >= 2 ? 1 : lv == 1 ? std::min(2, st.multiplier) : st.multiplier) : 1;
    f.gpu = labelGpu; f.w = src.w; f.h = src.h; f.outW = m_oi.width; f.outH = m_oi.height; f.fps = src.fps; f.outFps = src.fps * k; f.measuredFps = fps;
    if (!active) {
        { std::lock_guard<std::mutex> lk(g_statusLock); f.off = !s.enable ? L"you turned it off" : g_page.state; }
        if (f.offByChoice = !s.enable || f.off.empty(); f.off.empty()) f.off = L"not running";
    }
    f.passing = m_over.Busy(); f.foreign = m_filmSeen.loaded; f.ver = m_osdVer; f.gpuMs = m_gpuMsNow; f.srcHdr = src.hdr;
    f.counts = pm::live::Counts{ (long long)m_lateDelivered, (long long)m_dropGen, (long long)m_dropReal, (long long)m_skippedIngest };
    if (active && s.osdDetail != pm::OsdDetail::Basic) {
        auto& now = f.now.emplace();   // what Auto is doing this moment, from the state each check keeps, most important first
        if (lv >= 2) now.push_back({ pm::OsdNow::FgLevel2 }); else if (lv == 1) now.push_back({ pm::OsdNow::FgLevel1 });
        if (const int cap = LadNow().cap; cap > 0) now.push_back({ pm::OsdNow::DeliveryCap, double(cap) });
        if (m_lastUpgradeQpc && QpcMs(q - m_lastUpgradeQpc) < pm::step::kParams.upgradeWatchMs) now.push_back({ pm::OsdNow::UpgradeCheck, double(applied.multiplier) });
        if (!m_ilDecided && m_ilSeen > 0) now.push_back({ pm::OsdNow::InterlaceCheck });
        if (osdPicture.kind != pm::OsdNow::None) now.push_back(osdPicture);
        if (m_gpuMsNow <= 0) now.push_back({ pm::OsdNow::GpuMeasure });
        double blockedMs = 0;
        for (const auto& [key, t] : m_failedUpgrades) { const double left = pm::step::kParams.failedUpgradeBarMs - QpcMs(q - t); if (left > 0) blockedMs = std::max(blockedMs, left); }
        if (blockedMs > 0) now.push_back({ pm::OsdNow::UpgradeBlocked, std::ceil(blockedMs / 60000.0) });
        f.pic.cadence = pm::OsdCadence(src.fps, m_inInterlaced, false); f.pic.hdrOut = d.hdr && (src.hdr || c.hdr);
        if (src.contentClass != 0) f.pic.picture = Widen(pushmpc::content::ClassName(src.contentClass));
        f.pic.format = m_inP010 ? L"P010" : L"NV12";   // P869: Video row (Detailed)
        f.pic.toSdrByUs = m_coreToneMap; f.pic.boost = pm::HdrBoostStr(c.hdrBoost);   // the Picture row's mapping words; who tone-maps: the connected route
        f.outside = pm::OsdSourcesRead(d, (m_inCtrl & AMCONTROL_COLORINFO_PRESENT) ? m_inCtrl : 0, m_dvProfile, m_osdSide);
        if (s.osdDetail == pm::OsdDetail::Stats) {
            pm::OsdStats& st2 = f.stats.emplace();
            // the output frames' Deliver starts over the last 2 s, from the ring (newest back), as intervals oldest first
            const uint32_t n = m_ftN.load(std::memory_order_acquire);
            std::vector<int64_t> stamps;
            for (uint32_t i = 1; i <= std::min<uint32_t>(n - std::min(n, m_osdFtBase), kFtRing - 1); ++i) {   // P846: this file's frames only
                const int64_t t = m_ftQpc[(n - i) % kFtRing].load(std::memory_order_relaxed);
                if (!t || QpcMs(q - t) > 2000.0 || (!stamps.empty() && t >= stamps.back())) break;
                stamps.push_back(t);
            }
            for (size_t i = stamps.size(); i-- > 1;) st2.intervalsMs.push_back(QpcMs(stamps[i - 1] - stamps[i]));
            st2.queue = m_osdQueue.load();
            st2.rdrDrawn = m_rdrDrawn.load(); st2.rdrDropped = m_rdrDropped.load(); st2.rdrTiming = pm::OsdRendererTiming(pm::PresentProbe::Last());
        }
    }
    const bool news = m_live.Say(f, std::exchange(m_osdWhy, pm::OsdWhy::None), m_osdWhyNote);
    const std::vector<std::vector<pm::OsdSeg>> segs = m_live.Lines(s.osdDetail);
    // the plain joined text (no width guard; FillOsd fits it to the output): what "has something to show" means; P867: each
    // segment's own separator, colour / tab marks stripped, so any reader of m_osdText gets plain text
    const std::wstring osd = pm::OsdPlainText(segs), key = pm::OsdPlainText(segs, false);   // key keeps the marks: a colour-only change redraws
    bool first = false;
    {
        std::lock_guard<std::mutex> ol(m_osdLock); first = m_osdText.empty();
        if (key != m_osdKey) { m_osdText = osd; m_osdKey = key; m_osdSegs = segs; ++m_osdSerial; }
    }
    // Brief: the full three seconds count from when there is something to show, and from a change
    if (news || (first && QpcMs(Qpc()) < m_osdUntilMs.load())) OsdBrief();
}
// a new session (Activate): no lines until ComposeOsd has this session's; the serial makes the drawing side fit again
void CPushMpcFilter::ClearOsd()
{
    std::lock_guard<std::mutex> ol(m_osdLock); m_osdText.clear(); m_osdKey.clear(); m_osdSegs.clear(); ++m_osdSerial;
}
