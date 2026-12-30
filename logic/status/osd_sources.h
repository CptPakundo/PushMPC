// osd_sources.h (OSD-M7b): the Detail view's facts that come from outside PushMPC (the display, the renderer, the decoder,
// the source's colour and HDR facts), as one struct, and the rows they make. Every field has an "unknown" value (0 / empty)
// that leaves its words out; a row with no known value is not drawn (OsdRow). Never a stand-in value. A route reads the facts
// into the struct (DirectShow: routes/dshow/src/osd_read.h); no OS or GPU type here.
#pragma once
#include "osd_text.h"
#include "../hdr/profile_pin.h"   // PinWord
#include "../hdr/tier.h"          // Reason
#include "../vrr/film_word.h"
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
    int dolby = 0;     // Dolby Vision to the screen (pm::hdr::DolbyOut)
    int gaming = -1;   // why the title goes to a screen with HDR10+ as it does (pm::hdr::Reason; -1 = no title, or no such screen)
    vrr::FilmWord film;   // the film's screen in variable refresh: PushMPC's own switch (live_show.h Screen)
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
inline std::wstring OsdSize(unsigned w, unsigned h) { return std::to_wstring(w) + L"\u00D7" + std::to_wstring(h); }
// Video: source -> PushMPC's output -> the renderer's destination (only when it differs: the renderer scales), the decoder
// format, the decoding, the source's colour. Sizes with the multiplication sign; the output rate and SDR / HDR are in the headline
inline std::vector<OsdSeg> OsdVideoRow(const OsdFacts& f, const OsdSources& s = {})
{
    std::wstring io; wchar_t b[96] = {};
    if (f.srcW && f.srcH) {
        io = OsdSize(f.srcW, f.srcH);
        if (f.srcFps > 0) { swprintf(b, std::size(b), L" %.3f fps", f.srcFps); io += b; }   // Capture measures it: not known at first
        const std::wstring cad = OsdAscii(f.cadence, 16);
        if (!cad.empty() && cad.back() != L'p') io += L" " + cad;
    }
    if (f.outW && f.outH) io += (io.empty() ? L"output " : L" \u2192 ") + OsdSize(f.outW, f.outH);
    if (io.empty()) return {};
    if (s.destW && s.destH && (s.destW != f.outW || s.destH != f.outH)) {
        io += L" \u2192 " + OsdSize(s.destW, s.destH);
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
inline std::wstring OsdGamingText(int why)
{
    using R = hdr::Reason; const wchar_t* needs = L"HDR10+ Gaming: needs NVIDIA, HDMI and the TV's Game Mode";
    return OsdWord({ { int(R::GamingEngaged), L"HDR10+ Gaming on" }, { int(R::GamingSettingOff), L"HDR10+ Gaming off (your setting)" }, { int(R::GamingNotGated), L"HDR10+ Gaming: not yet released" },
                     { int(R::NotNvidia), needs }, { int(R::DisplayPort), needs }, { int(R::NoGamingCaps), needs },
                     { int(R::GamingRefused), L"HDR10+ Gaming: in use by another program" }, { int(R::CapsDisagree), L"HDR10+ Gaming: the screen did not take it" } }, why);
}
inline std::wstring OsdDolbyText(int out)
{
    using D = hdr::DolbyOut;
    return OsdWord({ { int(D::ByWindows), L"sent as Dolby Vision (low latency, by Windows)" }, { int(D::Hdr10Instead), L"Windows sends HDR10 now, not Dolby Vision" },
                     { int(D::StandardOnly), L"sent as HDR10: Windows can't send the kind of Dolby Vision this screen takes" } }, out);
}
// PushMPC has switched the film's screen, or could not. On is said only while the screen does not say otherwise: the user may have switched it off since
inline bool OsdFilmOn(const OsdSources& s) { return s.film.row && !s.film.refused && !(s.vrrKnown && !s.vrr); }
inline std::wstring OsdFilmText(const OsdSources& s)
{
    return OsdFilmOn(s) ? s.film.row->name + std::wstring(L" on for this screen") : s.film.row && s.film.refused ? s.film.row->name + std::wstring(L" could not be switched on for this screen") : std::wstring();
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
                                             { int(hdr::PinWord::Changed), L"calibration changed in Windows" } }, s.pin), OsdDolbyText(s.dolby), OsdGamingText(s.gaming), OsdFilmText(s), OsdVrrText(s) })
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

// one status window of the renderer's presents (OSD-T3), as the route's probe reduces it (DirectShow: PushMpcPresentProbe.h)
struct ProbeMinMax { float mn = 0, sum = 0, mx = 0; int n = 0; void Add(float v) { mn = n ? std::min(mn, v) : v; mx = n ? std::max(mx, v) : v; sum += v; ++n; } float Mean() const { return n ? sum / n : 0; } };
struct ProbeStats {   // one status window
    ProbeMinMax interval, call, draw, offset;   // ms; offset: Present call -> the frame's measured scan-out
    int frames = 0, named = 0, undated = 0, draws = 0, early = 0, blocked = 0;   // named: frames the statistics named (the offset sample)
    double periodMs = 0, displayMs = 0;         // refresh period from the measured vblanks (0 = none: bitblt windowed, all-zero statistics); the display rate's
    void* window = nullptr;                     // the matched chain's window (the owner or a child of it; last adopted)
};
// Renderer stats row (OSD-T3): the renderer's own presents as measured inside its Present (PushMpcPresentProbe.h), the mean over
// the last status window (one value each: the row must fit the 1080p box; OSD-M7f): the interval, the GPU time of its frame (only
// frames the hide rules keep), and when the frame reached the screen after Present (only frames the statistics named, "n of N")
inline std::vector<OsdSeg> OsdRendererTiming(const ProbeStats& p)
{
    std::vector<OsdSeg> v; wchar_t b[96] = {};
    auto mm = [&](const wchar_t* pre, const ProbeMinMax& m, const wchar_t* post) { swprintf(b, 96, L"%ls%.1f ms%ls", pre, m.Mean(), post); v.push_back({ b, L"", L"" }); };
    if (p.interval.n) mm(L"presents every ", p.interval, L"");
    if (p.draw.n) mm(L"GPU ", p.draw, L"");
    if (p.offset.n) { wchar_t n[32]; swprintf(n, 32, L" (%d of %d)", p.offset.n, p.frames); mm(L"on screen after ", p.offset, n); }
    return v;
}

}   // namespace pm
