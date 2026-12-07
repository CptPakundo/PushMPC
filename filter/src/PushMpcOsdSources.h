// PushMpcOsdSources.h (OSD-M7b): the Detail view's facts that come from outside PushMPC (the display, the renderer, the decoder,
// the source's colour and HDR facts), read once per status update into one struct, and the rows they make. Every field has an
// "unknown" value (0 / empty) that leaves its words out; a row with no known value is not drawn (OsdRow). Never a stand-in value.
#pragma once
#include "PushMpcOsdText.h"
#include <d3d9.h>      // D3DFORMAT, which dxva2api.h needs first
#include <dxva2api.h>   // DXVA2_ExtendedFormat: the input colour word
#include <atomic>

namespace pm {

struct OsdSources {
    // the display (pm::Display, QueryDisplayConfig)
    double refreshHz = 0; int displayBits = 0; bool hdrKnown = false, displayHdr = false, vrrKnown = false, vrr = false;
    // the renderer: what PushMPC delivers, the renderer's destination size and its configured scaler (0 / empty = not read)
    unsigned deliveredW = 0, deliveredH = 0, destW = 0, destH = 0; std::wstring scaler;
    // renderer timing (copy / draw / present) plugs in HERE once an in-process source exists (orchestrator D1): a field per value
    // and its words in OsdDisplayRow; nothing is shown until then
    // the decoder: "hardware decoding, D3D11" / "software decoding" (empty = unknown decoder)
    std::wstring decoding;
    // the source's colour (the upstream type's DXVA2 extended format; 0 = not present)
    int matrix = 0, range = 0, transfer = 0;
    // HDR source facts: Dolby Vision profile (0 = none); sideRead: the source forwarded HDR side data (so a missing HDR10+
    // means none was sent); HDR10+ seen; MaxCLL / MaxFALL / mastering peak in nits (0 = not sent)
    int dvProfile = 0; bool sideRead = false, hdr10Plus = false; int maxCll = 0, maxFall = 0, masteringNits = 0;
};

// LAV Video's decoder names (ILAVVideoStatus::GetActiveDecoderName) -> plain words, read from LAV Filters' source at the tag
// scripts/lav-pin.json pins (0.83, decoder/LAVVideo/decoders/*.h GetDecoderName). A name not listed shows no words
inline constexpr std::pair<const wchar_t*, const wchar_t*> kOsdLavDecoders[] = {
    { L"avcodec", L"software decoding" }, { L"wmv9 mft", L"software decoding" }, { L"msdk mvc", L"software decoding" },
    { L"cuvid", L"hardware decoding, NVDEC" }, { L"quicksync", L"hardware decoding, Quick Sync" }, { L"msdk mvc hw", L"hardware decoding, Quick Sync" },
    { L"dxva2n", L"hardware decoding, DXVA2" }, { L"dxva2cb", L"hardware decoding, DXVA2 copy-back" }, { L"dxva2cb direct", L"hardware decoding, DXVA2 copy-back" },
    { L"d3d11 native", L"hardware decoding, D3D11" }, { L"d3d11 cb", L"hardware decoding, D3D11 copy-back" }, { L"d3d11 cb direct", L"hardware decoding, D3D11 copy-back" },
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
// destination size (OSD-M7d, the deliverer's once-a-second renderer poll, IBasicVideo; packed (w << 32) | h, 0 = not read)
struct OsdSeen {
    std::atomic<bool> sideRead{ false }, hdr10Plus{ false };   // HDR10+ stays seen for the connection (not every frame carries it)
    std::atomic<int> maxCll{ 0 }, maxFall{ 0 }, masteringNits{ 0 }, decoder{ -1 };
    std::atomic<unsigned long long> dest{ 0 };
};

// the plain reads (no hook, nothing waits): the display state (each value only when its own query worked: no defaults), the
// input colour word, the stream's Dolby Vision profile, the facts seen (HDR side data, decoder, renderer destination)
inline OsdSources OsdSourcesRead(const Display& d, UINT inColour, int dvProfile, unsigned deliveredW, unsigned deliveredH, const OsdSeen& h)
{
    OsdSources s;
    if (d.refreshRead) s.refreshHz = d.refreshHz;
    if (d.hdrRead) { s.displayBits = d.bitsPerColor; s.hdrKnown = true; s.displayHdr = d.hdr; }
    s.vrrKnown = d.vrrKnown; s.vrr = d.vrr;
    s.deliveredW = deliveredW; s.deliveredH = deliveredH;
    const unsigned long long dest = h.dest; s.destW = unsigned(dest >> 32); s.destH = unsigned(dest & 0xFFFFFFFFu);
    if (const int i = h.decoder; i >= 0 && i < kOsdLavUnlisted) s.decoding = kOsdLavDecoders[i].second;
    if (inColour) { DXVA2_ExtendedFormat ex; ex.value = inColour; s.matrix = int(ex.VideoTransferMatrix); s.range = int(ex.NominalRange); s.transfer = int(ex.VideoTransferFunction); }
    s.dvProfile = std::max(0, dvProfile);
    s.sideRead = h.sideRead; s.hdr10Plus = h.hdr10Plus; s.maxCll = h.maxCll; s.maxFall = h.maxFall; s.masteringNits = h.masteringNits;
    return s;
}

// one value -> its words; 0 / not listed = unknown (left out). Matrix and range: DXVA2 (LAV's BT.2020 = 4 / 5). The transfer
// has no word here: SDR transfers add nothing to the matrix, PQ / HLG are the HDR row's format (said once)
inline std::wstring OsdWord(const std::vector<std::pair<int, const wchar_t*>>& t, int v)
{
    for (const auto& [k, w] : t) if (k == v) return w;
    return {};
}
inline std::wstring OsdColourText(const OsdSources& s)
{
    std::wstring t;
    for (const std::wstring& w : { OsdWord({ { 1, L"BT.709" }, { 2, L"BT.601" }, { 4, L"BT.2020" }, { 5, L"BT.2020" } }, s.matrix),
                                   OsdWord({ { 1, L"full range" }, { 2, L"limited range" } }, s.range) })
        if (!w.empty()) t += (t.empty() ? L"" : L", ") + w;
    return t;
}
// the Video row's extra values (Detailed): the decoding, then the source's colour
inline std::vector<OsdSeg> OsdVideoMore(const OsdSources& s) { return { { OsdAscii(s.decoding, 40), L"", L"" }, { OsdColourText(s), L"", L"" } }; }

// HDR (HDR sources only): the format, the mastering peak, MaxCLL / MaxFALL; "HDR pass-through" stays on the Picture row.
// PQ reads "HDR10" only once side data was seen without HDR10+ (an HDR10+ stream is never called HDR10); a PQ / HLG source
// without Dolby Vision whose decoder forwarded no HDR side data reads its transfer + "no HDR metadata from the decoder".
// transfer: the Media Foundation values the filter uses (kTransPQ 15, kTransHLG 16)
inline std::vector<OsdSeg> OsdHdrRow(const OsdSources& s, bool hdrIn)
{
    if (!hdrIn) return {};
    const bool bare = s.dvProfile <= 0 && !s.sideRead;
    const std::wstring tw = s.transfer == 16 ? L"HLG" : s.transfer == 15 ? (bare ? L"PQ" : L"HDR10") : L"";
    const std::wstring fmt = s.dvProfile > 0 ? L"Dolby Vision profile " + std::to_wstring(s.dvProfile) : s.hdr10Plus ? std::wstring(L"HDR10+") : tw;
    auto nits = [](const wchar_t* pre, int v, const wchar_t* post) { return v > 0 ? pre + std::to_wstring(v) + post : std::wstring(); };
    return OsdRow(L"HDR", { { fmt, L"", L"" }, { bare && !tw.empty() ? L"no HDR metadata from the decoder" : L"", L"", L"" }, { nits(L"mastered at ", s.masteringNits, L" nits"), L"", L"" },
                            { nits(L"MaxCLL ", s.maxCll, L""), L"", L"" }, { nits(L"MaxFALL ", s.maxFall, L""), L"", L"" } });
}

// Display (each value only when read): the renderer's scaling (only when its destination differs from what PushMPC delivers), refresh, bit depth, HDR, VRR (known only)
inline std::vector<OsdSeg> OsdDisplayRow(const OsdSources& s)
{
    wchar_t b[96] = {};
    std::wstring scale;
    if (s.destW && s.destH && s.deliveredW && s.deliveredH && (s.destW != s.deliveredW || s.destH != s.deliveredH)) {
        swprintf(b, 96, L"renderer scales %u\u00D7%u \u2192 %u\u00D7%u", s.deliveredW, s.deliveredH, s.destW, s.destH); scale = b;
        if (const std::wstring m = OsdAscii(s.scaler, 24); !m.empty()) scale += L", " + m;
    }
    std::wstring hz;
    if (s.refreshHz > 0) { swprintf(b, 96, std::fabs(s.refreshHz - std::round(s.refreshHz)) < 0.05 ? L"%.0f Hz" : L"%.2f Hz", s.refreshHz); hz = b; }
    return OsdRow(L"Display", { { scale, L"", L"" }, { hz, L"", L"" }, { s.displayBits > 0 ? std::to_wstring(s.displayBits) + L"-bit" : L"", L"", L"" },
                                { s.hdrKnown ? (s.displayHdr ? L"HDR on" : L"HDR off") : L"", L"", L"" }, { s.vrrKnown ? (s.vrr ? L"VRR on" : L"VRR off") : L"", L"", L"" } });
}

}   // namespace pm
