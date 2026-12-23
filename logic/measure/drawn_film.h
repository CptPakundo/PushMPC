// logic/measure/drawn_film.h - a film nobody has to have: soft waves with a hard bar that move to the right, 4:2:0 with 8 or 10 bits, drawn once. The trials of
// every engine run on it (platform/core/core_trial.h, routes/mpv/engine/side_trial.cpp). Pure
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include "trial.h"

namespace pm::measure {

class DrawnFilm {
public:
    static constexpr uint32_t kDrawn = 8;   // pictures of it, shown to and fro: never a cut
    static constexpr int kPlanes = 3;       // luma and the two colours
    struct Picture { std::vector<uint8_t> plane[kPlanes]; size_t pitch[kPlanes] = {}; };
    // semi: NV12 or P010 (its ten bits at the top of the word), the luma and the colour in plane 0, one after the other; else three planes, ten bits at the bottom
    DrawnFilm(const TrialFilm& f, bool semi)
    {
        constexpr double kAcross = 0.05, kDown = 0.04, kBarEvery = 96, kBarWide = 12; constexpr int kOne = 1024, kMiddle = 126, kWave = 55, kBar = 44, kGrey = 128; constexpr size_t kStep = 8;
        const size_t w = size_t(f.w), h = size_t(f.h), bytes = f.hdr ? 2 : 1; const int shift = semi ? 8 : 2;
        std::vector<int> along(w + kStep * kDrawn), bar(along.size());
        for (size_t x = 0; x < along.size(); ++x) { along[x] = int(kOne * std::sin(double(x) * kAcross)); bar[x] = std::fmod(double(x), kBarEvery) < kBarWide ? kBar : 0; }
        const auto put = [&](std::vector<uint8_t>& p, size_t at, int v) { if (f.hdr) { const uint16_t word = uint16_t(v << shift); std::memcpy(&p[at * 2], &word, sizeof word); } else p[at] = uint8_t(v); };
        for (uint32_t n = 0; n < kDrawn; ++n) {
            Picture& p = pictures_[n]; const size_t off = kStep * (kDrawn - n), colour = semi ? w * h / 2 : (w / 2) * (h / 2);
            p.plane[0].resize((w * h + (semi ? colour : 0)) * bytes); p.pitch[0] = w * bytes;
            if (semi) for (size_t i = 0; i < colour; ++i) put(p.plane[0], w * h + i, kGrey);
            else for (int c = 1; c < kPlanes; ++c) { p.plane[c].resize(colour * bytes); p.pitch[c] = w / 2 * bytes; for (size_t i = 0; i < colour; ++i) put(p.plane[c], i, kGrey); }
            for (size_t y = 0; y < h; ++y) {
                const int down = int(kOne * std::cos(double(y) * kDown));
                for (size_t x = 0; x < w; ++x) put(p.plane[0], y * w + x, kMiddle + along[x + off] * down / kOne * kWave / kOne + bar[x + off]);
            }
        }
    }
    static uint32_t Nth(uint64_t i) { const uint64_t k = i % (2 * kDrawn - 2); return uint32_t(k < kDrawn ? k : 2 * kDrawn - 2 - k); }
    const Picture& At(uint64_t i) const { return pictures_[Nth(i)]; }
private:
    Picture pictures_[kDrawn];
};

}  // namespace pm::measure
