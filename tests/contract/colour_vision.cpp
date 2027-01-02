// Module "colour_vision": Colour vision assist (logic/picture/colour_vision.h): its matrices, that two colours the eye takes for one are told apart after it, in SDR and in PQ, that greys stay, and
// the word that carries the wish. The core's pass against the same truth: tests/e2e/egress_contract_test.cpp
#include "logic_test.h"
#include "../../engines/nvidia-linux/nvl_auto.h"
#include "../../engines/portable/vision_rows.h"
#include "../../routes/vlc/display/tests/seen_apart.h"
#include "../support/hlsl_text.h"
#include "../support/seen_hard.h"

PM_EXACT_FLOAT_BEGIN
namespace pm::hlsl {
#define precise
#include "../../engine/shaders/seen_sure.hlsli"
#undef precise
}  // namespace pm::hlsl
PM_EXACT_FLOAT_END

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

// the processor's way over a 4:2:0 picture against the truth: every colour there is in steps, four lumas to a block, planar and interleaved, in place and into another one; greys to the bit
LOGIC_MODULE(vision_rows) {
    using namespace pm; using vision::Kind; using vision::Wish;
    for (const Light how : { Light::Sdr, Light::Pq, Light::Hlg }) for (double v = 0; v <= 1; v += 1 / 64.) {   // a value as light and back, as the truth has it
        const double one = how == Light::Pq ? 1 : WholeOf(how); CHECK_MSG(std::fabs(ToLight(v, how) / one / std::max(test::LightOf(v, how), 1e-9) - (v > 0)) < 1e-6 && std::fabs(ToShown(ToLight(v, how), how) - v) < 1e-6, "light %u, value %.3f", uint32_t(how), v); }
    struct Row { YuvColour codes; Light light; int bits, shift, step; } const rows[] = {
        { { 1, 1 }, Light::Sdr, 8, 0, 1 }, { { 1, 1 }, Light::Sdr, 8, 0, 2 }, { { 6, 1 }, Light::Sdr, 8, 0, 1 }, { { 1, 2 }, Light::Sdr, 8, 0, 1 }, { { 1, 1 }, Light::Sdr, 10, 0, 1 }, { { 9, 1 }, Light::Pq, 10, 6, 2 }, { { 9, 1 }, Light::Hlg, 10, 0, 1 }, { { 9, 1 }, Light::Pq, 12, 0, 1 } };
    constexpr int kSide = 17, w = 2 * kSide * kSide - 1, h = 2 * 15 - 1;   // odd: blocks of two pixels and of one at the edges
    for (const Row& r : rows) for (const Kind kind : { Kind::Red, Kind::Green, Kind::Blue }) for (const uint32_t percent : { 25u, 100u }) {
        const YuvCodes c = CodesOf(r.codes.range, r.bits); const int cw = (w + 1) / 2, ch = (h + 1) / 2, bytes = r.bits > 8 ? 2 : 1, pad = 3; const double scale = 1 << (r.bits - 8);
        struct Picture { std::vector<uint16_t> y, u, v; }; Picture in{ std::vector<uint16_t>(size_t(w * h)), std::vector<uint16_t>(size_t(cw * ch)), std::vector<uint16_t>(size_t(cw * ch)) };
        for (int y = 0; y < ch; ++y) for (int x = 0; x < cw; ++x) {
            const auto chroma = [&](int i) { return uint16_t(std::clamp(c.mid + c.chroma * (i - kSide / 2) / (kSide - 1), 0.f, c.most)); };   // the middle one is no colour
            in.u[size_t(y * cw + x)] = chroma(x % kSide); in.v[size_t(y * cw + x)] = chroma(x / kSide);
            for (int k = 0; k < 4; ++k) if (const int px = 2 * x + (k & 1), py = 2 * y + (k >> 1); px < w && py < h) in.y[size_t(py * w + px)] = uint16_t(std::clamp(c.black + c.luma * y / (ch - 1) + float(scale) * float(5 * k - 7), 0.f, c.most));
        }
        const size_t yPitch = size_t(w + pad) * size_t(bytes), cPitch = size_t(cw * r.step + pad) * size_t(bytes); constexpr uint8_t kFree = 0xA5;   // behind each row: nobody's
        std::vector<uint8_t> from(yPitch * size_t(h) + cPitch * size_t(ch) * 2, kFree), to = from;
        const auto planes = [&](auto* p) { auto* const u = p + yPitch * size_t(h); return vision::PlanesOf<std::remove_pointer_t<decltype(p)>>{ p, ptrdiff_t(yPitch), u, r.step == 2 ? u + bytes : u + cPitch * size_t(ch), ptrdiff_t(cPitch), r.step }; };
        const auto sample = [&](auto* plane, ptrdiff_t pitch, int x, int y) { return plane + pitch * y + x * bytes; };
        const auto put = [&](uint8_t* at, unsigned v) { v <<= r.shift; std::memcpy(at, &v, size_t(bytes)); }; const auto get = [&](const uint8_t* at) { unsigned v = 0; std::memcpy(&v, at, size_t(bytes)); return v >> r.shift; };
        const auto f = planes(from.data()); const auto t = planes(to.data());
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) put(sample(f.luma, f.lumaPitch, x, y), in.y[size_t(y * w + x)]);
        for (int y = 0; y < ch; ++y) for (int x = 0; x < cw; ++x) { put(sample(f.u, f.chromaPitch, x * r.step, y), in.u[size_t(y * cw + x)]); put(sample(f.v, f.chromaPitch, x * r.step, y), in.v[size_t(y * cw + x)]); }
        const Wish wish{ kind, percent }; const vision::Rows seen({ r.codes, r.light, r.bits, r.shift }, 2); const auto was = from;
        seen({ f.luma, f.lumaPitch, f.u, f.v, f.chromaPitch, f.step }, t, w, h, wish); CHECK(from == was); seen(f, w, h, wish); CHECK_MSG(from == to, "in place it is another picture");
        double worstY = 0, worstC = 0, moved = 0; int greys = 0, free = 0;
        for (int y = 0; y < ch; ++y) for (int x = 0; x < cw; ++x) {
            test::Block b{ {}, 0, double(in.u[size_t(y * cw + x)]), double(in.v[size_t(y * cw + x)]) }; const uint8_t* at[4]{};
            for (int py = 2 * y; py < std::min(h, 2 * y + 2); ++py) for (int px = 2 * x; px < std::min(w, 2 * x + 2); ++px) { at[b.n] = sample(t.luma, t.lumaPitch, px, py); b.y[b.n++] = in.y[size_t(py * w + px)]; }
            const test::Block want = test::SeenApart(b, c, r.codes.matrix, wish, r.light); const bool grey = b.u == c.mid && b.v == c.mid;
            for (int i = 0; i < b.n; ++i) { const double is = get(at[i]); worstY = std::max(worstY, std::fabs(is - want.y[i])); moved = std::max(moved, std::fabs(is - b.y[i])); greys += grey && is != b.y[i]; }
            const double u = get(sample(t.u, t.chromaPitch, x * r.step, y)), v = get(sample(t.v, t.chromaPitch, x * r.step, y)); worstC = std::max({ worstC, std::fabs(u - want.u), std::fabs(v - want.v) }); greys += grey && (u != b.u || v != b.v);
        }
        for (int y = 0; y < h; ++y) for (int i = w * bytes; i < int(yPitch); ++i) free += to[size_t(y) * yPitch + size_t(i)] != kFree;
        for (int y = 0; y < ch; ++y) for (int i = cw * r.step * bytes; i < int(cPitch); ++i) free += to[yPitch * size_t(h) + size_t(y) * cPitch + size_t(i)] != kFree;
        const double most = std::max(1.0, scale / 4);   // a code of 8 or 10 bits; of more bits a code of 10
        CHECK_MSG(worstY < most && worstC < most && moved > 5 * scale && !greys && !free, "%d bit, matrix %d, range %d, light %u, kind %u, %u %%: off by %.2f codes of luma, %.2f of colour, moved up to %.0f, %d greys, %d bytes behind the rows", r.bits, r.codes.matrix, r.codes.range, uint32_t(r.light), uint32_t(kind), percent, worstY, worstC, moved, greys, free);
        if (percent == 100) std::printf("colour vision assist on the processor: %d bit, light %u, kind %u: %.2f codes of luma, %.2f of colour off\n", r.bits, uint32_t(r.light), uint32_t(kind), worstY, worstC);
    }
}

