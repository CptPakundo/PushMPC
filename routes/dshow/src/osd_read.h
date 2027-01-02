// osd_read.h (OSD-M7b..e): the DirectShow route's read of the Detail view's outside facts into pm::OsdSources (the rows are
// logic/status/osd_sources.h): the display state, the input colour word (DXVA2), the stream's Dolby Vision profile, and the facts
// the filter's own threads saw (OsdSeen). Plain reads: no hook, nothing waits.
#pragma once
#include "PushMpcPresentProbe.h"   // the renderer's present timing (OSD-T3); includes logic/status/osd_sources.h
#include <d3d9.h>      // D3DFORMAT, which dxva2api.h needs first
#include <dxva2api.h>   // DXVA2_ExtendedFormat: the input colour word
#include <atomic>

namespace pm {

// LAV Video's decoder names (ILAVVideoStatus::GetActiveDecoderName) -> plain words, read from LAV Filters' source at the tag
// scripts/lav-pin.json pins (0.83, decoder/LAVVideo/decoders/*.h GetDecoderName). A name not listed shows no words
inline constexpr std::pair<const wchar_t*, const wchar_t*> kOsdLavDecoders[] = {
    { L"avcodec", L"software decoding" }, { L"wmv9 mft", L"software decoding" }, { L"msdk mvc", L"software decoding" },
    { L"cuvid", L"NVDEC" }, { L"quicksync", L"Quick Sync" }, { L"msdk mvc hw", L"Quick Sync" }, { L"dxva2n", L"DXVA2" }, { L"dxva2cb", L"DXVA2 copy-back" },
    { L"dxva2cb direct", L"DXVA2 copy-back" }, { L"d3d11 native", L"D3D11" }, { L"d3d11 cb", L"D3D11 copy-back" }, { L"d3d11 cb direct", L"D3D11 copy-back" },
};
// the table index of a decoder name; -1 = no name yet (ask again), kOsdLavUnlisted = not LAV or a name not listed (stop asking)
inline constexpr int kOsdLavUnlisted = int(std::size(kOsdLavDecoders));
inline int OsdLavDecoderIndex(const wchar_t* name)
{
    if (!name || !*name) return -1;
    for (int i = 0; i < kOsdLavUnlisted; ++i) if (wcscmp(kOsdLavDecoders[i].first, name) == 0) return i;
    return kOsdLavUnlisted;
}

// the outside facts seen on the filter's own threads, read by the status line (nothing waits): the source's HDR side data
// (OSD-M7c, per source sample on the streaming thread), LAV's decoder (OSD-M7d, same thread until known), the renderer's
// destination size (OSD-M7d, the deliverer's once-a-second renderer poll, IBasicVideo; packed (w << 32) | h, 0 = not read) and
// MPC-VR's tone map (OSD-M7e, same poll; packed type << 16 | dvOwn << 15 | nits, mpcvr::HdrToneMapNow), the display's brightness (OSD-M7e, ItmDisplay, every 5 s)
struct OsdSeen {
    std::atomic<bool> sideRead{ false }, hdr10Plus{ false }, peakSetting{ false };   // HDR10+ stays seen for the connection (not every frame carries it)
    std::atomic<int> maxCll{ 0 }, maxFall{ 0 }, masteringNits{ 0 }, decoder{ -1 }, vrToneMap{ 0 };
    std::atomic<int> pin{ 0 }, gaming{ -1 }, dolby{ 0 };
    std::atomic<float> peakNits{ 0 }, fullFrameNits{ 0 }, minNits{ 0 };
    std::atomic<unsigned long long> dest{ 0 };
};

// the plain reads (no hook, nothing waits): the display state (each value only when its own query worked: no defaults), the
// input colour word, the stream's Dolby Vision profile, the facts seen (HDR side data, decoder, renderer destination)
inline OsdSources OsdSourcesRead(const Display& d, UINT inColour, int dvProfile, const OsdSeen& h)
{
    OsdSources s;
    if (d.refreshRead) s.refreshHz = d.refreshHz;
    if (d.hdrRead) { s.displayBits = d.bitsPerColor; s.hdrKnown = true; s.displayHdr = d.hdr; }
    s.vrrKnown = d.vrrKnown; s.vrr = d.vrr; s.vrrReach = d.vrrReach;
    const unsigned long long dest = h.dest; s.destW = unsigned(dest >> 32); s.destH = unsigned(dest & 0xFFFFFFFFu);
    if (const int i = h.decoder; i >= 0 && i < kOsdLavUnlisted) s.decoding = kOsdLavDecoders[i].second;
    s.peakNits = h.peakNits; s.fullFrameNits = h.fullFrameNits; s.minNits = h.minNits; s.peakSetting = h.peakSetting; s.pin = h.pin; s.gaming = h.gaming; s.dolby = h.dolby;
    const int tm = h.vrToneMap; s.vrToneMapType = (tm >> 16) & 0xFF; s.vrDvOwn = (tm >> 15) & 1; s.vrToneMapNits = tm & 0x7FFF;
    if (inColour) { DXVA2_ExtendedFormat ex; ex.value = inColour; s.matrix = int(ex.VideoTransferMatrix); s.range = int(ex.NominalRange); s.transfer = int(ex.VideoTransferFunction); }
    s.dvProfile = std::max(0, dvProfile);
    s.sideRead = h.sideRead; s.hdr10Plus = h.hdr10Plus; s.maxCll = h.maxCll; s.maxFall = h.maxFall; s.masteringNits = h.masteringNits;
    return s;
}

}   // namespace pm
