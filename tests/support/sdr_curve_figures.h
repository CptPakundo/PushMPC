// PushMPC's SDR to HDR curve in doubles, typed here from engine/shaders/sdr_curve.hlsli: what every other spelling of it is held against (the processor's tables: tests/contract/hdr_curve.cpp;
// VLC's OpenGL output: tests/e2e/vlc_glhdr_test.cpp)
#pragma once
#include <algorithm>
#include <cmath>
#include "../../logic/hdr/sdr_curve.h"

namespace pm::test {

// a signal R'G'B' (0..1) as PQ, BT.2020, 0..1; c.gain is the extra light of this picture; wide: a film of BT.2020's primaries, whose light comes to BT.709's first
inline void CurveFigures(const double rgb[3], const hdr::SdrCurve& c, bool wide, double e[3])
{
    const double m[3][3] = { { 0.6274, 0.3293, 0.0433 }, { 0.0691, 0.9195, 0.0114 }, { 0.0164, 0.0880, 0.8956 } };
    const auto gain = [&](double x) { return x > 1e-6 ? 1 + c.gain * std::pow(std::clamp((x - 0.30) / 0.70, 0.0, 1.0), 2.2) / x : 1.0; };
    double L[3], g[3]; for (int i = 0; i < 3; ++i) L[i] = std::pow(std::clamp(rgb[i], 0.0, 1.0), double(c.gamma));
    if (wide) { const double n[3][3] = { { 1.6605, -0.5876, -0.0728 }, { -0.1246, 1.1329, -0.0083 }, { -0.0182, -0.1006, 1.1187 } }, w[3] = { L[0], L[1], L[2] }; for (int i = 0; i < 3; ++i) L[i] = std::clamp(n[i][0] * w[0] + n[i][1] * w[1] + n[i][2] * w[2], 0.0, 1.0); }
    const double Y = 0.2126 * L[0] + 0.7152 * L[1] + 0.0722 * L[2], most = std::max({ L[0], L[1], L[2] }), one = gain(most + (Y - most) * 2 / 3);
    for (int i = 0; i < 3; ++i) g[i] = one + (gain(L[i]) - one) * 0.15;
    for (int i = 0; i < 3; ++i) { const double y = std::max(0.0, m[i][0] * L[0] * g[0] + m[i][1] * L[1] * g[1] + m[i][2] * L[2] * g[2]) * c.white / 10000, p = std::pow(y, 0.1593017578125); e[i] = std::pow((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), 78.84375); }
}

}  // namespace pm::test
