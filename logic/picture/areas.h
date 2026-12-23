// logic/picture/areas.h: "Areas left alone": up to four boxes of the film picture that generated frames fill from the real picture before them.
// What the setting says (Read, Of) and how much of a pixel a box covers (Weight), once for every engine: a pixel's weight is the larger of this
// one and the logo lock's. Pure, plain C++17: no GPU type, no state; only Text and Words allocate. Contract: tests/contract/areas.cpp.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pm::areas {

#include "area_weight.hlsli"   // AreaWeight: the one text of a box's edge, the shader's too

inline constexpr int kMost = 4, kWhole = 1000;   // the most boxes; the picture's width or height in an Area's unit (a tenth of a percent)
struct Area {
    uint16_t left = 0, top = 0, right = 0, bottom = 0;
    constexpr bool Valid() const { return left < right && right <= kWhole && top < bottom && bottom <= kWhole; }   // else: no box
    constexpr bool operator==(const Area& o) const { return left == o.left && top == o.top && right == o.right && bottom == o.bottom; }
};
using List = std::array<Area, kMost>;
constexpr bool Any(const List& l) { for (const Area& a : l) if (a.Valid()) return true; return false; }

// the Areas row's values (schema/settings.json areas): Mine = the AreaList row
enum Pick { Off, TopLeft, TopRight, BottomLeft, BottomRight, Mine };
inline constexpr std::string_view kCorners[] = { "TopLeft", "TopRight", "BottomLeft", "BottomRight" };   // Pick - 1
inline constexpr uint16_t kCornerW = 200, kCornerH = 150;   // a corner's box, 20 x 15 %: a prior, not measured; the user's own box fits it
constexpr Area Corner(int pick) {
    const bool right = pick == TopRight || pick == BottomRight, bottom = pick == BottomLeft || pick == BottomRight;
    const uint16_t x = right ? kWhole - kCornerW : 0, y = bottom ? kWhole - kCornerH : 0;
    return { x, y, uint16_t(x + kCornerW), uint16_t(y + kCornerH) };
}

// percent with at most one decimal, from the front of t, in tenths; -1: no such number
constexpr int Tenths(std::string_view& t) {
    constexpr int kBase = 10; int v = 0; size_t i = 0;
    while (i < t.size() && v <= kWhole && t[i] >= '0' && t[i] <= '9') v = v * kBase + (t[i++] - '0');
    if (!i) return -1;
    v *= kBase;
    if (i < t.size() && t[i] == '.') { if (++i == t.size() || t[i] < '0' || t[i] > '9') return -1; v += t[i++] - '0'; }
    t.remove_prefix(i);
    return v;
}
constexpr bool Same(std::string_view a, std::string_view b) {   // any case, ASCII
    const auto low = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) if (low(a[i]) != low(b[i])) return false;
    return true;
}
// the AreaList text: pieces between ';', each a corner's word (any case) or left,top,width,height; "" = no box; nullopt = refused whole
constexpr std::optional<List> Read(std::string_view text) {
    List out{};
    for (int n = 0; !text.empty(); ++n) {
        if (n == kMost) return std::nullopt;
        const size_t end = text.find(';');
        std::string_view t = text.substr(0, end);
        text = end == text.npos ? std::string_view{} : text.substr(end + 1);
        int corner = 0;
        for (int c = TopLeft; c < Mine; ++c) if (Same(t, kCorners[c - 1])) corner = c;
        if (corner) { out[size_t(n)] = Corner(corner); continue; }
        int v[4]{};
        for (int k = 0; k < 4; ++k) {
            if (k && (t.empty() || t.front() != ',')) return std::nullopt;
            if (k) t.remove_prefix(1);
            if ((v[k] = Tenths(t)) < 0) return std::nullopt;
        }
        if (!t.empty() || v[0] + v[2] > kWhole || v[1] + v[3] > kWhole || !v[2] || !v[3]) return std::nullopt;
        out[size_t(n)] = { uint16_t(v[0]), uint16_t(v[1]), uint16_t(v[0] + v[2]), uint16_t(v[1] + v[3]) };
    }
    return out;
}
// a box as a piece of that text
inline std::string Text(const Area& a)
{
    std::string t;
    for (const int v : { int(a.left), int(a.top), a.right - a.left, a.bottom - a.top }) t += (t.empty() ? "" : ",") + std::to_string(v / 10) + (v % 10 ? "." + std::to_string(v % 10) : "");
    return t;
}
// the boxes the two rows ask for; a text Read refuses is none (Asked says so)
constexpr List Of(int pick, std::string_view mine) {
    if (pick == Mine) return Read(mine).value_or(List{});
    return pick > Off && pick < Mine ? List{ Corner(pick) } : List{};
}

// what the two rows ask an engine for; unread: My areas, and Read refuses the text
struct Wish {
    List boxes{}; bool unread = false;
    constexpr bool operator==(const Wish& o) const { for (size_t i = 0; i < boxes.size(); ++i) if (!(boxes[i] == o.boxes[i])) return false; return unread == o.unread; }
};
constexpr Wish Asked(int pick, std::string_view mine) { return { Of(pick, mine), pick == Mine && !Read(mine) }; }
// ... and what the log says of it, once when an engine opens; "" where nothing was asked for
inline constexpr std::string_view kUnread = "areas left alone: no area could be read from the setting: added frames are not changed";
inline std::string Words(const Wish& w)
{
    int n = 0; for (const Area& a : w.boxes) n += a.Valid();
    return w.unread ? std::string(kUnread) : n ? "areas left alone: " + std::to_string(n) : std::string();
}

// the soft edge inside a box, in pixels: 2 at 1080 lines, growing with the output's height, at most the engine's 64
inline constexpr float kFeatherMost = 64, kLinesAPixel = 540;   // growing with the height: a prior, not measured
constexpr float Feather(uint32_t height) { return std::min(kFeatherMost, float(height) / kLinesAPixel); }
static_assert(int(kAreaUnit) == kWhole);
// how much of the pixel with its centre at (x, y) belongs to the box, 0..1 (area_weight.hlsli)
constexpr float Weight(float x, float y, uint32_t width, uint32_t height, float feather, const Area& a) {
    return a.Valid() ? AreaWeight(x, y, float(width), float(height), feather, a.left, a.top, a.right, a.bottom) : 0;
}
constexpr float Weight(float x, float y, uint32_t width, uint32_t height, float feather, const List& l) {
    float w = 0;
    for (const Area& a : l) w = std::max(w, Weight(x, y, width, height, feather, a));
    return w;
}
// the cells a box touches in a grid of w x h over the picture (pixels are such cells too), with `around` more on each side
struct Cells { uint32_t x0, y0, x1, y1; };
constexpr Cells Touched(const Area& a, uint32_t w, uint32_t h, uint32_t around = 0) {
    const auto lo = [&](uint32_t side, uint32_t n) { const uint32_t c = side * n / kWhole; return c > around ? c - around : 0; };
    const auto hi = [&](uint32_t side, uint32_t n) { return std::min(n, (side * n + kWhole - 1) / kWhole + around); };
    return { lo(a.left, w), lo(a.top, h), hi(a.right, w), hi(a.bottom, h) };
}
// a mask of w x h cells gives back what it has in and around the boxes
constexpr void Clear(uint8_t* mask, uint32_t w, uint32_t h, uint32_t around, const List& l) {
    for (const Area& a : l) if (a.Valid())
        for (Cells c = Touched(a, w, h, around); c.y0 < c.y1; ++c.y0) for (uint32_t x = c.x0; x < c.x1; ++x) mask[size_t(c.y0) * w + x] = 0;
}

}  // namespace pm::areas
