// PushMpcOsdSources.h (OSD-M7b): the Detail view's facts that come from outside PushMPC (the display, the renderer, the decoder,
// the source's colour and HDR facts), read once per status update into one struct, and the rows they make. Every field has an
// "unknown" value (0 / empty) that leaves its words out; a row with no known value is not drawn (OsdRow). Never a stand-in value.
#pragma once
#include "PushMpcOsdText.h"
#include "PushMpcPresentProbe.h"   // ProbeStats: the renderer's present timing (OSD-T3)
#include "../../../logic/hdr/profile_pin.h"   // PinWord
#include <d3d9.h>      // D3DFORMAT, which dxva2api.h needs first
#include <dxva2api.h>   // DXVA2_ExtendedFormat: the input colour word
#include <atomic>
#include <tuple>

namespace pm {

struct OsdSources {
    // the display (pm::Display, QueryDisplayConfig)
    double refreshHz = 0; int displayBits = 0; bool hdrKnown = false, displayHdr = false, vrrKnown = false, vrr = false;
    int vrrReach = -1;   // Display::vrrReach (the setting's reach for this player; -1 = the user's override or not read)
    // its brightness in nits (ItmDisplay: DXGI_OUTPUT_DESC1 of the output showing the player; 0 = not reported); peakSetting: the
    // user's Display peak setting replaces the reported peak (the value PushMPC and MPC-VR use)
    float peakNits = 0, fullFrameNits = 0, minNits = 0; bool peakSetting = false;
    int pin = 0;   // the HDR calibration pin on this screen (pm::hdr::PinWord)
    // MPC-VR's HDR tone map as it runs (IVideoRenderer::GetSettings, proven layouts only): its type number (PropPage's list) and nits; 0 = off / not read;
    // vrDvOwn: its Dolby Vision method is not the HDR method (ST 2094-10 when the stream has L1 metadata, which PushMPC cannot see)
    int vrToneMapType = 0, vrToneMapNits = 0; bool vrDvOwn = false;
    // the renderer: its destination size and its configured scaler (0 / empty = not read)
    unsigned destW = 0, destH = 0; std::wstring scaler;
    // the decoder: "D3D11" / "NVDEC" / "software decoding" (empty = unknown decoder)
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
    std::atomic<int> pin{ 0 };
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
    s.peakNits = h.peakNits; s.fullFrameNits = h.fullFrameNits; s.minNits = h.minNits; s.peakSetting = h.peakSetting; s.pin = h.pin;
    const int tm = h.vrToneMap; s.vrToneMapType = (tm >> 16) & 0xFF; s.vrDvOwn = (tm >> 15) & 1; s.vrToneMapNits = tm & 0x7FFF;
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
// Video: source -> PushMPC's output -> the renderer's destination (only when it differs: the renderer scales), the decoder
// format, the decoding, the source's colour. Sizes with the multiplication sign; the output rate and SDR / HDR are in the headline
inline std::vector<OsdSeg> OsdVideoRow(const OsdFacts& f, const OsdSources& s = {})
{
    std::wstring io; wchar_t b[96] = {};
    if (f.srcW && f.srcH) {
        swprintf(b, 96, L"%u\u00D7%u %.3f fps", f.srcW, f.srcH, f.srcFps); io = b;
        const std::wstring cad = OsdAscii(f.cadence, 16);
        if (!cad.empty() && cad.back() != L'p') io += L" " + cad;
    }
    if (f.outW && f.outH) { swprintf(b, 96, L"%u\u00D7%u", f.outW, f.outH); io += (io.empty() ? std::wstring(L"output ") : std::wstring(L" \u2192 ")) + b; }
    if (io.empty()) return {};
    if (s.destW && s.destH && (s.destW != f.outW || s.destH != f.outH)) {
        swprintf(b, 96, L" \u2192 %u\u00D7%u", s.destW, s.destH); io += b;
        if (const std::wstring m = OsdAscii(s.scaler, 24); !m.empty()) io += L" " + m;
    }
    return OsdRow(L"Video", { { io, L"", L"" }, { OsdAscii(f.format, 8), L"", L"" }, { OsdAscii(s.decoding, 40), L"", L"" }, { OsdColourText(s), L"", L"" } });
}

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

// a nits value: whole numbers from 1, else up to 4 decimals (an OLED's 0.0005), trailing zeros cut
inline std::wstring OsdNits(float v)
{
    wchar_t b[32] = {}; swprintf(b, 32, v >= 1.0f ? L"%.0f" : L"%.4f", v);
    std::wstring t = b;
    if (t.find(L'.') != std::wstring::npos) { while (t.back() == L'0') t.pop_back(); if (t.back() == L'.') t.pop_back(); }
    return t;
}
// Display (each value only when read): its brightness first, so it sits under the HDR row's mastered / MaxCLL values ("peak 1000
// (your setting) . full-frame 250 . min 0.0005 nits": the unit once, on the last value), then refresh, bit depth, HDR, VRR (known only)
// OSD-F1: VRR from the driver setting that applies to THIS player (its profile, e.g. PushMPC's windowed-VRR values, else the
// global one; no driver says whether it engages for one window): "VRR on" (fullscreen and windowed), "VRR: fullscreen only"
// (the window covers the screen), "VRR: fullscreen only, not this window", "VRR off"; the user's override: "(your setting)"
// OSD-F2: reach is the VRR module's one check (vrr::NvProgramScope: scope values, override, NVIDIA's gate), and the headline
// word and the change row take the same value (OsdVrrOn), so no part of the view says "VRR" where the row does not
inline bool OsdVrrOn(bool vrr, int reach) { return reach < 0 ? vrr : reach >= 2; }
inline std::wstring OsdVrrText(const OsdSources& s)
{
    if (!s.vrrKnown) return {};
    if (s.vrrReach < 0) return OsdVrrOn(s.vrr, s.vrrReach) ? L"VRR on (your setting)" : L"VRR off (your setting)";
    return s.vrrReach == 0 ? L"VRR off" : OsdVrrOn(s.vrr, s.vrrReach) ? L"VRR on" : s.vrr ? L"VRR: fullscreen only" : L"VRR: fullscreen only, not this window";
}
inline std::vector<OsdSeg> OsdDisplayRow(const OsdSources& s)
{
    std::vector<OsdSeg> v;
    for (const auto& [pre, n, post] : { std::tuple{ L"peak ", s.peakNits, s.peakSetting ? L" (your setting)" : L"" }, std::tuple{ L"full-frame ", s.fullFrameNits, L"" },
                                        std::tuple{ L"min ", s.minNits, L"" } })
        if (n > 0) v.push_back({ pre + OsdNits(n) + post, L"", L"" });
    if (!v.empty()) { std::wstring& t = v.back().name; const size_t mark = t.find(L" ("); t.insert(mark == std::wstring::npos ? t.size() : mark, L" nits"); }
    wchar_t b[32] = {};
    std::wstring hz;
    if (s.refreshHz > 0) { swprintf(b, 32, std::fabs(s.refreshHz - std::round(s.refreshHz)) < 0.05 ? L"%.0f Hz" : L"%.2f Hz", s.refreshHz); hz = b; }
    for (const std::wstring& w : { hz, s.displayBits > 0 ? std::to_wstring(s.displayBits) + L"-bit" : std::wstring(),
                                   s.hdrKnown ? std::wstring(s.displayHdr ? L"HDR on" : L"HDR off") : std::wstring(),
                                   OsdWord({ { int(hdr::PinWord::Pinned), L"calibration pinned" }, { int(hdr::PinWord::OwnOnly), L"calibration pinned for PushMPC only" },
                                             { int(hdr::PinWord::Changed), L"calibration changed in Windows" } }, s.pin), OsdVrrText(s) })
        v.push_back({ w, L"", L"" });
    return OsdRow(L"Display", std::move(v));
}

// The Picture row's HDR words (P869 / P871, OSD-M7e, OSD-F1: who maps the brightness and to what; nothing when nothing maps):
// HDR in and out with MPC-VR's tone map on: "MPC-VR tone-maps to 1400 nits (Spline)", never "pass-through" (its shader runs on
// every frame). Its BT.2390 / ST 2094-10 / Spline curves (types 5-7) return the input unchanged when the content peak is at or
// below the target (MPC-VR ps_hdr10_tonemap.hlsl "displayMaxNits >= ..." and hdr_tone_mapping_spline.hlsl "P <= D"), so a
// video peak (MaxCLL, else the mastering peak) at or below its nits adds ", video fits"; its global curves (1-4) always reshape.
// No method word and no "video fits" for Dolby Vision when MPC-VR's Dolby Vision method is its own (L1 metadata PushMPC cannot see decides).
// Tone map off: "HDR pass-through", + "the display handles the rest (video up to 4000 nits, display 1000)" when the video's peak
// is above the display's peak (the display tone-maps or clips, HGIG). HDR in, SDR out: who converts (the connected route).
// SDR->HDR: "boost Medium" (the headline names the conversion: the same bool shows it there). Type names: MPC-VR's PropPage list
inline std::wstring OsdHdrText(const OsdFacts& f, const OsdSources& s = {})
{
    if (f.sdrToHdr) return f.hdrIn || f.boost.empty() ? std::wstring() : L"boost " + OsdAscii(f.boost, 8);
    if (!f.hdrIn) return {};
    if (!f.hdrOut) return f.toSdrByUs ? L"HDR→SDR by PushMPC" : L"HDR→SDR by the renderer";
    const int video = s.maxCll > 0 ? s.maxCll : s.masteringNits, disp = int(std::lround(s.peakNits)), type = s.vrToneMapType, nits = s.vrToneMapNits;
    if (type > 0 && nits > 0) {
        const bool dvOwn = s.dvProfile > 0 && s.vrDvOwn;   // OSD-F2: its Dolby Vision method follows L1 metadata: no method word, no "fits"
        const std::wstring how = dvOwn ? std::wstring() : OsdWord({ { 1, L"ACES" }, { 2, L"Reinhard" }, { 3, L"Hable" }, { 4, L"Mobius" }, { 5, L"BT.2390" }, { 7, L"Spline" } }, type);
        return L"MPC-VR tone-maps to " + std::to_wstring(nits) + L" nits" + (how.empty() ? L"" : L" (" + how + L")")
             + (!dvOwn && video > 0 && video <= nits && type >= 5 && type <= 7 ? L", video fits" : L"");
    }
    if (video > 0 && disp > 0 && video > disp)
        return L"HDR pass-through, the display handles the rest (video up to " + std::to_wstring(video) + L" nits, display " + std::to_wstring(disp) + L")";
    return L"HDR pass-through";
}

// Renderer stats row (OSD-T3): the renderer's own presents as measured inside its Present (PushMpcPresentProbe.h), the mean over
// the last status window (one value each: the row must fit the 1080p box; OSD-M7f): the interval, the GPU time of its frame (only
// frames the hide rules keep), and when the frame reached the screen after Present (only frames the statistics named, "n of N")
inline std::vector<OsdSeg> OsdRendererTiming(const ProbeStats& p)
{
    std::vector<OsdSeg> v; wchar_t b[96] = {};
    auto mm = [&](const wchar_t* pre, const ProbeMinMax& m, const wchar_t* post) { swprintf(b, 96, L"%s%.1f ms%s", pre, m.Mean(), post); v.push_back({ b, L"", L"" }); };
    if (p.interval.n) mm(L"presents every ", p.interval, L"");
    if (p.draw.n) mm(L"GPU ", p.draw, L"");
    if (p.offset.n) { wchar_t n[32]; swprintf(n, 32, L" (%d of %d)", p.offset.n, p.frames); mm(L"on screen after ", p.offset, n); }
    return v;
}

}   // namespace pm
