// Module "out_yuv": the YUV a picture of pushcore is handed out in (logic/picture/out_yuv.h): the file's own matrix and range, HDR10's where HDR was made
#include "logic_test.h"
#include "../../logic/picture/out_yuv.h"
#include "../../logic/picture/recode.h"
#include "../../engines/nvidia-linux/nvl_colour.h"

LOGIC_MODULE(out_yuv) {
    using pm::YuvColour;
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
    pm::RangeRecode(YuvColour::kFull, YuvColour::kLimited, 8, 1).Run(planes, strides, 2, 2);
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
