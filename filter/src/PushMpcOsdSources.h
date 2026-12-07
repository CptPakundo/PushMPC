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
    double refreshHz = 0; int displayBits = 0; bool displayHdr = false, vrrKnown = false, vrr = false;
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

// the source's HDR side data as last seen (OSD-M7c): written per source sample on the streaming thread, read by the status line
struct OsdHdrSeen {
    std::atomic<bool> sideRead{ false }, hdr10Plus{ false };   // HDR10+ stays seen for the connection (not every frame carries it)
    std::atomic<int> maxCll{ 0 }, maxFall{ 0 }, masteringNits{ 0 };
};

// the plain reads (no hook, nothing waits): the display state (only when it was read: no defaults), the input colour word, the
// stream's Dolby Vision profile, the HDR side data seen
inline OsdSources OsdSourcesRead(const Display& d, UINT inColour, int dvProfile, unsigned deliveredW, unsigned deliveredH, const OsdHdrSeen& h)
{
    OsdSources s;
    if (d.read) { s.refreshHz = d.refreshHz; s.displayBits = d.bitsPerColor; s.displayHdr = d.hdr; }
    s.vrrKnown = d.vrrKnown; s.vrr = d.vrr;
    s.deliveredW = deliveredW; s.deliveredH = deliveredH;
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
// PQ reads "HDR10" only once side data was seen without HDR10+ (an HDR10+ stream is never called HDR10); before that, no word.
// transfer: the Media Foundation values the filter uses (kTransPQ 15, kTransHLG 16)
inline std::vector<OsdSeg> OsdHdrRow(const OsdSources& s, bool hdrIn)
{
    if (!hdrIn) return {};
    const std::wstring fmt = s.dvProfile > 0 ? L"Dolby Vision profile " + std::to_wstring(s.dvProfile) : s.hdr10Plus ? std::wstring(L"HDR10+")
                           : s.transfer == 16 ? std::wstring(L"HLG") : s.transfer == 15 && s.sideRead ? std::wstring(L"HDR10") : std::wstring();
    auto nits = [](const wchar_t* pre, int v, const wchar_t* post) { return v > 0 ? pre + std::to_wstring(v) + post : std::wstring(); };
    return OsdRow(L"HDR", { { fmt, L"", L"" }, { nits(L"mastered at ", s.masteringNits, L" nits"), L"", L"" },
                            { nits(L"MaxCLL ", s.maxCll, L""), L"", L"" }, { nits(L"MaxFALL ", s.maxFall, L""), L"", L"" } });
}

// Display (refresh 0 = the display was not read: no display words): the renderer's scaling (only when its destination differs from what PushMPC delivers), refresh, bit depth, HDR, VRR (known only)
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
                                { s.refreshHz > 0 ? (s.displayHdr ? L"HDR on" : L"HDR off") : L"", L"", L"" }, { s.vrrKnown ? (s.vrr ? L"VRR on" : L"VRR off") : L"", L"", L"" } });
}

}   // namespace pm
