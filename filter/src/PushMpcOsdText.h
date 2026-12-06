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
#include <algorithm>
#include <functional>
#include <utility>
#include <string>
#include <vector>

namespace pm {

constexpr int kOsdLineChars = 128;   // per line (the FillOsd cbuffer holds kOsdMaxLines x kOsdLineChars glyphs)
constexpr int kOsdMaxLines = 5;      // Basic: up to 3 (run, versions, change); Detailed: + "Auto now", facts; Detailed + stats passes its own maxLines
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
};
struct OsdVersions { std::wstring pushmpc, engine, engineCore, driver, driverVendor, runtime; };   // runtime: the runtime manifest's version ("veyra-2.2.1-nvidia")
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
struct OsdSeg { std::wstring name, version, tail; bool keep = false; };   // shown as name [version] [tail]; keep: never dropped (the change line's why)
inline std::wstring OsdSegText(const OsdSeg& s, bool withVersion)
{
    std::wstring t = s.name;
    if (withVersion && !s.version.empty()) t += L" " + s.version;
    if (!s.tail.empty()) t += L" " + s.tail;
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
    if (!rtn.empty() && OsdAscii(ver.engine, 64).rfind(rtn, 0) != 0) v.push_back({ L"Veyra", rtn.substr(6), L"" });
    std::wstring e = OsdAscii(ver.engine, 64);
    if (const size_t w = e.find(L" with "); w != std::wstring::npos) e.resize(w);
    if (!e.empty()) {
        // "Veyra 2.2.4" / "PushFPS 4.5.9": the name keeps, the number is the version (dropped first by the width guard)
        const size_t sp = e.find_last_of(L' ');
        const bool num = sp != std::wstring::npos && sp + 1 < e.size() && iswdigit(e[sp + 1]);
        v.push_back(num ? OsdSeg{ e.substr(0, sp), e.substr(sp + 1), L"" } : OsdSeg{ e, L"", L"" });
    }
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
        for (size_t k = 0; k < idx.size(); ++k) t += (k ? sep : std::wstring()) + OsdSegText(segs[idx[k]], idx[k] < versionsUpTo);
        return t;
    };
    auto fits = [&](const std::wstring& t) {
        if (int(t.size()) > maxChars) return false;
        double w = 0; for (wchar_t ch : t) w += advance(ch);
        return w <= maxAdvance;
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
        while (!t.empty() && (t.back() == L' ' || t.back() == L':' || t.back() == 0x00B7)) t.pop_back();
        if (fits(t + L"...")) return t + L"...";
    }
    return {};
}

// why a switch happened, in plain words (one per path in the filter's Auto loop; auto_test pins each)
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
// Detail (WHAT it holds, this enum; registry OsdDetail, wired in a later round). The change line is in every Detail level.
enum class OsdDetail { Basic = 0, Detailed = 1, Stats = 2 };
struct OsdLinesIn {
    std::vector<OsdSeg> run, versions, change;   // Basic (+ change while its window lasts; empty otherwise)
    std::vector<OsdSeg> autoNow, facts;          // Detailed
    std::vector<std::vector<OsdSeg>> stats;      // Detailed + stats
};
inline std::vector<std::vector<OsdSeg>> OsdLinesFor(OsdDetail d, const OsdLinesIn& in)
{
    std::vector<std::vector<OsdSeg>> l = { in.run, in.versions, in.change };
    if (d >= OsdDetail::Detailed) { l.push_back(in.autoNow); l.push_back(in.facts); }
    if (d >= OsdDetail::Stats) for (const auto& s : in.stats) l.push_back(s);
    return l;
}

// every glyph the atlas has (ASCII 32..126, U+00B7, U+2192)
inline bool OsdGlyphsOk(const std::wstring& t)
{
    for (wchar_t ch : t) if (!((ch >= 32 && ch < 127) || ch == 0x00B7 || ch == 0x2192)) return false;
    return true;
}

// ---- the box layout (P814b), shared by FillOsd and the picture tool: top-left, text height 2.2 % of the frame, 1.5 % margin,
// one atlas cell (cellH atlas pixels) per line; the box is as wide as the longest line
constexpr int kOsdAtlasGlyphs = 97;
constexpr int kOsdCbLines = 8;   // the cbuffer's line table (Basic 3, Detailed 5, Detailed + stats up to 8)
inline int OsdGlyphIndex(wchar_t ch) { return ch >= 32 && ch < 127 ? ch - 32 : ch == 0x00B7 ? 95 : ch == 0x2192 ? 96 : ('?' - 32); }
inline float OsdScale(unsigned h, float cellH) { return float(h) * 0.022f / cellH; }
// the widest a line may be, in output pixels (90 % of the width less the margin and the box padding on both sides)
inline double OsdMaxAdvance(unsigned w, unsigned h, float cellH)
{
    const float scale = OsdScale(h, cellH), pad = 0.35f * cellH * scale, margin = float(h) * 0.015f;
    return 0.9 * double(w) - 2.0 * margin - 2.0 * pad;
}
struct OsdGlyphPos { float x; int glyph; };   // start within its line (atlas pixels), atlas glyph
struct OsdLayout {
    float box[4] = {}, text[4] = {};          // box: left, top, right, bottom (output pixels); text: origin x, y, scale, visible
    std::vector<OsdGlyphPos> glyphs;          // all lines, in order
    std::vector<std::pair<int, int>> lines;   // per line: first glyph, count
};
inline OsdLayout OsdLayoutFor(const std::vector<std::wstring>& lines, const float (*glyph)[2], float cellH, unsigned w, unsigned h)
{
    OsdLayout o;
    (void)w;
    float widest = 0.0f;
    for (const auto& l : lines) {
        if (int(o.lines.size()) >= kOsdCbLines) break;
        const int first = int(o.glyphs.size());
        float x = 0.0f;
        for (wchar_t ch : l) {
            if (int(o.glyphs.size()) - first >= kOsdLineChars) break;
            const int g = OsdGlyphIndex(ch);
            o.glyphs.push_back({ x, g });
            x += glyph[g][1];
        }
        widest = std::max(widest, x);
        o.lines.push_back({ first, int(o.glyphs.size()) - first });
    }
    if (o.lines.empty()) return o;
    const float scale = OsdScale(h, cellH), pad = 0.35f * cellH * scale, margin = float(h) * 0.015f;
    o.box[0] = margin; o.box[1] = margin; o.box[2] = margin + 2.0f * pad + widest * scale;
    o.box[3] = margin + float(o.lines.size()) * cellH * scale + 0.6f * pad;
    o.text[0] = margin + pad; o.text[1] = margin + 0.3f * pad; o.text[2] = scale; o.text[3] = 1.0f;
    return o;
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

}   // namespace pm
