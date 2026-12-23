#pragma once
// The status box's letters on this system: OsdLettersHere(), the one call for every route. Windows draws them with GDI as it always
// did: Segoe UI Semibold, grayscale antialiased, one row of 48-pixel cells; everywhere else, or when GDI fails, the ready-made table.
// The same GDI code makes that table from an open font (osd_picture --letters), so both sources have one shape and one line box.
#include "../../logic/status/osd_letters.h"
#include "win.h"

namespace pm {

#ifdef _WIN32
#pragma comment(lib, "gdi32.lib")
// face: null = the status box's own Segoe UI. A named face is for the table's maker: it must be there itself with every character but
// the drawn marks (GDI swaps a missing font without a word), and an arrow it lacks is drawn too.
inline bool BuildOsdAtlasBits(std::vector<uint8_t>& r8, int& width, float (*glyph)[2], const wchar_t* face = nullptr)
{
    const int cellH = kOsdAtlasCellH;
    std::vector<wchar_t> chars;
    for (wchar_t c = 32; c < 127; ++c) chars.push_back(c);
    chars.push_back(0x00B7); chars.push_back(0x2192);
    // P864: the multiplication sign from the font; the dot, the up / down triangles and the busy mark are drawn here (shapes
    // the same on every machine, whatever the installed Segoe UI covers): entries 97..101, as pm::OsdGlyphIndex
    chars.push_back(0x00D7); chars.push_back(0x25CF); chars.push_back(0x25B2); chars.push_back(0x25BC); chars.push_back(0x25D4);
    bool arrow = false;
    auto drawn = [&arrow](wchar_t c) { return c == 0x25CF || c == 0x25B2 || c == 0x25BC || c == 0x25D4 || (arrow && c == 0x2192); };
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    HFONT font = CreateFontW(-36, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face ? face : L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    if (face) {
        wchar_t got[LF_FACESIZE] = {}; GetTextFaceW(dc, LF_FACESIZE, got);
        std::vector<WORD> at(chars.size()); GetGlyphIndicesW(dc, chars.data(), int(chars.size()), at.data(), GGI_MARK_NONEXISTING_GLYPHS);
        bool all = _wcsicmp(got, face) == 0;
        for (size_t i = 0; i < chars.size(); ++i) if (at[i] == 0xFFFF) { arrow = arrow || chars[i] == 0x2192; all = all && drawn(chars[i]); }
        if (!all) { SelectObject(dc, oldFont); DeleteObject(font); DeleteDC(dc); return false; }
    }
    std::vector<int> adv(chars.size()), in(chars.size());   // in: how far right of its cell's start a letter is drawn
    width = 0;
    // P846: 8 px of empty atlas between glyphs (was 2): with the descent now inside the cell, j's hook (negative left bearing)
    // reached into i's cell and showed as a speck under every "i"
    constexpr int kGap = 8;
    for (size_t i = 0; i < chars.size(); ++i) {
        SIZE sz{}; GetTextExtentPoint32W(dc, drawn(chars[i]) ? L"0" : &chars[i], 1, &sz);
        adv[i] = chars[i] == 0x2192 && arrow ? 36 : drawn(chars[i]) ? 26 : std::max(1, int(sz.cx));   // the drawn marks: 26 px (a figure is ~20), room for a 17 px shape
        if (ABC b{}; !drawn(chars[i]) && GetCharABCWidthsW(dc, chars[i], chars[i], &b)) {
            // only the advance is shown, so a letter that reaches out of it (j's hook) gets a wider one around all its ink
            in[i] = b.abcA < -1 ? -b.abcA : 0; adv[i] += in[i] + (b.abcC < -1 ? -b.abcC : 0);
        }
        width += adv[i] + kGap;
    }
    BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(bi.bmiHeader); bi.bmiHeader.biWidth = width; bi.bmiHeader.biHeight = -cellH;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bmp && bits) {
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        std::memset(bits, 0, size_t(width) * cellH * 4);
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
        // P846: the cell is the line box, so the glyphs' descent (g, y, p) must end inside it: at y = 4 a 36 px Segoe UI
        // (tmHeight ~48-49) ran past the 48-row cell. Bottom-align the font's full height (at most 4 down; up into the
        // internal leading, which ASCII never inks, when the font is taller than the cell)
        TEXTMETRICW tm{}; GetTextMetricsW(dc, &tm);
        // a named font keeps the cell's last row free: ink there would be a cut letter (the contract row looks)
        const int top = tm.tmHeight > 0 ? std::clamp(cellH - int(tm.tmHeight) - (face ? 1 : 0), -int(tm.tmInternalLeading), 4) : 4;
        int x = 0;
        for (size_t i = 0; i < chars.size(); ++i) {
            if (!drawn(chars[i])) TextOutW(dc, x + kGap / 2 + in[i], top, &chars[i], 1);
            glyph[i][0] = float(x + kGap / 2); glyph[i][1] = float(adv[i]);
            x += adv[i] + kGap;
        }
        GdiFlush();
        r8.assign(size_t(width) * cellH, 0);
        for (size_t p = 0; p < r8.size(); ++p) r8[p] = static_cast<const uint8_t*>(bits)[p * 4 + 2];
        // P864: the drawn marks, 4 x 4 supersampled coverage, centred on the middle of a capital (baseline - 0.36 em)
        const float em = 36.0f, cy = float(top + (tm.tmAscent > 0 ? int(tm.tmAscent) : 38)) - 0.36f * em;
        for (size_t i = 0; i < chars.size(); ++i) {
            if (!drawn(chars[i])) continue;
            const wchar_t c = chars[i];
            const float cx = glyph[i][0] + 0.5f * float(adv[i]);
            auto inside = [&](float px, float py) {
                const float dx = px - cx, dy = py - cy;
                if (c == 0x25CF) return dx * dx + dy * dy <= 7.2f * 7.2f;                           // dot, radius 0.2 em
                if (c == 0x25B2 || c == 0x25BC) {                                                     // triangles: 17 px wide, 15 px high
                    const float t = c == 0x25B2 ? (dy + 7.5f) / 15.0f : (7.5f - dy) / 15.0f;          // 0 at the tip, 1 at the base
                    return t >= 0.0f && t <= 1.0f && std::fabs(dx) <= 8.5f * t;
                }
                if (c == 0x2192)                                                                      // arrow: a 28 px shaft, the head's two strokes
                    return (std::fabs(dy) <= 1.8f && dx >= -14.0f && dx <= 12.0f) || (std::fabs(dy) <= 9.0f && std::fabs(14.0f - dx - std::fabs(dy) - 2.4f) <= 2.4f);
                const float r2 = dx * dx + dy * dy;                                                   // busy: a ring with its top-right quarter filled
                return (r2 <= 8.0f * 8.0f && r2 >= 6.0f * 6.0f) || (r2 <= 8.0f * 8.0f && dx >= 0.0f && dy <= 0.0f);
            };
            for (int yy = 0; yy < cellH; ++yy)
                for (int xx = int(glyph[i][0]); xx < int(glyph[i][0]) + adv[i]; ++xx) {
                    int n = 0;
                    for (int sy = 0; sy < 4; ++sy) for (int sx = 0; sx < 4; ++sx) n += inside(float(xx) + (sx + 0.5f) / 4.0f, float(yy) + (sy + 0.5f) / 4.0f);
                    if (n) r8[size_t(yy) * width + xx] = uint8_t(std::min(255, n * 255 / 16));
                }
        }
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
        ok = true;
    }
    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteDC(dc);
    return ok;
}
#endif
// the letters this system draws with, made at the first call and kept
inline const OsdLetters& OsdLettersHere()
{
    static const OsdLetters here = [] {
#ifdef _WIN32
        OsdLetters l;
        if (BuildOsdAtlasBits(l.cov, l.width, l.glyph)) { l.cellH = kOsdAtlasCellH; return l; }
#endif
        return OsdLettersFrom(kOsdLetterTable);
    }();
    return here;
}

}   // namespace pm
