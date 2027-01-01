// engines/portable/vision_rows.h - Colour vision assist (logic/picture/colour_vision.h) on the processor: over a finished 4:2:0 picture in normal memory, 8 to 16 bits, its colour planar or interleaved,
// into another one laid out alike or in place. For the engines and players whose pictures pass through normal memory last; a card's: engine/shaders/seen_apart_yuv.hlsl.
// Each pixel is changed with the colour of its four, and the mean of the four colours goes out, as with the HDR curve (logic/hdr/sdr_to_hdr10.h). Where there is no colour the codes are copied: a grey
// stays the grey it was, to the bit. Pure. Contract: tests/contract/colour_vision.cpp
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
#include "../../base/rows.h"
#include "../../logic/picture/colour_vision.h"
#include "../../logic/picture/out_yuv.h"
#include "../grain/four.h"   // four floats at once

namespace pm::vision {

// how the film's pictures are coded; shift: how far up a sample's bits lie (P010: 6)
struct Coded {
    YuvColour codes; Light light = Light::Sdr; int bits = 8, shift = 0;
    friend constexpr bool operator==(const Coded& a, const Coded& b) { return a.codes == b.codes && a.light == b.light && a.bits == b.bits && a.shift == b.shift; }
};
template <class Byte> struct PlanesOf { Byte* luma; ptrdiff_t lumaPitch; Byte *u, *v; ptrdiff_t chromaPitch; int step = 1; };   // pitches in bytes; step: samples from one U to the next (2: U and V interleaved)

class Rows {
public:
    Rows(const Coded& as, int threads) : m_as(as), m_codes(CodesOf(as.codes.range, as.bits)), m_share(ChromaShareOf(as.codes.matrix)), m_luma(LumaShareOf(as.codes.matrix)), m_crew(RowCrew::Of(threads))
    {
        const double whole = WholeOf(as.light); double at = ToLight(0, as.light) / whole;
        for (int i = 0; i < kSteps + 1; ++i) { const double next = ToLight(double(i + 1) / kSteps, as.light) / whole; m_light[size_t(i)] = { float(at), i < kSteps ? float(next - at) : 0.0f }; at = next; }
        for (int i = 0; i < kTops; ++i) m_shown[size_t(i)] = float(ToShown(whole * From(kFirst + (uint32_t(i) << kShift) + (1u << kShift) / 2), as.light));
    }
    const Coded& As() const { return m_as; }
    // the picture of w x h; from may be to. Nothing is asked of a wish that is off
    void operator()(const PlanesOf<const uint8_t>& from, const PlanesOf<uint8_t>& to, int w, int h, const Wish& wish) const
    {
        const Numbers n = NumbersOf(wish, m_as.light);
        (*m_crew)((h + 1) / 2, [&](int a, int b) { for (int y = a; y < b; ++y) m_as.bits > 8 ? Two<uint16_t>(from, to, w, h, n, y) : Two<uint8_t>(from, to, w, h, n, y); });
    }
    void operator()(const PlanesOf<uint8_t>& on, int w, int h, const Wish& wish) const { (*this)({ on.luma, on.lumaPitch, on.u, on.v, on.chromaPitch, on.step }, on, w, h, wish); }

private:
    // light as a share of the whole. A value's: between two steps of a table, since what a dark channel keeps beside a bright one is a small difference. Its value again: a table by shares of an
    // octave, the upper bits of the number itself (sdr_to_hdr10.h), under half a code of 10 bits
    static constexpr int kSteps = 4096, kOctaves = 32, kShift = 13, kTops = kOctaves << (23 - kShift);
    static constexpr uint32_t kFirst = uint32_t(127 - kOctaves) << 23, kLast = (127u << 23) - 1;   // 2^-32, and the last number under 1
    struct Step { float at, rise; };
    static float From(uint32_t bits) { float v; std::memcpy(&v, &bits, sizeof v); return v; }
    static constexpr int kPart = 64;   // pixels of a row at once: in the processor's nearest memory
    Four LightOf(Four v) const
    {
        int32_t at[kFour]; const Four x = Least(Most(v, Same(0)), Same(1)) * Same(float(kSteps)), past = x - Whole(x, at);
        const float* const t = &m_light[0].at; float a[2 * kFour];
        for (int k = 0; k < kFour; k += 2) Store(a + 2 * k, Pairs(t + 2 * at[k], t + 2 * at[k + 1])); float is[kFour], rise[kFour]; for (int k = 0; k < kFour; ++k) is[k] = a[2 * k], rise[k] = a[2 * k + 1];
        return Load(is) + Load(rise) * past;
    }
    Four ShownOf(Four l) const
    {
        float in[kFour], is[kFour]; Store(in, Least(Most(l, Same(From(kFirst))), Same(From(kLast))));
        uint32_t at[kFour]; std::memcpy(at, in, sizeof at); for (int k = 0; k < kFour; ++k) is[k] = m_shown[(at[k] - kFirst) >> kShift];
        return Load(is);
    }
    // a PQ pixel of which one channel all but cancels out: what is left of two bright lights of 32 bits is their rounding, several codes of PQ. In doubles, then; few pixels of a film are (the shaders:
    // engine/shaders/seen_sure.hlsli)
    static constexpr float kSure = 1 / 1024.0f;   // of the brightest light the pixel has
    void Sure(int y, int u, int v, const Numbers& n, float& luma, float& blue, float& red) const
    {
        const double l = (y - m_codes.black) / double(m_codes.luma), cb = (u - m_codes.mid) / double(m_codes.chroma), cr = (v - m_codes.mid) / double(m_codes.chroma);
        const double in[kC] = { l + m_share.rv * cr, l + m_share.gu * cb + m_share.gv * cr, l + m_share.bu * cb }; double lit[kC], is[kC] = {};
        for (int c = 0; c < kC; ++c) lit[c] = ToLight(in[c], m_as.light);
        for (int c = 0; c < kC; ++c) { for (int i = 0; i < kC; ++i) is[c] += double(n.row[c][i]) * lit[i]; is[c] = std::clamp(ToShown(is[c], m_as.light), 0.0, 1.0); }
        const double whole = m_luma.r * is[0] + (1.0 - m_luma.r - m_luma.b) * is[1] + m_luma.b * is[2]; luma = float(whole); blue = float(is[2] - whole); red = float(is[0] - whole);
    }
    template <class T> void Two(const PlanesOf<const uint8_t>& from, const PlanesOf<uint8_t>& to, int w, int h, const Numbers& n, int by) const
    {
        const int lines = std::min(2, h - by * 2), up = m_as.shift, mid = int(m_codes.mid), most = int(m_codes.most);
        const auto in = [&](const uint8_t* plane, ptrdiff_t pitch, int y) { return reinterpret_cast<const T*>(plane + pitch * y); }; const auto out = [&](uint8_t* plane, ptrdiff_t pitch, int y) { return reinterpret_cast<T*>(plane + pitch * y); };
        const T *const pu = in(from.u, from.chromaPitch, by), *const pv = in(from.v, from.chromaPitch, by); T *const du = out(to.u, to.chromaPitch, by), *const dv = out(to.v, to.chromaPitch, by);
        const auto code = [&](float v, float zero, float whole) { return T(std::clamp(int(zero + whole * v + 0.5f), 0, most) << up); };
        const float perLuma = 1 / m_codes.luma, perChroma = 1 / m_codes.chroma, perB = 1 / (2 * (1 - m_luma.b)), perR = 1 / (2 * (1 - m_luma.r));
        const Four shareR = Same(m_luma.r), shareG = Same(1 - m_luma.r - m_luma.b), shareB = Same(m_luma.b); Four m[kC][kC]; for (int y = 0; y < kC; ++y) for (int x = 0; x < kC; ++x) m[y][x] = Same(n.row[y][x]);
        for (int x0 = 0; x0 < w; x0 += kPart) {
            const int wide = std::min(kPart, w - x0), half = (wide + 1) / 2, c0 = x0 / 2; bool colour = false; int u[kPart / 2], v[kPart / 2];
            for (int i = 0; i < half; ++i) { u[i] = pu[(c0 + i) * from.step] >> up; v[i] = pv[(c0 + i) * from.step] >> up; colour |= u[i] != mid || v[i] != mid; }
            float add[kC][kPart + 2], sum[2][kPart / 2] = {};   // what the colour adds to the luma, a pixel; what the changed one is, a block
            if (colour) for (int i = 0; i < half; ++i) {
                const float cb = float(u[i] - mid) * perChroma, cr = float(v[i] - mid) * perChroma, adds[kC] = { float(m_share.rv) * cr, float(m_share.gu) * cb + float(m_share.gv) * cr, float(m_share.bu) * cb };
                for (int c = 0; c < kC; ++c) add[c][2 * i] = add[c][2 * i + 1] = adds[c];
            }
            for (int line = 0; line < lines; ++line) {
                const T* const py = in(from.luma, from.lumaPitch, by * 2 + line) + x0; T* const dy = out(to.luma, to.lumaPitch, by * 2 + line) + x0;
                if (!colour) { if (dy != py) std::memcpy(dy, py, size_t(wide) * sizeof(T)); continue; }
                float l[kPart] = {}, luma[kPart], blue[kPart], red[kPart];
                for (int x = 0; x < wide; ++x) l[x] = (float(py[x] >> up) - m_codes.black) * perLuma;
                for (int x = wide; x < wide + kFour && x < kPart; ++x) for (auto& a : add) a[x] = 0;   // nobody's, up to the next four
                for (int x = 0; x < wide; x += kFour) {
                    const Four y = Load(l + x), r = LightOf(y + Load(add[0] + x)), g = LightOf(y + Load(add[1] + x)), b = LightOf(y + Load(add[2] + x));
                    const auto lit = [&](int c) { return (m[c][0] * r + m[c][1] * g) + m[c][2] * b; }; const Four lr = lit(0), lg = lit(1), lb = lit(2), R = ShownOf(lr), G = ShownOf(lg), B = ShownOf(lb), Y = (shareR * R + shareG * G) + shareB * B;
                    Store(luma + x, Y); Store(blue + x, B - Y); Store(red + x, R - Y);
                    if (m_as.light != Light::Pq) continue;
                    float cancels[kFour]; Store(cancels, Under(Least(Magnitude(lr), Least(Magnitude(lg), Magnitude(lb))), Most(r, Most(g, b)) * Same(kSure), Same(1), Same(0)));
                    for (int k = 0; k < kFour && x + k < wide; ++k) if (cancels[k] != 0) Sure(int(py[x + k] >> up), u[(x + k) / 2], v[(x + k) / 2], n, luma[x + k], blue[x + k], red[x + k]);
                }
                for (int x = 0; x < wide; ++x) { const int i = x / 2; dy[x] = u[i] == mid && v[i] == mid ? py[x] : code(luma[x], m_codes.black, m_codes.luma); sum[0][i] += blue[x]; sum[1][i] += red[x]; }
            }
            for (int i = 0; i < half; ++i) {
                T *const tu = du + (c0 + i) * to.step, *const tv = dv + (c0 + i) * to.step; const float each = 1 / float(lines * std::min(2, wide - 2 * i));
                if (u[i] == mid && v[i] == mid) { *tu = pu[(c0 + i) * from.step]; *tv = pv[(c0 + i) * from.step]; continue; }
                *tu = code(sum[0][i] * each * perB, m_codes.mid, m_codes.chroma); *tv = code(sum[1][i] * each * perR, m_codes.mid, m_codes.chroma);
            }
        }
    }
    Coded m_as; YuvCodes m_codes; ChromaShare m_share; LumaShare m_luma; std::shared_ptr<RowCrew> m_crew;
    std::vector<Step> m_light = std::vector<Step>(kSteps + 1); std::vector<float> m_shown = std::vector<float>(kTops);
};

}  // namespace pm::vision
