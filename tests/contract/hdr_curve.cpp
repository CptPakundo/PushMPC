// Module "hdr_curve": Veyra's HDR output curve as PushMPC wires it. Every preset the core lists (Presets) x display peaks
// {0 = Veyra's 1000 reference, 600, 1000, 1400, 4000} goes through the core's own resolve (ResolveCurve) and Veyra's CPU mirror
// hdrCurveLuminance(curve, pqCodeToNits(code / 1023)) at 9 PQ codes; one line per preset x peak, output nits, 3 decimals.
// The whole text must equal hdr_curve.ref.txt (PM_HDR_CURVE_REF overrides the path). It pins Veyra's values and our wiring
// (preset list, peak, strength, the "on" flag the pass uses); it is not an independent check of the curve.
// Needs the engine headers: the contract build requires the engine tree (CMakeLists.txt), so this module never skips.
#include "logic_test.h"
#include "../../engine/src/PushCoreHdrResolve.h"
#include "../../logic/hdr/sdr_to_hdr10.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

LOGIC_MODULE(hdr_curve) {
    namespace ve = veyra::engine;
    char ids[512];
    CHECK(pushmpc::hdrcurve::Presets(ids, sizeof ids) <= sizeof ids);
    std::string text, list = ids;
    for (size_t at = 0; at <= list.size();) {
        const size_t end = std::min(list.find(',', at), list.size());
        const std::string id = list.substr(at, end - at);
        at = end + 1;
        for (unsigned peak : {0u, 600u, 1000u, 1400u, 4000u}) {
            const auto r = pushmpc::hdrcurve::ResolveCurve(id.c_str(), peak);
            char row[256];
            int n = std::snprintf(row, sizeof row, "%s peak %u on %d:", id.c_str(), peak, int(r.k.on));
            for (int code : {0, 64, 256, 384, 512, 640, 768, 896, 1023})
                n += std::snprintf(row + n, sizeof row - n, " %.3f", ve::hdrCurveLuminance(r.curve, ve::pqCodeToNits(code / 1023.0)));
            text += std::string(row) + "\n";
        }
    }
    CHECK(!pushmpc::hdrcurve::ResolveCurve("noSuchPreset", 0).known);
    logic_test::Golden(lt_counts_, text, __FILE__, "hdr_curve", "PM_HDR_CURVE_REF", __LINE__);
}

// PushMPC's SDR to HDR curve: the numbers per boost and screen (typed from the filter's formulas before they moved here), and the bright-scene limiter
LOGIC_MODULE(sdr_curve) {
    using namespace pm::hdr;
    const struct { float times, peak, full, white, gain, average; } rows[] = {
        { 5, 0, 0, 203, 1.9557f, 300 }, { 5, 200, 0, 135, 1.2222f, 150 }, { 3.2f, 300, 250, 135, 1.2222f, 150 }, { 2, 300, 0, 135, 1, 150 }, { 1, 1000, 250, 203, 0, 150 },
        { 5, 1000, 250, 203, 3.9261f, 150 }, { 3.2f, 1000, 0, 203, 2.2f, 500 }, { 5, 1500, 0, 203, 4, 750 }, { 5, 4000, 0, 203, 4, 750 } };
    for (const auto& r : rows) {
        const SdrCurve c = SdrCurveFor(r.times, r.peak, r.full, false);
        CHECK_MSG(std::fabs(c.white - r.white) < 0.01f && std::fabs(c.gain - r.gain) < 0.0002f && std::fabs(c.average - r.average) < 0.01f && c.gamma == 2.2f,
                  "boost %.1f peak %.0f full %.0f: white %.2f gain %.4f average %.2f", r.times, r.peak, r.full, c.white, c.gain, c.average);
    }
    CHECK(SdrCurveFor(1, 0, 0, true).gamma == 2.4f);
    const SdrCurve c = SdrCurveFor(5, 0, 0, false);   // gain 1.9557, average 300
    const auto sums = [](double extra, double light, double signal) { return std::array<uint32_t, 4>{ uint32_t(extra * 102400), uint32_t(light * 102400), uint32_t(signal * 102400), 100 }; };
    CurveLimiter l;
    CHECK(l.Gain(c) == c.gain);                                                                              // nothing measured: the curve's own gain
    l.Take(sums(0.5, 1.0, 0.6).data(), 1.0, 0, c); CHECK(std::fabs(l.Gain(c) - 0.9557f) < 0.001f);               // the first frame: at once
    l.Take(sums(0.5, 0.0, 0.6).data(), 1.1, 0, c); CHECK(std::fabs(l.Gain(c) - 1.0202f) < 0.001f);               // up: slowly (1.5 s)
    l.Take(sums(0.5, 1.4, 0.6).data(), 1.2, 0, c); CHECK(l.Gain(c) < 0.6f && l.Gain(c) > 0.4f);                  // down: fast (0.15 s)
    l.Take(sums(0.5, 0.0, 0.6).data(), 1.3, 1, c); CHECK(std::fabs(l.Gain(c) - c.gain) < 0.001f);                // a cut the guard counted
    l.Take(sums(0.5, 1.0, 0.9).data(), 1.4, 1, c); CHECK(std::fabs(l.Gain(c) - 0.9557f) < 0.001f);               // a jump of the signal
    const std::array<uint32_t, 4> none{}; l.Take(none.data(), 1.5, 9, c); CHECK(std::fabs(l.Gain(c) - 0.9557f) < 0.001f);
    l.Restart(); CHECK(l.Gain(c) == c.gain);
}

