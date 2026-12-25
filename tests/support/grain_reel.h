// tests/support/grain_reel.h: a drawn film of several scenes, for what the grain meter knows of a film (logic/picture/grain_film.h): luma alone, 10-bit codes, small enough to be
// measured whole. Waves everywhere hold the meter's motion search; wide hills under them change by more than the cut's rule allows when the camera is whipped. Each scene has a grain,
// a light, a speed of its own
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace grain_reel {
inline constexpr int kW = 448, kH = 320;
inline constexpr double kBlack = 64;
struct Scene { int pictures; double grain = 0, light = 500, speed = 0; int fade = 0; bool black = false; };   // grain: its deviation in codes; speed: pixels a picture; fade: pictures the light takes to come up
using Reel = std::vector<Scene>;
inline int Pictures(const Reel& r) { int n = 0; for (const Scene& s : r) n += s.pictures; return n; }
inline std::vector<uint16_t> Draw(const Reel& r, int picture)   // the same numbers every time
{
    int n = picture; size_t at = 0; while (at + 1 < r.size() && n >= r[at].pictures) n -= r[at++].pictures;
    const Scene& s = r[at]; std::vector<uint16_t> out(size_t(kW) * kH, uint16_t(kBlack)); if (s.black) return out;
    std::mt19937_64 noise(910000 + uint64_t(picture)); std::normal_distribution<double> grain(0.0, 1.0);
    const double up = s.fade > n ? double(n) / s.fade : 1, turn = 2.4 * double(at);   // every scene has its own hills
    std::vector<double> across(kW), hill(kW), down(kH), slope(kH);
    for (int x = 0; x < kW; ++x) { const double u = x - s.speed * n; across[size_t(x)] = 30 * std::sin(u / 8); hill[size_t(x)] = std::sin(0.04 * u + turn); }
    for (int y = 0; y < kH; ++y) { down[size_t(y)] = 30 * std::sin(y / 8.0); slope[size_t(y)] = 90 * std::cos(0.03 * y + turn); }
    for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) {
        const double clean = kBlack + up * (s.light - kBlack + across[size_t(x)] + down[size_t(y)] + hill[size_t(x)] * slope[size_t(y)]);
        out[size_t(y) * kW + size_t(x)] = uint16_t(std::clamp(std::rint(clean + (s.grain > 0 ? up * s.grain * grain(noise) : 0)), kBlack, 940.0)); }
    return out;
}
}  // namespace grain_reel
