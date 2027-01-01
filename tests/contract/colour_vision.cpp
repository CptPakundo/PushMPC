// Module "colour_vision": Colour vision assist (logic/picture/colour_vision.h): its matrices, that two colours the eye takes for one are told apart after it, in SDR and in PQ, that greys stay, and
// the word that carries the wish. The core's pass against the same truth: tests/e2e/egress_contract_test.cpp
#include "logic_test.h"
#include "../../routes/vlc/display/tests/seen_apart.h"

LOGIC_MODULE(colour_vision) {
    using namespace pm; using vision::Kind; using vision::Wish; constexpr Wish off, green{ Kind::Green };
    const auto near = [](const vision::Matrix& a, const vision::Matrix& b, double by) { double d = 0; for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x) d = std::max(d, std::fabs(a.at[y][x] - b.at[y][x])); return d < by; };
    const vision::Matrix one{ { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
    CHECK(near(vision::MatrixOf(off, false), one, 1e-15) && near(vision::MatrixOf(off, true), one, 1e-15) && near(vision::kTo2020 * vision::Inverse(vision::kTo2020), one, 1e-12));
    // typed from a program of its own (numpy) that has the formula written out: what is lost, moved, added
    CHECK(near(vision::MatrixOf(green, false), { { { 1, 0, 0 }, { 0.1628, 0.7250, 0.1122 }, { 0.4547, -0.6454, 1.1907 } } }, 1e-4));
    CHECK(near(vision::MatrixOf(green, true), { { { 1.1356, -0.1819, 0.0462 }, { 0.2877, 0.6036, 0.1087 }, { 0.7717, -0.9482, 1.1765 } } }, 1e-4));
    // each kind's pair (8-bit codes): one colour to that eye, two to others
    const struct { Kind kind; test::Rgb a, b; double most; } pairs[] = { { Kind::Red, { 167, 121, 97 }, { 64, 135, 97 }, 2 }, { Kind::Green, { 167, 107, 99 }, { 64, 146, 95 }, 2 }, { Kind::Blue, { 154, 133, 192 }, { 141, 160, 74 }, 20 } };
    for (const auto& p : pairs) for (const Light how : { Light::Sdr, Light::Pq }) {
        const auto held = [&](test::Rgb v) { for (double& x : v) x = std::pow(x / 255, test::kPower) * (how == Light::Pq ? test::kWhite : 1); if (how == Light::Pq) v = test::Times(vision::kTo2020, v); for (double& x : v) x = test::ShownOf(x, how); return v; };
        const test::Rgb a = held(p.a), b = held(p.b); const auto apart = [&](Kind eye, uint32_t percent) { const Wish w{ percent ? p.kind : Kind::Off, percent }; return test::Apart(test::Seen(test::SeenApart(a, w, how), eye, how), test::Seen(test::SeenApart(b, w, how), eye, how)); };
        const double others = apart(Kind::Off, 0), was = apart(p.kind, 0), half = apart(p.kind, 50), is = apart(p.kind, 100);
        CHECK_MSG(others > 60 && was < p.most && half > was + 10 && is > 60 && is > half, "kind %u, light %u: others see %.1f, this eye %.1f, half %.1f, whole %.1f", uint32_t(p.kind), uint32_t(how), others, was, half, is);
    }
    // the matrices alone keep a grey (the shader hands it on untouched besides): no step of 10 bits is moved
    for (const Kind kind : { Kind::Red, Kind::Green, Kind::Blue }) for (const uint32_t percent : { 25u, 60u, 100u }) for (const bool wide : { false, true }) {
        const vision::Matrix m = vision::MatrixOf({ kind, percent }, wide);
        for (const auto& row : m.at) CHECK_MSG(std::fabs(row[0] + row[1] + row[2] - 1) < 2e-6, "kind %u, %u %%: a grey becomes %.8f of itself", uint32_t(kind), percent, row[0] + row[1] + row[2]);
    }
    // the word: 0 is off; a strength out of range is the nearest there is, an unknown kind is none
    CHECK(vision::WordOf(off) == 0 && vision::WordOf({ Kind::Off, 50 }) == 0 && vision::WishOf(0) == off && vision::WishOf(4u | 100u << 8) == off);
    for (const uint32_t kind : { 1u, 2u, 3u }) for (const uint32_t percent : { 25u, 80u, 100u }) CHECK(vision::WishOf(vision::WordOf({ Kind(kind), percent })) == (Wish{ Kind(kind), percent }));
    CHECK(vision::WishOf(2u | 5u << 8).percent == 25 && vision::WishOf(2u | 200u << 8).percent == 100);
    // as the shaders have it: by rows, and how the picture holds light behind each
    const vision::Numbers n = vision::NumbersOf(green, Light::Pq);
    CHECK(std::fabs(n.row[0][1] + 0.1819f) < 1e-4f && std::fabs(n.row[2][0] - 0.7717f) < 1e-4f && n.row[1][3] == float(uint32_t(Light::Pq)));
}