// a single picture made HDR10 on the processor, against the shader's formula (engine/shaders/sdr_curve.hlsli SdrCurve, typed here in doubles): within a code of 10 bit
LOGIC_MODULE(sdr_to_hdr10) {
    using namespace pm::hdr; using pm::YuvColour;
    const auto formula = [](const double rgb[3], const SdrCurve& c, bool wide, double e[3]) {   // wide: a film of BT.2020's primaries, whose light comes to BT.709's first
        const double m[3][3] = { { 0.6274, 0.3293, 0.0433 }, { 0.0691, 0.9195, 0.0114 }, { 0.0164, 0.0880, 0.8956 } };
        const auto gain = [&](double x) { return x > 1e-6 ? 1 + c.gain * std::pow(std::clamp((x - 0.30) / 0.70, 0.0, 1.0), 2.2) / x : 1.0; };
        double L[3], g[3]; for (int i = 0; i < 3; ++i) L[i] = std::pow(std::clamp(rgb[i], 0.0, 1.0), double(c.gamma));
        if (wide) { const double n[3][3] = { { 1.6605, -0.5876, -0.0728 }, { -0.1246, 1.1329, -0.0083 }, { -0.0182, -0.1006, 1.1187 } }, w[3] = { L[0], L[1], L[2] }; for (int i = 0; i < 3; ++i) L[i] = std::clamp(n[i][0] * w[0] + n[i][1] * w[1] + n[i][2] * w[2], 0.0, 1.0); }
        const double Y = 0.2126 * L[0] + 0.7152 * L[1] + 0.0722 * L[2], most = std::max({ L[0], L[1], L[2] }), one = gain(most + (Y - most) * 2 / 3);
        for (int i = 0; i < 3; ++i) g[i] = one + (gain(L[i]) - one) * 0.15;
        for (int i = 0; i < 3; ++i) { const double y = std::max(0.0, m[i][0] * L[0] * g[0] + m[i][1] * L[1] * g[1] + m[i][2] * L[2] * g[2]) * c.white / 10000, p = std::pow(y, 0.1593017578125); e[i] = std::pow((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), 78.84375); } };
    for (const int bits : { 8, 10 }) for (const YuvColour from : { YuvColour{ 1, 1 }, YuvColour{ 6, 1 }, YuvColour{ 1, 2 }, YuvColour{ 9, 1 } }) for (const float times : { 1.0f, 5.0f }) {
        const SdrCurve c = SdrCurveFor(times, 1000, 0, false); const bool wide = from.matrix == YuvColour::kBt2020; const SdrToHdr10 made(c, from, wide, bits, 2); const pm::YuvCodes in = pm::CodesOf(from.range, bits), out = pm::CodesOf(YuvColour::kLimited, 10); const pm::ChromaShare s = pm::ChromaShareOf(from.matrix);
        const double kr = wide ? 0.2627 : from.matrix == 6 ? 0.299 : 0.2126, kb = wide ? 0.0593 : from.matrix == 6 ? 0.114 : 0.0722; double worstY = 0, worstC = 0;
        for (int r = 0; r <= 8; ++r) for (int g = 0; g <= 8; ++g) for (int b = 0; b <= 8; ++b) {   // one colour a picture, 6 x 4, its codes as a decoder has them
            const double y = kr * r / 8 + (1 - kr - kb) * g / 8 + kb * b / 8, cb = (b / 8.0 - y) / (2 * (1 - kb)), cr = (r / 8.0 - y) / (2 * (1 - kr));
            const int code[3] = { int(in.black + in.luma * y + 0.5), int(std::min(double(in.most), in.mid + in.chroma * cb + 0.5)), int(std::min(double(in.most), in.mid + in.chroma * cr + 0.5)) };
            std::array<uint16_t, 24> px[3], to[3]; const uint8_t* src[3]; uint8_t* dst[3];
            for (int i = 0; i < 3; ++i) { if (bits > 8) px[i].fill(uint16_t(code[i])); else std::memset(px[i].data(), code[i], sizeof(px[i])); to[i].fill(0xffff); src[i] = reinterpret_cast<uint8_t*>(px[i].data()); dst[i] = reinterpret_cast<uint8_t*>(to[i].data()); }
            const ptrdiff_t ss[3] = { bits > 8 ? 12 : 6, bits > 8 ? 6 : 3, bits > 8 ? 6 : 3 }, ds[3] = { 12, 6, 6 }; made(src, ss, 6, 4, dst, ds);
            const double Y = (code[0] - in.black) / in.luma, U = (code[1] - in.mid) / in.chroma, V = (code[2] - in.mid) / in.chroma, rgb[3] = { Y + s.rv * V, Y + s.gu * U + s.gv * V, Y + s.bu * U }; double e[3]; formula(rgb, c, wide, e);
            const double l = 0.2627 * e[0] + 0.6780 * e[1] + 0.0593 * e[2], want[3] = { out.black + out.luma * l, out.mid + out.chroma * (e[2] - l) / 1.8814, out.mid + out.chroma * (e[0] - l) / 1.4746 };
            for (int i = 0; i < 24; ++i) worstY = std::max(worstY, std::fabs(to[0][size_t(i)] - want[0]));
            for (int p = 1; p < 3; ++p) for (int i = 0; i < 6; ++i) worstC = std::max(worstC, std::fabs(to[p][size_t(i)] - want[p]));
        }
        CHECK_MSG(worstY < 1 && worstC < 1, "%d bit, matrix %d, range %d, boost %.0f: off by %.2f codes of luma, %.2f of colour", bits, from.matrix, from.range, times, worstY, worstC);
    }
}
