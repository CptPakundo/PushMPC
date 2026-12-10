// What the filters above ours say about the stream: the colour description, the Dolby Vision profile and the bitrate, from the decoder's and the
// splitter's types; and LAV Video's deinterlacer, which is switched on for an interlaced file and put back afterwards.
#include "routes/dshow/src/filter.h"
#include <cstdio>
#include <cstring>
#include "pushmpc/include/pushmpc/pm_data_root.h"

// a Dolby Vision configuration record (dvcC, dvvC, dvwC) behind its four letters
static constexpr ULONG kDvRecordBytes = 9, kDvAtMajor = 4, kDvAtMinor = 5, kDvAtProfile = 6;
static constexpr int kDvCompatBluray = 6;                  // base layer compatibility: HDR10 as on disc
static constexpr double kVideoShare = 0.9;                 // of the file; audio and the container are the rest

DWORD CPushMpcFilter::UpstreamCtrl() const
{
    IPin* lavOut = m_pInput->GetConnected();
    if (!lavOut) return 0;
    PIN_INFO pi = {};
    if (FAILED(lavOut->QueryPinInfo(&pi)) || !pi.pFilter) return 0;
    ComPtr<IBaseFilter> f;
    f.Attach(pi.pFilter);
    ComPtr<IEnumPins> e;
    if (FAILED(f->EnumPins(&e))) return 0;
    DWORD r = 0;
    ComPtr<IPin> p;
    while (!r && e->Next(1, &p, nullptr) == S_OK) {
        PIN_DIRECTION d = PINDIR_OUTPUT;
        p->QueryDirection(&d);
        AM_MEDIA_TYPE mt = {};
        if (d == PINDIR_INPUT && SUCCEEDED(p->ConnectionMediaType(&mt))) {
            const VIDEOINFOHEADER2* v = nullptr;
            if (mt.formattype == FORMAT_VideoInfo2 && mt.cbFormat >= sizeof(VIDEOINFOHEADER2)) v = (const VIDEOINFOHEADER2*)mt.pbFormat;
            else if (mt.formattype == FORMAT_MPEG2Video && mt.cbFormat >= sizeof(MPEG2VIDEOINFO)) v = &((const MPEG2VIDEOINFO*)mt.pbFormat)->hdr;
            if (v && (v->dwControlFlags & AMCONTROL_COLORINFO_PRESENT)) r = v->dwControlFlags;
            FreeMediaType(mt);
        }
        p.Reset();
    }
    return r;
}
DWORD CPushMpcFilter::UpstreamBitstreamCtrl() const
{
    IPin* lavOut = m_pInput->GetConnected();
    if (!lavOut) return 0;
    PIN_INFO pi = {};
    if (FAILED(lavOut->QueryPinInfo(&pi)) || !pi.pFilter) return 0;
    ComPtr<IBaseFilter> f;
    f.Attach(pi.pFilter);
    ComPtr<IEnumPins> e;
    if (FAILED(f->EnumPins(&e))) return 0;
    DWORD r = 0;
    ComPtr<IPin> p;
    while (!r && e->Next(1, &p, nullptr) == S_OK) {
        PIN_DIRECTION d = PINDIR_OUTPUT;
        p->QueryDirection(&d);
        AM_MEDIA_TYPE mt = {};
        if (d == PINDIR_INPUT && SUCCEEDED(p->ConnectionMediaType(&mt))) {
            SpsColour c;
            if (mt.pbFormat && FindHevcSpsColour(mt.pbFormat, mt.cbFormat, c)) {
                r = CtrlFromH273(c);
                Log(std::format("colour description from the HEVC SPS in the splitter's type: {}x{}, primaries {} transfer {} matrix {} {} range",
                    c.w, c.h, c.primaries, c.transfer, c.matrix, c.full ? "full" : "limited"));
            }
            for (ULONG i = 0; !r && mt.pbFormat && i + kDvRecordBytes <= mt.cbFormat; i++) {
                const BYTE* b = mt.pbFormat + i;
                if (b[0] == 'd' && b[1] == 'v' && (b[2] == 'c' || b[2] == 'v' || b[2] == 'w') && b[3] == 'C') {
                    const int profile = b[6] >> 1, compat = b[8] >> 4;
                    if (compat == 1 || compat == kDvCompatBluray || compat == 4) {
                        SpsColour dc; dc.primaries = kH273Bt2020; dc.matrix = kH273Bt2020; dc.transfer = compat == 4 ? kH273Hlg : 16;
                        r = CtrlFromH273(dc);
                        Log(std::format("colour from the Dolby Vision configuration record: profile {}, base layer compatibility {} ({})", profile, compat, compat == 4 ? "HLG" : "HDR10"));
                    }
                    break;
                }
            }
            FreeMediaType(mt);
        }
        p.Reset();
    }
    return r;
}
bool CPushMpcFilter::LavDeinterlace()
{
#if PM_HAVE_LAV
    if (m_lav) return true;
    ComPtr<ILAVVideoSettings> lav = UpstreamLav();
    if (!lav) {
        Log("interlaced: the decoder is not LAV Video (no ILAVVideoSettings): the file passes through for the renderer to deinterlace");
        return false;
    }
    LavRecover(lav.Get());   // a session that died with LAV changed: its settings back first
    m_lavWas.mode = lav->GetDeinterlacingMode();
    m_lavWas.sw = lav->GetSWDeintMode();
    m_lavWas.swOut = lav->GetSWDeintOutput();
    m_lavWas.hwMode = lav->GetHWAccelDeintMode();
    m_lavWas.hwOut = lav->GetHWAccelDeintOutput();
    // the journal first: a standalone LAV saves every change at once, so a player killed before the restore below
    // would keep them; the next filter that finds this file puts them back (LavRecover)
    if (FILE* jf = _wfopen(LavJournal().c_str(), L"w")) {
        std::fprintf(jf, "%d %d %d %d %d\n", int(m_lavWas.mode), int(m_lavWas.sw), int(m_lavWas.swOut), int(m_lavWas.hwMode), int(m_lavWas.hwOut));
        std::fclose(jf);
    }
    // software decoding: LAV's YADIF; LAV's own hardware decoding with copy-back (DXVA2 / D3D11 / NVDEC copy-back): the
    // decoder's own hardware deinterlacer, also one frame per field. LAV's native hardware modes hand the decoder's
    // surfaces on untouched (no deinterlacer of LAV's runs there), so this path covers software decoding and
    // copy-back; the filter takes system-memory samples anyway
    const bool ok = SUCCEEDED(lav->SetDeinterlacingMode(DeintMode_Force)) && SUCCEEDED(lav->SetSWDeintMode(SWDeintMode_YADIF)) &&
                    SUCCEEDED(lav->SetSWDeintOutput(DeintOutput_FramePerField)) && SUCCEEDED(lav->SetHWAccelDeintMode(HWDeintMode_Hardware)) &&
                    SUCCEEDED(lav->SetHWAccelDeintOutput(DeintOutput_FramePerField));
    m_lav = lav;
    Log(std::format("interlaced: LAV Video deinterlaces this file (forced, YADIF in software, its hardware deinterlacer with copy-back; one frame "
                    "per field; it was mode {} software {} output {} hardware {} output {}): {}", int(m_lavWas.mode), int(m_lavWas.sw), int(m_lavWas.swOut),
                    int(m_lavWas.hwMode), int(m_lavWas.hwOut), ok ? "frame generation runs on its 50/60p frames" : "LAV refused a setting"));
    if (!ok) LavRestore();
    return ok;
#else
    Log("interlaced: this build has no LAV settings interface (LAVVideoSettings.h): the file passes through for the renderer to deinterlace");
    return false;
#endif
}
void CPushMpcFilter::LavRestore()
{
#if PM_HAVE_LAV
    if (!m_lav) return;
    m_lav->SetDeinterlacingMode(m_lavWas.mode);
    m_lav->SetSWDeintMode(m_lavWas.sw);
    m_lav->SetSWDeintOutput(m_lavWas.swOut);
    m_lav->SetHWAccelDeintMode(m_lavWas.hwMode);
    m_lav->SetHWAccelDeintOutput(m_lavWas.hwOut);
    m_lav.Reset();
    _wremove(LavJournal().c_str());
    Log("LAV Video's deinterlacing settings restored");
#endif
}
#if PM_HAVE_LAV
std::wstring CPushMpcFilter::LavJournal()
{
    std::wstring d = pm::DataRoot();
    if (d.empty()) d = L".";
    CreateDirectoryW(d.c_str(), nullptr);
    return d + L"\\lav-restore.txt";
}
ComPtr<ILAVVideoSettings> CPushMpcFilter::UpstreamLav() const
{
    ComPtr<ILAVVideoSettings> lav;
    IPin* up = m_pInput->GetConnected();
    if (!up) return lav;
    PIN_INFO pi = {};
    if (FAILED(up->QueryPinInfo(&pi)) || !pi.pFilter) return lav;
    ComPtr<IBaseFilter> f;
    f.Attach(pi.pFilter);
    f->QueryInterface(__uuidof(ILAVVideoSettings), reinterpret_cast<void**>(lav.GetAddressOf()));
    return lav;
}
void CPushMpcFilter::LavRecover(ILAVVideoSettings* lav)
{
    if (!lav || m_lav) return;
    FILE* jf = _wfopen(LavJournal().c_str(), L"r");
    if (!jf) return;
    int mode = 0, sw = 0, swOut = 0, hwMode = 0, hwOut = 0;
    const bool read = std::fscanf(jf, "%d %d %d %d %d", &mode, &sw, &swOut, &hwMode, &hwOut) == 5;
    std::fclose(jf);
    if (read) {
        lav->SetDeinterlacingMode(LAVDeintMode(mode));
        lav->SetSWDeintMode(LAVSWDeintModes(sw));
        lav->SetSWDeintOutput(LAVDeintOutput(swOut));
        lav->SetHWAccelDeintMode(LAVHWDeintModes(hwMode));
        lav->SetHWAccelDeintOutput(LAVDeintOutput(hwOut));
        Log(std::format("LAV Video's deinterlacing settings from an earlier session that ended before its restore: put back (mode {} software {} output {} hardware {} output {})",
                        mode, sw, swOut, hwMode, hwOut));
    }
    _wremove(LavJournal().c_str());
}
#endif
int CPushMpcFilter::UpstreamDvProfile() const
{
    IPin* lavOut = m_pInput->GetConnected();
    if (!lavOut) return -1;
    PIN_INFO pi = {};
    if (FAILED(lavOut->QueryPinInfo(&pi)) || !pi.pFilter) return -1;
    ComPtr<IBaseFilter> f;
    f.Attach(pi.pFilter);
    ComPtr<IEnumPins> e;
    if (FAILED(f->EnumPins(&e))) return -1;
    int profile = -1;
    ComPtr<IPin> p;
    while (profile < 0 && e->Next(1, &p, nullptr) == S_OK) {
        PIN_DIRECTION d = PINDIR_OUTPUT;
        p->QueryDirection(&d);
        AM_MEDIA_TYPE mt = {};
        if (d == PINDIR_INPUT && SUCCEEDED(p->ConnectionMediaType(&mt))) {
            const BYTE* b = mt.pbFormat;
            for (ULONG i = 0; b && i + kDvRecordBytes <= mt.cbFormat; i++) {
                if (b[i] == 'd' && b[i + 1] == 'v' && (b[i + 2] == 'c' || b[i + 2] == 'v' || b[i + 2] == 'w') && b[i + kDvAtMajor - 1] == 'C') {
                    profile = b[i + kDvAtProfile] >> 1;
                    Log(std::format("Dolby Vision configuration record upstream: version {}.{}, profile {}", b[i + kDvAtMajor], b[i + kDvAtMinor], profile));
                    break;
                }
            }
            FreeMediaType(mt);
        }
        p.Reset();
    }
    return profile;
}
// The stream's bitrate, for Auto's low-bitrate rules: the splitter's video type (dwBitRate), else the file's size over its
// duration with 90 % of it taken as video (audio and the container are the rest). The codec FourCC comes with it.
void CPushMpcFilter::ProbeBitrate()
{
    if (m_bitrateProbed) return;
    m_bitrateProbed = true;
    m_bitrate = -1; m_fourcc = 0; m_bitrateHow = L"unknown";
    IPin* lavOut = m_pInput->GetConnected();
    if (!lavOut) return;
    PIN_INFO pi = {};
    if (FAILED(lavOut->QueryPinInfo(&pi)) || !pi.pFilter) return;
    ComPtr<IBaseFilter> lav; lav.Attach(pi.pFilter);
    ComPtr<IEnumPins> e;
    if (FAILED(lav->EnumPins(&e))) return;
    ComPtr<IPin> p;
    while (e->Next(1, &p, nullptr) == S_OK) {
        PIN_DIRECTION d = PINDIR_OUTPUT; p->QueryDirection(&d);
        ComPtr<IPin> split;
        if (d != PINDIR_INPUT || FAILED(p->ConnectedTo(&split)) || !split) { p.Reset(); continue; }
        AM_MEDIA_TYPE mt = {};
        if (SUCCEEDED(p->ConnectionMediaType(&mt))) {
            m_fourcc = mt.subtype.Data1;
            DWORD br = 0;
            if (mt.formattype == FORMAT_VideoInfo2 && mt.cbFormat >= sizeof(VIDEOINFOHEADER2)) br = ((const VIDEOINFOHEADER2*)mt.pbFormat)->dwBitRate;
            else if (mt.formattype == FORMAT_VideoInfo && mt.cbFormat >= sizeof(VIDEOINFOHEADER)) br = ((const VIDEOINFOHEADER*)mt.pbFormat)->dwBitRate;
            else if (mt.formattype == FORMAT_MPEG2Video && mt.cbFormat >= sizeof(MPEG2VIDEOINFO)) br = ((const MPEG2VIDEOINFO*)mt.pbFormat)->hdr.dwBitRate;
            else if (mt.formattype == FORMAT_MPEGVideo && mt.cbFormat >= sizeof(MPEG1VIDEOINFO)) br = ((const MPEG1VIDEOINFO*)mt.pbFormat)->hdr.dwBitRate;
            FreeMediaType(mt);
            if (br > 10000) { m_bitrate = br; m_bitrateHow = L"the splitter's stream type"; }
        }
        if (m_bitrate <= 0) {
            ComPtr<IMediaSeeking> ms;
            LONGLONG dur = 0;
            PIN_INFO spi = {};
            if (SUCCEEDED(split.As(&ms)) && SUCCEEDED(ms->GetDuration(&dur)) && dur > 10000000 && SUCCEEDED(split->QueryPinInfo(&spi)) && spi.pFilter) {
                ComPtr<IBaseFilter> sf; sf.Attach(spi.pFilter);
                ComPtr<IFileSourceFilter> fs;
                LPOLESTR name = nullptr;
                if (SUCCEEDED(sf.As(&fs)) && SUCCEEDED(fs->GetCurFile(&name, nullptr)) && name) {
                    WIN32_FILE_ATTRIBUTE_DATA a = {};
                    if (GetFileAttributesExW(name, GetFileExInfoStandard, &a)) {
                        const double bytes = double((uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow);
                        m_bitrate = bytes * 8.0 / (double(dur) / 1e7) * kVideoShare;
                        m_bitrateHow = L"file size over duration (90 % video)";
                    }
                    CoTaskMemFree(name);
                }
            }
        }
        break;
    }
    const pm::Source s = SourceInfo();
    Log(std::format("bitrate: {:.2f} Mbit/s from {}, codec {:08X}, {:.3f} H.264-equivalent bits per pixel ({} for Auto's low-bitrate rules, threshold {:.2f})",
        m_bitrate / 1e6, Narrow(m_bitrateHow), m_fourcc, s.bppEq, s.bppEq < 0 ? "unknown" : s.bppEq <= pm::kLowBitrateBpp ? "low" : "high", pm::kLowBitrateBpp));
}
