// logic/hdr/sdr_to_hdr10.h - an ordinary picture as HDR10, on the processor: the curve of sdr_curve.h where no engine gave the picture and Kodi was told HDR10 for the whole film: one that
// stands in, or every picture until Kodi has heard that HDR ends. The formula is engine/shaders/sdr_curve.hlsli's, without its dither; rows are split over threads. Pure.
// Contract: tests/contract/hdr_curve.cpp
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
#include "../../base/rows.h"
#include "../picture/out_yuv.h"
#include "sdr_curve.h"
#include "tier.h"   // PqOfNits

namespace pm::hdr {

class SdrToHdr10 {
public:
    static constexpr int kBits = 10;   // out: planar 4:2:0, 10 bits in 16-bit words, BT.2020, limited range, PQ
    SdrToHdr10(const SdrCurve& c, const YuvColour& from, bool primaries2020, int bits, int threads) : m_primaries2020(primaries2020), m_share(ChromaShareOf(from.matrix)), m_in(CodesOf(from.range, bits)), m_wide(bits > 8), m_scale(float(c.white / kPqTop)), m_crew(RowCrew::Of(threads))
    {
        const auto extra = [&](double light) { return c.gain * std::pow(std::clamp((light - SdrCurve::t) / (1 - SdrCurve::t), 0.0, 1.0), double(SdrCurve::p)); };
        for (int i = 0; i <= kSteps; ++i) {
            const double x = double(i) / kSteps, light = std::pow(x, double(c.gamma));
            m_light[size_t(i)] = { float(light), float((light + extra(light)) * SdrCurve::mix) };
            m_gain[size_t(i)] = float((i ? 1 + extra(x) / x : 1.0) * (1 - SdrCurve::mix));
        }
        for (int i = 0; i < kPqSteps; ++i) m_pq[size_t(i)] = float(PqOfNits(kPqTop * Bits<float>(kPqFirst + (uint32_t(i) << kPqShift) + (1u << kPqShift) / 2)));
    }
    void operator()(const uint8_t* const src[3], const ptrdiff_t ss[3], int w, int h, uint8_t* const dst[3], const ptrdiff_t ds[3]) const
    {
        (*m_crew)((h + 1) / 2, [&](int from, int to) { for (int y = from; y < to; ++y) m_wide ? Rows<uint16_t>(src, ss, w, h, dst, ds, y) : Rows<uint8_t>(src, ss, w, h, dst, ds, y); });
    }

private:
    // each table is fine enough to be read at the nearest step: together under half a code of 10 bit (the contract's rows). PQ is steepest at black, so its steps are shares of an octave of the
    // light: the upper bits of the number itself, no root and no logarithm for a sample
    static constexpr int kSteps = 16384, kOctaves = 28, kPqShift = 14, kPqSteps = kOctaves << (23 - kPqShift);
    static constexpr double kPqTop = 2048.0;   // cd/m2: above every peak the curve gives (kPeakMost)
    static constexpr uint32_t kPqFirst = uint32_t(127 - kOctaves) << 23;   // 2^-28 of it: under every code
    static constexpr float kPqLast = 0.999f;   // still in the table
    using Matrix = float[3][3];   // of light, as sdr_curve.hlsli has them: M709to2020, M2020to709
    static constexpr Matrix kTo2020 = { { 0.6274f, 0.3293f, 0.0433f }, { 0.0691f, 0.9195f, 0.0114f }, { 0.0164f, 0.0880f, 0.8956f } }, kTo709 = { { 1.6605f, -0.5876f, -0.0728f }, { -0.1246f, 1.1329f, -0.0083f }, { -0.0182f, -0.1006f, 1.1187f } };
    static float Row(const float (&m)[3], float r, float g, float b) { return m[0] * r + m[1] * g + m[2] * b; }
    struct Light { float light, own; };   // of a signal; own: its share of the channel's own gain
    static int Step(float x) { return std::clamp(int(x * float(kSteps) + 0.5f), 0, kSteps); }
    Light Of(float light) const { return { light, light * m_gain[size_t(Step(light))] * (SdrCurve::mix / (1 - SdrCurve::mix)) }; }   // of a light
    template <class To, class From> static To Bits(From v) { static_assert(sizeof(To) == sizeof(From)); To t; std::memcpy(&t, &v, sizeof t); return t; }   // GCC 10 has no std::bit_cast
    float Pq(float light) const { return m_pq[(Bits<uint32_t>(std::clamp(light, Bits<float>(kPqFirst), kPqLast)) - kPqFirst) >> kPqShift]; }
    template <class T> void Rows(const uint8_t* const src[3], const ptrdiff_t ss[3], int w, int h, uint8_t* const dst[3], const ptrdiff_t ds[3], int by) const
    {
        constexpr LumaShare in = LumaShareOf(YuvColour::kBt709), to = LumaShareOf(YuvColour::kBt2020);   // the light's shares: BT.709 primaries
        constexpr YuvCodes out = CodesOf(YuvColour::kLimited, kBits);
        const auto code = [](float v, float zero, float whole) { return uint16_t(std::clamp(int(zero + whole * v + 0.5f), 0, int(out.most))); };
        const float perLuma = 1 / m_in.luma, perChroma = 1 / m_in.chroma, s = m_scale;
        const auto *pu = reinterpret_cast<const T*>(src[1] + ss[1] * by), *pv = reinterpret_cast<const T*>(src[2] + ss[2] * by);
        auto *du = reinterpret_cast<uint16_t*>(dst[1] + ds[1] * by), *dv = reinterpret_cast<uint16_t*>(dst[2] + ds[2] * by);
        const int lines = std::min(2, h - by * 2);
        for (int bx = 0; bx < (w + 1) / 2; ++bx) {
            const float cb = (float(pu[bx]) - m_in.mid) * perChroma, cr = (float(pv[bx]) - m_in.mid) * perChroma;
            const float addR = float(m_share.rv) * cr, addG = float(m_share.gu) * cb + float(m_share.gv) * cr, addB = float(m_share.bu) * cb;
            const int wide = std::min(2, w - bx * 2); float sumB = 0, sumR = 0;
            for (int line = 0; line < lines; ++line) {
                const T* const py = reinterpret_cast<const T*>(src[0] + ss[0] * (by * 2 + line)) + bx * 2; uint16_t* const dy = reinterpret_cast<uint16_t*>(dst[0] + ds[0] * (by * 2 + line)) + bx * 2;
                for (int x = 0; x < wide; ++x) {
                    const float l = (float(py[x]) - m_in.black) * perLuma;
                    Light r = m_light[size_t(Step(l + addR))], g = m_light[size_t(Step(l + addG))], b = m_light[size_t(Step(l + addB))];
                    if (m_primaries2020) { const float R = r.light, G = g.light, B = b.light; const auto as709 = [&](int c) { return Of(std::clamp(Row(kTo709[c], R, G, B), 0.0f, 1.0f)); }; r = as709(0); g = as709(1); b = as709(2); }   // sdr_curve.hlsli To709
                    const float Y = in.r * r.light + (1 - in.r - in.b) * g.light + in.b * b.light, most = std::max(r.light, std::max(g.light, b.light));
                    const float gain = m_gain[size_t(Step(most + (Y - most) * (2.0f / 3.0f)))] * s;
                    const float R = r.light * gain + r.own * s, G = g.light * gain + g.own * s, B = b.light * gain + b.own * s;
                    const float e0 = Pq(Row(kTo2020[0], R, G, B)), e1 = Pq(Row(kTo2020[1], R, G, B)), e2 = Pq(Row(kTo2020[2], R, G, B));
                    const float luma = to.r * e0 + (1 - to.r - to.b) * e1 + to.b * e2;
                    dy[x] = code(luma, out.black, out.luma);
                    sumB += e2 - luma; sumR += e0 - luma;
                }
            }
            const float n = float(lines * wide);
            du[bx] = code(sumB / (n * 2 * (1 - to.b)), out.mid, out.chroma); dv[bx] = code(sumR / (n * 2 * (1 - to.r)), out.mid, out.chroma);
        }
    }
    bool m_primaries2020; ChromaShare m_share; YuvCodes m_in; bool m_wide; float m_scale;
    std::vector<Light> m_light = std::vector<Light>(kSteps + 1); std::vector<float> m_gain = std::vector<float>(kSteps + 1), m_pq = std::vector<float>(kPqSteps);
    std::shared_ptr<RowCrew> m_crew;
};

}  // namespace pm::hdr
