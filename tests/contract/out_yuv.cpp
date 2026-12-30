// Module "out_yuv": the YUV a picture of pushcore is handed out in (logic/picture/out_yuv.h): the file's own matrix and range, HDR10's where HDR was made; and a film
// that names no colours has the ones its player takes
#include "logic_test.h"
#include "../../logic/picture/out_yuv.h"
#include "../../logic/picture/recode.h"
#include "../../engines/nvidia-linux/nvl_colour.h"

namespace {
// a picture written anew in another matrix has the colours it had: fields of one colour, 8 and 10 bits, odd sizes, every pair of matrices, full range to limited
void Turned(logic_test::Counts& lt_counts_) {
    using pm::YuvColour; constexpr double kColours[][3] = { { 0, 0, 0 }, { 1, 1, 1 }, { 0.5, 0.5, 0.5 }, { 0.8, 0.2, 0.2 }, { 0.2, 0.7, 0.3 }, { 0.25, 0.3, 0.8 }, { 0.9, 0.7, 0.55 } };   // the last: skin
    for (int bits : { 8, 10 }) for (int range : { 1, 2 }) for (int from : { 6, 1, 9 }) for (int to : { 1, 6 }) for (const auto& c : kColours) {
        const auto codes = [&](const YuvColour& as, double* out) { const pm::LumaShare s = pm::LumaShareOf(as.matrix); const pm::ChromaShare h = pm::ChromaShareOf(as.matrix); const pm::YuvCodes n = pm::CodesOf(as.range, bits);
            const double y = s.r * c[0] + (1.0 - s.r - s.b) * c[1] + s.b * c[2]; out[0] = n.black + n.luma * y; out[1] = n.mid + n.chroma * (c[2] - y) / h.bu; out[2] = n.mid + n.chroma * (c[0] - y) / h.rv; };
        constexpr int kW = 5, kH = 3; double was[3], want[3]; codes({ from, range }, was); codes({ to, 1 }, want);
        uint16_t px[3][kW * kH]; uint8_t* planes[3]; const ptrdiff_t strides[3] = { kW * 2, kW * 2, kW * 2 };   // 8 bits: the same rows, a byte a sample
        for (int i = 0; i < 3; ++i) { planes[i] = reinterpret_cast<uint8_t*>(px[i]); for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) if (bits > 8) px[i][y * kW + x] = uint16_t(std::lround(was[i])); else planes[i][y * kW * 2 + x] = uint8_t(std::lround(was[i])); }
        pm::Recode({ from, range }, { to, 1 }, bits, 1).Run(planes, strides, kW, kH);
        double worst = 0; for (int i = 0; i < 3; ++i) for (int y = 0; y < (i ? 2 : kH); ++y) for (int x = 0; x < (i ? 3 : kW); ++x) worst = std::max(worst, std::fabs((bits > 8 ? px[i][y * kW + x] : planes[i][y * kW * 2 + x]) - want[i]));
        CHECK_MSG(worst <= 1.6, "%d bit, matrix %d range %d to %d: %.2f codes off", bits, from, range, to, worst);
    }
}
// matrix / primaries of a film that names nothing, by player: the limits of each rule and the sizes beside them
void Takes(logic_test::Counts& lt_counts_) {
    using pm::FilmColour;
    struct Two { int matrix, primaries; };
    const struct { int w, h; Two mpc, mpv, kodi, vlc; } films[] = {
        { 720, 480, { 6, 1 }, { 6, 6 }, { 6, 5 }, { 6, 6 } }, { 720, 576, { 6, 1 }, { 6, 5 }, { 6, 5 }, { 6, 5 } }, { 1024, 576, { 6, 1 }, { 6, 5 }, { 6, 5 }, { 6, 5 } },
        { 1025, 576, { 1, 1 }, { 6, 5 }, { 1, 1 }, { 6, 5 } }, { 1024, 577, { 1, 1 }, { 1, 1 }, { 6, 5 }, { 1, 1 } }, { 1024, 600, { 1, 1 }, { 1, 1 }, { 1, 1 }, { 1, 1 } },
        { 640, 360, { 6, 1 }, { 6, 1 }, { 6, 5 }, { 6, 6 } }, { 1279, 486, { 1, 1 }, { 6, 6 }, { 1, 1 }, { 6, 6 } }, { 1280, 536, { 1, 1 }, { 1, 1 }, { 1, 1 }, { 6, 5 } },
        { 1920, 1080, { 1, 1 }, { 1, 1 }, { 1, 1 }, { 1, 1 } }, { 3840, 2160, { 1, 1 }, { 1, 1 }, { 1, 1 }, { 1, 1 } } };
    const pm::PlayerTakes* const players[] = { &pm::kMpcTakes, &pm::kMpvTakes, &pm::kKodiTakes, &pm::kVlcTakes };
    for (const auto& f : films) for (int i = 0; i < 4; ++i) {
        const Two want = i == 0 ? f.mpc : i == 1 ? f.mpv : i == 2 ? f.kodi : f.vlc; const pm::PlayerTakes& p = *players[i];
        const FilmColour none = pm::Completed({}, p, f.w, f.h), named = { 9, 9, 16, 2 }, half = pm::Completed({ 1, 2, 2, 2 }, p, f.w, f.h);
        CHECK_MSG(none == (FilmColour{ want.matrix, want.primaries, 1, 1 }), "player %d, %dx%d: matrix %d, primaries %d", i, f.w, f.h, none.matrix, none.primaries);
        CHECK(pm::Completed(named, p, f.w, f.h) == named && half == (FilmColour{ 1, 1, 1, 2 }));   // what a film says stays
        const bool uhd = f.w >= 3200;   // before the first picture: the guess for the open, 10 bits at UHD size alone
        CHECK(pm::Expected({}, p, f.w, f.h, 8) == none && pm::Expected({}, p, f.w, f.h, 10) == (uhd ? FilmColour{ 9, 9, 16, 1 } : none));
    }
    CHECK(pm::Expected({ 9, 2, 2, 1 }, pm::kMpvTakes, 1920, 1080, 10) == (FilmColour{ 9, 9, 16, 1 }) && pm::Expected({ 1, 2, 2, 1 }, pm::kMpvTakes, 3840, 2160, 10) == (FilmColour{ 1, 1, 1, 1 }));
    // an HDR transfer without a matrix: BT.2020 in MPC, where the pictures leave as HDR10; the other players go by the size alone
    CHECK(pm::Completed({ 2, 2, 16, 0 }, pm::kMpcTakes, 720, 576) == (FilmColour{ 9, 9, 16, 1 }) && pm::Completed({ 2, 2, 16, 0 }, pm::kMpvTakes, 3840, 2160) == (FilmColour{ 1, 1, 16, 1 }));
    // what comes to light after an engine opened: an ordinary HD film and a small one that names BT.601 are what was taken, the others open it again
    const struct { int w; FilmColour named; bool alike; } late[] = { { 720, { 6, 6, 6, 1 }, true }, { 720, { 5, 5, 1, 1 }, true }, { 720, { 1, 1, 1, 1 }, false }, { 1280, { 1, 1, 1, 1 }, true }, { 1280, { 1, 1, 13, 1 }, true }, { 1280, { 1, 1, 1, 2 }, false },
        { 1280, { 6, 6, 6, 1 }, false }, { 1280, { 9, 9, 14, 1 }, false }, { 1280, { 9, 9, 16, 1 }, false }, { 1280, { 1, 1, 16, 1 }, false } };
    for (const auto& l : late) CHECK_MSG(pm::ShownAlike(pm::Completed({}, pm::kMpcTakes, l.w, 480), l.named) == l.alike, "%d wide, matrix %d range %d transfer %d", l.w, l.named.matrix, l.named.range, l.named.transfer);
    CHECK(!pm::ShownAlike({ 9, 9, 16, 1 }, { 9, 9, 18, 1 }));
    CHECK(pm::Completed({ 9, 2, 1, 0 }, pm::kMpcTakes, 1920, 1080).primaries == 1 && pm::Completed({ 9, 2, 1, 0 }, pm::kMpvTakes, 1920, 1080).primaries == 9);
}
}