// the hardest colours (tests/support/seen_hard.h): one channel all but cancels out. With 10 bits of PQ some ten of two million go wrong without the precise way, so there every fourth is asked. The processor's step, and the shader's text for such a PQ pixel, each within a code of the truth
LOGIC_MODULE(vision_hard) {
    using namespace pm; using vision::Kind; constexpr int kStep = 12, kFine = 4; struct Row { int matrix; Light light; } const rows[] = { { 6, Light::Pq }, { 9, Light::Pq }, { 9, Light::Hlg }, { 1, Light::Sdr } };
    for (const Row& r : rows) for (const int bits : { 8, 10 }) {
        double rowsOff = 0, sureOff = 0; size_t colours = 0;
        for (const Kind kind : { Kind::Red, Kind::Green, Kind::Blue }) for (const uint32_t percent : { 50u, 100u }) {
            vision::Film f; f.wish = { kind, percent }; f.codes = { r.matrix, YuvColour::kLimited }; f.light = r.light; const YuvCodes c = CodesOf(f.codes.range, bits); const auto hard = test::HardColours(f, bits, bits == 8 ? kStep / 4 : r.light == Light::Pq ? kFine : kStep); const int n = int(hard.size()); colours += hard.size();
            std::vector<uint16_t> y(size_t(4 * n)), u(hard.size()), v(hard.size()); for (int i = 0; i < n; ++i) { for (const int at : { 2 * i, 2 * i + 1, 2 * (n + i), 2 * (n + i) + 1 }) y[size_t(at)] = uint16_t(hard[size_t(i)][0]); u[size_t(i)] = uint16_t(hard[size_t(i)][1]); v[size_t(i)] = uint16_t(hard[size_t(i)][2]); }
            const auto run = [&](auto one) { using T = decltype(one); std::vector<T> a(y.begin(), y.end()), b(u.begin(), u.end()), d(v.begin(), v.end()); const ptrdiff_t per = sizeof(T);
                vision::Rows({ f.codes, r.light, bits, 0 }, 2)({ reinterpret_cast<uint8_t*>(a.data()), 2 * n * per, reinterpret_cast<uint8_t*>(b.data()), reinterpret_cast<uint8_t*>(d.data()), n * per, 1 }, 2 * n, 2, f.wish); y.assign(a.begin(), a.end()); u.assign(b.begin(), b.end()); v.assign(d.begin(), d.end()); };
            if (bits > 8) run(uint16_t{}); else run(uint8_t{});
            const vision::Numbers m = vision::NumbersOf(f.wish, r.light); const ChromaShare s = ChromaShareOf(r.matrix); const LumaShare k = LumaShareOf(r.matrix); const auto low = [](double a) { return float(a - double(float(a))); }; const auto row = [&](int i) { return hlsl::float4{ m.row[i][0], m.row[i][1], m.row[i][2], m.row[i][3] }; };
            for (int i = 0; i < n; ++i) {
                const auto& h = hard[size_t(i)]; const double l = h[0]; const test::Block want = test::SeenApart(test::Block{ { l, l, l, l }, 4, double(h[1]), double(h[2]) }, c, r.matrix, f.wish, r.light);
                rowsOff = std::max({ rowsOff, std::fabs(y[size_t(2 * i)] - want.y[0]), std::fabs(u[size_t(i)] - want.u), std::fabs(v[size_t(i)] - want.v) }); if (r.light != Light::Pq) continue;
                const hlsl::float3 e = hlsl::SeenSure({ l, double(h[1]), double(h[2]) }, { float(s.rv), float(s.gu), float(s.gv), float(s.bu) }, { low(s.rv), low(s.gu), low(s.gv), low(s.bu) }, { c.black, c.luma, c.mid, c.chroma }, row(0), row(1), row(2));
                const double luma = k.r * e.x + (1.0 - k.r - k.b) * e.y + k.b * e.z; const auto code = [&](double a) { return std::clamp(std::floor(a + 0.5), 0.0, double(c.most)); };
                sureOff = std::max({ sureOff, std::fabs(code(c.black + c.luma * luma) - want.y[0]), std::fabs(code(c.mid + c.chroma * (e.z - luma) / (2 * (1.0 - k.b))) - want.u), std::fabs(code(c.mid + c.chroma * (e.x - luma) / (2 * (1.0 - k.r))) - want.v) });
            }
        }
        std::printf("  the hardest colours, %d bit, matrix %d, light %u: %zu of them, the processor %.2f codes off at most, the shader's text %.2f\n", bits, r.matrix, uint32_t(r.light), colours, rowsOff, sureOff);
        CHECK_MSG(colours > 10000 && rowsOff <= 1 && sureOff <= 1, "%d bit, matrix %d, light %u: the processor %.2f codes off, the shader's text %.2f", bits, r.matrix, uint32_t(r.light), rowsOff, sureOff);
    }
}

