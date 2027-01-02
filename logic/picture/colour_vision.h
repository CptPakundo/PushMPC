// logic/picture/colour_vision.h - Colour vision assist, the one home of its numbers and its rule: colours that differ only in what an eye with weak colour vision misses are moved to where it sees
// a difference: red against green lighter or darker and bluer, blue against yellow redder or greener. A grey stays the grey it was.
// From PushFPS 4.9.0 (GPL-3.0-or-later, include/veyra/engine/PushColourVision.h). Daltonization after Fidaner, Lin and Ozguven (2005): what the eye sees by the matrices of Machado, Oliveira and
// Fernandes (2009, severity 1, linear light of BT.709's primaries), and what it loses goes to the channels it still sees. All of that is one matrix over the light: 1 + strength x Shift x (1 - Sees).
// Two things are ours: light outside BT.709's colours is not cut before the matrix, and an SDR picture is decoded by the power the HDR curve has (light.hlsli), not by sRGB's pieces.
// A step over the finished picture, real and made alike, once, before the player's subtitles: each route has it where its last colour change is. The shaders' text of the rule:
// engine/shaders/colour_vision.hlsli. Pure: no OS, no GPU. Contract: tests/contract/colour_vision.cpp
#pragma once
#include <cstdint>
#include "light.h"

namespace pm::vision {

enum class Kind : uint32_t { Off, Red, Green, Blue };   // which colour the eye sees weakly
inline constexpr uint32_t kKinds = 4, kLeast = 25, kMost = 100;   // the strength in percent

struct Wish {
    Kind kind = Kind::Off; uint32_t percent = kMost;
    constexpr bool On() const { return kind != Kind::Off; }
    friend constexpr bool operator==(const Wish& a, const Wish& b) { return a.kind == b.kind && a.percent == b.percent; }
};
// as one number, for the interfaces between our parts: the kind in its low byte, the strength in the next one. 0: off, whatever the strength is
constexpr uint32_t WordOf(const Wish& w) { return w.On() ? uint32_t(w.kind) | w.percent << 8 : 0; }
constexpr Wish WishOf(uint32_t word)
{
    const uint32_t kind = word & 255u, percent = word >> 8 & 255u;
    return kind && kind < kKinds ? Wish{ Kind(kind), percent < kLeast ? kLeast : percent > kMost ? kMost : percent } : Wish{};
}
template <class S> constexpr Wish Asked(const S& s) { return WishOf(s.enable && s.colourVision > 0 ? uint32_t(s.colourVision) | uint32_t(s.colourVisionStrength) << 8 : 0); }   // of the user's settings: none while PushMPC is off as a whole

inline constexpr int kC = 3;   // the channels of a colour
struct Matrix {
    double at[kC][kC];
    static constexpr Matrix Of(const double (&rows)[kC][kC]) { Matrix m{}; for (int y = 0; y < kC; ++y) for (int x = 0; x < kC; ++x) m.at[y][x] = rows[y][x]; return m; }
};
constexpr Matrix operator*(const Matrix& a, const Matrix& b)
{
    Matrix c{};
    for (int y = 0; y < kC; ++y) for (int x = 0; x < kC; ++x) for (int i = 0; i < kC; ++i) c.at[y][x] += a.at[y][i] * b.at[i][x];
    return c;
}
constexpr Matrix Inverse(const Matrix& m)
{
    const auto& a = m.at; Matrix r{};
    for (int y = 0; y < kC; ++y) for (int x = 0; x < kC; ++x) r.at[x][y] = a[(y + 1) % kC][(x + 1) % kC] * a[(y + 2) % kC][(x + 2) % kC] - a[(y + 1) % kC][(x + 2) % kC] * a[(y + 2) % kC][(x + 1) % kC];
    const double d = a[0][0] * r.at[0][0] + a[0][1] * r.at[1][0] + a[0][2] * r.at[2][0];
    for (auto& row : r.at) for (double& v : row) v /= d;
    return r;
}

constexpr double kLight709[kC][kC] = { { 0.6274, 0.3293, 0.0433 }, { 0.0691, 0.9195, 0.0114 }, { 0.0164, 0.0880, 0.8956 } };
inline constexpr Matrix kTo2020 = Matrix::Of(kLight709);   // light of BT.709's primaries as BT.2020's: sdr_curve.hlsli M709to2020
struct Eye { Matrix sees, shift; };   // what is left of a light; where what is lost goes
inline constexpr double kShare = 0.7;   // of what red or blue loses, to each of the two others
inline constexpr Matrix kFromRedAndGreen{ { { 0, 0, 0 }, { kShare, 1, 0 }, { kShare, 0, 1 } } }, kFromBlue{ { { 1, 0, kShare }, { 0, 1, kShare }, { 0, 0, 0 } } };
inline constexpr Eye kEyes[kKinds - 1] = {
    { { { { 0.152286, 1.052583, -0.204868 }, { 0.114503, 0.786281, 0.099216 }, { -0.003882, -0.048116, 1.051998 } } }, kFromRedAndGreen },
    { { { { 0.367322, 0.860646, -0.227968 }, { 0.280085, 0.672501, 0.047413 }, { -0.011820, 0.042940, 0.968881 } } }, kFromRedAndGreen },
    { { { { 1.255528, -0.076749, -0.178779 }, { -0.078411, 0.930809, 0.147602 }, { 0.004733, 0.691367, 0.303900 } } }, kFromBlue } };

// each number a whole count of 2^-20, and each row exactly 1 together: 32 bits hold them as they are, so every form of the step has the same ones. Rounded by each form for itself they would be some
// 1e-8 apart, which beside the brightest light is several codes of a dark channel
constexpr Matrix OnGrid(const Matrix& m)
{
    constexpr double kGrid = 1 << 20; Matrix g{};
    for (int y = 0; y < kC; ++y) { double rest = 1; for (int x = 0; x < kC; ++x) if (x != y) { const double v = m.at[y][x] * kGrid; g.at[y][x] = double(int64_t(v < 0 ? v - 0.5 : v + 0.5)) / kGrid; rest -= g.at[y][x]; } g.at[y][y] = rest; }
    return g;
}
// the whole step over the light of a picture. wide: its primaries are BT.2020's
constexpr Matrix MatrixOf(const Wish& w, bool wide)
{
    Matrix m{ { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
    if (!w.On()) return m;
    const Eye& eye = kEyes[uint32_t(w.kind) - 1]; Matrix lost = m;
    for (int y = 0; y < kC; ++y) for (int x = 0; x < kC; ++x) lost.at[y][x] -= eye.sees.at[y][x];
    const Matrix moved = eye.shift * lost;
    for (int y = 0; y < kC; ++y) for (int x = 0; x < kC; ++x) m.at[y][x] += moved.at[y][x] * w.percent / double(kMost);
    return OnGrid(wide ? kTo2020 * m * Inverse(kTo2020) : m);
}
constexpr bool Wide(Light how) { return how == Light::Pq || how == Light::Hlg; }   // how our pictures are: HDR10's and HLG's are BT.2020, the others BT.709

// as the shaders read it (colour_vision.hlsli SeenApart): the matrix by its rows, and how the picture holds light
struct Numbers { float row[kC][kC + 1]; };
inline Numbers NumbersOf(const Wish& w, Light how)
{
    const Matrix m = MatrixOf(w, Wide(how)); Numbers n{};
    for (int y = 0; y < kC; ++y) { for (int x = 0; x < kC; ++x) n.row[y][x] = float(m.at[y][x]); n.row[y][kC] = float(uint32_t(how)); }
    return n;
}

}  // namespace pm::vision
