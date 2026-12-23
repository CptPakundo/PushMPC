// logic/picture/grain_lay.h: grain laid over a finished picture: which grain a pixel gets. ONE text for the shader (engine/shaders/grain_back.hlsl) and the C++ engines, as
// grain_math.h is for the removal. The tile and the constants come from grain_back.h.
// The shape is AV1's film grain (AV1 Bitstream & Decoding Process Specification, 7.18.3.5 Add noise synthesis process): the picture is cut into cells of 32 samples, each takes a piece of one
// tile from a random start, two samples run over into the next cell and are blended there; at s times the film's size all of it is s times as large.
#ifdef __cplusplus
#pragma once
#include <cmath>
#include <cstdint>
#define TILE const float*
namespace pm::grain::lay {
using std::sqrt; using uint = uint32_t;
inline float clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
#else
#define TILE StructuredBuffer<float>
#endif
static const int CELL = 32, OVER = 2;        // a cell and what runs over into the next, in film pixels
static const float BLACK = 64.0f, WHITE = 940.0f, RANGE = 876.0f;   // of a luma sample, in 10-bit codes
static const float ROOM = 3.0f;              // a grain reaches three deviations: nearer to black or white it gets smaller, so nothing is cut off and black bars stay black
// the middles of the six luma bands (grain_math.h EDGE1..5)
static const float MIDS[6] = {128.0f, 256.0f, 384.0f, 512.0f, 640.0f, 822.0f};

// a number from a number, every bit of it moved by every bit (the finalizer of MurmurHash3)
inline uint Mix(uint v)
{
    v ^= v >> 16; v *= 0x85ebca6bu; v ^= v >> 13; v *= 0xc2b2ae35u; v ^= v >> 16; return v;
}
// the sample (x, y) of what cell (cx, cy) took from the tile; x and y may run over by `over`
inline float Piece(TILE tile, int cell, int over, uint seed, int cx, int cy, int x, int y)
{
    static const uint ROW = 0x9e3779b9u, HALF = 0xffffu; static const int BITS = 16;
    uint r = Mix(Mix(seed + (uint)cx) ^ ((uint)cy * ROW)), starts = (uint)(cell - over + 1);   // a tile is two cells wide and high
    int ox = (int)(((r & HALF) * starts) >> BITS), oy = (int)(((r >> BITS) * starts) >> BITS);
    return tile[(oy + y) * 2 * cell + ox + x];
}
// one row of cells: at a cell's first `over` samples the one before it runs out (both by the root of their share, so the spread stays)
inline float Across(TILE tile, int cell, int over, uint seed, int cx, int cy, int x, int y)
{
    float g = Piece(tile, cell, over, seed, cx, cy, x, y);
    if (x < over) { float t = ((float)x + 0.5f) / (float)over; g = sqrt(t) * g + sqrt(1.0f - t) * Piece(tile, cell, over, seed, cx - 1, cy, x + cell, y); }
    return g;
}
// the pattern at a pixel, of deviation 1
inline float Pattern(TILE tile, int cell, int over, uint seed, int x, int y)
{
    float per = 1.0f / (float)cell; int cx = (int)(((float)x + 0.5f) * per), cy = (int)(((float)y + 0.5f) * per), qx = x - cx * cell, qy = y - cy * cell;
    float g = Across(tile, cell, over, seed, cx, cy, qx, qy);
    if (qy < over) { float t = ((float)qy + 0.5f) / (float)over; g = sqrt(t) * g + sqrt(1.0f - t) * Across(tile, cell, over, seed, cx, cy - 1, qx, qy + cell); }
    return g;
}
// its deviation at a brightness (10-bit codes): smooth between the bands
inline float Deviation(const float amount[6], float code)
{
    static const int LAST = 5;
    float a = amount[0];
    for (int b = 0; b < LAST; ++b) a += (amount[b + 1] - amount[b]) * clamp((code - MIDS[b]) / (MIDS[b + 1] - MIDS[b]), 0.0f, 1.0f);
    return clamp(a, 0.0f, clamp((code - BLACK < WHITE - code ? code - BLACK : WHITE - code) / ROOM, 0.0f, RANGE));
}
#ifdef __cplusplus
}  // namespace pm::grain::lay
#undef TILE
#endif
