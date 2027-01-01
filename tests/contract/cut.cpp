// Module "cut": logic/picture/cut.h: every limit from both sides, the order of the rules, agreement not measured; the rule without motion, on numbers and on pictures.
#include "logic_test.h"
#include <cmath>
#include <vector>
#include "../../logic/picture/cut.h"

LOGIC_MODULE(cut) {
    using namespace pm::cut;
    const auto below = [](float x) { return std::nextafter(x, -1.f); };
    const struct { bool blockRule; float agreement, change; Verdict want; } rows[] = {
        { true, below(0.5f), 0, kBlockRule }, { true, 0.5f, 255, kNone }, { true, 0, 255, kBlockRule },
        { false, below(0.15f), 255, kDisagree }, { false, 0.15f, 255, kNone }, { false, 0, 8, kNone }, { false, 0, std::nextafter(8.f, 9.f), kDisagree },
        { true, NAN, 255, kBlockRule }, { false, NAN, 255, kNone } };
    for (const auto& r : rows) CHECK_EQ(Decide(kPortable, r.blockRule, r.agreement, r.change), r.want);
    // without motion: each limit from both sides, from a pair that is a cut (light of one side: dm / sad)
    const SmallLimits& s = kSmall; const auto over = [](float x) { return std::nextafter(x, 9.f); };
    const struct { const char* id; float sad, unlike, hist16, oneWay, sigA, sigB; bool want; } pairs[] = {
        { "a cut", 0.2f, 1.2f, 0.4f, 0.5f, 0.2f, 0.2f, true }, { "at each limit", s.minChange, s.minUnlike, s.minHistogram, 0.96f, s.plain, s.plain, true }, { "hardly changed", below(s.minChange), 1.2f, 0.4f, 0.5f, 0.2f, 0.2f, false },
        { "as alike as in a movement", 0.2f, below(s.minUnlike), 0.4f, 0.5f, 0.2f, 0.2f, false }, { "the same light in other places", 0.2f, 1.2f, below(s.minHistogram), 0.5f, 0.2f, 0.2f, false }, { "a light", 0.2f, 1.2f, 0.4f, 0.98f, 0.2f, 0.2f, false },
        { "to a plain card, all one way", 0.2f, 0.4f, 0.05f, 1, 0.2f, below(s.plain), true }, { "from one", 0.2f, 0.4f, 0.05f, 1, 0, s.plain, true }, { "one card after another", 0.2f, 1.2f, 1, 1, 0, below(s.plain), false }, { "a card that hardly changes it", below(s.minChange), 1.2f, 0.4f, 1, 0, 0.2f, false } };
    for (const auto& r : pairs) CHECK_MSG(Decide(s, Measures{ .sad = r.sad, .histogram16 = r.hist16, .mrSadN = r.unlike, .meanA = 0, .meanB = r.oneWay * r.sad * 255, .sigA = r.sigA, .sigB = r.sigB }) == r.want, "%s", r.id);
    CHECK(!Decide({ s.minChange, s.minUnlike, s.minHistogram, below(s.maxOneWay), s.plain }, Measures{ .sad = 0.2f, .histogram16 = 1, .mrSadN = 2, .meanB = s.maxOneWay * 0.2f * 255, .sigA = 1, .sigB = 1 }));
    // the same on pictures, at 8 and 10 bits, both ranges, with and without black bars: a box moves over a pattern while the light goes up by a third, or down to a quarter; another shot; black; a small thing alone on black
    struct Shot { int of, box; double gain; };
    const auto draw = [](const Shot& p, int bits, bool full, int bar) {
        constexpr int w = 320, h = 180; std::vector<uint16_t> out(w * h);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            double v = p.of == 0 ? 90 + 40 * std::sin(x * 0.06) * std::cos(y * 0.05) : p.of == 1 ? 120 + 90 * std::cos(x * 0.03 + y * 0.09) : 0;
            if (x >= p.box && x < p.box + 40 && y >= 70 && y < 110) v = 120 + x % 16 * 6;
            v = y < bar || y >= h - bar ? 0 : std::min(255.0, v * p.gain);
            out[size_t(y * w + x)] = uint16_t(std::lround((full ? v : 16 + v * 219 / 255) * (1 << (bits - 8))));
        }
        return out;
    };
    const struct { const char* id; Shot a, b; bool want; } shots[] = { { "a movement", { 0, 40, 1 }, { 0, 60, 1 }, false }, { "a flash while the box moves", { 0, 40, 1 }, { 0, 60, 1.33 }, false }, { "a light goes out", { 0, 40, 1 }, { 0, 60, 0.25 }, false },
        { "another shot", { 0, 40, 1 }, { 1, 60, 1 }, true }, { "a small thing comes on black", { 2, 400, 1 }, { 2, 140, 1 }, false }, { "to black", { 0, 40, 1 }, { 2, 400, 1 }, true } };
    for (const auto& r : shots) for (const int bits : { 8, 10 }) for (const bool full : { false, true }) for (const int bar : { 0, 24 }) {
        const auto a = draw(r.a, bits, full, bar), b = draw(r.b, bits, full, bar);
        CHECK_MSG(SmallPictureCut(a.data(), b.data(), 320, 180, bits, full) == r.want && SmallPictureCut(b.data(), a.data(), 320, 180, bits, full) == r.want, "%s, %d bits, full %d, bars %d", r.id, bits, int(full), bar);
    }
}
