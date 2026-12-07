#pragma once
// PushMPC on-screen status text (P814): what runs now with full names and versions, the versions line, and the change
// line ("was -> now" plus a plain reason). Pure: no Windows calls, no clocks, no reads; the filter reads the versions
// once per session (or on a graph change) and passes them in; auto_test pins every string.
//
// Lines:  1  what runs now: "3x DLSS Frame Generation 310.2.1 \u00B7 RTX Video Super Resolution level 4 \u00B7 240 fps \u00B7 SDR\u2192HDR"
//            (off: "PushMPC \u00B7 off: <reason>", as before)
//         2  versions: "PushMPC 1.0.0 \u00B7 Veyra 2.2.4 \u00B7 NVIDIA driver 591.44"
//         3  only for the brief window after a switch: "3x \u2192 2x DLSS Frame Generation \u00B7 why: the GPU could not keep up"
// Glyphs: ASCII 32..126, U+00B7 and U+2192 only (the OSD atlas); every input string is reduced to ASCII.
// Width guard (FitOsdLine): a line wider than the allowed width (90 % of the output) or longer than kOsdLineChars loses
// versions from its end first, then whole segments from its end; the first segment is shortened at a word boundary
// ("...") only if it alone does not fit. A name is never cut mid-word.
#include "PushMpcAuto.h"
#include "PushMpcOsdGraph.h"   // P878: OsdGraphHistBins for the layout's graph block
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <utility>
#include <string>
#include <vector>

