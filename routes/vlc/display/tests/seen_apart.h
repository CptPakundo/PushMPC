// seen_apart.h: Colour vision assist in doubles, the truth the shaders and the matrices are held to (logic/picture/colour_vision.h), and how far apart two lights are: Delta E ITP
// (ITU-R BT.2124), where 1 is what an eye just sees.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include "../../../../logic/hdr/tier.h"   // PQ
#include "../../../../logic/picture/colour_vision.h"

namespace pm::test {

using Rgb = std::array<double, 3>;
inline Rgb Times(const vision::Matrix& m, const Rgb& v) { Rgb o{}; for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x) o[y] += m.at[y][x] * v[x]; return o; }
constexpr double kPower = 2.2, kWhite = 203, kPqTop = 10000;
inline double LightOf(double v, Light how) { return how == Light::Pq ? hdr::PqToNits(v * 4095) : how == Light::Linear ? v : std::pow(std::max(v, 0.0), kPower); }
inline double ShownOf(double l, Light how) { return how == Light::Linear ? l : how == Light::Pq ? hdr::PqOfNits(std::clamp(l, 0.0, kPqTop)) : std::pow(std::clamp(l, 0.0, 1.0), 1 / kPower); }
inline Rgb SeenApart(Rgb v, const vision::Wish& w, Light how)
{
    if (v[0] == v[1] && v[1] == v[2]) return v;
    for (double& x : v) x = LightOf(x, how);
    v = Times(vision::MatrixOf(w, vision::Wide(how)), v);
    for (double& x : v) x = ShownOf(x, how);
    return v;
}
// how far one channel lies from the truth, as a share of the whole range; from: the picture's value before the step. PQ is decoded with 32 bits, where 2413 - 2392 p (the formula's divisor) loses two
// digits: a channel's light is sure to some 3 parts in 100000 of the brightest one beside it (measured: 0.0012 cd/m2 at most, where the true light was below 0.004). What is dark
// only because two bright channels cancel is off by as much, which is several codes there and no light to see. Dark beside dark has no such leave: a black that is raised shows
inline double CodesOff(double got, double truth, const Rgb& from, Light how)
{
    constexpr double kSure = 4e-5, kLight = 0.0015;   // of the brightest channel; cd/m2 at the most
    const double brightest = std::max({ LightOf(from[0], how), LightOf(from[1], how), LightOf(from[2], how) });
    const bool same = how == Light::Pq && std::fabs(LightOf(got, how) - LightOf(truth, how)) < std::min(kSure * brightest, kLight);
    return same ? 0 : std::fabs(got - truth);
}
// what an eye of that kind makes of a picture's value: light of BT.709's primaries, paper white 1
inline Rgb Seen(Rgb v, vision::Kind kind, Light how)
{
    for (double& x : v) x = LightOf(x, how) / (how == Light::Pq ? kWhite : 1);
    if (vision::Wide(how)) v = Times(vision::Inverse(vision::kTo2020), v);
    return kind == vision::Kind::Off ? v : Times(vision::kEyes[uint32_t(kind) - 1].sees, v);
}
inline double Apart(const Rgb& a, const Rgb& b)
{
    const auto itp = [](const Rgb& l) {
        constexpr vision::Matrix lms{ { { 1688 / 4096., 2146 / 4096., 262 / 4096. }, { 683 / 4096., 2951 / 4096., 462 / 4096. }, { 99 / 4096., 309 / 4096., 3688 / 4096. } } },
            ictcp{ { { 0.5, 0.5, 0 }, { 3305 / 4096., -6806.5 / 4096, 3501.5 / 4096 }, { 17933 / 4096., -17390 / 4096., -543 / 4096. } } };   // the second row halved: T
        Rgb e = Times(lms, Times(vision::kTo2020, l)); for (double& x : e) x = hdr::PqOfNits(std::max(x, 0.0) * kWhite);
        return Times(ictcp, e); };
    const Rgb x = itp(a), y = itp(b); double s = 0; for (int i = 0; i < 3; ++i) s += (x[i] - y[i]) * (x[i] - y[i]);
    return 720 * std::sqrt(s);
}

}  // namespace pm::test