// NVIDIA's engine outside Windows' core: its kernel's rule over a 4:2:0 block (engines/nvidia-linux/nvl_colour.h SeenBlock), on the processor; the card's own pictures: pushmpc-nvvfx-selftest
LOGIC_MODULE(vision_nvl) {
    // every kind, strength, light, matrix, range and depth, one to four pixels
    using namespace pm; using namespace pmvs::nvl; using vision::Wish; using vision::Kind;
    for (const Light how : { Light::Sdr, Light::Pq, Light::Hlg }) for (const int bits : { 8, 10 }) for (const int range : { YuvColour::kLimited, YuvColour::kFull }) for (const int matrix : { YuvColour::kBt709, YuvColour::kBt601, YuvColour::kBt2020 }) {
        const YuvCodes codes = CodesOf(range, bits); const Coeffs k = MatrixCoeffs(matrix); const double unit = double(1 << (bits - 8)); double worst = 0; unsigned greys = 0, moved = 0, rnd = 1;
        const auto any = [&](double least, double most) { rnd = rnd * 1664525u + 1013904223u; return uint32_t(least + (most - least) * (rnd >> 8) / double(1 << 24) + 0.5); };
        for (const Kind kind : { Kind::Red, Kind::Green, Kind::Blue }) for (const uint32_t percent : { 25u, 60u, 100u }) for (int i = 0; i < 4000; ++i) {
            const Wish wish{ kind, percent };
            const int n = 1 + i % kBlock; const bool grey = i % 5 == 0; uint32_t luma[kBlock] = {}, u = uint32_t(codes.mid), v = u; test::Block in{ {}, n, codes.mid, codes.mid };
            if (!grey) { u = any(codes.mid - codes.chroma / 2, codes.mid + codes.chroma / 2 - 1); v = any(codes.mid - codes.chroma / 2, codes.mid + codes.chroma / 2 - 1); in.u = u; in.v = v; }
            for (int p = 0; p < n; ++p) in.y[p] = luma[p] = any(codes.black, codes.black + codes.luma);
            const test::Block t = test::SeenApart(in, codes, matrix, wish, how); SeenBlock(SeenFor(wish, how), k, codes, luma, n, u, v);
            double d = std::max(std::fabs(u - t.u), std::fabs(v - t.v)); for (int p = 0; p < n; ++p) d = std::max(d, std::fabs(luma[p] - t.y[p]));
            if (grey) { ++greys; moved += d > 0; } else worst = std::max(worst, d / unit);
        }
        CHECK_MSG(worst <= 1 && !moved && greys > 1000, "the assist, light %d, %d bits, range %d, matrix %d: %.2f codes of 8 bits from the truth, %u of %u greys moved", int(how), bits, range, matrix, worst, moved, greys);
    }
    // the hardest colours of a PQ film (tests/support/seen_hard.h): one channel all but cancels out
    for (const int matrix : { YuvColour::kBt601, YuvColour::kBt2020 }) for (const int bits : { 8, 10 }) {
        double worst = 0; constexpr int kStep = 4; const YuvCodes codes = CodesOf(YuvColour::kLimited, bits); const Coeffs k = MatrixCoeffs(matrix);
        for (const Kind kind : { Kind::Red, Kind::Green, Kind::Blue }) for (const uint32_t percent : { 50u, 100u }) {
            vision::Film f; f.wish = { kind, percent }; f.codes = { matrix, YuvColour::kLimited }; f.light = Light::Pq; const Seen as = SeenFor(f.wish, f.light);
            for (const auto& h : test::HardColours(f, bits, bits > 8 ? kStep : kStep - 1)) {
                const double l = h[0]; const test::Block t = test::SeenApart(test::Block{ { l, l, l, l }, kBlock, double(h[1]), double(h[2]) }, codes, matrix, f.wish, f.light);
                uint32_t luma[kBlock], u = uint32_t(h[1]), v = uint32_t(h[2]); for (uint32_t& p : luma) p = uint32_t(h[0]);
                SeenBlock(as, k, codes, luma, kBlock, u, v); worst = std::max({ worst, std::fabs(luma[0] - t.y[0]), std::fabs(u - t.u), std::fabs(v - t.v) });
            }
        }
        std::printf("  the hardest colours, NVIDIA's kernel, %d bit, matrix %d: %.2f codes off at most\n", bits, matrix, worst); CHECK_MSG(worst <= 1, "the hardest colours, NVIDIA's kernel, %d bit, matrix %d: %.2f codes off", bits, matrix, worst);
    }
}
