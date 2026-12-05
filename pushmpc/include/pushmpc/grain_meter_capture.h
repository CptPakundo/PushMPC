// TEST ONLY (P384, grain meter step a; no host sets it and it is no user setting): PUSHMPC_TEST_GRAIN_METER=1 makes
// pushcore copy the grain meter's 16 luma tiles of a few source frame triplets per shot into staging textures and read
// them back without waiting (frames later), logging a checksum per tile. No meter maths yet. Unset (or anything but "1"):
// nothing is created and the ingress path is unchanged.
// Layout and schedule as the offline reference (grain_meter_ref.cpp --front, P359 tiles.json): 4 x 4 tiles of 512 x 512,
// tile j = row * 4 + col, each centred in its quarter cell of the picture; triplets centre-1, centre, centre+1 for the
// centres 4, 10, 16, 22 (frames since the shot start). Header-only so the filter's auto_test can check it without a GPU.
#pragma once
#include <cstddef>
#include <cstdint>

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

// FNV-1a 32 over bytes (the checksum the log shows per tile)
inline uint32_t Fnv1a(const uint8_t* p, size_t n, uint32_t h = 2166136261u)
{
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
    return h;
}

}   // namespace pushmpc::grainmeter
