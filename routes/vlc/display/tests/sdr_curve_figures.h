// PushMPC's SDR to HDR curve in doubles, typed here from engine/shaders/sdr_curve.hlsli: what every other spelling of it is held against (the processor's tables: tests/contract/hdr_curve.cpp;
// VLC's OpenGL output: tests/e2e/vlc_glhdr_test.cpp), and what lies over the film (both outputs of VLC, by one table)
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include "../../../../logic/hdr/sdr_curve.h"

namespace pm::test {

// the light of a signal R'G'B' (0..1), 1 = paper white, BT.709's primaries; c.gain is the extra light of this picture; wide: a film of BT.2020's primaries, whose light comes to BT.709's first
inline void CurveLight(const double rgb[3], const hdr::SdrCurve& c, bool wide, double l[3])
{
    const auto gain = [&](double x) { return x > 1e-6 ? 1 + c.gain * std::pow(std::clamp((x - 0.30) / 0.70, 0.0, 1.0), 2.2) / x : 1.0; };
    double L[3]; for (int i = 0; i < 3; ++i) L[i] = std::pow(std::clamp(rgb[i], 0.0, 1.0), double(c.gamma));
    if (wide) { const double n[3][3] = { { 1.6605, -0.5876, -0.0728 }, { -0.1246, 1.1329, -0.0083 }, { -0.0182, -0.1006, 1.1187 } }, w[3] = { L[0], L[1], L[2] }; for (int i = 0; i < 3; ++i) L[i] = std::clamp(n[i][0] * w[0] + n[i][1] * w[1] + n[i][2] * w[2], 0.0, 1.0); }
    const double Y = 0.2126 * L[0] + 0.7152 * L[1] + 0.0722 * L[2], most = std::max({ L[0], L[1], L[2] }), one = gain(most + (Y - most) * 2 / 3);
    for (int i = 0; i < 3; ++i) l[i] = L[i] * (one + (gain(L[i]) - one) * 0.15);
}
// that light as PQ, BT.2020, 0..1
inline void LightAsPq(const double l[3], const hdr::SdrCurve& c, double e[3])
{
    const double m[3][3] = { { 0.6274, 0.3293, 0.0433 }, { 0.0691, 0.9195, 0.0114 }, { 0.0164, 0.0880, 0.8956 } };
    for (int i = 0; i < 3; ++i) { const double y = std::max(0.0, m[i][0] * l[0] + m[i][1] * l[1] + m[i][2] * l[2]) * c.white / 10000, p = std::pow(y, 0.1593017578125); e[i] = std::pow((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), 78.84375); }
}
inline void CurveFigures(const double rgb[3], const hdr::SdrCurve& c, bool wide, double e[3]) { double l[3]; CurveLight(rgb, c, wide, l); LightAsPq(l, c, e); }
inline double NitsOfPq(double e) { const double p = std::pow(e, 1 / 78.84375); return 10000 * std::pow(std::max(0.0, p - 0.8359375) / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125); }

// What VLC lays over an ordinary film shown in HDR (subtitles, their boxes and shadows) darkens it as in the ordinary picture: mixed in that one's signal, the film's with its light as the curve shows it, but
// what is above paper white only by the fourth power of what still shows through. A picture of
// kRows bands of grey film, each kColumns fields wide with an overlay over each; the last field has two, one over the other
struct Overlay { const char* name; uint8_t r, g, b, a; };
struct OverTable {
    static constexpr int kRows = 5, kColumns = 11;
    static constexpr Overlay kText = { "white 50 % over black 50 %", 255, 255, 255, 128 };   // the last field's second one
    static constexpr Overlay kOver[kColumns] = { { "black 25 %", 0, 0, 0, 64 }, { "black 50 %", 0, 0, 0, 128 }, { "black 75 %", 0, 0, 0, 191 }, { "grey 25 %", 128, 128, 128, 64 }, { "grey 50 %", 128, 128, 128, 128 }, { "grey 75 %", 128, 128, 128, 191 },
                                                 { "white 25 %", 255, 255, 255, 64 }, { "white 50 %", 255, 255, 255, 128 }, { "white 75 %", 255, 255, 255, 191 }, { "yellow 50 %", 255, 255, 0, 128 }, { kText.name, 0, 0, 0, 128 } };
    hdr::SdrCurve c; int steps, film[kRows];                 // steps: the film's codes from black to white; film: the ones that show 5, 44, 203 and 812 cd/m2 best, and its white
    OverTable(const hdr::SdrCurve& curve, int steps_) : c(curve), steps(steps_)
    {
        const double nits[kRows] = { 5, 44, 203, 812, 1e9 };
        for (int r = 0; r < kRows; ++r) { film[r] = 0; for (int i = 1; i <= steps; ++i) if (std::fabs(Light(i) - nits[r]) < std::fabs(Light(film[r]) - nits[r])) film[r] = i; }
    }
    double Light(int code) const { const double v = double(code) / steps, rgb[3] = { v, v, v }; double l[3]; CurveLight(rgb, c, false, l); return l[0] * c.white; }
    // the field's signal in the ordinary picture (hdr: with the film's light, above 1 where what is left of it is more than paper white)
    void Signal(int row, int column, bool hdr, double s[3]) const
    {
        const double left = (1 - kOver[column].a / 255.0) * (column == kColumns - 1 ? 1 - kText.a / 255.0 : 1.0), light = Light(film[row]) / c.white, shown = std::min(light, 1.0) + std::max(light - 1, 0.0) * std::pow(left, 4);
        for (int i = 0; i < 3; ++i) s[i] = hdr ? std::pow(shown, 1.0 / c.gamma) : double(film[row]) / steps;
        const auto lay = [&](const Overlay& o) { const uint8_t v[3] = { o.r, o.g, o.b }; for (int i = 0; i < 3; ++i) s[i] += (v[i] / 255.0 - s[i]) * o.a / 255.0; };
        lay(kOver[column]); if (column == kColumns - 1) lay(kText);
    }
    // got(row, column, pq): what the output shows of a field; ordinary(row, column, s): the same without HDR. How far each is off at most: codes of 10 bits, steps of 8 bits
    template <class Got, class Ordinary> void Read(Got got, Ordinary ordinary, double& codes, std::string& where, double& ordinarySteps) const
    {
        codes = ordinarySteps = 0;
        std::printf("over the film, green in cd/m2: ordinary / HDR (the rule)\n");
        for (int n = 0; n < kColumns; ++n) {
            std::printf("  %-27s", kOver[n].name);
            for (int r = 0; r < kRows; ++r) {
                double s[3], l[3], want[3], pq[3], plain[3]; Signal(r, n, true, s); for (int i = 0; i < 3; ++i) l[i] = std::pow(s[i], double(c.gamma)); LightAsPq(l, c, want); got(r, n, pq); ordinary(r, n, plain); Signal(r, n, false, s);
                for (int i = 0; i < 3; ++i) { if (const double off = std::fabs(pq[i] - want[i]) * 1023; !(off <= codes)) { codes = off; where = std::string(kOver[n].name) + " on " + std::to_string(int(std::lround(Light(film[r])))) + " cd/m2"; } ordinarySteps = std::max(ordinarySteps, std::fabs(plain[i] - s[i]) * 255); }
                std::printf(" | on %4.0f: %6.2f / %6.2f (%6.2f)", Light(film[r]), std::pow(plain[1], double(c.gamma)) * c.white, NitsOfPq(pq[1]), NitsOfPq(want[1]));
            }
            std::printf("\n");
        }
    }
};

}  // namespace pm::test