LOGIC_MODULE(out_yuv) {
    using pm::YuvColour;
    Takes(lt_counts_); Turned(lt_counts_);
    const struct { int matrix, range; bool hdrMade; YuvColour want; } told[] = {
        { 1, 1, false, { 1, 1 } }, { 6, 1, false, { 6, 1 } }, { 1, 2, false, { 1, 2 } }, { 9, 2, false, { 9, 2 } }, { 1, 0, false, { 1, 1 } }, { 1, 2, true, { 9, 1 } } };
    for (const auto& r : told) CHECK(pm::HandedOut(r.matrix, r.range, r.hdrMade) == r.want);
    const struct { int range, bits; float black, white, mid; } codes[] = { { 1, 8, 16, 235, 128 }, { 1, 10, 64, 940, 512 }, { 2, 8, 0, 255, 128 }, { 2, 10, 0, 1023, 512 } };
    for (const auto& r : codes) { const pm::YuvCodes c = pm::CodesOf(r.range, r.bits); CHECK(c.black == r.black && c.black + c.luma == r.white && c.mid == r.mid); }
    CHECK(pm::LumaShareOf(5).r == pm::LumaShareOf(6).r && pm::LumaShareOf(10).r == pm::LumaShareOf(9).r && pm::LumaShareOf(6).r != pm::LumaShareOf(1).r);
    // to the last bit the numbers VLC 3.0.24's own output has for BT.709 and BT.601, limited, 8 bit (d3d11_quad.c): what its films show without a scaler stays
    const struct { int matrix; double rv, gu, gv, bu; } vlc[] = { { YuvColour::kBt709, 1.792741071428571, -0.213248614273730, -0.532909328559444, 2.112401785714286 },
                                                                  { YuvColour::kBt601, 1.596026785714286, -0.391762290094914, -0.812967647237771, 2.017232142857142 } };
    for (const auto& r : vlc) {
        const pm::ChromaShare c = pm::ChromaShareOf(r.matrix); const double up = 255.0 / pm::CodesOf(YuvColour::kLimited, 8).chroma;
        CHECK(float(c.rv * up) == float(r.rv) && float(c.gu * up) == float(r.gu) && float(c.gv * up) == float(r.gv) && float(c.bu * up) == float(r.bu));
    }
    uint8_t y[4] = { 0, 128, 255, 235 }, u = 255, v = 0;   // full range codes of one 2 x 2 block, written anew as limited
    uint8_t* const planes[] = { y, &u, &v }; const ptrdiff_t strides[] = { 2, 1, 1 };
    pm::Recode({ 1, YuvColour::kFull }, { 1, YuvColour::kLimited }, 8, 1).Run(planes, strides, 2, 2);
    CHECK(y[0] == 16 && y[1] == 126 && y[2] == 235 && y[3] == 218 && u == 240 && v == 16);
    // the NVIDIA engine on Linux writes them (its formulas, on the host): limited range as ever, every range and matrix there and back
    using namespace pmvs::nvl;
    for (int bits : { 8, 10 }) for (int range : { YuvColour::kLimited, YuvColour::kFull }) for (int matrix : { YuvColour::kBt709, YuvColour::kBt601, YuvColour::kBt2020 }) {
        const pm::YuvCodes c = pm::CodesOf(range, bits);
        const InFormat f = { bits, range == YuvColour::kFull, matrix };
        const Coeffs k = MatrixCoeffs(matrix);
        const float s = float(1 << (bits - 8));
        int worst = 0, moved = 0;
        for (int i = 0; i <= 255; ++i) {
            const float v = float(i) / 255, rgb[3] = { v, 1 - v, v * v };
            float y, cb, cr, Y, Cb, Cr, back[3];
            RgbToYuv(k, rgb[0], rgb[1], rgb[2], y, cb, cr);
            if (range == YuvColour::kLimited) moved += CodeY(y, c) != uint32_t((16.f + 219.f * Clamp01(y)) * s + 0.5f) || CodeC(cb, c) != uint32_t((128.f + 224.f * cb) * s + 0.5f);
            Normalise(f, float(CodeY(y, c)), float(CodeC(cb, c)), float(CodeC(cr, c)), Y, Cb, Cr);
            YuvToRgb(k, Y, Cb, Cr, back[0], back[1], back[2]);
            for (int j = 0; j < 3; ++j) worst = std::max(worst, int(std::lround(std::fabs(back[j] - rgb[j]) * 255)));
        }
        CHECK(moved == 0); CHECK(worst <= 2);
        CHECK(CodeY(0, c) == uint32_t(c.black) && CodeY(1, c) == uint32_t(c.black + c.luma) && CodeC(0, c) == uint32_t(c.mid) && CodeC(1, c) <= uint32_t(c.most));
    }
}
