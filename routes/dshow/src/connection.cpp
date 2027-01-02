// The filter's connections: which types it takes and offers, why a file passes through instead (Eligibility), and what each connection sets up.
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/ids.h"
#include "routes/dshow/src/page_status.h"
#include "routes/dshow/src/source_measure.h"
#include <algorithm>
#include <cmath>
#include <cstring>

static constexpr int kDvProfile4 = 4, kDvProfile5 = 5;     // IPT-PQ-C2 base layers
static constexpr WORD kP010Bits = 24;                      // biBitCount, as MPC Video Renderer expects it
static constexpr long kPassBuffers = 3;

CBasePin* CPushMpcFilter::GetPin(int n)
{
    HRESULT hr = S_OK;
    if (!m_pInput) {
        m_pInput = new CPushInPin(this, &hr);
        m_pOutput = new CPushOutPin(this, &hr);
    }
    return n == 0 ? (CBasePin*)m_pInput : n == 1 ? (CBasePin*)m_pOutput : nullptr;
}
bool CPushMpcFilter::ParseVideo(const AM_MEDIA_TYPE* mt, BITMAPINFOHEADER& bih, REFERENCE_TIME& atpf, DWORD& ctrl, DWORD& interlace, DWORD& arx, DWORD& ary, RECT* src)
{
    ctrl = interlace = arx = ary = 0;
    if (src) *src = {};
    if (mt->formattype == FORMAT_VideoInfo2 && mt->cbFormat >= sizeof(VIDEOINFOHEADER2)) {
        auto* v = (const VIDEOINFOHEADER2*)mt->pbFormat;
        bih = v->bmiHeader; atpf = v->AvgTimePerFrame; ctrl = v->dwControlFlags; interlace = v->dwInterlaceFlags;
        arx = v->dwPictAspectRatioX; ary = v->dwPictAspectRatioY;
        if (src) *src = v->rcSource;
        return true;
    }
    if (mt->formattype == FORMAT_VideoInfo && mt->cbFormat >= sizeof(VIDEOINFOHEADER)) {
        auto* v = (const VIDEOINFOHEADER*)mt->pbFormat;
        bih = v->bmiHeader; atpf = v->AvgTimePerFrame;
        if (src) *src = v->rcSource;
        return true;
    }
    return false;
}
HRESULT CPushMpcFilter::CheckInputType(const CMediaType* mt)
{
    if (mt->majortype != MEDIATYPE_Video) return VFW_E_TYPE_NOT_ACCEPTED;
    if (mt->subtype != MEDIASUBTYPE_NV12 && mt->subtype != MEDIASUBTYPE_P010_PM) return VFW_E_TYPE_NOT_ACCEPTED;
    BITMAPINFOHEADER bih; REFERENCE_TIME atpf; DWORD c, il, ax, ay;
    if (!ParseVideo(mt, bih, atpf, c, il, ax, ay)) return VFW_E_TYPE_NOT_ACCEPTED;
    if (bih.biWidth <= 0 || bih.biHeight == 0 || (bih.biWidth & 1) || (labs(bih.biHeight) & 1)) return VFW_E_TYPE_NOT_ACCEPTED;
    return S_OK;
}
OutFmt CPushMpcFilter::GuessOut(Fmt fmt) const
{
    // the 4K-fit guess at connect time (pushcore's real size is known after the open; a dynamic type change follows)
    const double s = std::min(3840.0 / m_visW, 2160.0 / m_visH);
    return Shaped(fmt, UINT(m_visW * s + 0.5) & ~1u, UINT(m_visH * s + 0.5) & ~1u);
}
OutFmt CPushMpcFilter::Shaped(Fmt fmt, UINT w, UINT h) const   // in the film's shape: what its type says, else that of its picture
{
    return { fmt, w, h, m_inArX ? m_inArX : m_visW.load(), m_inArY ? m_inArY : m_visH.load() };
}
void CPushMpcFilter::BuildMediaType(const OutFmt& f, CMediaType* pmt) const
{
    if (f.fmt == Fmt::NV12 || f.fmt == Fmt::P010) {
        *pmt = m_inMt;
        return;
    }
    const bool y410 = f.fmt == Fmt::Y410, y416 = f.fmt == Fmt::Y416, p010 = f.fmt == Fmt::P010H, hdr = y410 || y416 || p010;
    pmt->InitMediaType();
    pmt->SetType(&MEDIATYPE_Video);
    pmt->SetSubtype(y410 ? &MEDIASUBTYPE_Y410_PM : y416 ? &MEDIASUBTYPE_Y416_PM : p010 ? &MEDIASUBTYPE_P010_PM : &MEDIASUBTYPE_ARGB32);
    pmt->SetFormatType(&FORMAT_VideoInfo2);
    pmt->SetTemporalCompression(FALSE);
    const ULONG size = p010 ? f.w * f.h * 3 : y416 ? f.w * f.h * 8 : f.w * f.h * 4;
    pmt->SetSampleSize(size);
    auto* v = (VIDEOINFOHEADER2*)pmt->AllocFormatBuffer(sizeof(VIDEOINFOHEADER2));
    ZeroMemory(v, sizeof(*v));
    v->rcSource = { 0, 0, LONG(f.w), LONG(f.h) };
    v->rcTarget = v->rcSource;
    v->AvgTimePerFrame = m_atpf / std::max<uint32_t>(1u, m_facts->mult.load());
    v->dwPictAspectRatioX = f.arX; v->dwPictAspectRatioY = f.arY;
    if (hdr) {
        // pushcore's HDR output is always HDR10 (PQ, BT.2020), also for an HLG source (PushFPS converts it)
        DXVA2_ExtendedFormat ex; ex.value = 0;
        ex.SampleFormat = AMCONTROL_USED | AMCONTROL_COLORINFO_PRESENT;
        ex.VideoChromaSubsampling = p010 ? DXVA2_VideoChromaSubsampling_MPEG2 : DXVA2_VideoChromaSubsampling_Unknown;
        ex.NominalRange = DXVA2_NominalRange_16_235;
        ex.VideoTransferMatrix = 4;   // MFVideoTransferMatrix_BT2020_10
        ex.VideoLighting = DXVA2_VideoLighting_dim;
        ex.VideoPrimaries = kPrimBt2020;   // MFVideoPrimaries_BT2020
        ex.VideoTransferFunction = kTransPQ;
        v->dwControlFlags = ex.value;
    }
    v->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    v->bmiHeader.biWidth = LONG(f.w);
    v->bmiHeader.biHeight = hdr ? LONG(f.h) : -LONG(f.h); // top-down for BI_RGB; FOURCC types use positive heights
    v->bmiHeader.biPlanes = 1;
    v->bmiHeader.biBitCount = p010 ? kP010Bits : y416 ? 64 : 32;
    v->bmiHeader.biCompression = y410 ? MAKEFOURCC('Y', '4', '1', '0') : y416 ? MAKEFOURCC('Y', '4', '1', '6') : p010 ? MAKEFOURCC('P', '0', '1', '0') : BI_RGB;
    v->bmiHeader.biSizeImage = size;
}
void CPushMpcFilter::ResolveRt() { m_rt = ResolveRuntime(m_cfg); }   // the callers' guards differ: the open always, the GPU query never tried, the DV check also after an error
std::wstring CPushMpcFilter::Eligibility(std::vector<OutFmt>& fmts)
{
    fmts.clear();
    if (!m_cfg.forceFallback.empty()) return L"ForceFallback: " + m_cfg.forceFallback;
    if (!m_cfg.enable) return L"PushMPC is switched off (Enable PushMPC on its property page)";
    if (m_inInterlaced) return L"interlaced input (one field per sample)";
    {   // a file whose frames this process already found interlaced (it was reopened for that): LAV Video deinterlaces it
        // at double rate (LavDeinterlace), or the source format goes on, so MPC Video Renderer deinterlaces it
#if PM_HAVE_LAV
        if (!m_lav) if (ComPtr<ILAVVideoSettings> l = UpstreamLav()) LavRecover(l.Get());   // a killed session's LAV settings back
#endif
        const std::wstring f = SourceFile();
        bool known = false, film = false;
        { std::lock_guard<std::mutex> lk(g_ilLock); known = !f.empty() && g_interlacedFiles.count(f) != 0; film = !f.empty() && g_telecineFiles.count(f) != 0; }
        if (film) return std::wstring(L"film in a TV signal (2:3 pulldown measured on this file before): ") + pm::HostName() + L" shows it as it does without PushMPC";
        if (known && !LavDeinterlace() && m_typeInterlaced) return L"interlaced input (the decoder marks its frames interlaced)";
    }
    if (!HasHardwareAdapter()) return L"no DirectX 12 hardware adapter";
    ResolveRt();
    if (!m_rt.error.empty()) return m_rt.error;
    Prewarm();
    if (const int dv = UpstreamDvProfile(); m_dvProfile = std::max(0, dv), dv == kDvProfile5 || dv == kDvProfile4) {
        // IPT-PQ-C2 base layer: converted per frame from its RPU, as PushFPS's own player does (pushcore's
        // Dolby Vision profile 5 path), then processed as HDR10. Without that pushcore feature: MPC-VR's own Dolby
        // Vision path through the pass-through (the decoded YCbCr plus the RPU, untouched).
        if (!CoreSupportsDvP5()) return std::format(L"Dolby Vision profile {} and this pushcore.dll has no profile 5 conversion: MPC Video Renderer's own Dolby Vision path", dv);
        if (!m_dvP5) { UseDvP5(); Log(std::format("Dolby Vision profile {} (from the stream's configuration record): converted by pushcore, output HDR10", dv)); }
    }
    if (!m_inCtrl) {
        if (const DWORD up = UpstreamCtrl()) {
            m_inCtrl = up;
            DXVA2_ExtendedFormat ex; ex.value = up;
            Log(std::format("colour description from the upstream type: range {} matrix {} primaries {} transfer {}", (int)ex.NominalRange,
                (int)ex.VideoTransferMatrix, (int)ex.VideoPrimaries, (int)ex.VideoTransferFunction));
        } else if (const DWORD bs = UpstreamBitstreamCtrl()) {
            m_inCtrl = bs;
        } else if (!m_loggedNoColour) {
            m_loggedNoColour = true;
            Log("no colour description at connect time (LAV, its upstream type, the HEVC SPS, a Dolby Vision record): SDR output; an HDR stream is then tone-mapped by PushFPS");
        }
    }
    ProbeBitrate();
    bool sdrToHdr = false; const pm::Settings u = m_appliedSettings.Now();   // S37: one snapshot of the owner for the connect-time format choice
    if (!LegacyMode() && !InputHdr()) {
        // SDR to HDR (RTX Video HDR) needs an HDR10 output: decided now, from the window's display (the format
        // cannot change while playing)
        EnsureGpu(0);
        // only Windows HDR matters here: no VRR probe (NVAPI and the driver profile take ~200 ms; the open asks again)
        UpdateDisplay(pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Off, m_gpu.nvidia()));
        const pm::Choice c = DecideNow(u, m_display);
        sdrToHdr = c.hdr;
        SetItm(c, c.hdr);
        Log(std::format("connect-time Auto: display {} {:.3f} Hz {}x{} Windows HDR {}; SDR to HDR {}", Narrow(m_display.name), m_display.refreshHz,
            m_display.width, m_display.height, m_display.hdr ? "on" : "off", Narrow(c.hdrNote)));
    }
    m_coreToneMap = InputHdr() && m_cfg.hdrPushFps;   // the legacy (PushFPS session) route: only the debug switch
    if (!LegacyMode() && InputHdr()) {
        // HDR to SDR (Windows HDR off): PushMPC tone-maps (BGRA out) or the renderer does (HDR10 out). Decided now, as
        // the output format cannot change while playing: Auto's plan for this display (HdrToSdr Auto: the cheaper one)
        EnsureGpu(0);
        UpdateDisplay(DisplayForPlan());
        const pm::Choice c = DecideNow(u, m_display);
        m_coreToneMap = !m_display.hdr && (m_cfg.hdrPushFps || c.coreToneMap);
        Log(std::format("connect-time Auto: display {} {:.3f} Hz {}x{} Windows HDR {} {}; HDR to SDR {}{}", Narrow(m_display.name), m_display.refreshHz,
            m_display.width, m_display.height, m_display.hdr ? "on" : "off", m_display.fullscreen ? "fullscreen" : "windowed", Narrow(c.toneMapNote),
            m_cfg.hdrPushFps && !m_display.hdr ? " -> PushMPC (HdrPushFpsToneMap)" : ""));
    }
    if ((InputHdr() && !m_coreToneMap) || sdrToHdr) {
        // Y410 before Y416 (R-HDR1): MPC Video Renderer draws Y416 sheared, with green blocks, in some small windows
        // (3840x2160 or 1920x1080 into ~590x330 in a tall window); Y410 and P010 are clean there. Both are 4:4:4, and
        // the Y410 pass dithers its 10-bit codes
        if (!m_cfg.forceP010) { fmts.push_back(GuessOut(Fmt::Y410)); if (!m_cfg.skipY416) fmts.push_back(GuessOut(Fmt::Y416)); }
        fmts.push_back(GuessOut(Fmt::P010H));
    }
    fmts.push_back(GuessOut(Fmt::BGRA));
    return {};
}
HRESULT CPushMpcFilter::GetMediaType(int pos, CMediaType* pmt)
{
    if (!m_pInput->IsConnected()) return E_UNEXPECTED;
    if (pos < 0) return E_INVALIDARG;
    if (pos == 0) {
        const int64_t q0 = Qpc();
        const std::wstring why = Eligibility(m_offered);
        Log(std::format("connect: output types decided in {:.0f} ms", QpcMs(Qpc() - q0)));
        if (why != m_passWhy) { m_passWhy = why; if (!why.empty()) LogW(L"pass-through offered: " + why); }
        if (!why.empty()) m_offered.clear();
        m_offeredP010H.InitMediaType();
        for (const auto& f : m_offered) if (f.fmt == Fmt::P010H) BuildMediaType(f, &m_offeredP010H);
    }
    if (pos < int(m_offered.size())) { BuildMediaType(m_offered[pos], pmt); return S_OK; }
    if (pos == int(m_offered.size())) { *pmt = m_inMt; return S_OK; } // the pass-through type
    // then the decoder's usual fallbacks, converted on the CPU, for renderers that refuse NV12 / P010 (EVR without a
    // hardware video processor took only YUY2): pass-through all the same, no PushFPS
    if (pos == int(m_offered.size()) + 1) { BuildConvType(pm::pass::Conv::Yuy2, pmt); return S_OK; }
    if (pos == int(m_offered.size()) + 2) { BuildConvType(pm::pass::Conv::Rgb32, pmt); return S_OK; }
    return VFW_S_NO_MORE_ITEMS;
}
bool CPushMpcFilter::IsOfferedP010H(const AM_MEDIA_TYPE* out) const
{
    return out->subtype == MEDIASUBTYPE_P010_PM && m_offeredP010H.subtype == MEDIASUBTYPE_P010_PM && out->cbFormat == m_offeredP010H.cbFormat
        && out->pbFormat && memcmp(out->pbFormat, m_offeredP010H.pbFormat, out->cbFormat) == 0;
}
void CPushMpcFilter::BuildConvType(pm::pass::Conv c, CMediaType* pmt) const
{
    *pmt = m_inMt;
    const bool yuy2 = c == pm::pass::Conv::Yuy2;
    pmt->SetSubtype(yuy2 ? &MEDIASUBTYPE_YUY2 : &MEDIASUBTYPE_RGB32);
    BITMAPINFOHEADER* bih = pmt->formattype == FORMAT_VideoInfo2 && pmt->cbFormat >= sizeof(VIDEOINFOHEADER2) ? &((VIDEOINFOHEADER2*)pmt->pbFormat)->bmiHeader
        : pmt->formattype == FORMAT_VideoInfo && pmt->cbFormat >= sizeof(VIDEOINFOHEADER) ? &((VIDEOINFOHEADER*)pmt->pbFormat)->bmiHeader : nullptr;
    if (!bih) return;
    const LONG w = bih->biWidth, h = labs(bih->biHeight);
    bih->biBitCount = WORD(8 * pm::pass::BytesPerPixel(c));
    bih->biCompression = yuy2 ? MAKEFOURCC('Y', 'U', 'Y', '2') : BI_RGB;
    bih->biHeight = yuy2 ? h : -h;   // FOURCC types positive; RGB top-down
    bih->biSizeImage = DWORD(w) * DWORD(h) * pm::pass::BytesPerPixel(c);
    pmt->SetSampleSize(bih->biSizeImage);
    if (!yuy2 && pmt->formattype == FORMAT_VideoInfo2) ((VIDEOINFOHEADER2*)pmt->pbFormat)->dwControlFlags = 0;   // RGB: no Y'CbCr description
}
HRESULT CPushMpcFilter::CheckTransform(const CMediaType* in, const CMediaType* out)
{
    if (FAILED(CheckInputType(in))) return VFW_E_TYPE_NOT_ACCEPTED;
    if (out->majortype != MEDIATYPE_Video) return VFW_E_TYPE_NOT_ACCEPTED;
    BITMAPINFOHEADER bi, bo; REFERENCE_TIME a; DWORD c, il, ax, ay;
    if (!ParseVideo(in, bi, a, c, il, ax, ay) || !ParseVideo(out, bo, a, c, il, ax, ay)) return VFW_E_TYPE_NOT_ACCEPTED;
    if (IsOfferedP010H(out)) return S_OK;
    if (ConvOf(out) != pm::pass::Conv::None || out->subtype == in->subtype) {
        // pass-through, as it is or converted on the CPU: same picture; the downstream may ask for a wider stride
        if (labs(bo.biHeight) != labs(bi.biHeight) || bo.biWidth < bi.biWidth) return VFW_E_TYPE_NOT_ACCEPTED;
        return S_OK;
    }
    if (out->subtype != MEDIASUBTYPE_ARGB32 && out->subtype != MEDIASUBTYPE_Y410_PM && out->subtype != MEDIASUBTYPE_Y416_PM && out->subtype != MEDIASUBTYPE_P010_PM) return VFW_E_TYPE_NOT_ACCEPTED;
    if (bo.biWidth <= 0 || bo.biHeight == 0) return VFW_E_TYPE_NOT_ACCEPTED;
    return S_OK;
}
// a type for the film that plays (pins.h, CPushInPin). Its size is never refused; another format only where the renderer does not take it: a decoder has others
HRESULT CPushMpcFilter::CheckInputChange(const CMediaType* mt)
{
    const HRESULT hr = CheckInputType(mt);
    if (hr != S_OK || m_facts->mode != Mode::PassSys || m_passConv != pm::pass::Conv::None || mt->subtype == m_inMt.subtype) return hr;
    IPin* const renderer = m_pOutput->GetConnected();
    return renderer ? renderer->QueryAccept(mt) : hr;
}
long CPushMpcFilter::BytesOf(const CMediaType& mt)   // not by lSampleSize: LAV Video leaves the one of the picture before in it
{
    BITMAPINFOHEADER b = {}; REFERENCE_TIME a; DWORD c, il, ax, ay;
    if (!ParseVideo(&mt, b, a, c, il, ax, ay)) return 0;
    const pm::pass::Conv conv = ConvOf(&mt); const long picture = long(b.biWidth) * labs(b.biHeight);
    return std::max(long(b.biSizeImage), conv != pm::pass::Conv::None ? picture * pm::pass::BytesPerPixel(conv) : picture * kHalfRows420 / 2 * (mt.subtype == MEDIASUBTYPE_P010_PM ? 2 : 1));
}
static_assert(pm::kColourInfoPresent == AMCONTROL_COLORINFO_PRESENT);
pm::InputFacts CPushMpcFilter::InputOf(const CMediaType& mt, const pm::InputFacts& was)
{
    BITMAPINFOHEADER bih; REFERENCE_TIME atpf; DWORD ctrl, il, arx, ary; RECT rs;
    if (!ParseVideo(&mt, bih, atpf, ctrl, il, arx, ary, &rs) || bih.biWidth <= 0) return was;
    const bool ten = mt.subtype == MEDIASUBTYPE_P010_PM, part = rs.right > 0 && rs.bottom > 0;
    const UINT w = UINT(bih.biWidth), h = UINT(labs(bih.biHeight));
    return pm::InputFactsOf(was, { atpf, ctrl, arx, ary, w * (ten ? 2 : 1), w, h, part ? UINT(rs.right - rs.left) : w, part ? UINT(rs.bottom - rs.top) : h, ten });
}
void CPushMpcFilter::TakeInput(const CMediaType& mt, const pm::InputFacts& n)
{
    m_inMt = mt;
    m_atpf = n.atpf; m_inCtrl = n.ctrl; m_inArX = n.arX; m_inArY = n.arY; m_inStride = n.stride;
    m_inW = n.w; m_inH = n.h; m_visW = n.visW; m_visH = n.visH; m_inP010 = n.ten;
    In()->SetMt(mt);   // what the renderer asks for from here on is held against it
}
HRESULT CPushMpcFilter::SetMediaType(PIN_DIRECTION dir, const CMediaType* mt)
{
    BITMAPINFOHEADER bih; REFERENCE_TIME atpf; DWORD c, il, ax, ay;
    ParseVideo(mt, bih, atpf, c, il, ax, ay);
    if (dir == PINDIR_INPUT) {
        TakeInput(*mt, InputOf(*mt, {}));   // a new connection: nothing plays that a change could touch
        // AMINTERLACE_IsInterlaced only says the stream may hold interlaced frames (LAV sets it, with
        // DisplayModeWeaveOnly 0x80 or BobOrWeave 0x40, wherever the codec can code fields, e.g. MPEG-4 ASP in
        // AVI: RC1 F6). The samples' AM_VIDEO_FLAG_WEAVE / field flags decide (CheckInterlace); only one field
        // per sample is refused here.
        m_typeInterlaced = (il & AMINTERLACE_IsInterlaced) != 0;
        FastStartKick();
        m_typeIlFlags = il;
        m_inInterlaced = m_typeInterlaced && (il & AMINTERLACE_1FieldPerSample) != 0;
        ResetSourceMeasures();   // a new stream: every source measurement starts again (source_measure.cpp)
        DXVA2_ExtendedFormat ex; ex.value = m_inCtrl;
        Log(std::format("input type: {} {}x{} (visible {}x{}), atpf {}, colour {} (range {} matrix {} primaries {} transfer {}), interlace 0x{:X}", m_inP010 ? "P010" : "NV12",
            m_inW, m_inH, m_visW.load(), m_visH.load(), m_atpf, m_inCtrl ? "present" : "absent", (int)ex.NominalRange, (int)ex.VideoTransferMatrix, (int)ex.VideoPrimaries,
            (int)ex.VideoTransferFunction, il));
    } else {
        OutFmt f;
        if (IsPassType(mt)) {
            m_passConv = ConvOf(mt);
            f = { m_inP010 ? Fmt::P010 : Fmt::NV12, UINT(bih.biWidth), UINT(labs(bih.biHeight)), ax, ay };
            SetPassStride(UINT(bih.biWidth));
            if (m_passConv != pm::pass::Conv::None) Log(std::format("output type: {} (the source picture converted on the CPU)", m_passConv == pm::pass::Conv::Yuy2 ? "YUY2" : "RGB32"));
        } else {
            f = { IsOfferedP010H(mt) ? Fmt::P010H : mt->subtype == MEDIASUBTYPE_Y410_PM ? Fmt::Y410 : mt->subtype == MEDIASUBTYPE_Y416_PM ? Fmt::Y416 : Fmt::BGRA, UINT(bih.biWidth), UINT(labs(bih.biHeight)), ax, ay };
        }
        SetOutFmt(f);   // the Auto loop reads it under the lock
        m_deliveredFmt = f;
        Log(std::format("output type: {}", f.Str()));
    }
    return S_OK;
}
HRESULT CPushMpcFilter::CompleteConnect(PIN_DIRECTION dir, IPin* pReceivePin)
{
    if (dir == PINDIR_INPUT && m_teardownTail.watch) { SetEvent(m_teardownTail.watch); CloseHandle(m_teardownTail.watch); m_teardownTail.watch = nullptr; }
    if (dir == PINDIR_INPUT) m_filmFile = FilmFile(), StartOver();   // P683: a (re)connected source clears the cost rung's memory (taken / dead are per source); P707: and Auto's multiplier hold
    IPin* const renderer = dir == PINDIR_OUTPUT ? pReceivePin : m_pOutput ? m_pOutput->GetConnected() : nullptr;
    return renderer ? GraphOnConnection(renderer, dir == PINDIR_OUTPUT) : S_OK;
}
void CPushMpcFilter::SayPass()
{
    const std::wstring why = m_passWhy.empty() ? m_lastRefusal : m_passWhy;
    SetStatus(std::wstring(m_passConv == pm::pass::Conv::None ? L"pass-through (source format, no PushMPC): " : m_passConv == pm::pass::Conv::Yuy2 ? L"pass-through (converted to YUY2 for the renderer, no PushMPC): "
              : L"pass-through (converted to RGB32 for the renderer, no PushMPC): ") + (why.empty() ? std::wstring(L"the downstream filter took the source format") : why));
}
HRESULT CPushMpcFilter::GraphOnConnection(IPin* renderer, bool rendererNew)
{
    const CMediaType& mt = m_pOutput->CurrentMediaType();
    if (IsPassType(&mt)) {
        SetMode(Mode::PassSys);
        SayPass();
        return S_OK;
    }
    ComPtr<ID3D11DecoderConfiguration> cfg;
    HRESULT hr = renderer->QueryInterface(__uuidof(ID3D11DecoderConfiguration), (void**)&cfg);
    if (FAILED(hr)) {
        m_lastRefusal = DownstreamName(renderer) + L" is not MPC Video Renderer in D3D11 mode (no ID3D11DecoderConfiguration)";
        LogW(L"processed type refused: " + m_lastRefusal + L"; the source format is tried next");
        return VFW_E_TYPE_NOT_ACCEPTED;
    }
    const UINT idx = cfg->GetD3D11AdapterIndex();
    if (DeviceGone()) { Log("the D3D11 device was lost: a new one is made for this connection"); GraphEnds(); DropDevice(); }
    const bool deviceNew = !m_device;
    if (deviceNew) {
        hr = CreateDevice(idx);
        if (FAILED(hr)) { m_lastRefusal = L"no D3D11 device on MPC Video Renderer's adapter"; return VFW_E_TYPE_NOT_ACCEPTED; }
    }
    const Fmt of = OutFmtNow().fmt;
    if (m_fmtOff >> int(of) & 1) { Log(std::format("{} refused: this GPU cannot draw it (reason above); the next format", FmtName(of))); return VFW_E_TYPE_NOT_ACCEPTED; }
    if (rendererNew || deviceNew) {   // a renderer that stayed connected holds our device already
        hr = cfg->ActivateD3D11Decoding(m_device.Get(), m_ctx.Get(), nullptr, 0);
        Log(std::format("ActivateD3D11Decoding(our device, adapter index from MPC-VR {}) -> 0x{:08X}", idx, uint32_t(hr)));
    }
    if (FAILED(hr)) { m_lastRefusal = L"MPC Video Renderer refused ActivateD3D11Decoding"; return VFW_E_TYPE_NOT_ACCEPTED; }
    if (auto* const samples = Out()->ours) samples->device = m_device;   // the output stayed connected: its samples are made on this device
    SetMode(Mode::Warmup);
    m_down = FilterOf(renderer);   // its state: see DelivererLoop
    m_lastRefusal.clear();
    if (!InputHdr()) StartOpen(nullptr); // HDR waits for the first sample's static metadata
    SetStatus(L"opening pushcore (source frames shown meanwhile)");
    return S_OK;
}
std::wstring CPushMpcFilter::DownstreamName(IPin* p)
{
    std::wstring n = L"the downstream filter";
    if (const ComPtr<IBaseFilter> f = FilterOf(p)) {
        FILTER_INFO fi = {};
        if (SUCCEEDED(f->QueryFilterInfo(&fi))) { n = fi.achName; if (fi.pGraph) fi.pGraph->Release(); }
        CLSID cls = {};
        if (SUCCEEDED(f->GetClassID(&cls))) { wchar_t g[64]; StringFromGUID2(cls, g, 64); n += std::wstring(L" ") + g; }
    }
    return n;
}
void CPushMpcFilter::GraphEnds() { StopThreads(); StopWatcher(); StopAuto(); StopContent(); CloseCore(true); SetMode(Mode::None); }
HRESULT CPushMpcFilter::BreakConnect(PIN_DIRECTION dir)
{
    if (dir == PINDIR_INPUT) {
        if (!m_teardownTail.watch && m_openStarted) m_teardownTail.watch = StartTeardownWatch();   // RC2 F2: a stuck close explains itself
        m_displays.Stop(); GraphEnds();
        UpstreamGone();
    }
    if (dir == PINDIR_OUTPUT) {   // the renderer's VP back as the user had it (logged once the output was connected: failed type attempts break too)
        if (const pm::mpcvr::VpEnd e = m_rendererVp.End(); m_down) Log(std::string("MPC Video Renderer video processor at disconnect: ") + pm::mpcvr::VpEndText(e));
        Out()->ours = nullptr; m_down.Reset();
    }
    return S_OK;
}
HRESULT CPushMpcFilter::DecideBufferSize(IMemAllocator* pAlloc, ALLOCATOR_PROPERTIES* req)
{
    auto* pin = Out();
    ALLOCATOR_PROPERTIES p = {}, act = {};
    if (m_facts->mode == Mode::PassSys || IsPassType(&m_pOutput->CurrentMediaType())) {
        p.cBuffers = std::max<long>(kPassBuffers, req->cBuffers);
        p.cbBuffer = std::max<long>(long(m_pOutput->CurrentMediaType().GetSampleSize()), long(m_outStride * OutFmtNow().h * (m_passConv == pm::pass::Conv::None ? kHalfRows420 : 2) / 2));
        p.cbAlign = std::max<long>(1, req->cbAlign);
        HRESULT hr = pAlloc->SetProperties(&p, &act);
        Log(std::format("DecideBufferSize (pass-through): {} x {} bytes -> 0x{:08X}", act.cBuffers, act.cbBuffer, uint32_t(hr)));
        return FAILED(hr) ? hr : (act.cbBuffer < p.cbBuffer ? E_FAIL : S_OK);
    }
    if (!pin->ours || static_cast<IMemAllocator*>(pin->ours) != pAlloc) {
        Log("DecideBufferSize: downstream offered its own (system memory) allocator: refused");
        return E_FAIL;
    }
    pin->ours->device = m_device;
    pin->ours->fmt = OutFmtNow();
    p.cBuffers = kRing; p.cbBuffer = 1; p.cbAlign = 1;
    HRESULT hr = pAlloc->SetProperties(&p, &act);
    Log(std::format("DecideBufferSize: {} D3D11 samples -> 0x{:08X}", act.cBuffers, uint32_t(hr)));
    return hr;
}
