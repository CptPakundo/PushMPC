// TEST ONLY (P384, grain meter step a; no host sets it and it is no user setting): PUSHMPC_TEST_GRAIN_METER=1 makes
// pushcore copy the grain meter's 16 luma tiles of a few source frame triplets per shot into staging textures and read
// them back without waiting (frames later), logging a checksum per tile. No meter maths yet. Unset (or anything but "1"):
// nothing is created and the ingress path is unchanged.
// Layout and schedule as the offline reference (grain_meter_ref.cpp --front, P359 tiles.json): 4 x 4 tiles of 512 x 512,
// tile j = row * 4 + col, each centred in its quarter cell of the picture; triplets centre-1, centre, centre+1 for the
// centres 4, 10, 16, 22 (frames since the shot start). Header-only so the filter's auto_test can check it without a GPU.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pushmpc::grainmeter {

constexpr int kTile = 512, kGrid = 4, kTiles = kGrid * kGrid, kSlots = 3, kTriplets = 4;
constexpr int kCentre[kTriplets] = { 4, 10, 16, 22 };

// the knob's value: on only for exactly "1"
inline bool KnobOn(const char* v) { return v && v[0] == '1' && v[1] == 0; }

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

// frame k since the shot start (0 = the first frame of the shot): its triplet (0..3) and slot in it (0..2), or -1 when
// the frame is not captured
inline int SlotOf(uint64_t k, int& triplet)
{
    for (int t = 0; t < kTriplets; ++t)
        if (k + 1 >= uint64_t(kCentre[t]) && k <= uint64_t(kCentre[t]) + 1) { triplet = t; return int(k + 1 - uint64_t(kCentre[t])); }
    triplet = -1;
    return -1;
}

// ---- P810g (grain SD path R1; header-only, NOTHING calls these yet): SD pictures are measured as ONE unit per triplet = the whole
// active picture, 14 triplets per shot (centres 4, 7, ..., 43: frames 3-5 ... 42-44), offline reference P784g s784.py (-> s775.py).
// IsSd is tested BEFORE the tile path (720x576 passes TileOrigin today). Sizes between SD and 1080p (768x576, 960x540, 1024x576,
// 1280x720) stay on the tile path (orchestrator decision 12-06; the later G-PAR gate includes a 720p clip and extends the SD path to it
// if 720p fails the tile-count floor). TileOrigin, kTriplets, kCentre and SlotOf are unchanged (auto_test pins them; 4K/1080p fnv gates).
constexpr int kSdTriplets = 14, kSdMaxW = 720, kSdMaxH = 576, kSdMin = 128;
constexpr int SdCentre(int t) { return 4 + 3 * t; }

// SD: both dims within 720 x 576 (720x480, 720x576, letterboxed SD) and at least 128 (a 2x2 cell keeps >= 64 px per side)
inline bool IsSd(int w, int h) { return w >= kSdMin && h >= kSdMin && w <= kSdMaxW && h <= kSdMaxH; }

// frame k since the shot start: its SD triplet (0..13) and slot (0..2), or -1 when not captured (frames 3..44 in a row)
inline int SdSlotOf(uint64_t k, int& triplet)
{
    if (k + 1 >= uint64_t(SdCentre(0)) && k <= uint64_t(SdCentre(kSdTriplets - 1)) + 1) { triplet = int((k - 3) / 3); return int((k - 3) % 3); }
    triplet = -1;
    return -1;
}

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
struct Rect { int y0 = 0, y1 = 0, x0 = 0, x1 = 0; bool dark = false, bars = false; };
template <class T> Rect ActiveRect(const T* const* planes, int n, int w, int h, size_t pitch, int bits, bool even = true)
{
    const double lim = (64.0 + 16.0) * std::ldexp(1.0, bits - 10);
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

// FNV-1a 32 over bytes (the checksum the log shows per tile)
inline uint32_t Fnv1a(const uint8_t* p, size_t n, uint32_t h = 2166136261u)
{
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
    return h;
}

}   // namespace pushmpc::grainmeter
