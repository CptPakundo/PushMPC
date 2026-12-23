// A part of the status text as the one picture file Kodi takes as it is, without decoding it: a DDS named "ARGB", which its reader hands to the card as
// rows of B G R A (xbmc/guilib/DDSImage.cpp, GetFormat and ReadFile; the same in 21 and 22). Kodi's blender multiplies by the strength itself.
#pragma once
#include "osd_paint.h"

namespace pm {

// the canvas with clear pixels around it, so that its place and size are whole steps: a player that places pictures in units of its own then does not scale
// them. An empty one: it is on them already
inline OsdCanvas OsdOnGrid(const OsdCanvas& c, int step)
{
    const auto up = [step](int v) { return (v + step - 1) / step * step; };
    OsdCanvas g; g.x = c.x / step * step; g.y = c.y / step * step;
    const int w = up(c.x + c.w) - g.x, h = up(c.y + c.h) - g.y;
    if (g.x == c.x && g.y == c.y && w == c.w && h == c.h) return {};
    g.w = w; g.h = h; g.bgra.resize(size_t(w) * size_t(h) * 4);
    for (int y = 0; y < c.h; ++y) std::memcpy(&g.bgra[(size_t(y + c.y - g.y) * size_t(w) + size_t(c.x - g.x)) * 4], &c.bgra[size_t(y) * size_t(c.w) * 4], size_t(c.w) * 4);
    return g;
}
inline std::vector<uint8_t> OsdDds(const OsdCanvas& c)
{
    constexpr size_t kHead = 128, kHeight = 12, kWidth = 16, kBytes = 20, kFormat = 76, kNamed = 80, kTexture = 108;   // where the file format has them
    constexpr uint32_t kHeadSize = 124;
    const uint32_t bytes = uint32_t(c.w) * uint32_t(c.h) * 4;
    std::vector<uint8_t> f(kHead + bytes);
    const auto word = [&f](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) f[at + size_t(i)] = uint8_t(v >> 8 * i); };
    std::memcpy(f.data(), "DDS ", 4); std::memcpy(&f[84], "ARGB", 4);
    word(4, kHeadSize); word(8, 0x81007);   // these are given: caps, height, width, format, bytes
    word(kHeight, uint32_t(c.h)); word(kWidth, uint32_t(c.w)); word(kBytes, bytes);
    word(kFormat, 32); word(kNamed, 4); word(kTexture, 0x1000);   // the format's size; named by four letters; a texture
    OsdStraight(c, &f[kHead], ptrdiff_t(c.w) * 4);
    for (size_t i = kHead; i < f.size(); i += 4) std::swap(f[i], f[i + 2]);
    return f;
}

}  // namespace pm
