#pragma once
// The status box's letters: one strip of coverage (0..255) with every character the box can write (OsdGlyphsOk; a character outside is
// drawn as '?', OsdGlyphIndex) in cells of one height. One size serves every output: the painter samples it at the output's scale,
// about 1:1 at 4K and 2:1 at 1080p. Two sources make the same strip: the system's font (platform/os/osd_letters_pc.h, which also picks
// the source) and the table here, for systems without one. Pure.
#include "osd_letters_table.h"
#include "osd_text.h"
#include <cstdint>
#include <cstring>
#include <vector>

namespace pm {

constexpr int kOsdAtlasCellH = 48;
struct OsdLetters {
    int width = 0, cellH = 0;                    // the strip; 0 = no letters
    std::vector<uint8_t> cov;                    // width x cellH, rows top down
    float glyph[kOsdAtlasGlyphs][2] = {};        // per character: x in the strip, advance
    float At(float u, float v) const             // bilinear, clamped, texel centres at +0.5, as the shader's sampler
    {
        const float x = u - 0.5f, y = v - 0.5f, fx = x - std::floor(x), fy = y - std::floor(y);
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        auto t = [&](int xx, int yy) { return float(cov[size_t(std::clamp(yy, 0, cellH - 1)) * size_t(width) + size_t(std::clamp(xx, 0, width - 1))]) / 255.0f; };
        return (t(x0, y0) * (1 - fx) + t(x0 + 1, y0) * fx) * (1 - fy) + (t(x0, y0 + 1) * (1 - fx) + t(x0 + 1, y0 + 1) * fx) * fy;
    }
};
// The table's text (osd_letters_table.h), the characters in OsdGlyphIndex order, each closed by ';': the advance, then the cell's
// pixels row by row, kOsdLetterPad columns more on both sides; one sign each, 64 steps; '*' n = the pixel before n times more.
constexpr int kOsdLetterPad = 4, kOsdLetterTop = 63, kOsdLetterRun = 3;   // the highest sign's value; the shortest repeat worth its two signs
constexpr const char* kOsdLetterSigns = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
inline std::string OsdLetterPack(const OsdLetters& l)
{
    std::string o;
    for (int i = 0; i < kOsdAtlasGlyphs; ++i) {
        const int adv = int(l.glyph[i][1]), x0 = int(l.glyph[i][0]) - kOsdLetterPad, w = adv + 2 * kOsdLetterPad, n = w * l.cellH;
        auto at = [&](int p) { return (l.cov[size_t(p / w) * size_t(l.width) + size_t(x0 + p % w)] * kOsdLetterTop + 255 / 2) / 255; };
        o += kOsdLetterSigns[adv];
        for (int p = 0, r; p < n; p += r + 1) {
            for (r = 0; p + r + 1 < n && r < kOsdLetterTop && at(p + r + 1) == at(p);) ++r;
            if (r < kOsdLetterRun) r = 0;
            o += kOsdLetterSigns[at(p)];
            if (r) { o += '*'; o += kOsdLetterSigns[r]; }
        }
        o += ';';
    }
    return o;
}
inline OsdLetters OsdLettersFrom(const char* table)
{
    OsdLetters l; l.cellH = kOsdAtlasCellH;
    auto sign = [](char c) { const char* p = c ? std::strchr(kOsdLetterSigns, c) : nullptr; return p ? int(p - kOsdLetterSigns) : 0; };
    const char* from[kOsdAtlasGlyphs] = {};
    for (int i = 0; i < kOsdAtlasGlyphs; ++i) {
        const int adv = *table && *table != ';' ? sign(*table++) : 0;
        from[i] = table; while (*table && *table != ';') ++table;
        if (*table) ++table;
        l.glyph[i][0] = float(l.width + kOsdLetterPad); l.glyph[i][1] = float(adv); l.width += adv + 2 * kOsdLetterPad;
    }
    l.cov.assign(size_t(l.width) * size_t(l.cellH), 0);
    for (int i = 0; i < kOsdAtlasGlyphs; ++i) {
        const int x0 = int(l.glyph[i][0]) - kOsdLetterPad, w = int(l.glyph[i][1]) + 2 * kOsdLetterPad; int p = 0; uint8_t v = 0;
        auto put = [&] { if (p < w * l.cellH) l.cov[size_t(p / w) * size_t(l.width) + size_t(x0 + p % w)] = v; ++p; };
        for (const char* s = from[i]; *s && *s != ';'; ++s) {
            if (*s == '*' && s[1]) { for (int r = sign(*++s); r > 0; --r) put(); }
            else { v = uint8_t((sign(*s) * 255 + kOsdLetterTop / 2) / kOsdLetterTop); put(); }
        }
    }
    return l;
}

}   // namespace pm
