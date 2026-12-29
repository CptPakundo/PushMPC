// Module "osd_paint": contract check of the status box's painter (logic/status/osd_paint.h) and of its ready-made letters
// (logic/status/osd_letters.h, osd_letters_table.h). Pure code: no filter, no GPU. What the filter's shader makes of the canvas:
// routes/dshow/tools/osd_picture.cpp.
#include "logic_test.h"
#include "../../logic/status/status_box.h"
#include "../../platform/os/osd_letters_pc.h"
#include <format>
#include <string>
#include <vector>

using namespace pm;

namespace {
// the stacked box's two graphs with flat data, placed on a layout
struct Flat {
    std::vector<OsdGraphDot> cols; OsdGraphs g;
    explicit Flat(const OsdLayout& lo)
    {
        cols.resize(40); for (size_t i = 0; i < 30; ++i) { cols[i].v = i == 20 ? 30.0f : 14.0f; cols[i].x = lo.graphA[0] + float(i) * (lo.graphA[2] - lo.graphA[0]) / 29.0f; }
        for (size_t i = 30; i < 40; ++i) { cols[i].v = 60.0f; cols[i].x = i == 35 ? 1.0f : 0.0f; }
        g.one = OsdGraphGeomFor(lo.graphA, 35.0f, 14.0f, 30, 1080); g.one.style[3] = 2.0f;
        g.two = OsdGraphGeomFor(lo.stackBot, 72.0f, 1.0f, 10, 1080); g.two.style[3] = 1.0f;
        g.cols = cols;
    }
};
}

