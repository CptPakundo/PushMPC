// logic/picture/grain_tiles.h: which pieces of a picture the grain meter looks at, and how they lie in a buffer. Pure; who copies them: engines/grain/feed.h;
// which of them are measured, and when that is enough: grain_film.h.
// A look is three pictures in a row. The pieces are those of the offline reference (grain_meter_ref.cpp --front, P359 tiles.json): 4 x 4 tiles of 512 x 512
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pushmpc::grainmeter {

constexpr int kTile = 512, kGrid = 4, kTiles = kGrid * kGrid, kSlots = 3;

// tile j's top-left corner in a w x h picture (the whole picture is the active area): the 512 tile centred in its cell
// (cell = size / 4), even, clamped into the picture (smaller than 2048: the tiles overlap). False when w or h < 512.
inline bool TileOrigin(int w, int h, int j, int& x, int& y)
{
    if (w < kTile || h < kTile || j < 0 || j >= kTiles) return false;
    auto at = [](int size, int i) {
        const int cell = size / kGrid;
        int o = i * cell + (cell - kTile) / 2;
        if (o < 0) o = 0;
        if (o > size - kTile) o = size - kTile;
        return o & ~1;   // NV12 / P010 copies need even coordinates
    };
    x = at(w, j % kGrid); y = at(h, j / kGrid);
    return true;
}

// ---- P810g: SD pictures are measured as ONE piece = the whole active picture (offline reference P784g s784.py (-> s775.py)).
// IsSd is tested BEFORE the tile path (720x576 passes TileOrigin today). Sizes between SD and 1080p (768x576, 960x540, 1024x576,
// 1280x720) stay on the tile path (orchestrator decision 12-06; the later G-PAR gate includes a 720p clip and extends the SD path to it
// if 720p fails the tile-count floor).
constexpr int kSdMaxW = 720, kSdMaxH = 576, kSdMin = 128;

// SD: both dims within 720 x 576 (720x480, 720x576, letterboxed SD) and at least 128 (a 2x2 cell keeps >= 64 px per side)
inline bool IsSd(int w, int h) { return w >= kSdMin && h >= kSdMin && w <= kSdMaxW && h <= kSdMaxH; }

// SD staging layout: one texture of W x 3H, slot s (0..2) of W x H at row s * H (stride H rows, not s * 2048)
inline int SdSlotRow(int s, int h) { return s * h; }

// centred crop of the largest power of two per (active) dimension: s775.seed_fix p2 + (H - ch) // 2 (not forced even: a CPU crop)
struct Crop { int x = 0, y = 0, w = 0, h = 0; };
inline int Pow2Floor(int n) { int p = 1; while (p * 2 <= n) p *= 2; return p; }
inline Crop Pow2Crop(int w, int h) { const int cw = Pow2Floor(w), ch = Pow2Floor(h); return { (w - cw) / 2, (h - ch) / 2, cw, ch }; }

// SD 2x2 cell of a B x B block at (x, y) of a w x h active rect (s784.py: ((y + B/2) * 2 // H) * 2 + (x + B/2) * 2 // W)
inline int SdLabel(int x, int y, int B, int w, int h) { return ((y + B / 2) * 2 / h) * 2 + (x + B / 2) * 2 / w; }

// active picture of n luma planes (judgedec.active_rect): a row / column is bar if the temporal MAX of its mean is <= black + thr
// (64 + 16 in 10-bit codes, scaled to `bits`: 8-bit 16 + 4), counted only in runs anchored at the frame edge; a whole frame of
// bar-like rows or columns -> the full frame, dark. even: corners rounded inward to even (NV12 / P010 copies); judgedec's raw rect otherwise.
constexpr double kBar = 64.0 + 16.0;   // as dark as a black bar, in 10-bit codes: here, and for the film's memory (grain_film.h)
struct Rect { int y0 = 0, y1 = 0, x0 = 0, x1 = 0; bool dark = false, bars = false; };
template <class T> Rect ActiveRect(const T* const* planes, int n, int w, int h, size_t pitch, int bits, bool even = true)
{
    const double lim = kBar * std::ldexp(1.0, bits - 10);
    std::vector<double> rowMax(size_t(h), -HUGE_VAL), colMax(size_t(w), -HUGE_VAL), colSum(size_t(w), 0.0);
    for (int i = 0; i < n; ++i) {
        std::fill(colSum.begin(), colSum.end(), 0.0);
        for (int y = 0; y < h; ++y) { const T* p = planes[i] + size_t(y) * pitch; double s = 0;
            for (int x = 0; x < w; ++x) { const double v = double(p[x]); s += v; colSum[size_t(x)] += v; }
            rowMax[size_t(y)] = std::max(rowMax[size_t(y)], s / double(w)); }
        for (int x = 0; x < w; ++x) { const double c = colSum[size_t(x)] / double(h); if (c > colMax[size_t(x)]) colMax[size_t(x)] = c; }
    }
    auto run = [&](const std::vector<double>& v, int& a, int& b) {
        a = 0; while (a < int(v.size()) && v[size_t(a)] <= lim) ++a;
        b = int(v.size()); while (b > a && v[size_t(b - 1)] <= lim) --b;
    };
    Rect r; run(rowMax, r.y0, r.y1); run(colMax, r.x0, r.x1);
    if (r.y1 <= r.y0 || r.x1 <= r.x0) return Rect{ 0, h, 0, w, true, false };
    r.bars = r.y0 != 0 || r.y1 != h || r.x0 != 0 || r.x1 != w;
    if (even) { r.y0 = (r.y0 + 1) & ~1; r.x0 = (r.x0 + 1) & ~1; r.y1 &= ~1; r.x1 &= ~1; }
    return r;
}

enum class Sample { U16Codes, P010, NV12 };   // 10-bit codes as u16 (the reference dump) / P010 (codes << 6) / NV12 (8-bit, x 4)

// how the pictures of a stream are measured, in one form for both ways: a small one whole (IsSd, asked first: 720x576 would pass TileOrigin), else its 16
// tiles. A buffer holds one look, its three pictures stacked: BufferW x BufferH samples. Boxes: what to copy of a picture, and where to.
struct Box { int x = 0, y = 0, w = 0, h = 0, toX = 0, toY = 0; };
struct Layout {
    int w = 0, h = 0; Sample fmt = Sample::P010; bool sd = false;
    bool operator==(const Layout&) const = default;
    bool Measured() const { int x, y; return sd ? !((w | h) & 1) : TileOrigin(w, h, 0, x, y); }   // copies need even boxes; under 512 in a direction: no tiles
    int Pieces() const { return sd ? 1 : kTiles; }
    int Every() const { return sd ? kSlots : 2 * kSlots; }   // pictures from one look of a round to the next, as in the references: a small picture has few blocks, so one look follows the other
    int BufferW() const { return sd ? w : kGrid * kTile; }
    int BufferH() const { return kSlots * (sd ? h : kGrid * kTile); }
    int Boxes(int slot, Box (&b)[kTiles]) const
    {
        if (sd) { b[0] = { 0, 0, w, h, 0, SdSlotRow(slot, h) }; return 1; }
        for (int j = 0; j < kTiles; ++j) {
            b[j] = { 0, 0, kTile, kTile, (j % kGrid) * kTile, (slot * kGrid + j / kGrid) * kTile };
            TileOrigin(w, h, j, b[j].x, b[j].y);
        }
        return kTiles;
    }
};
inline Layout LayoutOf(int w, int h, Sample fmt) { return { w, h, fmt, IsSd(w, h) }; }

}   // namespace pushmpc::grainmeter
