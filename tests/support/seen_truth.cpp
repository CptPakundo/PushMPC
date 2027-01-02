// seen_truth <width> <height> <bits> <without.yuv> <with.yuv> <kind 1 to 3> <percent> <matrix> <transfer 1|16|18> <range 1|2>: two raw planar 4:2:0 films, without Colour vision assist and with it: is each picture
// of the second one the first's, changed once (seen_film.h)? For a host that is tested in another language (tests/e2e/vs_seen_test.py)
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <vector>
#include "seen_film.h"

int main(int argc, char** argv)
{
    constexpr int kWords = 11; if (argc != kWords) { std::printf("seen_truth <width> <height> <bits> <without.yuv> <with.yuv> <kind 1 to 3> <percent> <matrix> <transfer 1|16|18> <range 1|2>\n"); return 2; }
    const auto word = [&](int i) { return std::atoi(argv[i]); }; const int w = word(1), h = word(2), bits = word(3), cw = (w + 1) / 2, ch = (h + 1) / 2, bytes = bits > 8 ? 2 : 1;
    pm::FilmColour is; is.matrix = word(8); is.transfer = word(9); is.range = word(10); const pm::vision::Film f = pm::vision::FilmOf({ pm::vision::Kind(word(6)), uint32_t(word(7)) }, is);
    std::FILE *const a = std::fopen(argv[4], "rb"), *const b = std::fopen(argv[5], "rb"); std::vector<uint8_t> was(size_t(w * h + 2 * cw * ch) * size_t(bytes)), now = was; pm::test::SeenOff all; bool whole = a && b;
    const auto at = [&](const std::vector<uint8_t>& v) { return [&, w, cw](int plane, int x, int y) { const size_t i = plane ? size_t(w * h + (plane - 1) * cw * ch + y * cw + x) : size_t(y * w + x); return bytes > 1 ? v[2 * i] | v[2 * i + 1] << 8 : int(v[i]); }; };
    while (whole) { const bool one = std::fread(was.data(), 1, was.size(), a) == was.size(), two = std::fread(now.data(), 1, now.size(), b) == now.size(); whole = one == two; if (!one || !two) break; all.Add(pm::test::Against(w, h, bits, f, at(was), at(now))); }
    if (a) std::fclose(a); if (b) std::fclose(b);
    std::printf("%d pictures, off %.2f codes, moved by %.1f, %d greys%s\n", all.pictures, all.off, all.moved, all.greys, whole ? "" : ", not as many in both"); return whole && all.pictures && all.Right() ? 0 : 1;
}