namespace pm {

constexpr int kOsdLineChars = 160;   // per line (the FillOsd cbuffer holds kOsdCbLines x kOsdLineChars glyphs; P836: 128 -> 160 for the facts line)
constexpr int kOsdLabelRuns = 8;     // G6: the cbuffer's label-run table (osdRuns[8]: the stacked graphs' stats line + axis labels, 7 used)
// the cbuffer's line table, sized from the row list (OSD-M7b): headline + OsdLinesV2's body rows (Video, PushMPC GPU, Auto now, Picture,
// HDR, Display, Versions) + OsdStatsRows (Delivery, Frames, Renderer) + the change row; the shader's cbuffer O takes its sizes from
// these constants (OsdHlslDefines), so a new row changes one number here
constexpr int kOsdBodyRows = 7, kOsdStatsRows = 3;
constexpr int kOsdCbLines = 1 + kOsdBodyRows + kOsdStatsRows + 1;
constexpr int kOsdMaxLines = 5;      // Basic: up to 3 (run, versions, change); Detailed: + "Auto now", facts; Detailed + stats passes its own maxLines
// OSD-M7b: the shader text's size defines, put before kHlsl by every compile (the filter, its shader cache key, osd_picture)
inline std::string OsdHlslDefines() { return "#define OSD_CB_LINES " + std::to_string(kOsdCbLines) + "\n#define OSD_LINE_CHARS " + std::to_string(kOsdLineChars) + "\n"; }
constexpr int kOsdVersionChars = 24;

// text from a file, a manifest or the driver: ASCII only, trimmed, capped at a word (or, for a version, at a separator: never a
// number cut in half; no separator in reach = empty, the name alone). version: "3, 10, 2, 1" -> "3.10.2.1" (version fields only)
inline std::wstring OsdAscii(const std::wstring& in, size_t cap = kOsdVersionChars, bool version = false)
{
    std::wstring v;
    for (size_t i = 0; i < in.size(); ++i) {
        const wchar_t ch = in[i];
        if (version && ch == L',' && i + 1 < in.size() && in[i + 1] == L' ' && !v.empty() && iswdigit(v.back()) && i + 2 < in.size() && iswdigit(in[i + 2])) { v += L'.'; ++i; continue; }
        if (version && ch == L',' && !v.empty() && iswdigit(v.back()) && i + 1 < in.size() && iswdigit(in[i + 1])) { v += L'.'; continue; }
        if (ch >= 32 && ch < 127) v += ch;
    }
    const size_t a = v.find_first_not_of(L' '), b = v.find_last_not_of(L' ');
    v = a == std::wstring::npos ? std::wstring() : v.substr(a, b - a + 1);
    if (v.size() > cap) {
        const size_t sp = v.substr(0, cap + 1).find_last_of(version ? L" .-" : L" ");
        v = sp != std::wstring::npos && sp > 0 ? v.substr(0, sp) : std::wstring();
        while (!v.empty() && (v.back() == L' ' || v.back() == L'.' || v.back() == L'-')) v.pop_back();
    }
    return v;
}
inline std::wstring OsdVer(const std::wstring& in) { return OsdAscii(in, kOsdVersionChars, true); }

// full names (the README's wording where it has one; the short label stays where no long form is confirmed)
inline const wchar_t* FgFullName(FgMethod m, const Gpu& g)
{
    switch (m) {
    case FgMethod::Vfg: return g.family != kFamUnknown && !g.nvidia() ? L"DirectML VFG (Experimental)" : L"NVIDIA Frame Generation (VFG)";
    case FgMethod::Dlssg: return L"DLSS Frame Generation";
    case FgMethod::PushFlow: return L"PushFlow";
    case FgMethod::Fsr: return L"AMD FSR Frame Generation";
    case FgMethod::AmdFrc: return L"AMD Fluid Motion";
    case FgMethod::Nvof: return L"NVIDIA Optical Flow FG";
    case FgMethod::XeFg: return L"Intel XeSS Frame Generation";
    case FgMethod::Vpl: return L"Intel VPL Frame Interpolation";
    case FgMethod::HelixFg: return L"HelixSR Frame Generation";
    default: return L"frame generation";
    }
}
inline std::wstring SrFullName(Upscaler u, int animeModel)
{
    switch (u) {
    case Upscaler::Rtx: return L"RTX Video Super Resolution";
    case Upscaler::Fsr: return L"AMD FSR";
    case Upscaler::Nis: return L"NVIDIA Image Scaling";
    case Upscaler::Xess: return L"Intel XeSS Super Resolution";
    case Upscaler::IntelVsr: return L"Intel Video Super Resolution";
    case Upscaler::Anime: return animeModel >= 0 && animeModel < kAnimeSrModels ? std::wstring(AnimeSrModel(animeModel).label) : std::wstring(L"anime upscaler");
    default: return L"upscaling";
    }
}

// what runs, as the status thread sees it (versions read once per session by the filter; empty = unknown)
struct OsdState {
    bool fg = false;                   // frame generation runs (multiplier >= 2 and a known method)
    FgMethod fgMethod = FgMethod::Auto;
    int multiplier = 1;
    int fgQuality = 0;                 // as QualityName (PushFlow tier, VFG quality, kDlssgLiteQ)
    std::wstring fgVersion;            // DLSS-G: the DLL's file version; VFG: model / backend; empty: the name alone
    bool sr = false;
    Upscaler srMethod = Upscaler::Auto;
    int srLevel = 0;                   // RTX VSR quality level (shown as "level N", never as a version)
    int animeModel = -1;
    std::wstring srVersion;
    bool hdr = false, vrr = false, battery = false;
    int fgLevel = 0;                   // P851: the delivery ladder's step-down level (0 none, 1 = 2x for now, 2 = no generated frames for now)
};
// runtime: the runtime manifest's version ("veyra-2.2.1-nvidia"); pushfpsLayer: the core manifest's pushfps-layer= (P846: the
// PushFPS layer the Veyra engine carries, "4.7.1"; empty when the manifest does not name it)
struct OsdVersions { std::wstring pushmpc, engine, engineCore, driver, driverVendor, runtime, pushfpsLayer; };
// "veyra-2.2.1-nvidia" -> "Veyra 2.2.1" (the runtime package the engine runs from); anything else: empty
inline std::wstring OsdRuntimeName(const std::wstring& v)
{
    const std::wstring a = OsdAscii(v, 40);
    if (a.size() < 7 || _wcsnicmp(a.c_str(), L"veyra-", 6) != 0) return {};
    const size_t e = a.find(L'-', 6);
    const std::wstring num = a.substr(6, e == std::wstring::npos ? std::wstring::npos : e - 6);
    return num.empty() || !iswdigit(num[0]) ? std::wstring() : L"Veyra " + num;
}

// one segment of a line: the name part is never cut mid-word; the version part is the first thing the width guard drops
// P864: colour by meaning (design 6b-9): an in-band marker U+E000 + index switches the colour of the glyphs after it (zero width,
// never drawn); each line starts in colour 0. Colour only marks events and always pairs with a word or a glyph; no green.
enum class OsdCol { Text = 0, Dim, Warn, Bad, Busy, Off, Line, Mark, Count };   // G2: Line = the 90 s graph line, Mark = its red seconds
constexpr wchar_t kOsdColMark = 0xE000;
inline bool OsdIsColMark(wchar_t ch) { return ch >= kOsdColMark && ch < kOsdColMark + wchar_t(OsdCol::Count); }
inline std::wstring OsdColMark(OsdCol c) { return std::wstring(1, wchar_t(kOsdColMark + wchar_t(c))); }
// P865: the tab mark (zero glyph, never drawn): the text after it starts at the label column (8.5 x the advance of 'M'), or one space
// after the label when the label is longer
constexpr wchar_t kOsdTab = 0xE010;
constexpr double kOsdLabelCol = 8.5;   // in advances of 'M'
inline bool OsdIsMark(wchar_t ch) { return OsdIsColMark(ch) || ch == kOsdTab; }
// the text without colour / tab marks (for any reader other than the box: logs, status pages); the tab reads as ": "
inline std::wstring OsdStripMarks(const std::wstring& t)
{
    std::wstring o;
    for (wchar_t ch : t) { if (ch == kOsdTab) o += L": "; else if (!OsdIsColMark(ch)) o += ch; }
    return o;
}
// the palette (SDR sRGB, 0..1): text (today's 0.93 white), label/dim #9AA0A6, warn amber #F2AE2E, bad reddish purple #CC79A7
// (with "!"), busy sky blue #62BDF0, off #7A7F86 (Okabe-Ito based; blue vs orange is the safe colourblind pair)
constexpr float kOsdPalette[int(OsdCol::Count)][3] = { { 0.93f, 0.93f, 0.93f }, { 0x9A / 255.f, 0xA0 / 255.f, 0xA6 / 255.f }, { 0xF2 / 255.f, 0xAE / 255.f, 0x2E / 255.f },
                                                         { 0xCC / 255.f, 0x79 / 255.f, 0xA7 / 255.f }, { 0x62 / 255.f, 0xBD / 255.f, 0xF0 / 255.f }, { 0x7A / 255.f, 0x7F / 255.f, 0x86 / 255.f },
// G2: graph inks (Bad stays reserved for dropped frames): line green #56D364, red-second mark #E5534B; every channel < 0.93, so the
// PQ ink (pal / 0.93)^2.2 at 203 cd/m2 does not clip
                                                         { 0x56 / 255.f, 0xD3 / 255.f, 0x64 / 255.f }, { 0xE5 / 255.f, 0x53 / 255.f, 0x4B / 255.f } };
// P864: the new glyphs (atlas entries 97..101): multiplication sign, filled dot (status), up / down triangle (stepped up / down),
// quarter-filled circle (busy). "!" (the error mark) is ASCII.
constexpr wchar_t kOsdTimes = 0x00D7, kOsdDot = 0x25CF, kOsdUp = 0x25B2, kOsdDown = 0x25BC, kOsdBusy = 0x25D4;
struct OsdSeg { std::wstring name, version, tail; bool keep = false; OsdCol colour = OsdCol::Text; std::wstring sep; };   // shown as name [version] [tail]; keep: never dropped (the change line's why); colour: the whole segment's (P864); sep: the separator BEFORE it (P865; empty = " . ")
inline std::wstring OsdSegText(const OsdSeg& s, bool withVersion)
{
    std::wstring t = s.name;
    if (withVersion && !s.version.empty()) t += L" " + s.version;
    if (!s.tail.empty()) t += L" " + s.tail;
    if (s.colour != OsdCol::Text && !t.empty()) t = OsdColMark(s.colour) + t + OsdColMark(OsdCol::Text);   // scoped: the next segment starts in text colour
    return t;
}
inline std::wstring FgText(const OsdState& st, const Gpu& g, bool withMult)
{
    std::wstring t = withMult ? std::to_wstring(st.multiplier) + L"x " + FgFullName(st.fgMethod, g) : std::wstring(FgFullName(st.fgMethod, g));
    return t;
}
inline const wchar_t* FgQualityText(const OsdState& st) { return QualityName(st.fgMethod, st.fgQuality); }
inline std::wstring SrTail(const OsdState& st) { return st.srMethod == Upscaler::Rtx ? L"level " + std::to_wstring(st.srLevel) : std::wstring(); }

// line 1, active: segments (FG, upscaler, rate, SDR->HDR, VRR, battery)
inline std::vector<OsdSeg> OsdRunSegments(const OsdState& st, const Gpu& g, double fps)
{
    std::vector<OsdSeg> v;
    if (st.fg) v.push_back({ FgText(st, g, true), OsdVer(st.fgVersion), FgQualityText(st) });
    if (st.sr) v.push_back({ SrFullName(st.srMethod, st.animeModel), OsdVer(st.srVersion), SrTail(st) });
    wchar_t b[32]; swprintf(b, 32, L"%.0f fps", fps); v.push_back({ b, L"", L"" });
    if (st.hdr) v.push_back({ L"SDR\u2192HDR", L"", L"" });
    if (st.vrr) v.push_back({ L"VRR", L"", L"" });
    if (st.battery) v.push_back({ L"battery", L"", L"" });
    return v;
}
// line 1, off: "PushMPC \u00B7 off" / "PushMPC \u00B7 off: <reason>" (the reason is shortened by the width guard, at a word)
inline std::vector<OsdSeg> OsdOffSegments(bool enabled, const std::wstring& why)
{
    if (!enabled) return { { L"PushMPC \u00B7 off", L"", L"" } };
    return { { L"PushMPC \u00B7 off: " + OsdAscii(why, 200), L"", L"" } };
}
// line 2: PushMPC, the engine (its " with PushMPC changes" suffix dropped), the engine core's own string, the driver
inline std::vector<OsdSeg> OsdVersionSegments(const OsdVersions& ver)
{
    std::vector<OsdSeg> v;
    v.push_back({ L"PushMPC", OsdVer(ver.pushmpc), L"" });
    // P814b: the runtime package (Veyra) before the engine core's own name, when the runtime manifest names one
    const std::wstring rtn = OsdRuntimeName(ver.runtime);
    std::wstring e = OsdAscii(ver.engine, 64);
    if (const size_t w = e.find(L" with "); w != std::wstring::npos) e.resize(w);
    const bool engVeyra = e.rfind(L"Veyra ", 0) == 0 && e.size() > 6 && iswdigit(e[6]);
    if (!rtn.empty() && engVeyra && e != rtn) {
        // P846: runtime and engine both Veyra, different versions: one labelled segment, never two bare "Veyra" entries
        v.push_back({ L"Veyra", L"runtime " + rtn.substr(6) + L" \u00B7 engine " + e.substr(6), L"" });
        e.clear();
    } else if (!rtn.empty() && e.rfind(rtn, 0) != 0) v.push_back({ L"Veyra", rtn.substr(6), L"" });
    if (!e.empty()) {
        // "Veyra 2.2.4" / "PushFPS 4.5.9": the name keeps, the number is the version (dropped first by the width guard)
        const size_t sp = e.find_last_of(L' ');
        const bool num = sp != std::wstring::npos && sp + 1 < e.size() && iswdigit(e[sp + 1]);
        v.push_back(num ? OsdSeg{ e.substr(0, sp), e.substr(sp + 1), L"" } : OsdSeg{ e, L"", L"" });
    }
    // P846: the PushFPS layer inside the Veyra engine, when the core manifest names it (not when the engine itself is PushFPS)
    if (const std::wstring pl = OsdVer(ver.pushfpsLayer); !pl.empty() && OsdAscii(ver.engine, 64).rfind(L"PushFPS", 0) != 0) v.push_back({ L"PushFPS", pl, L"" });
    if (const std::wstring c = OsdVer(ver.engineCore); !c.empty()) v.push_back({ L"core", c, L"" });
    if (const std::wstring dv = OsdVer(ver.driver); !dv.empty()) {
        const std::wstring vendor = OsdAscii(ver.driverVendor, 16);
        v.push_back({ (vendor.empty() ? std::wstring(L"GPU") : vendor) + L" driver", dv, L"" });
    }
    return v;
}

// the width guard: advance(ch) in the caller's units (FillOsd: atlas advance x scale), maxAdvance the allowed width
inline std::wstring FitOsdLine(const std::vector<OsdSeg>& segs, const std::function<double(wchar_t)>& advance, double maxAdvance, int maxChars = kOsdLineChars)
{
    if (segs.empty()) return {};
    const std::wstring sep = L" \u00B7 ";
    std::vector<size_t> idx; for (size_t i = 0; i < segs.size(); ++i) idx.push_back(i);
    auto join = [&](size_t versionsUpTo) {   // the segments in idx; versions kept on segments [0, versionsUpTo)
        std::wstring t;
        for (size_t k = 0; k < idx.size(); ++k) t += (k ? (segs[idx[k]].sep.empty() ? sep : segs[idx[k]].sep) : std::wstring()) + OsdSegText(segs[idx[k]], idx[k] < versionsUpTo);
        return t;
    };
    const double tabX = kOsdLabelCol * advance(L'M');
    auto fits = [&](const std::wstring& t) {   // P864: colour marks take no width and no glyph; P865: the tab jumps to the label column
        int n = 0; double w = 0;
        for (wchar_t ch : t) {
            if (ch == kOsdTab) w = std::max(w + advance(L' '), tabX);
            else if (!OsdIsColMark(ch)) { ++n; w += advance(ch); }
        }
        return n <= maxChars && w <= maxAdvance;
    };
    for (size_t keep = segs.size() + 1; keep-- > 0;) {   // 1: versions dropped from the end first (all segments kept)
        if (keep < segs.size() && segs[keep].version.empty()) continue;
        const std::wstring t = join(keep);
        if (fits(t)) return t;
    }
    for (;;) {                                            // 2: no versions; whole segments dropped from the end (not the first, not a kept one)
        size_t k = idx.size();
        while (k-- > 1 && segs[idx[k]].keep) {}
        if (k == 0 || k >= idx.size()) break;
        idx.erase(idx.begin() + k);
        const std::wstring t = join(0);
        if (fits(t)) return t;
    }
    // the first segment alone is too wide: shorten it at a word boundary
    std::wstring t = OsdSegText(segs[0], false);
    while (!t.empty()) {
        const size_t sp = t.find_last_of(L' ');
        if (sp == std::wstring::npos || sp == 0) return std::wstring();
        t.resize(sp);
        while (!t.empty() && (t.back() == L' ' || t.back() == L':' || t.back() == 0x00B7 || OsdIsMark(t.back()))) t.pop_back();
        if (fits(t + L"...")) return t + L"...";
    }
    return {};
}

// why a switch happened, in plain words (one per path in the filter's Auto loop; AutoWhyOf names it, the osd contract module pins each)
// (P814b: Display split into Battery / Mains / Vrr; DeliveryCheck and PlaybackRate are their own paths; Content fires when the
// picture's measurement settles)
enum class OsdWhy { None = 0, Setting, Display, SourceRate, GpuOver, GpuRoom, GpuCost, Content, HeldArmed, HeldDisarmed, HeldGrew, Open,
                    DeliveryCheck, PlaybackRate, Battery, Mains, Vrr, DeliveryOk };
inline const wchar_t* OsdWhyText(OsdWhy w)
{
    switch (w) {
    case OsdWhy::Setting: return L"you changed a setting";
    case OsdWhy::Display: return L"the display changed";
    case OsdWhy::SourceRate: return L"the video's frame rate changed";
    case OsdWhy::GpuOver: return L"the GPU could not keep up";
    case OsdWhy::GpuRoom: return L"the GPU has room for more";
    case OsdWhy::GpuCost: return L"the GPU's measured load changed";
    case OsdWhy::Content: return L"the picture was measured";
    case OsdWhy::DeliveryCheck: return L"frames were not delivered in time";
    case OsdWhy::PlaybackRate: return L"the playback speed changed";
    case OsdWhy::Battery: return L"switched to battery";
    case OsdWhy::Mains: return L"back on mains power";
    case OsdWhy::Vrr: return L"variable refresh (VRR) changed";
    case OsdWhy::DeliveryOk: return L"frames are delivered in time again";
    case OsdWhy::HeldArmed: return L"repeated frames found in the video";
    case OsdWhy::HeldDisarmed: return L"no more repeated frames in the video";
    case OsdWhy::HeldGrew: return L"handling repeated frames costs more now";
    case OsdWhy::Open: return L"a new video started";
    default: return L"";
    }
}

// OSD-M2: the ONE record of why Auto applies a switch. The filter's Auto loop fills AutoWhyIn from its path flags (taken when the
// decision is made, before the inputs are marked as seen) and both its log line and the on-screen change line come from this
// record; no second chain of checks. Dyn names the log texts the loop formats itself (route ms, NR menu word, ladder step name).
struct AutoWhyIn {
    bool inputs = false, inputsBase = false, askLowered = false;      // any input / an input other than the ladder's cost ask
    bool settings = false, capChanged = false, capDown = false;       // settings changed; the delivery check's cap moved (set or lowered)
    bool display = false, battery = false, onBattery = false, vrr = false;
    bool rate = false, rateRecalled = false;                          // playback speed changed (its earlier graph recalled)
    bool routeDue = false, routeCounted = false, growStep = false, nrCut = false, heldEnd = false;
    bool contentChange = false, lateral = false, up = false, down = false;
    int contentClass = 0;                                             // 1 hand-drawn, 2 3D CG, 3 live action, 4 game footage
};
enum class AutoWhyDyn { None, Route, Nr, Ladder };
struct AutoWhy { OsdWhy osd = OsdWhy::None; const wchar_t* what = L""; const char* log = ""; AutoWhyDyn dyn = AutoWhyDyn::None; };
inline AutoWhy AutoWhyOf(const AutoWhyIn& in)
{
    static const wchar_t* const kWhat[] = { L"", L"hand-drawn animation", L"3D CG animation", L"live action", L"game footage" };
    const wchar_t* what = in.contentClass >= 1 && in.contentClass <= 4 ? kWhat[in.contentClass] : L"";
    if (!in.inputs && in.routeDue) return { in.routeCounted ? OsdWhy::HeldArmed : OsdWhy::HeldDisarmed, L"", "", AutoWhyDyn::Route };
    if (in.growStep) return { OsdWhy::HeldGrew, L"", "", AutoWhyDyn::Route };
    if (in.nrCut && !in.inputs) return { OsdWhy::Content, kWhat[1], "", AutoWhyDyn::Nr };          // W3c-2: NR off at the cut (hand-drawn)
    if (in.heldEnd) return { OsdWhy::GpuRoom, L"", "", AutoWhyDyn::Ladder };                        // P809: a held lowered ask lands
    if (!in.inputs) {
        if (in.contentChange) return { OsdWhy::Content, what, "content measured in the picture (settled)" };
        if (in.lateral) return { in.down ? OsdWhy::GpuOver : OsdWhy::GpuCost, L"", "measured GPU cost: over budget, lateral trade [P583]" };
        if (in.up) return { OsdWhy::GpuRoom, L"", "measured GPU cost: room for more" };
        return in.down ? AutoWhy{ OsdWhy::GpuOver, L"", "measured GPU cost: over budget" } : AutoWhy{ OsdWhy::GpuCost, L"", "measured GPU cost" };
    }
    if (!in.inputsBase) return { in.askLowered ? OsdWhy::GpuRoom : OsdWhy::GpuOver, L"", "", AutoWhyDyn::Ladder };   // P690 / P756
    if (in.settings) return in.capChanged ? AutoWhy{ in.capDown ? OsdWhy::DeliveryCheck : OsdWhy::DeliveryOk, L"", "delivery check" }
                                          : AutoWhy{ OsdWhy::Setting, L"", "settings" };
    if (in.display) return { in.battery ? (in.onBattery ? OsdWhy::Battery : OsdWhy::Mains) : in.vrr ? OsdWhy::Vrr : OsdWhy::Display, L"", "display" };
    if (in.rate) return { OsdWhy::PlaybackRate, L"", in.rateRecalled ? "playback rate (the graph this rate ran before)" : "playback rate" };
    return { OsdWhy::SourceRate, L"", "measured frame rate" };
}

// the change line: only the parts that changed, "was \u2192 now" with full names (no versions), then "why: <reason>";
// empty when nothing shown on line 1 changed
inline std::vector<OsdSeg> OsdChangeSegments(const OsdState& was, const OsdState& now, const Gpu& g, OsdWhy why, const std::wstring& whyNote = {})
{
    const std::wstring ar = L" \u2192 ";
    std::vector<OsdSeg> v;
    auto fgFull = [&](const OsdState& s) {
        if (!s.fg) return std::wstring(L"frame generation off");
        std::wstring t = FgText(s, g, true); if (*FgQualityText(s)) t += std::wstring(L" ") + FgQualityText(s); return t; };
    // quality compared by its shown name (a number the method does not show is no change); an empty name on either side: full form
    const std::wstring qWas = was.fg ? FgQualityText(was) : L"", qNow = now.fg ? FgQualityText(now) : L"";
    if (was.fg != now.fg || (now.fg && (was.fgMethod != now.fgMethod || was.multiplier != now.multiplier || qWas != qNow))) {
        if (was.fg && now.fg && was.fgMethod == now.fgMethod && qWas == qNow)
            v.push_back({ std::to_wstring(was.multiplier) + L"x" + ar + std::to_wstring(now.multiplier) + L"x " + FgFullName(now.fgMethod, g) + (qNow.empty() ? std::wstring() : L" " + qNow), L"", L"" });
        else if (was.fg && now.fg && was.fgMethod == now.fgMethod && was.multiplier == now.multiplier && !qWas.empty() && !qNow.empty())
            v.push_back({ FgText(now, g, true) + L" " + FgQualityText(was) + ar + FgQualityText(now), L"", L"" });
        else v.push_back({ fgFull(was) + ar + fgFull(now), L"", L"" });
    }
    // P851: the step-down level (line 1 keeps the set multiplier; this says what is delivered for now)
    if (was.fg && now.fg && was.fgLevel != now.fgLevel) {
        const int lv = std::clamp(now.fgLevel, 0, 2);
        const std::wstring what = lv == 1 ? std::wstring(L"2x for now") : lv == 2 ? std::wstring(L"no generated frames for now")
                                : L"back to " + std::to_wstring(now.multiplier) + L"x";
        v.push_back({ L"step-down level " + std::to_wstring(std::clamp(was.fgLevel, 0, 2)) + ar + std::to_wstring(lv) + L": " + what, L"", L"" });
    }
    auto srFull = [&](const OsdState& s) {
        if (!s.sr) return std::wstring(L"upscaling off");
        const std::wstring tail = SrTail(s); return SrFullName(s.srMethod, s.animeModel) + (tail.empty() ? std::wstring() : L" " + tail); };
    const bool srDiff = was.sr != now.sr || (now.sr && (was.srMethod != now.srMethod || (now.srMethod == Upscaler::Rtx && was.srLevel != now.srLevel)
                                                         || (now.srMethod == Upscaler::Anime && was.animeModel != now.animeModel)));
    if (srDiff) {
        if (was.sr && now.sr && was.srMethod == Upscaler::Rtx && now.srMethod == Upscaler::Rtx)
            v.push_back({ SrFullName(now.srMethod, -1) + L" level " + std::to_wstring(was.srLevel) + ar + std::to_wstring(now.srLevel), L"", L"" });
        else v.push_back({ srFull(was) + ar + srFull(now), L"", L"" });
    }
    if (was.hdr != now.hdr) v.push_back({ std::wstring(L"SDR\u2192HDR ") + (was.hdr ? L"on" : L"off") + ar + (now.hdr ? L"on" : L"off"), L"", L"" });
    if (was.vrr != now.vrr) v.push_back({ std::wstring(L"VRR ") + (was.vrr ? L"on" : L"off") + ar + (now.vrr ? L"on" : L"off"), L"", L"" });
    if (was.battery != now.battery) v.push_back({ std::wstring(L"battery saving ") + (was.battery ? L"on" : L"off") + ar + (now.battery ? L"on" : L"off"), L"", L"" });
    if (v.empty()) return v;
    // whyNote: what the measurement found ("anime"), after the reason: "why: the picture was measured: anime"
    const std::wstring note = OsdAscii(whyNote, 32);
    if (*OsdWhyText(why)) v.push_back({ std::wstring(L"why: ") + OsdWhyText(why) + (note.empty() ? std::wstring() : L": " + note), L"", L"", true });   // kept by the width guard
    return v;
}

// the Detailed preset's "Auto now:" line (next round): the phrases the state machines publish, most important first, at most two
inline std::vector<OsdSeg> OsdAutoNowSegments(const std::vector<std::wstring>& phrases)
{
    std::vector<OsdSeg> v;
    for (const auto& p : phrases) {
        const std::wstring t = OsdAscii(p, 80);
        if (t.empty()) continue;
        v.push_back({ v.empty() ? L"Auto now: " + t : t, L"", L"" });
        if (v.size() == 2) break;
    }
    return v;
}
// all lines in order (empty lines skipped), each through the width guard, at most kOsdMaxLines
inline std::vector<std::wstring> FitOsdLines(const std::vector<std::vector<OsdSeg>>& lines, const std::function<double(wchar_t)>& advance, double maxAdvance, int maxLines = kOsdMaxLines)
{
    std::vector<std::wstring> out;
    for (const auto& l : lines) {
        if (int(out.size()) >= maxLines) break;
        std::wstring t = FitOsdLine(l, advance, maxAdvance);
        if (!t.empty()) out.push_back(std::move(t));
    }
    return out;
}

// the user's two settings (12-06 16:23): Show (Off / Brief / Always, pm::OsdMode: WHEN the box is visible, the filter's business) and
// Detail (WHAT it holds, pm::OsdDetail in PushMpcSettings.h; registry OsdDetail). The change line is in every Detail level.
struct OsdLinesIn {
    std::vector<OsdSeg> run, versions, change;   // Basic (+ change while its window lasts; empty otherwise)
    std::vector<OsdSeg> autoNow, facts;          // Detailed
    std::vector<std::vector<OsdSeg>> stats;      // Detailed + stats
};
inline std::vector<std::vector<OsdSeg>> OsdLinesFor(OsdDetail d, const OsdLinesIn& in)
{
    std::vector<std::vector<OsdSeg>> l = { in.run, in.versions, in.change };
    if (d >= OsdDetail::Detailed) {
        // P851: each fact once: a facts segment "Auto now" already says (the picture class while its check runs) or line 1 already
        // shows as the same segment (SDR->HDR) is left out
        std::vector<OsdSeg> facts;
        for (const auto& f : in.facts) {
            bool said = false;
            for (const auto& a : in.autoNow) said = said || (!f.name.empty() && a.name.find(f.name) != std::wstring::npos);
            for (const auto& r : in.run) said = said || (!f.name.empty() && r.name == f.name);
            if (!said) facts.push_back(f);
        }
        l.push_back(in.autoNow); l.push_back(facts);
    }
    if (d >= OsdDetail::Stats) for (const auto& s : in.stats) l.push_back(s);
    return l;
}

// ---- P836: the Detailed level. "Auto now:" = what Auto is doing / checking / measuring at this moment, one value per state the
// filter really has (each set where that state lives in the filter; auto_test pins every phrase). Numbers: a, b as noted.
enum class OsdNow { None = 0, Steady, FgLevel2, FgLevel1, DeliveryCap, UpgradeCheck, InterlaceCheck, PictureCheck, PictureMeasure,
                    GpuMeasure, SpeedTest, UpgradeBlocked };
struct OsdNowItem { OsdNow kind = OsdNow::None; double a = 0, b = 0; std::wstring note; };
inline std::wstring OsdNowText(const OsdNowItem& n)
{
    wchar_t b[96] = {};
    switch (n.kind) {
    case OsdNow::Steady: return L"steady, nothing to check";
    case OsdNow::FgLevel2: return L"GPU busy: no generated frames for now";                       // the delivery ladder at level 2
    case OsdNow::FgLevel1: return L"GPU busy: 2x for now";                                         // level 1
    case OsdNow::DeliveryCap: swprintf(b, 96, L"at most %.0fx: frames came late", n.a); return b;   // a = the cap
    case OsdNow::UpgradeCheck: return L"checking that the step up holds";                          // P846: no number (the window follows any step up)
    case OsdNow::InterlaceCheck: return L"checking for interlacing";
    case OsdNow::PictureCheck:                                                                     // a = held s, b = needed s, note = class
        swprintf(b, 96, L"checking the picture: %ls (%.0f of %.0f s)", OsdAscii(n.note, 40).c_str(), std::max(0.0, n.a), std::max(0.0, n.b)); return b;
    case OsdNow::PictureMeasure: return L"measuring the picture";
    case OsdNow::GpuMeasure: return L"measuring the GPU time";
    case OsdNow::SpeedTest: return L"testing PushFlow's speed";
    case OsdNow::UpgradeBlocked: swprintf(b, 96, L"waiting to retry the step up (%.0f min)", std::max(1.0, n.a)); return b;   // a = minutes left
    default: return L"";
    }
}
// the filter lists what is true now, most important first; the line shows the first two, "steady" when none
inline std::vector<std::wstring> OsdNowPhrases(const std::vector<OsdNowItem>& items)
{
    std::vector<std::wstring> v;
    for (const auto& i : items) { std::wstring t = OsdNowText(i); if (!t.empty()) v.push_back(std::move(t)); if (v.size() == 2) break; }
    if (v.empty()) v.push_back(OsdNowText({ OsdNow::Steady }));
    return v;
}
// the facts line: source -> output, GPU time per source frame against the source frame's interval, drops over the last 10 s,
// HDR in / out, the picture's verdict. Values PushMPC measured already; 0 / empty = not known, left out.
struct OsdFacts {
    unsigned srcW = 0, srcH = 0; double srcFps = 0; std::wstring cadence;   // cadence: "24p", "3:2 telecine", "interlaced"
    unsigned outW = 0, outH = 0; double outFps = 0;
    double gpuMs = 0, intervalMs = 0;
    long long dropGen = -1, dropReal = -1;
    bool hdrIn = false, hdrOut = false; int peakNits = 0;
    bool sdrToHdr = false;                                                  // P871: the SDR->HDR conversion RUNS (OsdSdrToHdrOn), the headline's word
    std::wstring picture;                                                  // the content verdict ("drawn animation")
    std::wstring format;                                                    // P869: decoder output format ("NV12", "P010"; Detailed Video row)
};
inline std::wstring OsdCadence(double fps, bool interlaced, bool telecine)
{
    if (interlaced) return L"interlaced";
    if (telecine) return L"3:2 telecine";
    wchar_t b[16] = {}; if (fps > 0) swprintf(b, 16, L"%.0fp", fps);
    return b;
}
// P846: kept <= 128 chars on the usual case so the drops show: "source -> output", GPU, drops over the last 10 s, HDR, picture.
// The width guard drops whole segments from the end, so the drops come before HDR and the picture verdict.
inline std::vector<OsdSeg> OsdFactsSegments(const OsdFacts& f)
{
    std::vector<OsdSeg> v; wchar_t b[96] = {};
    std::wstring io;
    if (f.srcW && f.srcH) {
        swprintf(b, 96, L"%ux%u %.3f fps", f.srcW, f.srcH, f.srcFps); io = b;
        const std::wstring cad = OsdAscii(f.cadence, 16);   // a plain progressive rate ("24p") repeats the fps: left out here (the stats line has it)
        if (!cad.empty() && cad.back() != L'p') io += L" " + cad;
    }
    if (f.outW && f.outH) { swprintf(b, 96, L"%ux%u %.0f fps", f.outW, f.outH, f.outFps); io += (io.empty() ? std::wstring(L"output ") : std::wstring(L" \u2192 ")) + b; }
    if (!io.empty()) v.push_back({ io, L"", L"" });
    if (f.gpuMs > 0 && f.intervalMs > 0) { swprintf(b, 96, L"GPU %.1f of %.1f ms", f.gpuMs, f.intervalMs); v.push_back({ b, L"", L"" }); }
    else v.push_back({ L"GPU time not measured yet", L"", L"" });
    if (f.dropGen >= 0 && f.dropReal >= 0) { swprintf(b, 96, L"dropped in 10 s: %lld generated, %lld real", f.dropGen, f.dropReal); v.push_back({ b, L"", L"" }); }
    std::wstring hdr = f.hdrIn == f.hdrOut ? std::wstring(f.hdrOut ? L"HDR" : L"SDR") : std::wstring(f.hdrIn ? L"HDR\u2192SDR" : L"SDR\u2192HDR");
    if (f.hdrOut && f.peakNits > 0) hdr += L" " + std::to_wstring(f.peakNits) + L" nits";
    v.push_back({ hdr, L"", L"" });
    if (!f.picture.empty()) v.push_back({ OsdAscii(f.picture, 40), L"", L"" });
    return v;
}
// P846: a count over the last 10 s from a cumulative counter: one sample per second, the oldest within 10 s is the base;
// Reset() at a new file (until 10 s have passed the count runs from the reset)
struct OsdRecent {
    struct S { double t; long long c; };
    S s[16] = {}; int n = 0;
    void Reset() { n = 0; }
    void Add(double t, long long c)
    {
        if (n > 0 && t < s[n - 1].t + 1.0) return;
        if (n == 16) { for (int i = 1; i < n; ++i) s[i - 1] = s[i]; --n; }
        s[n++] = { t, c };
        while (n > 1 && s[0].t < t - 10.0 - 1e-9) { for (int i = 1; i < n; ++i) s[i - 1] = s[i]; --n; }
    }
    long long Recent(long long now) const { return n ? std::max(0LL, now - s[0].c) : 0; }
};
// Detailed + stats: what PushMPC itself sees, never the renderer's present timing (that stays in the renderer's own readout)
struct OsdStats {
    double inFps = 0; std::wstring cadence, format;                // decoder output format ("NV12", "P010")
    double outFps = 0;
    std::vector<double> intervalsMs;                               // PushMPC's output frame intervals over the last 2 s (oldest first)
    double targetMs = 0;                                           // the output's ideal interval (1000 / output rate)
    long long late = -1, dropGen = -1, dropReal = -1, skippedIn = -1;   // since the file opened: generated frames late, dropped (out); source frames skipped (in)
    int queue = -1;                                                // frames waiting in PushMPC's output queue
    double gpuMs = 0, intervalMs = 0;                              // GPU time of PushMPC's passes per source frame vs the source interval
    long long rdrDrawn = -1, rdrDropped = -1;                      // the renderer's own counters as it reports them to PushMPC (IQualProp)
};
// a small frame-time graph: one ASCII mark per slice of the 2 s window, its worst interval against the target:
// '_' on time (<= 1.25x), '-' up to 1.75x, '=' up to 2.5x, '#' longer (a frame shown at least twice as long)
inline std::wstring OsdFrameGraph(const std::vector<double>& ms, double targetMs, int cols = 40)
{
    if (ms.empty() || targetMs <= 0 || cols <= 0) return {};
    std::wstring g;
    const int n = int(ms.size()), c = std::min(cols, n);
    for (int i = 0; i < c; ++i) {
        double worst = 0;
        for (int k = i * n / c; k < (i + 1) * n / c; ++k) worst = std::max(worst, ms[size_t(k)]);
        const double r = worst / targetMs;
        g += r <= 1.25 ? L'_' : r <= 1.75 ? L'-' : r <= 2.5 ? L'=' : L'#';
    }
    return g;
}
// four lines; with a change line showing, the box's eight lines leave room for three (the last, the renderer note, goes)
inline std::vector<std::vector<OsdSeg>> OsdStatsLines(const OsdStats& s)
{
    std::vector<std::vector<OsdSeg>> l; wchar_t b[128] = {};
    {   // input and output rates
        std::vector<OsdSeg> v;
        swprintf(b, 128, L"in %.3f fps", s.inFps);
        v.push_back({ std::wstring(b) + (s.cadence.empty() ? L"" : L" " + OsdAscii(s.cadence, 16)) + (s.format.empty() ? L"" : L" " + OsdAscii(s.format, 20)), L"", L"" });
        swprintf(b, 128, L"out %.1f fps", s.outFps); v.push_back({ b, L"", L"" });
        if (s.queue >= 0) v.push_back({ L"queue " + std::to_wstring(s.queue), L"", L"" });
        // P851: GPU time is in the facts line (always shown with the stats), not repeated here
        l.push_back(v);
    }
    {   // frame times over the last 2 s
        std::vector<OsdSeg> v;
        if (s.intervalsMs.size() >= 2) {
            double mn = s.intervalsMs[0], mx = mn, sum = 0;
            for (double x : s.intervalsMs) { mn = std::min(mn, x); mx = std::max(mx, x); sum += x; }
            swprintf(b, 128, L"frame time 2 s: min %.2f avg %.2f max %.2f ms", mn, sum / double(s.intervalsMs.size()), mx);
            v.push_back({ b, L"", L"" });
            const std::wstring g = OsdFrameGraph(s.intervalsMs, s.targetMs);
            if (!g.empty()) v.push_back({ g, L"", L"" });
        } else v.push_back({ L"frame time: not measured yet", L"", L"" });
        l.push_back(v);
    }
    {   // late and dropped, in and out of PushMPC; the renderer's counters labelled as the renderer's
        std::vector<OsdSeg> v;
        if (s.skippedIn >= 0) v.push_back({ L"in: " + std::to_wstring(s.skippedIn) + L" skipped", L"", L"" });
        if (s.late >= 0 && s.dropGen >= 0 && s.dropReal >= 0) {
            swprintf(b, 128, L"out: %lld late, %lld + %lld dropped", s.late, s.dropGen, s.dropReal); v.push_back({ b, L"", L"" });
        }
        if (s.rdrDrawn >= 0 && s.rdrDropped >= 0) { swprintf(b, 128, L"renderer says: %lld drawn, %lld dropped", s.rdrDrawn, s.rdrDropped); v.push_back({ b, L"", L"" }); }
        l.push_back(v);
    }
    l.push_back({ { L"display timing: see the renderer's own readout (not visible to PushMPC)", L"", L"" } });
    return l;
}

// ---- P865: the redesign's composer (design 6b wins over 2-6). New functions; the old ones above stay as they are (the filter still uses
// them until it is wired). Colour marks events only: amber = the frame rate went down (headline rate + dot, step-down line), purple "!" =
// error, blue = busy; labels dim; no green. OSD-M4: a number over its (existing) limit stays in text colour with a "!" mark before it.
inline std::wstring OsdOver(bool over, const std::wstring& t) { return over ? L"! " + t : t; }
inline const std::wstring& OsdHeadSep() { static const std::wstring s = L"   "; return s; }                          // three spaces between headline items
inline const std::wstring& OsdRowSep() { static const std::wstring s = OsdColMark(OsdCol::Dim) + L" \u00B7 " + OsdColMark(OsdCol::Text); return s; }   // a dim dot inside rows
struct OsdHeadIn {
    OsdState st;
    double srcFps = 0, outFps = 0;   // the source rate and the target output rate
    double measuredFps = 0;          // PushMPC's measured output rate (shown, amber, once late / dropped > 0 in the last 10 s)
    bool late10s = false;            // late or dropped frames in the last 10 s
    bool off = false, offEnabled = true; std::wstring offWhy;   // off: by choice (offEnabled false) or for an error (offWhy)
};
// the headline: status dot (white fine; amber when stepped down or late / dropped in the last 10 s), what runs WITHOUT versions,
// "24 -> 72 fps", SDR->HDR, VRR, battery. Off: "PushMPC off" (off-grey dot) or a purple "!" + "PushMPC off: <reason>"
inline std::vector<OsdSeg> OsdHeadlineSegments(const OsdHeadIn& h, const Gpu& g)
{
    std::vector<OsdSeg> v;
    if (h.off) {
        if (!h.offEnabled || h.offWhy.empty()) return { { OsdColMark(OsdCol::Off) + std::wstring(1, kOsdDot) + OsdColMark(OsdCol::Text) + L" PushMPC off", L"", L"" } };
        return { { OsdColMark(OsdCol::Bad) + L"!" + OsdColMark(OsdCol::Text) + L" PushMPC off: " + OsdAscii(h.offWhy, 200), L"", L"" } };
    }
    const bool warn = h.st.fgLevel > 0 || h.late10s;
    const std::wstring dot = warn ? OsdColMark(OsdCol::Warn) + std::wstring(1, kOsdDot) + OsdColMark(OsdCol::Text) : std::wstring(1, kOsdDot);
    if (h.st.fg) { const std::wstring q = FgQualityText(h.st); v.push_back({ FgText(h.st, g, true) + (q.empty() ? std::wstring() : L" " + q), L"", L"" }); }
    if (h.st.sr) v.push_back({ SrFullName(h.st.srMethod, h.st.animeModel), L"", SrTail(h.st), false, OsdCol::Text, OsdHeadSep() });
    wchar_t b[64] = {};
    std::wstring rate;
    if (h.srcFps > 0) { swprintf(b, 64, L"%.0f \u2192 ", h.srcFps); rate = b; }
    if (h.late10s && h.measuredFps > 0) { swprintf(b, 64, L"%.1f fps", h.measuredFps); rate += OsdColMark(OsdCol::Warn) + b + OsdColMark(OsdCol::Text); }
    else { swprintf(b, 64, L"%.0f fps", h.outFps); rate += b; }
    v.push_back({ rate, L"", L"", false, OsdCol::Text, OsdHeadSep() });
    if (h.st.hdr) v.push_back({ L"SDR\u2192HDR", L"", L"", false, OsdCol::Text, OsdHeadSep() });
    if (h.st.vrr) v.push_back({ L"VRR", L"", L"", false, OsdCol::Text, OsdHeadSep() });
    if (h.st.battery) v.push_back({ L"battery", L"", L"", false, OsdCol::Text, OsdHeadSep() });
    v[0].name = dot + L" " + v[0].name; v[0].sep.clear();
    return v;
}
// a label / value row: the dim label (segment 0, kept), the tab mark, then the values with a dim dot between them; no values: no row
inline std::vector<OsdSeg> OsdRow(const std::wstring& label, std::vector<OsdSeg> values)
{
    std::vector<OsdSeg> v;
    for (auto& s : values) if (!s.name.empty()) { s.sep = v.empty() ? std::wstring(1, kOsdTab) : OsdRowSep(); v.push_back(std::move(s)); }
    if (v.empty()) return v;
    v.insert(v.begin(), OsdSeg{ label, L"", L"", true, OsdCol::Dim });
    return v;
}
// Video: the sizes (multiplication sign) and the source rate only (the output rate and SDR / HDR are in the headline)
inline std::vector<OsdSeg> OsdVideoRow(const OsdFacts& f, std::vector<OsdSeg> more = {})   // more: OSD-M7b decoding + input colour (OsdVideoMore)
{
    std::wstring io; wchar_t b[96] = {};
    if (f.srcW && f.srcH) {
        swprintf(b, 96, L"%u\u00D7%u %.3f fps", f.srcW, f.srcH, f.srcFps); io = b;
        const std::wstring cad = OsdAscii(f.cadence, 16);
        if (!cad.empty() && cad.back() != L'p') io += L" " + cad;
    }
    if (f.outW && f.outH) { swprintf(b, 96, L"%u\u00D7%u", f.outW, f.outH); io += (io.empty() ? std::wstring(L"output ") : std::wstring(L" \u2192 ")) + b; }
    if (io.empty()) return {};
    more.insert(more.begin(), { { io, L"", L"" }, { OsdAscii(f.format, 8), L"", L"" } });   // P869: + the decoder format
    return OsdRow(L"Video", std::move(more));
}
// PushMPC GPU: "9.4 of 41.7 ms per source frame", "!" from 70 % of the source interval; "-" when not measured (never an empty bar)
inline std::vector<OsdSeg> OsdGpuRow(double gpuMs, double intervalMs)
{
    if (!(gpuMs > 0 && intervalMs > 0)) return OsdRow(L"PushMPC GPU", { { L"-", L"", L"" } });
    wchar_t b[96] = {}; swprintf(b, 96, L"%.1f of %.1f ms per source frame", gpuMs, intervalMs);
    return OsdRow(L"PushMPC GPU", { { OsdOver(gpuMs >= 0.7 * intervalMs, b), L"", L"" } });
}
// Auto now: up to two phrases, blue (busy) unless Auto is steady
inline std::vector<OsdSeg> OsdAutoNowRow(const std::vector<std::wstring>& phrases)
{
    std::vector<OsdSeg> vals;
    const std::wstring steady = OsdNowText({ OsdNow::Steady });
    for (const auto& p : phrases) {
        const std::wstring t = OsdAscii(p, 80);
        if (t.empty()) continue;
        vals.push_back({ t, L"", L"", false, t == steady ? OsdCol::Text : OsdCol::Busy });
        if (vals.size() == 2) break;
    }
    return OsdRow(L"Auto now", std::move(vals));
}
// P869: the HDR words for the Picture row: "HDR pass-through" (HDR in and out), "HDR\u2192SDR"; "peak N nits" when the output is
// HDR and the peak is known; SDR->HDR is in the headline, so it is not repeated here
// P871: the SDR->HDR conversion runs only for an SDR source into an HDR output with the setting on (the filter's SetItm rule);
// the headline (OsdState.hdr) and OsdFacts.sdrToHdr both come from this one value, so the box never says SDR->HDR next to
// "HDR pass-through"
// P873: outFmtHdr = the filter's OUTPUT FORMAT is HDR (IsHdrFmt(m_outFmt.fmt)), not the display's HDR flag: Windows HDR switched on
// after the file opened leaves the format SDR, the conversion off, and so the headline quiet
inline bool OsdSdrToHdrOn(bool srcHdr, bool outFmtHdr, bool setting) { return setting && outFmtHdr && !srcHdr; }
inline std::wstring OsdHdrText(const OsdFacts& f)
{
    std::wstring t = f.sdrToHdr ? std::wstring() : f.hdrIn && f.hdrOut ? std::wstring(L"HDR pass-through") : f.hdrIn ? std::wstring(L"HDR\u2192SDR") : std::wstring();
    if (f.hdrOut && f.peakNits > 0) t += (t.empty() ? std::wstring(L"peak ") : std::wstring(L", peak ")) + std::to_wstring(f.peakNits) + L" nits";
    return t;
}
// Picture: the content verdict, only when Auto now does not already say it; P869: + the HDR words (shown even when the verdict is not)
inline std::vector<OsdSeg> OsdPictureRow(const std::wstring& picture, const std::vector<std::wstring>& phrases, const std::wstring& hdr = {})
{
    std::wstring p = OsdAscii(picture, 40);
    for (const auto& a : phrases) if (!p.empty() && a.find(p) != std::wstring::npos) p.clear();
    return OsdRow(L"Picture", { { p, L"", L"" }, { hdr, L"", L"" } });
}
// P869: the headline's 10 s warning: late OR dropped frames in the last 10 s (the design's rule; P867 counted dropped only)
inline bool OsdLate10s(long long late10, long long dropGen10, long long dropReal10) { return late10 + dropGen10 + dropReal10 > 0; }
// P869: the box's panel in LINEAR light: x0.10, then the brightest channel capped at 3 % of the text white's linear level, so bright
// frames cannot bleed through. The shader's OsdPanel uses the same constants (SDR: gamma 2.2 like the palette path; PQ: 203-nit white).
constexpr float kOsdPanelGain = 0.10f, kOsdPanelCapFrac = 0.03f;
inline float OsdPanelCapSdrLin() { return kOsdPanelCapFrac * std::pow(0.93f, 2.2f); }
inline bool OsdPanelSdr(float c[3])   // encoded 0..1 in / out; returns true when the cap acted
{
    float l[3], m = 0.0f;
    for (int k = 0; k < 3; ++k) { l[k] = std::pow(std::clamp(c[k], 0.0f, 1.0f), 2.2f) * kOsdPanelGain; m = std::max(m, l[k]); }
    const float cap = OsdPanelCapSdrLin(), sc = m > cap ? cap / m : 1.0f;
    for (int k = 0; k < 3; ++k) c[k] = std::pow(l[k] * sc, 1.0f / 2.2f);
    return m > cap;
}
inline double OsdPanelPqNits(double maxChannelNits) { return std::min(maxChannelNits * kOsdPanelGain, kOsdPanelCapFrac * 203.0); }   // PQ: nits in -> out
// Versions: the whole row dim (Basic shows it only for the first 5 s after opening; Detailed always)
inline std::vector<OsdSeg> OsdVersionsRow(const OsdVersions& ver)
{
    std::vector<OsdSeg> vals = OsdVersionSegments(ver);
    for (auto& s : vals) s.colour = OsdCol::Dim;
    return OsdRow(L"Versions", std::move(vals));
}
// the change row: a direction mark (amber down triangle = stepped down, up triangle = stepped up, blue dot = a setting or another
// change), the A -> B parts (amber for a step-down), then the reason in text colour after three spaces (no "why:")
enum class OsdDir { Down = 0, Up, Other };
inline OsdDir OsdChangeDir(const OsdState& was, const OsdState& now, OsdWhy why)
{
    if (why == OsdWhy::Setting) return OsdDir::Other;
    if (was.fg && now.fg && now.fgLevel != was.fgLevel) return now.fgLevel > was.fgLevel ? OsdDir::Down : OsdDir::Up;
    if (was.fg != now.fg) return now.fg ? OsdDir::Up : OsdDir::Down;
    if (was.fg && now.fg && was.multiplier != now.multiplier) return now.multiplier < was.multiplier ? OsdDir::Down : OsdDir::Up;
    if (was.sr != now.sr) return now.sr ? OsdDir::Up : OsdDir::Down;
    return OsdDir::Other;
}
inline std::vector<OsdSeg> OsdChangeRowSegments(const OsdState& was, const OsdState& now, const Gpu& g, OsdWhy why, const std::wstring& whyNote = {})
{
    std::vector<OsdSeg> v = OsdChangeSegments(was, now, g, why, whyNote);
    if (v.empty()) return v;
    const OsdDir d = OsdChangeDir(was, now, why);
    for (auto& s : v) {
        if (s.keep && s.name.rfind(L"why: ", 0) == 0) { s.name = s.name.substr(5); s.sep = OsdHeadSep(); }   // the reason: text colour, no "why:"
        else if (d == OsdDir::Down) s.colour = OsdCol::Warn;
    }
    const std::wstring mark = d == OsdDir::Down ? std::wstring(1, kOsdDown) : d == OsdDir::Up ? std::wstring(1, kOsdUp)
                            : OsdColMark(OsdCol::Busy) + std::wstring(1, kOsdDot) + OsdColMark(OsdCol::Text);
    v[0].name = mark + L" " + v[0].name;   // a step-down's mark takes the segment's amber
    return v;
}
// the lines per Detail level: headline; Basic: (Versions while versionsInBasic) + change; Detailed: Video, PushMPC GPU, Auto now, Picture,
// Versions; Detailed + stats: the stats lines; the change row last (empty rows skipped by FitOsdLines)
// P867: the stats rows with named windows (design 6b-5/6; no Display row: the display's timing is not visible to PushMPC).
// Frames: late / dropped since the file opened, "!" before each count above 0; also shown in Detailed when any (the amber dot's explaining line)
inline std::vector<OsdSeg> OsdDropsRow(long long late, long long dropGen, long long dropReal, long long skippedIn = -1)
{
    if (late < 0 || dropGen < 0 || dropReal < 0) return {};
    auto n = [](long long v) { return OsdOver(v > 0, std::to_wstring(v)); };
    std::vector<OsdSeg> vals = { { L"since open: " + n(late) + L" late, " + n(dropGen) + L" generated + " + n(dropReal) + L" real dropped", L"", L"", true } };
    if (skippedIn > 0) vals.push_back({ n(skippedIn) + L" source frames skipped", L"", L"" });
    return OsdRow(L"Frames", std::move(vals));
}
inline std::vector<std::vector<OsdSeg>> OsdStatsRows(const OsdStats& s)
{
    std::vector<std::vector<OsdSeg>> l; wchar_t b[128] = {};
    {   // Delivery: PushMPC's output frame intervals over the last 2 s (min / avg / max), the queue. P906: no text-art graph here
        // (the user dislikes text-art graphs; graph A under the rows draws the intervals on Stats). Everywhere, not only with graph A:
        // the row is composed on the status thread, graph A is decided per draw, and a visible Stats box lacks graph A only when its
        // buffer could not be made (logged), so a text fallback would be a cross-thread guess for a failure case.
        std::vector<OsdSeg> vals;
        if (s.intervalsMs.size() >= 2) {
            double mn = s.intervalsMs[0], mx = mn, sum = 0;
            for (double x : s.intervalsMs) { mn = std::min(mn, x); mx = std::max(mx, x); sum += x; }
            swprintf(b, 128, L"interval, last 2 s: min %.2f avg %.2f max %.2f ms", mn, sum / double(s.intervalsMs.size()), mx);
            vals.push_back({ b, L"", L"", true });
        } else vals.push_back({ L"interval, last 2 s: not measured yet", L"", L"", true });
        if (s.queue >= 0) vals.push_back({ L"queue " + std::to_wstring(s.queue), L"", L"" });
        l.push_back(OsdRow(L"Delivery", std::move(vals)));
    }
    l.push_back(OsdDropsRow(s.late, s.dropGen, s.dropReal, s.skippedIn));
    if (s.rdrDrawn >= 0 && s.rdrDropped >= 0) {   // the renderer's own counters, named as the renderer's
        swprintf(b, 128, L"says %lld drawn, %lld dropped since open", s.rdrDrawn, s.rdrDropped);
        l.push_back(OsdRow(L"Renderer", { { b, L"", L"", true } }));
    }
    return l;
}
struct OsdLinesV2In {
    std::vector<OsdSeg> head, change, video, gpu, autoNow, picture, hdr, display, versions;   // OSD-M7b: hdr, display (PushMpcOsdSources.h)
    std::vector<OsdSeg> drops;                  // P867: Detailed only, when any frame was late / dropped (stats have their own)
    bool versionsInBasic = false;               // the first 5 s after opening
    std::vector<std::vector<OsdSeg>> stats;
};
// P867: the change row is never the one the cap cuts: body rows go from the end (stats first, then Detailed rows; never the headline)
// until headline + body + change fit maxLines non-empty rows
inline std::vector<std::vector<OsdSeg>> OsdLinesV2(OsdDetail d, const OsdLinesV2In& in, int maxLines = kOsdCbLines)
{
    std::vector<std::vector<OsdSeg>> body;
    if (d == OsdDetail::Basic) { if (in.versionsInBasic) body.push_back(in.versions); }
    else {
        body.push_back(in.video); body.push_back(in.gpu); body.push_back(in.autoNow); body.push_back(in.picture); body.push_back(in.hdr); body.push_back(in.display);
        body.push_back(in.versions);
        if (d == OsdDetail::Detailed) body.push_back(in.drops);
    }
    if (d >= OsdDetail::Stats) for (const auto& s : in.stats) body.push_back(s);
    int n = (in.head.empty() ? 0 : 1) + (in.change.empty() ? 0 : 1);
    for (const auto& r : body) n += r.empty() ? 0 : 1;
    while (n > maxLines && !body.empty()) { if (!body.back().empty()) --n; body.pop_back(); }
    std::vector<std::vector<OsdSeg>> l = { in.head };
    for (auto& r : body) l.push_back(std::move(r));
    l.push_back(in.change);
    return l;
}
// P867: the plain text of composed lines for every reader other than the shader: each segment with its own separator, marks stripped
inline std::wstring OsdPlainText(const std::vector<std::vector<OsdSeg>>& lines, bool strip = true)
{
    std::vector<std::wstring> plain;
    for (const auto& l : lines) {
        std::wstring t;
        for (const auto& sg : l) {
            const std::wstring x = OsdSegText(sg, true);
            if (x.empty()) continue;
            if (!t.empty()) t += sg.sep.empty() ? std::wstring(L" \u00B7 ") : sg.sep;
            t += x;
        }
        if (strip) t = OsdStripMarks(t);
        if (!t.empty()) plain.push_back(t);
    }
    std::wstring o;
    for (const auto& p : plain) { if (!o.empty()) o += L'\n'; o += p; }
    return o;
}

// every glyph the atlas has (ASCII 32..126, U+00B7, U+2192, P864: the five new ones) and the colour marks
inline bool OsdGlyphsOk(const std::wstring& t)
{
    for (wchar_t ch : t)
        if (!((ch >= 32 && ch < 127) || ch == 0x00B7 || ch == 0x2192 || ch == kOsdTimes || ch == kOsdDot || ch == kOsdUp || ch == kOsdDown || ch == kOsdBusy || OsdIsMark(ch))) return false;
    return true;
}

// ---- the box layout (P814b), shared by FillOsd and the picture tool: top-left, text height 2.2 % of the frame, 1.5 % margin,
// one atlas cell (cellH atlas pixels) per line; the box is as wide as the longest line
constexpr int kOsdAtlasGlyphs = 102;   // P864: 97 + multiplication sign, dot, up / down triangle, busy (the HLSL declares osdGlyph[102])
inline int OsdGlyphIndex(wchar_t ch)
{
    return ch >= 32 && ch < 127 ? ch - 32 : ch == 0x00B7 ? 95 : ch == 0x2192 ? 96 : ch == kOsdTimes ? 97 : ch == kOsdDot ? 98 : ch == kOsdUp ? 99
         : ch == kOsdDown ? 100 : ch == kOsdBusy ? 101 : ('?' - 32);
}
inline float OsdScale(unsigned h, float cellH) { return float(h) * 0.022f / cellH; }
// the widest a line may be, in output pixels (90 % of the width less the margin and the box padding on both sides)
inline double OsdMaxAdvance(unsigned w, unsigned h, float cellH)
{
    const float scale = OsdScale(h, cellH), pad = 0.35f * cellH * scale, margin = float(h) * 0.015f;
    return 0.9 * double(w) - 2.0 * margin - 2.0 * pad;
}
struct OsdGlyphPos { float x; int glyph; };   // start within its line (atlas pixels), atlas glyph + 256 x colour (P864; the shader splits it)
// P871 (design section 4): the headline pitch 30 px and the row pitch 26 px at 1080p (24 before = one atlas cell), both scaling
// with the height, kept in ATLAS pixels (the scale is h x 0.022 / cellH, so these do not depend on the height); the panel's corner
// radius 8 px at 1080p (16 at 4K) in OUTPUT pixels; the shader's osdStyle carries all three
constexpr float kOsdHeadPitch1080 = 30.0f, kOsdRowPitch1080 = 26.0f, kOsdCorner1080 = 8.0f;
inline float OsdPitchAtlas(float px1080, float cellH) { return px1080 / 1080.0f * cellH / 0.022f; }
inline float OsdCornerPx(unsigned h) { return kOsdCorner1080 * float(h) / 1080.0f; }
// the line under a text-space y (atlas px from the text origin): row 0 while y < the headline pitch, then one row pitch each; ly =
// y within that line; false = the gap between a line's cell and the next line (the shader draws the panel only there)
inline bool OsdRowAt(float lyAll, float headPitch, float rowPitch, float cellH, int& row, float& ly)
{
    if (lyAll < 0.0f) return false;
    if (lyAll < headPitch) { row = 0; ly = lyAll; }
    else { row = 1 + int((lyAll - headPitch) / rowPitch); ly = lyAll - headPitch - float(row - 1) * rowPitch; }
    return ly < cellH;
}
// the rounded panel: a pixel centre inside the box AND within the radius of the nearest corner's centre (outside = the picture, untouched)
inline bool OsdInRoundedBox(const float box[4], float r, float px, float py)
{
    if (px < box[0] || py < box[1] || px >= box[2] || py >= box[3]) return false;
    const float cx = std::clamp(px, box[0] + r, box[2] - r), cy = std::clamp(py, box[1] + r, box[3] - r);
    return (px - cx) * (px - cx) + (py - cy) * (py - cy) <= r * r;
}
struct OsdLayout {
    float box[4] = {}, text[4] = {};          // box: left, top, right, bottom (output pixels); text: origin x, y, scale, visible
    float style[4] = {};                      // P871: headline pitch, row pitch (atlas px), corner radius (output px), 0 = the shader's osdStyle
    std::vector<OsdGlyphPos> glyphs;          // all lines, in order
    std::vector<std::pair<int, int>> lines;   // per line: first glyph, count
    // P878 (graph programme R1b-2): the Stats graph block below the last text row, all edges in whole output px (left, top, right,
    // bottom); all zero when graphH = 0. graph = the whole block (label gutter included); A = main graph, B = histogram (right of A,
    // same y range), C = cadence strip, D = GPU track (both under A, A's x range). cols = A's width in px (one column per px),
    // bins = OsdGraphHistBins(A's height).
    float graph[4] = {}, graphA[4] = {}, graphB[4] = {}, graphC[4] = {}, graphD[4] = {};
    int graphCols = 0, graphBins = 0;
    float contentW = 0.0f;                    // P907: box width less 2 pads (output px): the value OsdWidthLatch keeps
    // G5 (stacked = the detailed Stats box with BOTH graphs; graphB / C / D stay zero): graphA = the TOP graph (per-frame frame time),
    // bot = the 90 s line below it; reserved text room (drawn by later rounds): stats = the stats-line row above the top graph (block
    // width), topT / botT = a time-axis label row under each graph (the graph's x range), topV / botV = a value-label column right of
    // each graph (B's x range: target / 2x "ms", top / 0 "fps"; the graph's y range); the label gutter left of the graphs as before.
    float stackStats[4] = {}, stackTopT[4] = {}, stackTopV[4] = {}, stackBot[4] = {}, stackBotT[4] = {}, stackBotV[4] = {};
    // G6: label runs (the stacked graphs' text, OsdStackLabels): a glyph run at its own output-px cell origin (x, y = the cell top) up
    // to `right`; its glyphs follow the text lines' glyphs in `glyphs` (x in atlas px from the run start, as a line's). Empty = none.
    struct Run { float x = 0, y = 0, right = 0; int first = 0, count = 0; };
    std::vector<Run> runs;
};
// P878: U = one text line height (0.022 x output height). The block: gap .25 U + A + gap .25 U + C .6 U + gap .25 U + D .4 U;
// OsdGraphBlockH(h) = the spec's 5.75 U with A = 4 U (aU = 3 gives the open-question-6 variant).
inline float OsdGraphU(unsigned h) { return float(h) * 0.022f; }
inline float OsdGraphBlockH(unsigned h, float aU = 4.0f) { return (aU + 1.75f) * OsdGraphU(h); }
// G5: the stacked block: gap .25 U + stats row + top graph 4 U + time row + gap .25 U + bottom graph 3 U + time row + gap .25 U; a
// label row = one text row pitch in output px (kOsdRowPitch1080 = 26 at 1080p: the text cell U plus its row gap)
inline float OsdGraphLabelRowH(unsigned h) { return std::round(kOsdRowPitch1080 * float(h) / 1080.0f); }
inline float OsdGraphStackH(unsigned h) { return std::round(0.25f * OsdGraphU(h)) * 3.0f + std::round(4.0f * OsdGraphU(h)) + std::round(3.0f * OsdGraphU(h)) + 3.0f * OsdGraphLabelRowH(h); }
// P873: right = the top-right corner (the user's setting; top-left default): the same box mirrored, its right edge one margin
// from the output's right edge; y, size, padding and style are the same as top-left
// P878: graphH (output px, 0 = no graph = exactly the old layout) grows the box by graphH below the last text row; A's height =
// graphH - 1.75 U. x: A starts one label gutter (kOsdLabelCol x 'M', where the axis numbers go) right of the text origin; B is 5 U
// wide and ends at the text's right edge, 0.25 U right of A. Sizes are rounded once and placed from one rounded origin, so both
// corners get the same px sizes.
// P907: A's width is FIXED per output height (716 px at 1080p, 1432 at 4K: its pre-P906 width), clamped so the graph block fits the
// width guard's max advance (portrait outputs) and never under 8 U; it no longer follows the text, so it never changes while the
// Auto now phrases come and go. With the graph the box content width = max(widest text row, graph block, minContentW (the
// caller's latched width, OsdWidthLatch)); graphH 0 = exactly the old text-only box (minContentW ignored).
inline float OsdGraphAWidth(unsigned w, unsigned h, float cellH, float gGut, float gGap, float gBw)
{
    const float U = OsdGraphU(h), fit = std::floor(float(OsdMaxAdvance(w, h, cellH))) - gGut - gGap - gBw;
    return std::max(std::round(8.0f * U), std::min(std::round(716.0f * float(h) / 1080.0f), fit));
}
// the stats line (stacked Stats box, run 0): dim words, values in text colour; jitter over its levels and hitches > 0 get the "!" mark.
using OsdPiece = std::pair<std::wstring, OsdCol>;
inline std::vector<OsdPiece> OsdStatsPieces(const OsdPaceStats& p)
{
    auto num = [](const wchar_t* f, double v) { wchar_t b[32]; if (std::isnan(v)) return std::wstring(L"-"); swprintf(b, 32, f, v); return std::wstring(b); };
    const std::wstring gap = L"   "; const OsdCol D = OsdCol::Dim, T = OsdCol::Text;
    return { { L"FPS ", D }, { num(L"%.0f", p.fps), T }, { gap + L"1 % low ", D }, { num(L"%.0f", p.low1Fps), T }, { gap + L"0.1 % low ", D },
             { num(L"%.0f", p.low01Fps), T }, { gap + L"frame time ", D }, { num(L"%.1f", p.frameMs) + L" ms", T }, { gap + L"jitter ", D },
             { OsdOver(p.jitterLevel >= 1, num(L"%.1f", p.jitter * 100.0) + L" %"), T }, { gap + L"hitches ", D }, { OsdOver(p.hitches > 0, std::to_wstring(p.hitches) + L" in 5 s"), T } };
}
inline float OsdPiecesAdv(const std::vector<OsdPiece>& ps, const float (*glyph)[2])
{
    float x = 0.0f; for (const auto& q : ps) for (wchar_t ch : q.first) x += glyph[OsdGlyphIndex(ch)][1]; return x;
}
inline float OsdLabelGutter(const float (*glyph)[2], float scale) { return std::round(float(kOsdLabelCol) * glyph[OsdGlyphIndex(L'M')][1] * scale); }
// OSD-M5: the stacked Stats box's minimum content width for this pace = label gutter + the stats line (current numbers, no
// reservation), capped at the width guard's max advance; the caller's grow-only latch keeps it (the box may widen once mid-playback)
inline float OsdStatsMinW(const OsdPaceStats& p, const float (*glyph)[2], float cellH, unsigned w, unsigned h)
{
    const float scale = OsdScale(h, cellH);
    return std::min(OsdLabelGutter(glyph, scale) + OsdPiecesAdv(OsdStatsPieces(p), glyph) * scale, std::floor(float(OsdMaxAdvance(w, h, cellH))));
}
inline OsdLayout OsdLayoutFor(const std::vector<std::wstring>& lines, const float (*glyph)[2], float cellH, unsigned w, unsigned h, bool right = false,
                              float graphH = 0.0f, float minContentW = 0.0f, bool stacked = false)
{
    OsdLayout o;
    float widest = 0.0f;
    const float tabX = float(kOsdLabelCol) * glyph[OsdGlyphIndex(L'M')][1];
    for (const auto& l : lines) {
        if (int(o.lines.size()) >= kOsdCbLines) break;
        const int first = int(o.glyphs.size());
        float x = 0.0f; int col = 0;   // P864: each line starts in colour 0; a colour mark switches it and takes no glyph
        for (wchar_t ch : l) {
            if (OsdIsColMark(ch)) { col = int(ch - kOsdColMark); continue; }
            if (ch == kOsdTab) { x = std::max(x + glyph[0][1], tabX); continue; }   // P865: to the label column (glyph 0 = space)
            if (int(o.glyphs.size()) - first >= kOsdLineChars) break;
            const int g = OsdGlyphIndex(ch);
            o.glyphs.push_back({ x, g + 256 * col });
            x += glyph[g][1];
        }
        widest = std::max(widest, x);
        o.lines.push_back({ first, int(o.glyphs.size()) - first });
    }
    if (o.lines.empty()) return o;
    const float scale = OsdScale(h, cellH), pad = 0.35f * cellH * scale, margin = float(h) * 0.015f;
    const float padR = pad + glyph[0][1] * scale;   // OSD-M4: + one space: a row's width ends at its last advance, the ink stays off the edge
    o.box[0] = margin; o.box[1] = margin; o.box[2] = margin + pad + padR + widest * scale; o.contentW = widest * scale;
    const float hp = OsdPitchAtlas(kOsdHeadPitch1080, cellH), rp = OsdPitchAtlas(kOsdRowPitch1080, cellH);   // P871: the pitch split
    const size_t n = o.lines.size();
    o.box[3] = margin + 0.6f * pad + ((n >= 2 ? hp + float(n - 2) * rp : 0.0f) + cellH) * scale;   // the last line = one cell
    o.text[0] = margin + pad; o.text[1] = margin + 0.3f * pad; o.text[2] = scale; o.text[3] = 1.0f;
    o.style[0] = hp; o.style[1] = rp; o.style[2] = OsdCornerPx(h); o.style[3] = 0.0f;
    const bool hasGraph = graphH > 0.0f;
    const float U = OsdGraphU(h), gGap = std::round(0.25f * U), gBw = std::round(5.0f * U), gGut = OsdLabelGutter(glyph, scale);
    const float gAh = std::max(1.0f, std::round(graphH - 1.75f * U)), gCh = std::round(0.6f * U), gDh = std::round(0.4f * U);
    float gAw = 0.0f, gTop = 0.0f;
    if (hasGraph) {   // P878: sizes + y (corner independent); the text bottom = the old box bottom minus its 0.3 pad
        if (stacked) {   // OSD-M4/M5: the Stats box = its text block (rows, or the caller's minimum: OsdStatsMinW + latch); both graphs fill it
            o.contentW = std::ceil(std::max({ widest * scale, gGut + std::round(8.0f * U) + gGap + gBw, minContentW }));
            gAw = std::min(o.contentW - gGut - gGap - gBw, float(kOsdGraphGpuColsMax));   // never past the GPU column buffer
        } else {
            gAw = OsdGraphAWidth(w, h, cellH, gGut, gGap, gBw);   // P907: fixed per output size
            o.contentW = std::max({ widest * scale, gGut + gAw + gGap + gBw, minContentW });
        }
        o.box[2] = margin + pad + padR + o.contentW;
        gTop = std::round(o.box[3] - 0.3f * pad);
        o.box[3] += graphH;
    }
    if (right) {   // P873: mirror x (box width and the text's offset inside the box unchanged)
        const float bw = o.box[2] - o.box[0];
        o.box[2] = float(w) - margin; o.box[0] = o.box[2] - bw; o.text[0] = o.box[0] + pad;
    }
    if (hasGraph && stacked) {   // G5: the stacked block (OsdGraphStackH); the bottom graph takes the remainder of graphH
        const float x0 = std::round(o.text[0]), ax0 = x0 + gGut, ax1 = ax0 + gAw, bx0 = ax1 + gGap, bx1 = bx0 + gBw;
        const float rowH = OsdGraphLabelRowH(h), tH = std::round(4.0f * U), bH = std::max(1.0f, std::round(graphH - 3.0f * gGap - 3.0f * rowH - tH));
        const float sy0 = gTop + gGap, ty0 = sy0 + rowH, ty1 = ty0 + tH, by0 = ty1 + rowH + gGap, by1 = by0 + bH;
        const float r[8][4] = { { x0, gTop, bx1, by1 + rowH + gGap }, { ax0, ty0, ax1, ty1 }, { x0, sy0, bx1, ty0 }, { ax0, ty1, ax1, ty1 + rowH },
                                { bx0, ty0, bx1, ty1 }, { ax0, by0, ax1, by1 }, { ax0, by1, ax1, by1 + rowH }, { bx0, by0, bx1, by1 } };
        float* dst[8] = { o.graph, o.graphA, o.stackStats, o.stackTopT, o.stackTopV, o.stackBot, o.stackBotT, o.stackBotV };
        for (int i = 0; i < 8; ++i) for (int j = 0; j < 4; ++j) dst[i][j] = r[i][j];
        o.graphCols = int(gAw);
    } else if (hasGraph) {   // P878: x from one rounded origin (the text's left edge)
        const float x0 = std::round(o.text[0]), ax0 = x0 + gGut, ax1 = ax0 + gAw, bx0 = ax1 + gGap, bx1 = bx0 + gBw;
        const float ay0 = gTop + gGap, ay1 = ay0 + gAh, cy0 = ay1 + gGap, cy1 = cy0 + gCh, dy0 = cy1 + gGap, dy1 = dy0 + gDh;
        const float r[5][4] = { { x0, gTop, bx1, dy1 }, { ax0, ay0, ax1, ay1 }, { bx0, ay0, bx1, ay1 }, { ax0, cy0, ax1, cy1 }, { ax0, dy0, ax1, dy1 } };
        float* dst[5] = { o.graph, o.graphA, o.graphB, o.graphC, o.graphD };
        for (int i = 0; i < 5; ++i) for (int j = 0; j < 4; ++j) dst[i][j] = r[i][j];
        o.graphCols = int(gAw); o.graphBins = int(OsdGraphHistBins(gAh));
    }
    return o;
}
// G6: the stacked box's text as label runs (units on both axes of both graphs, user 12-07) + C's stats line. Runs (output px):
// 0 stats line (stackStats row, from the top graph's x): OsdStatsPieces; 1 / 2 top values "<2x target> ms" / "<target> ms" (stackTopV, cell centred on the dashed guide);
// 3 top time row "-4 s" (left) "-2 s" (centred) "now" (right) under the graph's x range; 4 / 5 bottom values "<top> fps" / "0 fps";
// 6 bottom time row "-90 s" "-60 s" "-30 s" "now". A label wider than its rect or text + labels over the cbuffer's glyph slots ->
// NO runs (never a cut label); G7: except the stats line: wider than its row (narrow outputs) -> that run alone is left out. Returns each run's plain text (tests / prints); l.runs / l.glyphs get the runs (l must be stacked).
// G9: a graph that is off (after a Reset: graph 1 until a target, graph 2 until the first 1 s bucket closes) drops only its value
// labels (graph 1 both ms labels, graph 2 the "<top> fps" one); the stats line, both time rows and "0 fps" stay: 4 runs with both
// off, 6 with graph 2 off; the stats run stays FIRST.
inline std::vector<std::wstring> OsdStackLabels(OsdLayout& l, const float (*glyph)[2], float cellH, unsigned h, const OsdPaceStats& p,
                                                const OsdGraphGeom& top, const OsdGraphGeom& bot)
{
    std::vector<std::wstring> texts;
    if (l.lines.empty() || l.stackStats[2] <= l.stackStats[0]) return texts;
    const bool topOn = top.scale[3] > 0.5f, botOn = bot.scale[3] > 0.5f;   // G9: off after a Reset (no target yet / no closed second)
    const float scale = l.text[2], cellPx = cellH * scale, rowH = OsdGraphLabelRowH(h), digitC = 0.55f * cellPx;
    auto adv = [&](const std::wstring& s) { float x = 0.0f; for (wchar_t ch : s) x += glyph[OsdGlyphIndex(ch)][1]; return x; };
    using Piece = OsdPiece;
    struct Lab { float x, y, right; std::vector<std::pair<float, Piece>> at; };   // at: (output px x, piece)
    std::vector<Lab> labs;
    auto row = [&](const float r[4], std::vector<Piece> ps) {   // one left-aligned run of pieces
        Lab a{ r[0], r[1] + 0.5f * (rowH - cellPx), r[2], {} }; float x = r[0];
        for (auto& q : ps) { a.at.push_back({ x, q }); x += adv(q.first) * scale; }
        labs.push_back(std::move(a));
    };
    // stats line (from the top graph's x)
    const float sr[4] = { l.graphA[0], l.stackStats[1], l.stackStats[2], l.stackStats[3] };
    row(sr, OsdStatsPieces(p));
    // value labels: the cell's digit centre on the guide / range line (as drawn: floor(y) + 0.5)
    auto val = [&](const float r[4], float yLine, const std::wstring& s) {
        Lab a{ r[0], yLine - digitC, r[2], { { r[0], { s, OsdCol::Text } } } }; labs.push_back(std::move(a)); };
    if (topOn) {   // OSD-M4: at least one label cell between the two: the lower one moves down
        const float y2 = std::floor(OsdGraphY(top, 2.0f * top.scale[1])) + 0.5f;
        val(l.stackTopV, y2, OsdGraphAxisLabel(2.0 * top.scale[1]) + L" ms");
        val(l.stackTopV, std::max(std::floor(OsdGraphY(top, top.scale[1])) + 0.5f, y2 + cellPx), OsdGraphAxisLabel(top.scale[1]) + L" ms");
    }
    // time rows: first label left-aligned at the left edge, last right-aligned at the right edge, the rest centred at their x
    auto times = [&](const float r[4], const std::vector<std::wstring>& ts) {
        Lab a{ r[0], r[1] + 0.5f * (rowH - cellPx), r[2], {} };
        const size_t n = ts.size();
        for (size_t i = 0; i < n; ++i) {
            const float wpx = adv(ts[i]) * scale, xc = r[0] + (r[2] - r[0]) * float(i) / float(n - 1);
            a.at.push_back({ i == 0 ? r[0] : i + 1 == n ? r[2] - wpx : xc - 0.5f * wpx, { ts[i], OsdCol::Text } });
        }
        labs.push_back(std::move(a));
    };
    times(l.stackTopT, { L"-4 s", L"-2 s", L"now" });
    wchar_t tb[32]; swprintf(tb, 32, L"%.0f fps", double(bot.scale[0]));
    if (botOn) val(l.stackBotV, std::floor(OsdGraphY(bot, bot.scale[0])) + 0.5f, tb);
    val(l.stackBotV, std::floor(OsdGraphY(bot, 0.0f)) + 0.5f, L"0 fps");   // G9: also with graph 2 empty (OsdGraphBuildSec top 1: finite y)
    times(l.stackBotT, { L"-90 s", L"-60 s", L"-30 s", L"now" });
    // glyphs: per run, x in atlas px from the run start; checks first (all or nothing)
    std::vector<OsdGlyphPos> gs; std::vector<OsdLayout::Run> rs;
    for (size_t li = 0; li < labs.size(); ++li) {
        const Lab& a = labs[li];
        const size_t g0 = gs.size();
        OsdLayout::Run r{ a.x, a.y, a.right, int(l.glyphs.size() + gs.size()), 0 };
        std::wstring t; bool fits = true;
        for (const auto& [x, pc] : a.at) {
            float gx = (x - a.x) / scale;
            for (wchar_t ch : pc.first) { const int g = OsdGlyphIndex(ch); gs.push_back({ gx, g + 256 * int(pc.second) }); gx += glyph[g][1]; ++r.count; }
            if (x < a.x || x + adv(pc.first) * scale > a.right + 0.01f) { fits = false; break; }
            t += pc.first;
        }
        if (!fits && li == 0) { gs.resize(g0); continue; }   // G7: a too-wide stats line fails alone (the axis units stay)
        if (!fits) return {};                                // an axis label wider than its rect: no labels at all
        rs.push_back(r); texts.push_back(t);
    }
    if (rs.size() > size_t(kOsdLabelRuns) || l.glyphs.size() + gs.size() > size_t(kOsdCbLines * kOsdLineChars)) return {};
    l.glyphs.insert(l.glyphs.end(), gs.begin(), gs.end()); l.runs = rs;
    return texts;
}
// the composed lines -> the text FillOsd draws (one '\n' between lines)
inline std::wstring OsdJoin(const std::vector<std::wstring>& lines)
{
    std::wstring t;
    for (const auto& l : lines) { if (!t.empty()) t += L'\n'; t += l; }
    return t;
}
inline std::vector<std::wstring> OsdSplit(const std::wstring& t)
{
    std::vector<std::wstring> v;
    size_t a = 0;
    while (a <= t.size() && !t.empty()) {
        const size_t b = t.find(L'\n', a);
        v.push_back(t.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a));
        if (b == std::wstring::npos) break;
        a = b + 1;
    }
    return v;
}

