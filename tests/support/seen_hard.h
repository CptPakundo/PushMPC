// tests/support/seen_hard.h: the colours that are hardest for Colour vision assist: those of which one channel all but cancels out, where a rounding of the brightest light is several codes of a dark one. Every
// `step`th colour there is, and for each every luma within a few codes of where a channel's new light is none; between them a coarse grid of all the others
#pragma once
#include <algorithm>
#include <array>
#include <vector>
#include "../../logic/picture/vision_film.h"
#include "../../routes/vlc/display/tests/seen_apart.h"

namespace pm::test {

using Codes = std::array<int, 3>;   // Y', Cb, Cr
inline std::vector<Codes> HardColours(const vision::Film& f, int bits, int step)
{
    constexpr int kValues = 1 << 14, kRound = 4, kCoarse = 8, kGrid = 16; const YuvCodes c = CodesOf(f.codes.range, bits); const ChromaShare s = ChromaShareOf(f.codes.matrix); const vision::Matrix m = vision::MatrixOf(f.wish, vision::Wide(f.light));
    std::vector<double> light(kValues + 1); for (int i = 0; i <= kValues; ++i) light[size_t(i)] = LightOf(double(i) / kValues, f.light);
    std::vector<Codes> all; const int black = int(c.black), white = int(c.black + c.luma), low = int(c.mid - c.chroma / 2), high = int(std::min(c.mid + c.chroma / 2, c.most));
    for (int u = low; u <= high; u += step) for (int v = low; v <= high; v += step) {
        if (u == int(c.mid) && v == int(c.mid)) continue;
        const double cb = (u - c.mid) / c.chroma, cr = (v - c.mid) / c.chroma; double last[3] = {}; int done = black - 1;
        for (int y = black; y <= white; y += kCoarse) {
            const double l = (y - c.black) / c.luma, in[3] = { l + s.rv * cr, l + s.gu * cb + s.gv * cr, l + s.bu * cb }; bool turns = false;
            for (int i = 0; i < 3; ++i) { double is = 0; for (int k = 0; k < 3; ++k) is += m.at[i][k] * light[size_t(std::clamp(in[k], 0.0, 1.0) * kValues)]; turns |= y > black && (is > 0) != (last[i] > 0); last[i] = is; }
            for (int at = std::max(done + 1, y - kCoarse - kRound); turns && at <= std::min(white, y + kRound); ++at) all.push_back({ done = at, u, v });
        }
    }
    for (int i = 0; i <= kGrid; ++i) for (int j = 0; j <= kGrid; ++j) for (int k = 0; k <= kGrid; ++k) if (2 * j != kGrid || 2 * k != kGrid) all.push_back({ black + (white - black) * i / kGrid, low + (high - low) * j / kGrid, low + (high - low) * k / kGrid });
    return all;
}

}  // namespace pm::test
