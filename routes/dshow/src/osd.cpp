// The on-screen status, the DirectShow route's side: the facts it shows about the source, the versions and the methods, its glyph atlas, and
// the constants of one output frame. The text itself is composed in osd_text.h; which facts go in: ComposeOsd, called by the Auto loop.
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/learned.h"       // g_benchRunning
#include "routes/dshow/src/page_status.h"   // g_page: why the filter is off
#include "routes/dshow/src/version.h"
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
    m_osdVer.pushmpc = Widen(PUSHMPC_VERSION_STR);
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
void CPushMpcFilter::ComposeOsd(const pm::Settings& s, const pm::Choice& c, const pm::Display& d, const pm::Source& src, const PushCoreSettings& applied,
                                const pm::Gpu& labelGpu, int64_t q, double fps, double interval, const pm::OsdNowItem& osdPicture)
{
    // P814b: the OSD's lines through the composer (osd_text.h): 1 what runs now with full names and versions,
    // 2 PushMPC / engine / core / driver versions (read once per session), 3 the change line for the brief window after a switch
    ReadOsdVersions();
    const bool active = s.enable && m_facts->mode == Mode::Active;   // P869: the old composer's run line is gone (the headline says off / what runs)
    pm::OsdState st;
    if (active) {
        st = pm::OsdCoreState(m_fgRun, m_srRun, m_animeSrModelNow.load(), applied);
        // P871: the conversion that RUNS, not the setting; P873: fed the OUTPUT FORMAT (SetItm's input), not the display's HDR
        // flag, and st.battery restored (P871's edit had pulled it into the comment)
        const bool outFmtHdr = IsHdrFmt(OutFmtNow().fmt);
        st.hdr = pm::OsdSdrToHdrOn(src.hdr, outFmtHdr, c.hdr); st.vrr = pm::OsdVrrOn(d.vrr, d.vrrReach); st.battery = d.battery;
        st.fgLevel = st.fg ? std::clamp(m_fgLevel.load(), 0, 2) : 0;   // P851: the step-down level for the change line
        ReadOsdMethodVersions(st);
        st.fgVersion = st.fg ? m_osdFgVer : std::wstring(); st.srVersion = st.sr ? m_osdSrVer : std::wstring();
    }
    // the change line: latched at the first tick the shown state differs (the reason comes from the switch's path, or
    // from the display state when no switch named one), recomputed against the current state until its window ends
    const double nowMs = QpcMs(Qpc());
    std::vector<pm::OsdSeg> change;
    bool firstText = false;
    { std::lock_guard<std::mutex> ol(m_osdLock); firstText = m_osdText.empty(); }
    if (!active || firstText || !m_osdShownSet) {
        m_osdShown = st; m_osdShownSet = active; m_osdChangeUntil = 0.0; m_osdWhy = pm::OsdWhy::None; m_osdWhyNote.clear();
    } else {
        if (!pm::OsdChangeSegments(m_osdShown, st, labelGpu, pm::OsdWhy::None).empty()) {
            // a reason from a switch more than 15 s back belongs to a switch that never showed (a rebuild that did not happen)
            const bool fresh = nowMs - m_osdWhyMs < 15000.0;
            pm::OsdWhy why = fresh ? m_osdWhy : pm::OsdWhy::None;
            if (!fresh) m_osdWhyNote.clear();
            if (why == pm::OsdWhy::None)
                why = m_osdShown.battery != st.battery ? (st.battery ? pm::OsdWhy::Battery : pm::OsdWhy::Mains)
                    : m_osdShown.vrr != st.vrr ? pm::OsdWhy::Vrr
                    : m_osdShown.fgLevel != st.fgLevel ? (st.fgLevel > m_osdShown.fgLevel ? pm::OsdWhy::GpuOver : pm::OsdWhy::DeliveryOk)   // P851: the step-down ladder
                    : pm::OsdWhy::None;
            // a second step inside the window (the multiplier first, the running method a tick later): one line from
            // the state before the first step, its reason kept unless this step names its own
            if (nowMs >= m_osdChangeUntil) { m_osdWas = m_osdShown; m_osdChangeWhy = why; m_osdChangeNote = m_osdWhyNote; }
            else if (why != pm::OsdWhy::None) { m_osdChangeWhy = why; m_osdChangeNote = m_osdWhyNote; }
            if (why != pm::OsdWhy::None) { m_liveWhy = why; m_liveNote = m_osdWhyNote; }
            m_osdShown = st;
            m_osdWhy = pm::OsdWhy::None; m_osdWhyNote.clear();
            m_osdChangeUntil = nowMs + 3000.0;
            OsdBrief();   // the window starts when the switch shows (a rebuild may have used the apply's 3 s)
        }
        if (nowMs < m_osdChangeUntil) change = pm::OsdChangeRowSegments(m_osdWas, st, labelGpu, m_osdChangeWhy, m_osdChangeNote);   // P867: the redesign's change row
    }
    // P867: the redesign's composer (OsdLinesV2): headline, label / value rows, the change row last (never cut by the cap)
    pm::OsdLinesV2In in; in.versions = pm::OsdVersionsRow(m_osdVer); in.change = change;
    // P846: per-file baselines (a new file = the graph started from Stopped) and the drops over the last 10 s
    if (const uint32_t fs = m_osdFileSerial.load(); fs != m_osdFileSeen) {
        m_live.New();
        m_osdFileSeen = fs; m_osdFtBase = m_ftN.load(std::memory_order_acquire); m_osdOpenMs = nowMs;   // P867: Basic shows Versions the first 5 s
        m_osdBaseLate = m_lateDelivered; m_osdBaseGen = m_dropGen; m_osdBaseReal = m_dropReal; m_osdBaseSkip = m_skippedIngest;
        m_osdRecentGen.Reset(); m_osdRecentReal.Reset(); m_osdRecentLate.Reset();
    }
    m_osdRecentLate.Add(QpcMs(q) / 1000.0, (long long)(m_lateDelivered - m_osdBaseLate));   // P869: late counts for the 10 s warning too
    m_osdRecentGen.Add(QpcMs(q) / 1000.0, (long long)(m_dropGen - m_osdBaseGen));
    m_osdRecentReal.Add(QpcMs(q) / 1000.0, (long long)(m_dropReal - m_osdBaseReal));
    in.versionsInBasic = nowMs - m_osdOpenMs < 5000.0;
    {   // the headline: off (by choice / for an error) or what runs, "24 -> 72 fps" (the measured rate in amber when frames were late / dropped in 10 s)
        pm::OsdHeadIn hi;
        if (!s.enable) { hi.off = true; hi.offEnabled = false; }
        else if (!active) { hi.off = true; std::lock_guard<std::mutex> lk(g_statusLock); hi.offWhy = g_page.state; }
        hi.st = st; hi.srcFps = src.fps; hi.outFps = src.fps > 0 && st.fgLevel == 0 ? src.fps * std::max<uint32_t>(1, st.fg ? applied.multiplier : 1) : fps; hi.measuredFps = fps;   // stepped down: the measured rate (the multiplier stays the target)
        hi.late10s = pm::OsdLate10s(m_osdRecentLate.Recent((long long)(m_lateDelivered - m_osdBaseLate)), m_osdRecentGen.Recent((long long)(m_dropGen - m_osdBaseGen)),
                                    m_osdRecentReal.Recent((long long)(m_dropReal - m_osdBaseReal)));   // P869: late OR dropped
        in.head = pm::OsdHeadlineSegments(hi, labelGpu);
        if (!m_quickPhase) {   // what plays, for the app, whatever the box shows; a quick graph is on its way out and no choice of Auto's
            const int lv = st.fgLevel, k = st.fg ? (lv >= 2 ? 1 : lv == 1 ? std::min(2, st.multiplier) : st.multiplier) : 1;
            pm::live::Facts f{ st, labelGpu, src.w, src.h, m_oi.width, m_oi.height, src.fps, src.fps * k };
            if (hi.off) f.off = !s.enable ? L"you turned it off" : hi.offWhy.empty() ? L"not running" : hi.offWhy;
            m_live.Say(f, m_liveWhy, m_liveNote);
            m_liveWhy = pm::OsdWhy::None; m_liveNote.clear();
        }
    }
    // P836: the Detail setting. Detailed: "Auto now" (what Auto is doing this moment, from the state each check keeps,
    // most important first) + the facts line; Detailed + stats: + what PushMPC itself measures (never the renderer's timing)
    if (active && s.osdDetail != pm::OsdDetail::Basic) {
        std::vector<pm::OsdNowItem> now;
        if (const int lv = m_fgLevel.load(); lv >= 2) now.push_back({ pm::OsdNow::FgLevel2 }); else if (lv == 1) now.push_back({ pm::OsdNow::FgLevel1 });
        if (m_autoCap > 0) now.push_back({ pm::OsdNow::DeliveryCap, double(m_autoCap) });
        if (m_lastUpgradeQpc && QpcMs(q - m_lastUpgradeQpc) < pm::step::kParams.upgradeWatchMs) now.push_back({ pm::OsdNow::UpgradeCheck, double(applied.multiplier) });
        if (!m_ilDecided && m_ilSeen > 0) now.push_back({ pm::OsdNow::InterlaceCheck });
        if (osdPicture.kind != pm::OsdNow::None) now.push_back(osdPicture);
        if (m_gpuMsNow <= 0) now.push_back({ pm::OsdNow::GpuMeasure });
        if (g_benchRunning.load()) now.push_back({ pm::OsdNow::SpeedTest });
        double blockedMs = 0;
        for (const auto& [k, t] : m_failedUpgrades) { const double left = pm::step::kParams.failedUpgradeBarMs - QpcMs(q - t); if (left > 0) blockedMs = std::max(blockedMs, left); }
        if (blockedMs > 0) now.push_back({ pm::OsdNow::UpgradeBlocked, std::ceil(blockedMs / 60000.0) });
        const std::vector<std::wstring> phrases = pm::OsdNowPhrases(now);
        in.autoNow = pm::OsdAutoNowRow(phrases);
        pm::OsdFacts f;
        f.srcW = src.w; f.srcH = src.h; f.srcFps = src.fps; f.cadence = pm::OsdCadence(src.fps, m_inInterlaced, false);
        f.outW = m_oi.width; f.outH = m_oi.height;
        f.hdrIn = src.hdr; f.hdrOut = d.hdr && (src.hdr || c.hdr); f.sdrToHdr = st.hdr;   // P871: one bool for headline + Picture
        if (src.contentClass != 0) f.picture = Widen(pushmpc::content::ClassName(src.contentClass));
        f.format = m_inP010 ? L"P010" : L"NV12";   // P869: Video row (Detailed)
        f.toSdrByUs = m_coreToneMap; f.boost = pm::HdrBoostStr(c.hdrBoost);   // the Picture row's mapping words; who tone-maps: the connected route
        const pm::OsdSources os = pm::OsdSourcesRead(d, (m_inCtrl & AMCONTROL_COLORINFO_PRESENT) ? m_inCtrl : 0, m_dvProfile, m_osdSide);
        in.video = pm::OsdVideoRow(f, os); in.hdr = pm::OsdHdrRow(os, src.hdr); in.display = pm::OsdDisplayRow(os); in.gpu = pm::OsdGpuRow(m_gpuMsNow, interval); in.picture = pm::OsdPictureRow(f.picture, phrases, pm::OsdHdrText(f, os));
        {   // P867: Detailed explains an amber dot: the late / dropped row (since open) when any
            const long long late = (long long)(m_lateDelivered - m_osdBaseLate), gen = (long long)(m_dropGen - m_osdBaseGen), real = (long long)(m_dropReal - m_osdBaseReal);
            if (late + gen + real > 0) in.drops = pm::OsdDropsRow(late, gen, real, (long long)(m_skippedIngest - m_osdBaseSkip));
        }
        if (s.osdDetail == pm::OsdDetail::Stats) {
            pm::OsdStats st2;
            // the output frames' Deliver starts over the last 2 s, from the ring (newest back), as intervals oldest first
            const uint32_t n = m_ftN.load(std::memory_order_acquire);
            std::vector<int64_t> stamps;
            for (uint32_t k = 1; k <= std::min<uint32_t>(n - std::min(n, m_osdFtBase), kFtRing - 1); ++k) {   // P846: this file's frames only
                const int64_t t = m_ftQpc[(n - k) % kFtRing].load(std::memory_order_relaxed);
                if (!t || QpcMs(q - t) > 2000.0 || (!stamps.empty() && t >= stamps.back())) break;
                stamps.push_back(t);
            }
            for (size_t k = stamps.size(); k-- > 1;) st2.intervalsMs.push_back(QpcMs(stamps[k - 1] - stamps[k]));
            st2.late = (long long)(m_lateDelivered - m_osdBaseLate); st2.dropGen = (long long)(m_dropGen - m_osdBaseGen);   // P846: since this file started
            st2.dropReal = (long long)(m_dropReal - m_osdBaseReal); st2.skippedIn = (long long)(m_skippedIngest - m_osdBaseSkip);
            st2.queue = m_osdQueue.load();
            st2.rdrDrawn = m_rdrDrawn.load(); st2.rdrDropped = m_rdrDropped.load(); st2.rdrTiming = pm::OsdRendererTiming(pm::PresentProbe::Last());
            in.stats = pm::OsdStatsRows(st2);   // P867: named windows, no Display row
        }
    }
    const std::vector<std::vector<pm::OsdSeg>> segs = pm::OsdLinesV2(s.osdDetail, in);
    // the plain joined text (no width guard; FillOsd fits it to the output): what "has something to show" means; P867: each
    // segment's own separator, colour / tab marks stripped, so any reader of m_osdText gets plain text
    const std::wstring osd = pm::OsdPlainText(segs), key = pm::OsdPlainText(segs, false);   // key keeps the marks: a colour-only change redraws
    bool first = false;
    {
        std::lock_guard<std::mutex> ol(m_osdLock); first = m_osdText.empty();
        if (key != m_osdKey) { m_osdText = osd; m_osdKey = key; m_osdSegs = segs; ++m_osdSerial; }
    }
    // Brief: the full three seconds count from when there is something to show
    if (first && QpcMs(Qpc()) < m_osdUntilMs.load()) OsdBrief();
}
// a new session (Activate): no lines until ComposeOsd has this session's; the serial makes the drawing side fit again
void CPushMpcFilter::ClearOsd()
{
    std::lock_guard<std::mutex> ol(m_osdLock); m_osdText.clear(); m_osdKey.clear(); m_osdSegs.clear(); ++m_osdSerial;
}