LOGIC_MODULE(osd_paint)
{
    auto check = [&](bool ok, const char* what, const std::string& got) { logic_test::Report(lt_counts_, ok, what, __FILE__, __LINE__, ok ? std::string() : got); };
    const OsdLetters ls = OsdLettersFrom(kOsdLetterTable);
#ifdef _WIN32
    {   // Windows' own letters by the same rule: none shows without all its ink (j's hook)
        const OsdLetters& here = OsdLettersHere(); std::string bad;
        for (int i = 0; i < kOsdAtlasGlyphs; ++i) {
            int out = 0; const int x0 = int(here.glyph[i][0]), w = int(here.glyph[i][1]);
            for (int y = 0; y < here.cellH; ++y) for (int x = -4; x < w + 4; ++x) out += x < -1 || x > w ? here.cov[size_t(y) * size_t(here.width) + size_t(x0 + x)] : 0;
            if (out) bad += std::format("{}: {} outside; ", i, out);
        }
        check(bad.empty(), "Windows letters: none reaches out of its cell", bad);
    }
#endif
    {   // the table: every character the box can write, whole, in the cell
        std::string bad;
        for (int i = 0; i < kOsdAtlasGlyphs; ++i) {
            int ink = 0, cut = 0; const int x0 = int(ls.glyph[i][0]), w = int(ls.glyph[i][1]);
            for (int y = 0; y < ls.cellH; ++y) for (int x = -kOsdLetterPad; x < w + kOsdLetterPad; ++x) {
                const int v = ls.cov[size_t(y) * size_t(ls.width) + size_t(x0 + x)];
                ink += v; cut += (y == 0 || y == ls.cellH - 1 || x < -1 || x > w) ? v : 0;
            }
            if (w < 4 || (ink == 0) != (i == 0) || cut) bad += std::format("{}: advance {}, ink {}, at the edge {}; ", i, w, ink, cut);
        }
        if (OsdLetterPack(ls) != kOsdLetterTable) bad += "packed again: not the maker's text";
        check(bad.empty(), "letters table: all 102 characters have ink (the space has none), none is cut at its cell, packed again = the same text", bad);
        const int q = OsdGlyphIndex(L'?'); bool stand = true;
        for (const wchar_t c : { L'é', L'中', L'…', L'\t' }) stand = stand && OsdGlyphIndex(c) == q;
        check(stand && q == '?' - 32, "a character without a letter shows as '?', never as nothing", std::to_string(q));
    }
    {   // the words: one language ships (English); names, reasons and Auto's phrases from their own tables
        std::vector<std::wstring> words;
        for (const uint32_t fam : { uint32_t(kRtx50), uint32_t(0) }) { Gpu gpu; gpu.family = decltype(gpu.family)(fam); for (int m = 0; m < 16; ++m) words.push_back(FgFullName(FgMethod(m), gpu)); }
        for (int u = 0; u < 24; ++u) for (int a = -1; a < (u ? kAnimeSrModels : 0); ++a) words.push_back(SrFullName(Upscaler(u), a));
        for (int w = 0; w <= int(OsdWhy::DeliveryOk); ++w) words.push_back(OsdWhyText(OsdWhy(w)));
        for (int n = 0; n < 32; ++n) words.push_back(OsdNowText({ OsdNow(n), 3, 5, L"live action" }));
        std::string bad; size_t seen = 0;
        for (const auto& w : words) { seen += w.empty() ? 0 : 1; if (!OsdGlyphsOk(w)) { bad += "["; for (wchar_t c : w) bad += c < 128 ? char(c) : '?'; bad += "] "; } }
        check(bad.empty() && seen > 40, "every name, reason and phrase of the status has its letters", bad + std::to_string(seen));
    }
    const std::vector<std::wstring> lines = { L"3x DLSS Frame Generation · 72 fps", OsdColMark(OsdCol::Dim) + L"Versions" + std::wstring(1, kOsdTab) + OsdColMark(OsdCol::Warn) + L"PushMPC 1.0.0 gjpqy" };
    const OsdLayout lo = OsdLayoutFor(lines, ls.glyph, float(ls.cellH), 1920, 1080, false, OsdGraphStackH(1080), 0.0f, true);
    const Flat f(lo);
    for (const OsdInk ink : { OsdInk::Srgb, OsdInk::Pq }) {   // the canvas over a picture = the same box drawn on that picture
        const OsdInks inks = OsdInksOf(ink); const float white = 1.0f - OsdPanelBlack(ink);
        OsdCanvas c; OsdPaint(c, lo, f.g, ls, ink, 1920, 1080);
        int worst = 0, inkPx = 0, graphPx = 0, outside = 0;
        for (const float film : { 0.0f, 0.4f, 1.0f })
            for (int y = 0, hint = 0; y < c.h; ++y, hint = 0) for (int x = 0; x < c.w; ++x) {
                const float px = float(c.x + x) + 0.5f, py = float(c.y + y) + 0.5f; const uint8_t* o = &c.bgra[(size_t(y) * size_t(c.w) + size_t(x)) * 4];
                const OsdAt at = OsdAtPixel(lo, f.g, ls, px, py, hint);
                if (at.what == OsdAt::Outside) { outside += o[0] + o[1] + o[2] + o[3]; continue; }
                inkPx += at.cov > 0.99f; graphPx += at.what != OsdAt::Text && o[1] > 60;
                float want[3] = { film * white, film * white, film * white }; OsdOverPanel(at, f.g, inks, px, py, want);
                for (int k = 0; k < 3; ++k) worst = std::max(worst, int(std::fabs(float(o[2 - k]) + (1.0f - float(o[3]) / 255.0f) * film * 255.0f - want[k] * 255.0f) + 0.5f));
            }
        check(worst <= 2 && inkPx > 500 && graphPx > 500 && outside == 0 && c.x == int(lo.box[0]) && c.x + c.w == int(std::ceil(lo.box[2])),
              ink == OsdInk::Pq ? "canvas in the PQ signal: laid over black, mid and white = the box drawn there" : "canvas in SDR: laid over black, mid and white = the box drawn there",
              std::format("worst {} / 255, full ink {} px, graph {} px, outside {}", worst, inkPx, graphPx, outside));
    }
    {   // painted fast = painted pixel by pixel, byte for byte: both outputs, both corners, both inks, the box in two parts
        OsdGraphLive<> live; int64_t t = 0;
        for (int i = 0; i < 900; ++i) { OsdFrameSample s; t += i % 41 ? 138889 + (i * 7919 % 3000) : 520000; s.qpc = s.presentQpc = t; s.targetUs = 13889; s.kind = i % 3 ? kOsdFrGen : kOsdFrReal; s.flags = i % 97 ? 0 : kOsdFlDropped; live.Feed(s, 1e7, true); }
        std::string bad; size_t seen = 0;
        for (const auto& [h, right, ink] : { std::tuple{ 1080u, false, OsdInk::Srgb }, std::tuple{ 2160u, true, OsdInk::Pq }, std::tuple{ 719u, true, OsdInk::Srgb } }) {
            const unsigned w = h * 16 / 9; const OsdInks inks = OsdInksOf(ink); const OsdTwo two(ink);
            OsdStackSnap snap; const OsdStackSnap* data = nullptr; OsdLayout box = OsdStackedLayout(lines, ls.glyph, float(ls.cellH), w, h, right, live, t, 1e7, nullptr, snap, data);
            const OsdGraphs g{ data->g1.geom, data->g2.geom, data->t3 };
            OsdCanvas c, top, low; OsdPaint(c, box, g, ls, ink, w, h); OsdPaint(top, box, g, ls, ink, w, h, 0, int(box.graph[1])); OsdPaint(low, box, g, ls, ink, w, h, int(box.graph[1]));
            std::vector<uint8_t> slow(c.bgra.size()), parts = top.bgra; parts.insert(parts.end(), low.bgra.begin(), low.bgra.end());
            for (int y = 0, hint = 0; y < c.h; ++y, hint = 0) for (int x = 0; x < c.w; ++x) {
                const float px = float(c.x + x) + 0.5f, py = float(c.y + y) + 0.5f; const OsdAt at = OsdAtPixel(box, g, ls, px, py, hint);
                if (at.what == OsdAt::Outside) continue;
                float q[6]; two.Bare(q); OsdOverPanel(at, g, inks, px, py, q); OsdOverPanel(at, g, inks, px, py, q + kOsdRgb);
                two.Put(q, &slow[(size_t(y) * size_t(c.w) + size_t(x)) * 4]);
            }
            size_t off = 0, at = 0; for (size_t i = 0; i < slow.size(); ++i) if (slow[i] != c.bgra[i]) { off ? void() : void(at = i / 4); ++off; }
            seen += slow.size();
            if (off || parts != c.bgra || box.runs.size() < 6) bad += std::format("{}p: {} bytes differ, the first at {},{} of {}x{}, parts {}, labels {}; ", h, off, at % size_t(c.w), at / size_t(c.w), c.w, c.h, parts == c.bgra, box.runs.size());
        }
        check(bad.empty() && seen > 4000000, "painted fast = painted pixel by pixel, whole and in two parts", bad + std::to_string(seen));
    }
    for (const OsdInk ink : { OsdInk::Srgb, OsdInk::Pq }) {   // laid in the film's own light = the same box drawn on the film's panel, whole and at rest
        const OsdInks inks = OsdInksOf(ink); OsdCanvas c; OsdPaint(c, lo, f.g, ls, ink, 1920, 1080); float worst = 0; size_t seen = 0;
        const OsdUnder u = OsdUnderOf(ink);
        for (const float light : { 1.0f, kStatusRest }) {
            OsdCanvas d = c; if (light < 1) OsdDim(d, ink, light);
            const float s = light == 1 ? 1.0f : ink == OsdInk::Pq ? OsdPqOetfF(light * 0.0203f) / inks.c[0][0] : std::pow(light, 1 / 2.2f);
            for (int y = 0, hint = 0; y < c.h; ++y, hint = 0) for (int x = 0; x < c.w; ++x) {
                const float px = float(c.x + x) + 0.5f, py = float(c.y + y) + 0.5f; const OsdAt at = OsdAtPixel(lo, f.g, ls, px, py, hint);
                const float film[3] = { float(x % 11) / 10.0f, 0.3f, float(y % 7) / 6.0f }; float want[3] = { film[0], film[1], film[2] }, got[3] = { film[0], film[1], film[2] };
                if (at.what != OsdAt::Outside) { OsdPanelled(u, ink, want); float bare[3]; std::copy_n(want, 3, bare); OsdOverPanel(at, f.g, inks, px, py, want); for (int k = 0; k < 3; ++k) want[k] = bare[k] + (want[k] - bare[k]) * s; ++seen; }
                OsdLaid(u, ink, &d.bgra[(size_t(y) * size_t(d.w) + size_t(x)) * 4], got);
                for (int k = 0; k < 3; ++k) worst = std::max(worst, std::fabs(got[k] - want[k]) * 255.0f);
            }
        }
        check(worst <= 2.0f && seen > 100000, ink == OsdInk::Pq ? "laid in the film's light, PQ: the box as drawn on the film's panel" : "laid in the film's light, SDR: the box as drawn on the film's panel", std::format("worst {:.2f} / 255, {} px", worst, seen));
    }
    for (const OsdInk ink : { OsdInk::Srgb, OsdInk::Pq }) {   // at rest: the box as it was, and what is written on it still readable over any film, laid in its light and by a player's blender
        const bool pq = ink == OsdInk::Pq; const std::vector<std::wstring> two = { L"MMMM", OsdColMark(OsdCol::Dim) + L"MMMM" };
        const OsdLayout l2 = OsdLayoutFor(two, ls.glyph, float(ls.cellH), 3840, 2160, false); const OsdUnder u = OsdUnderOf(ink);
        OsdCanvas full; OsdPaint(full, l2, {}, ls, ink, 3840, 2160); OsdCanvas rest = full; OsdDim(rest, ink, kStatusRest);
        size_t bare = 0, moved = 0; const uint8_t* at[2][3] = {};   // [full, rest][the bare box, the text, a label]
        for (int y = 0, hint = 0; y < full.h; ++y, hint = 0) for (int x = 0; x < full.w; ++x) {
            const size_t i = (size_t(y) * size_t(full.w) + size_t(x)) * 4; const OsdAt a = OsdAtPixel(l2, {}, ls, float(full.x + x) + 0.5f, float(full.y + y) + 0.5f, hint);
            if (a.cov == 0) { ++bare; moved += std::memcmp(&full.bgra[i], &rest.bgra[i], 4) != 0; }
            const int what = a.what != OsdAt::Text ? -1 : a.cov == 0 ? 0 : a.cov < 0.999f ? -1 : a.col == int(OsdCol::Dim) ? 2 : 1;
            if (what >= 0) { at[0][what] = &full.bgra[i]; at[1][what] = &rest.bgra[i]; }
        }
        const auto light = [&](const uint8_t* q, float film, bool blender) {   // of the text white
            float c[3] = { film, film, film }; if (blender) for (int k = 0; k < 3; ++k) c[k] = float(q[2 - k]) / 255 + (1 - float(q[3]) / 255) * film; else OsdLaid(u, ink, q, c);
            const float w[3] = { pq ? 0.2627f : 0.2126f, pq ? 0.6780f : 0.7152f, pq ? 0.0593f : 0.0722f }; float s = 0;
            for (int k = 0; k < 3; ++k) s += w[k] * (pq ? OsdPqEotfF(c[k]) * kOsdPqNits / kOsdWhiteNits : std::pow(c[k] / kOsdPalette[0][0], kOsdGamma));
            return s;
        };
        float least[2][3] = { { 99, 99, 99 }, { 99, 99, 99 } }; const bool found = at[0][0] && at[0][1] && at[0][2];
        if (found) for (int r = 0; r < 2; ++r) for (const bool blender : { false, true }) for (int f = 0; f <= 50; ++f) for (int c = 1; c < 3; ++c)
            least[r][c] = std::min(least[r][c], (light(at[r][c], float(f) / 50, blender) + 0.05f) / (light(at[r][0], float(f) / 50, blender) + 0.05f));   // WCAG 2: 4.5 for text, 3 the least for any
        check(found && bare > 1000 && moved == 0, pq ? "at rest, PQ: the box keeps every byte" : "at rest, SDR: the box keeps every byte", std::format("{} of {} moved", moved, bare));
        check(std::fabs(least[0][1] - 13.1f) < 0.3f && least[1][1] >= 4.5f && least[1][2] >= 3.0f && least[1][1] < 0.6f * least[0][1],
              pq ? "at rest, PQ: the text and its labels are dimmed and readable over any film" : "at rest, SDR: the text and its labels are dimmed and readable over any film",
              std::format("least contrast: full {:.2f} and {:.2f}, at rest {:.2f} and {:.2f}", least[0][1], least[0][2], least[1][1], least[1][2]));
    }
    {   // the fixed shares stand where the panel in the film's light ends on a white picture; there the bare canvas is that share
        std::string bad;
        for (const OsdInk ink : { OsdInk::Srgb, OsdInk::Pq }) {
            const OsdUnder u = OsdUnderOf(ink); float w[3] = { 1.0f, 1.0f, 1.0f }; OsdPanelled(u, ink, w);
            if (std::fabs(1.0f - w[1] - OsdPanelBlack(ink)) >= 0.005f || std::fabs(u.bare - OsdPanelBlack(ink)) > 1.0f / 255.0f) bad += std::format("ink {}: {} bare {}; ", int(ink), w[1], u.bare);
        }
        check(bad.empty(), "panel: the fixed shares are its cap, two decimals", bad);
    }
    {   // every strength with every colour it can hold, as a blender with straight alpha takes it: multiplied again it is the canvas
        OsdCanvas c; c.w = 256; c.h = 256; c.bgra.resize(size_t(c.w) * c.h * 4); const ptrdiff_t row = 1040; std::vector<uint8_t> s(size_t(c.h) * row, 7);
        for (int a = 0; a < 256; ++a) for (int v = 0; v < 256; ++v) { uint8_t* p = &c.bgra[(size_t(a) * 256 + v) * 4]; p[0] = uint8_t(std::min(v, a)); p[1] = 0; p[2] = uint8_t(a); p[3] = uint8_t(a); }
        OsdStraight(c, s.data(), row); int off = 0;
        for (int a = 0; a < 256; ++a) for (int v = 0; v < 256; ++v) {
            const uint8_t* p = &c.bgra[(size_t(a) * 256 + v) * 4]; const uint8_t* q = &s[size_t(a * row) + size_t(v) * 4];
            off += q[3] != a || (q[0] * a + 127) / 255 != p[2] || q[1] != 0 || (q[2] * a + 127) / 255 != p[0];
        }
        check(off == 0 && s[1024] == 7, "straight colours: multiplied again they are the canvas, every strength and colour", std::to_string(off));
    }
    {   // painted only when something changed
        OsdPainter p; Flat g(lo); OsdLayout l2 = lo;
        auto paint = [&](OsdInk ink = OsdInk::Srgb, unsigned h = 1080) { return p.Paint(l2, g.g, ls, ink, 1920, h); };
        const bool first = paint(), again = paint();
        g.cols[5].v += 1.0f; const bool graph = paint();
        l2.glyphs[2].glyph += 1; const bool word = paint();
        const bool ink = paint(OsdInk::Pq), same = paint(OsdInk::Pq), clip = paint(OsdInk::Pq, 60);
        const int h60 = p.canvas.y + p.canvas.h;
        l2 = {}; const bool gone = paint();
        check(first && !again && graph && word && ink && !same && clip && h60 == 60 && gone && p.canvas.w == 0 && !paint(),
              "painter: a word, a graph point, the ink or the output's size paint anew, the same box does not; no lines = no canvas; never past the output",
              std::format("{}{}{}{}{}{}{} {} {}", first, again, graph, word, ink, same, clip, h60, gone));
    }
}