// P882: the OSD cbuffer (kHlsl cbuffer O, b5) and its packing, hoisted from the filter's FillOsd so the filter and osd_picture's
// GPU path (the real PS_RGB) fill it with the same code: box, text, params (glyphs, atlas w, cell h, lines), glyph atlas table,
// per-line (first, count), glyphs (2 per float4: start, glyph + 256 x colour), palette, style, then the graph params (P879).
struct OsdCb { float box[4], text[4], params[4], glyph[kOsdAtlasGlyphs][4], lines[kOsdCbLines][4], chars[kOsdCbLines * kOsdLineChars / 2][4],
               pal[int(OsdCol::Count)][4], style[4], graphA[4], graphScale[4], graphStyle[4], graphA2[4], graphScale2[4], graphStyle2[4], runs[kOsdLabelRuns][4]; };
static_assert(sizeof(OsdCb) / 16 == 3 + kOsdAtlasGlyphs + kOsdCbLines * (1 + kOsdLineChars / 2) + int(OsdCol::Count) + 7 + kOsdLabelRuns && sizeof(OsdGraphGeom) == 3 * 16,
              "OsdCb = the HLSL cbuffer O (sizes from these constants, OsdHlslDefines; style + graph 1 / 2 = 7 float4s); graph params = OsdGraphGeom");
