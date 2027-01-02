// PushMPC's SDR to HDR curve in numbers (pure), one home for every route: its parameters from HDR boost and the screen's light, and the bright-scene
// limiter that follows the picture. The shader half is engine/shaders/sdr_curve.hlsli. Users: the core's curve stage (to_core.h sends the parameters,
// engine/src/stages/egress.cpp draws) and the DirectShow filter, which fuses the curve into its own output conversion.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace pm::hdr {

struct SdrCurve {
    static constexpr float t = 0.30f, p = 2.2f, mix = 0.15f;   // the shoulder's start and power, the per-channel share
    static constexpr float kWhite = 203.0f, kPower = 2.2f, kPower24 = 2.4f;   // ITU-R BT.2408's HDR reference white; the decode powers offered
    float gamma = kPower, white = kWhite, gain = 0.0f;   // decode power; paper white, cd/m2; the extra light at the top (boost M - 1)
    float average = 0.0f;                              // the limiter's frame average, cd/m2
    bool dither = true;                                // the last rounding to 10 bit dithered (off: the picture compare)
    float Peak() const { return white * (1.0f + gain); }
    struct Numbers { float a[4], b[4]; };              // as every shader of it reads them (engine/shaders/sdr_curve.hlsli); extra: what the limiter leaves of the gain
    Numbers For(float extra) const { return { { gamma, white, extra, t }, { p, mix, dither ? 1.0f : 0.0f, 0.0f } }; }
    bool operator==(const SdrCurve&) const = default;
};

// the screen's peak as the curve takes it (0 = not reported)
inline constexpr float kPeakLeast = 300.0f, kPeakMost = 1500.0f, kPeakUnknown = 600.0f;   // cd/m2
inline float CurvePeak(float reported) { return reported > 0.0f ? std::clamp(reported, kPeakLeast, kPeakMost) : kPeakUnknown; }
// times: HDR boost's highlights against paper white (BoostTimes, logic/settings/settings.h); fullFrame: the screen's full-frame light (0 = not reported)
inline SdrCurve SdrCurveFor(float times, float reported, float fullFrame, bool gamma24)
{
    constexpr float kWhiteOfPeak = 0.45f, kFullFrameShare = 0.6f, kPeakShare = 0.5f;   // paper white at most; the limiter's average of the full-frame light, else of the peak
    const float peak = CurvePeak(reported);
    SdrCurve c;
    c.gamma = gamma24 ? SdrCurve::kPower24 : SdrCurve::kPower;
    c.white = std::min(SdrCurve::kWhite, kWhiteOfPeak * peak);
    c.gain = std::max(0.0f, std::min(times, peak / c.white) - 1.0f);
    c.average = fullFrame > 0.0f ? kFullFrameShare * fullFrame : kPeakShare * peak;
    return c;
}

// The bright-scene limiter: a global, slow cap on the extra light only. From each real frame's sums (the shader's: extra light at gain 1, light,
// signal, pixels; x 1024) the gain that keeps the frame average at the target; the running gain follows it (down fast, up slowly) and snaps at a scene
// cut (the cut guard's count, or a jump of the mean signal when no guard runs). It moves on real frames only, so a real frame and its generated
// frames get the same curve.
class CurveLimiter {
public:
    float Gain(const SdrCurve& c) const { const float k = m_k; return k >= 0.0f ? std::min(k, c.gain) : c.gain; }
    void Restart() { m_k = -1.0f; }
    uint64_t Cuts() const { return m_cuts; }
    void Take(const uint32_t sums[4], double seconds, uint64_t cuts, const SdrCurve& c)
    {
        constexpr double kDownS = 0.15, kUpS = 1.5;
        if (!sums[3]) return;
        const float n = float(sums[3]) * 1024.0f, extra = float(sums[0]) / n, light = float(sums[1]) / n, mean = float(sums[2]) / n;
        const float aim = std::clamp((c.average / c.white - light) / std::max(extra, 1e-5f), 0.0f, c.gain);
        const bool cut = cuts != m_cuts || (m_mean >= 0.0f && std::fabs(mean - m_mean) > 0.10f);
        float k = m_k;
        if (k < 0.0f || cut) k = aim;
        else k += float((aim - k) * (1.0 - std::exp(-std::clamp(seconds - m_last, 0.0, 1.0) / (aim < k ? kDownS : kUpS))));
        m_k = k; m_cuts = cuts; m_mean = mean; m_last = seconds;
    }
    // ... from an average a card made of those sums (less their rounding, / 1024), where nobody counts cuts
    void TakeAverage(const float mean[3], double seconds, const SdrCurve& c)
    {
        constexpr uint32_t kPixels = 4096; constexpr float kWhole = float(kPixels) * 1024.0f;
        const auto sum = [&](int i) { return uint32_t(std::lround(mean[i] * kWhole)); };
        const uint32_t sums[4] = { sum(0), sum(1), sum(2), kPixels };
        Take(sums, seconds, 0, c);
    }
private:
    std::atomic<float> m_k = -1.0f;   // < 0: none yet, the curve's own gain
    float m_mean = -1.0f; uint64_t m_cuts = 0; double m_last = 0;
};

}  // namespace pm::hdr
