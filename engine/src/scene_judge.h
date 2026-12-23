// scene_judge.h: the self-test's little film and the one judge of a method's answer (part_selftest.cpp gives both kinds of method this film).
// Pure, no GPU (tests/contract/scene_judge.cpp). What is asked: is it a picture of what went in, and of the right moment? The film is known at
// every point and moment, so the answer is compared with the film itself. Likeness is a correlation: an upscaler, Neural Rendering and a change
// to HDR may move brightness and contrast, none of them may move the picture.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

namespace pushmpc::selftest {
inline constexpr uint32_t kWidth = 1280, kHeight = 720;   // of the film
inline constexpr double kStepPixels = 8.0;                // it moves to the right, from picture to picture
// 0 to 1, for one place of a grid and no other: no row of these repeats
inline double chance(double column, double row)
{
    constexpr uint32_t kColumn = 374761393u, kRow = 668265263u, kMix = 1274126177u, kMost = 0xFFFFu;
    uint32_t h = uint32_t(int32_t(column)) * kColumn + uint32_t(int32_t(row)) * kRow;
    h = (h ^ h >> 13) * kMix;
    return ((h ^ h >> 16) & kMost) / double(kMost + 1);
}
// the film at a point and a moment (0 = its first picture, 0.5 = halfway to the next): soft hills and hard bars. Nothing in it repeats: in a film that does, an
// optical flow may follow the next repeat instead, and a method that trusts it shows a wrong picture (DLSS-G's performance mode, RTX 5090, 2026-12-17: 19.1 dB, here 62.0)
inline double scene(double x, double y, double moment)
{
    constexpr double kHill = 48.0, kBarEvery = 96.0, kBarWide = 12.0, kDark = 0.2, kHigh = 0.5, kBar = 0.25;
    const double at = x - kStepPixels * moment, column = std::floor(at / kHill), row = std::floor(y / kHill), bar = std::floor(at / kBarEvery);
    const auto soft = [](double t) { return t * t * (1 + 2 * (1 - t)); };
    const double across = soft(at / kHill - column), down = soft(y / kHill - row);
    const auto level = [&](double r) { return std::lerp(chance(column, r), chance(column + 1, r), across); };
    const double into = at - bar * kBarEvery - chance(bar, -1) * (kBarEvery - kBarWide);   // each bar has a place of its own
    return kDark + kHigh * std::lerp(level(row), level(row + 1), down) + (into >= 0 && into < kBarWide ? kBar : 0.0);
}
// what a method shows that finds no movement: the two pictures around the moment, laid over each other
inline double blend(double x, double y, double moment)
{
    const double before = std::floor(moment), part = moment - before;
    return scene(x, y, before) * (1 - part) + scene(x, y, before + 1) * part;
}
struct Look {
    std::string wrong;                          // "" = the picture that was due
    double mean = 0, likeness = 0, off = 0;     // off: pixels of the film it stands beside its place
};
inline constexpr double kDarkest = 0.05, kFlattest = 0.02;   // the film's own mean is near 0.48 and its spread near 0.13: below these it is no picture of it
inline constexpr double kAlike = 0.9;                        // measured on an RTX 5090: 16 methods, 0.969 to 1.000; noise and an upside-down light are near 0 and below
inline constexpr double kBeside = kStepPixels / 4;           // nearer to its place than to a neighbour's, half a step off; the same methods: 0 to 1 pixel
// light: w x h values, a picture of the film at `moment`
inline Look judge(const std::vector<float>& light, uint32_t w, uint32_t h, double moment)
{
    constexpr double kReach = 12.0, kFine = 0.5;             // how far, and how finely, its place is looked for
    constexpr uint32_t kColumns = 3, kRows = 16, kEdge = 48; // film pixels between two looks (3: no divisor of the step), and what a moving edge may spoil
    Look r;
    double sum = 0, squares = 0;
    for (const float v : light) { sum += v; squares += double(v) * v; }
    const double n = double(light.size()), spread = n ? std::sqrt(std::max(0.0, squares / n - sum / n * (sum / n))) : 0.0;
    r.mean = n ? sum / n : 0.0;
    if (!(r.mean > kDarkest)) { r.wrong = std::format("its picture is black (mean {:.3f})", r.mean); return r; }
    if (!(spread > kFlattest)) { r.wrong = std::format("its picture is one colour (mean {:.3f}, spread {:.3f})", r.mean, spread); return r; }
    r.likeness = -1;
    const auto alikeTo = [&](const auto& film) {
        double a = 0, b = 0, aa = 0, bb = 0, ab = 0, looks = 0;
        for (uint32_t y = kEdge; y < kHeight - kEdge; y += kRows) for (uint32_t x = kEdge; x < kWidth - kEdge; x += kColumns) {
            const double is = light[size_t(y) * h / kHeight * w + size_t(x) * w / kWidth], due = film(double(x), double(y));
            a += is; b += due; aa += is * is; bb += due * due; ab += is * due; ++looks;
        }
        const double both = std::sqrt(std::max(1e-12, (looks * aa - a * a) * (looks * bb - b * b)));
        return (looks * ab - a * b) / both;
    };
    for (double off = -kReach; off <= kReach; off += kFine) {
        const double alike = alikeTo([&](double x, double y) { return scene(x - off, y, moment); });
        if (alike > r.likeness) { r.likeness = alike; r.off = off; }
    }
    // Nearer to the blend than to the truth: asked first, for a blend with a little noise is less like the truth than kAlike. The film moves 8 pixels, so the two lie
    // far apart (a blend is 0.92 like the truth): a right picture of it, also of a method that moves things only a little wrong, cannot fail here. For a film that
    // hardly moves the question would have no answer
    const double mixed = moment != std::floor(moment) ? alikeTo([&](double x, double y) { return blend(x, y, moment); }) : -1;
    if (mixed > kAlike && mixed > r.likeness) r.wrong = "its picture is a plain blend of its two neighbours: it found no movement";
    else if (!(r.likeness > kAlike)) r.wrong = std::format("its picture is not the one that went in (likeness {:.3f})", r.likeness);
    else if (std::abs(r.off) > kBeside) r.wrong = std::format("its picture is of another moment: {:+.1f} pixels beside its place, one picture is {:.0f}", r.off, kStepPixels);
    return r;
}
}  // namespace pushmpc::selftest