// fills o (zero it first: OsdCb o{}) for a visible box; graph = nullptr keeps the graph off (on = 0); G5: graph2 = the stacked box's
// second graph (its t3 follows graph 1's: graph 1's scale[2] must equal its t3 element count)
inline void OsdCbFill(OsdCb& o, const OsdLayout& l, const float glyph[kOsdAtlasGlyphs][2], float atlasW, float cellH, const OsdGraphGeom* graph = nullptr,
                      const OsdGraphGeom* graph2 = nullptr)
{
    if (graph2) { std::memcpy(o.graphA2, graph2->a, sizeof(o.graphA2)); std::memcpy(o.graphScale2, graph2->scale, sizeof(o.graphScale2)); std::memcpy(o.graphStyle2, graph2->style, sizeof(o.graphStyle2)); }
    std::memcpy(o.box, l.box, sizeof(o.box)); std::memcpy(o.text, l.text, sizeof(o.text)); std::memcpy(o.style, l.style, sizeof(o.style));   // P871
    for (size_t i = 0; i < l.glyphs.size() && i < size_t(kOsdCbLines * kOsdLineChars); ++i) {
        o.chars[i / 2][(i & 1) * 2] = l.glyphs[i].x; o.chars[i / 2][(i & 1) * 2 + 1] = float(l.glyphs[i].glyph);
    }
    for (size_t i = 0; i < l.lines.size(); ++i) { o.lines[i][0] = float(l.lines[i].first); o.lines[i][1] = float(l.lines[i].second); }
    o.params[0] = float(l.glyphs.size()); o.params[1] = atlasW; o.params[2] = cellH; o.params[3] = float(l.lines.size());
    for (int i = 0; i < kOsdAtlasGlyphs; ++i) { o.glyph[i][0] = glyph[i][0]; o.glyph[i][1] = glyph[i][1]; }
    for (int i = 0; i < int(OsdCol::Count); ++i) for (int k = 0; k < 3; ++k) o.pal[i][k] = kOsdPalette[i][k];
    if (graph) { std::memcpy(o.graphA, graph->a, sizeof(o.graphA)); std::memcpy(o.graphScale, graph->scale, sizeof(o.graphScale)); std::memcpy(o.graphStyle, graph->style, sizeof(o.graphStyle)); }
    for (size_t i = 0; i < l.runs.size() && i < size_t(kOsdLabelRuns); ++i) {   // G6: (x, y, first + 2048 x count, right); right > x = on
        const OsdLayout::Run& r = l.runs[i];
        o.runs[i][0] = r.x; o.runs[i][1] = r.y; o.runs[i][2] = float(r.first + 2048 * r.count); o.runs[i][3] = r.right;
    }
}
// P902 (R4b): the filter's FillOsd body for a visible box (osd_picture's PM_P902_LIVE arm and auto_test call the same function).
// graph = the box shows graph A (Stats detail on the SDR draw): the layout gets the graph block, A is built from the live ring
// (OsdGraphLive::Build) and its t3 goes to `t3`; returns true = upload t3. Otherwise the old box exactly, t3 untouched, false (no upload).
// P907: the Stats box's width latch: during one playback the box only grows (the Auto now phrases come and go; any on-screen
// width jump is noticed). Cleared when the reset key changes (OsdGraphLive::resets: new file, seek, resume after a pause, the
// off -> on edge = Basic -> Stats) or the output size changes. Drawing thread only.
struct OsdWidthLatch {
    float w = 0.0f; uint32_t key = ~0u; unsigned ow = 0, oh = 0;
    float Min(uint32_t k, unsigned outW, unsigned outH) {   // the minimum content width for this draw (0 after a reset)
        if (k != key || outW != ow || outH != oh) { w = 0.0f; key = k; ow = outW; oh = outH; }
        return w;
    }
    void Keep(float contentW) { w = std::max(w, contentW); }
};
// G7: the stacked Stats box's data from ONE ring snapshot per build, shared by the stats line (OsdPaceStatsFor, 5 s) and graph 1
// (OsdGraphBuildFrm, 4 s), plus graph 2 (OsdGraphBuildSec on Seconds()); t3 = graph 1 then graph 2 (graph 1's scale[2] == its t3
// count). Throttled: rebuilt at most every throttleMs; otherwise the cached stats, geoms and t3 are reused. The label runs are NOT
// cached (a run's first glyph follows this draw's text): OsdStackLabels runs every draw on the cached stats + geoms (same inputs ->
// same bytes). A reset (live.resets, read before the snapshots), an output height or graph rect change, an empty cache or a clock
// going back forces a rebuild. Drawing thread only.
struct OsdStackSnap {
    bool valid = false; uint32_t key = 0; unsigned h = 0; int64_t builtQpc = 0; float rt[4] = {}, rb[4] = {};
    unsigned builds = 0;   // rebuild count (tests)
    OsdPaceStats pace; OsdGraphBuiltFrm g1; OsdGraphBuiltSec g2; std::vector<OsdGraphGpuCol> t3;
};
constexpr double kOsdStackThrottleMs = 100.0;
template <uint32_t N>
inline const OsdStackSnap& OsdStackSnapFor(OsdStackSnap& c, const OsdGraphLive<N>& live, int64_t nowQpc, double qpcFreq, const float rectTop[4],
                                           const float rectBot[4], unsigned h, double throttleMs = kOsdStackThrottleMs)
{
    const uint32_t key = live.resets.load(std::memory_order_acquire);
    const bool same = c.valid && key == c.key && h == c.h && std::memcmp(c.rt, rectTop, sizeof(c.rt)) == 0 && std::memcmp(c.rb, rectBot, sizeof(c.rb)) == 0;
    if (same && nowQpc >= c.builtQpc && double(nowQpc - c.builtQpc) < throttleMs * qpcFreq / 1000.0) return c;
    const std::vector<OsdFrameSample> s = live.ring.Snapshot(live.base.load(std::memory_order_acquire));
    c.pace = OsdPaceStatsFor(s, nowQpc, qpcFreq, live.which);
    c.g1 = OsdGraphBuildFrm(s, nowQpc, qpcFreq, rectTop, h, 4.0, live.which);
    c.g2 = OsdGraphBuildSec(live.Seconds(), rectBot, h, true);   // G10: the stacked box's graph 2 draws the 0 baseline
    c.t3 = c.g1.t3; c.t3.insert(c.t3.end(), c.g2.t3.begin(), c.g2.t3.end());
    c.valid = true; c.key = key; c.h = h; c.builtQpc = nowQpc; ++c.builds;
    std::memcpy(c.rt, rectTop, sizeof(c.rt)); std::memcpy(c.rb, rectBot, sizeof(c.rb));
    return c;
}
template <uint32_t N>
inline bool OsdCbFillLive(OsdCb& o, const std::vector<std::wstring>& lines, const float glyph[kOsdAtlasGlyphs][2], float atlasW, float cellH,
                          unsigned w, unsigned h, bool right, bool graph, const OsdGraphLive<N>* live, int64_t nowQpc, double qpcFreq,
                          std::vector<OsdGraphGpuCol>& t3, OsdWidthLatch* latch = nullptr, OsdStackSnap* stack = nullptr)
{
    graph = graph && live != nullptr;
    const bool stacked = graph && stack != nullptr;   // G8: the stacked box (the filter); nullptr = graph A (mode 0 + the P902 / P908 rows)
    const uint32_t key = graph ? live->resets.load(std::memory_order_acquire) : 0u;
    float minW = graph && latch ? latch->Min(key, w, h) : 0.0f;   // P907
    if (stacked && stack->valid && stack->key == key) minW = std::max(minW, OsdStatsMinW(stack->pace, glyph, cellH, w, h));   // OSD-M5: cached pace
    auto layout = [&] { return OsdLayoutFor(lines, glyph, cellH, w, h, right, graph ? (stacked ? OsdGraphStackH(h) : OsdGraphBlockH(h)) : 0.0f, minW, stacked); };
    OsdLayout l = layout();
    const OsdStackSnap* c = stacked && l.graphCols > 0 ? &OsdStackSnapFor(*stack, *live, nowQpc, qpcFreq, l.graphA, l.stackBot, h) : nullptr;
    if (c && OsdStatsMinW(c->pace, glyph, cellH, w, h) > l.contentW) {   // OSD-M5: this draw's fresh pace is wider: lay out once more,
        minW = OsdStatsMinW(c->pace, glyph, cellH, w, h); l = layout();      // so the stats line is never left out (G7) for a draw
        c = &OsdStackSnapFor(*stack, *live, nowQpc, qpcFreq, l.graphA, l.stackBot, h);
    }
    if (graph && latch && !l.lines.empty()) latch->Keep(l.contentW);
    if (c) {   // G8: one shared snapshot (OsdStackSnapFor, throttled) + the label runs every draw
        OsdStackLabels(l, glyph, cellH, h, c->pace, c->g1.geom, c->g2.geom);
        OsdCbFill(o, l, glyph, atlasW, cellH, &c->g1.geom, &c->g2.geom);
        t3 = c->t3;
        return !t3.empty();
    }
    if (graph && !stacked && l.graphCols > 0) {
        OsdGraphBuiltA ba = live->Build(nowQpc, qpcFreq, l.graphA, unsigned(l.graphCols), h);
        OsdCbFill(o, l, glyph, atlasW, cellH, &ba.geom);
        t3 = std::move(ba.t3);
        return !t3.empty();
    }
    OsdCbFill(o, l, glyph, atlasW, cellH);
    return false;
}

}   // namespace pm
