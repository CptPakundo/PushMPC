#pragma once
// The OSD glyph atlas (P814b: factored out of BuildOsdAtlas so the picture tool draws with the very same atlas): Segoe UI
// Semibold, grayscale antialiased, printable ASCII plus the middle dot and the arrow, one row of 48-pixel cells (sampled
// bilinearly: about 1:1 at 4K, 2:1 at 1080p). Out: r8 (width x cellH, one byte per pixel), width, per glyph atlas x and width.
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace pm {

constexpr int kOsdAtlasCellH = 48;
inline bool BuildOsdAtlasBits(std::vector<uint8_t>& r8, int& width, float (*glyph)[2])
{
    const int cellH = kOsdAtlasCellH;
    std::vector<wchar_t> chars;
    for (wchar_t c = 32; c < 127; ++c) chars.push_back(c);
    chars.push_back(0x00B7); chars.push_back(0x2192);
    // P864: the multiplication sign from the font; the dot, the up / down triangles and the busy mark are drawn here (shapes
    // the same on every machine, whatever the installed Segoe UI covers): entries 97..101, as pm::OsdGlyphIndex
    chars.push_back(0x00D7); chars.push_back(0x25CF); chars.push_back(0x25B2); chars.push_back(0x25BC); chars.push_back(0x25D4);
    auto drawn = [](wchar_t c) { return c == 0x25CF || c == 0x25B2 || c == 0x25BC || c == 0x25D4; };
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    HFONT font = CreateFontW(-36, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    std::vector<int> adv(chars.size());
    width = 0;
    // P846: 8 px of empty atlas between glyphs (was 2): with the descent now inside the cell, j's hook (negative left bearing)
    // reached into i's cell and showed as a speck under every "i"
    constexpr int kGap = 8;
    for (size_t i = 0; i < chars.size(); ++i) {
        SIZE sz{}; GetTextExtentPoint32W(dc, drawn(chars[i]) ? L"0" : &chars[i], 1, &sz);
        adv[i] = drawn(chars[i]) ? 26 : std::max(1, int(sz.cx));   // the drawn marks: 26 px (a figure is ~20), room for a 17 px shape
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
        const int top = tm.tmHeight > 0 ? std::clamp(cellH - int(tm.tmHeight), -int(tm.tmInternalLeading), 4) : 4;
        int x = 0;
        for (size_t i = 0; i < chars.size(); ++i) {
            if (!drawn(chars[i])) TextOutW(dc, x + kGap / 2, top, &chars[i], 1);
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

}   // namespace pm
