// logic/picture/recode.h - a planar 4:2:0 picture's codes written anew in another range and another matrix, in place: a player that takes every picture of ours for
// limited range, and for the matrix that goes with its size, gets the film's own pictures so too, before any engine sees them, and no two pictures of a stream differ. Pure.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
#include "../../base/rows.h"
#include "out_yuv.h"

namespace pm {

class Recode {
public:
    Recode(const YuvColour& from, const YuvColour& to, int bits, int threads = 0) : m_wide(bits > 8), m_crew(RowCrew::Of(threads)), m_a(CodesOf(from.range, bits)), m_b(CodesOf(to.range, bits))
    {
        for (int c = 0; c <= int(m_a.most); ++c) {
            m_luma.push_back(Code(m_b.black + (float(c) - m_a.black) * m_b.luma / m_a.luma));
            m_chroma.push_back(Code(m_b.mid + (float(c) - m_a.mid) * m_b.chroma / m_a.chroma));
        }
        const LumaShare n = LumaShareOf(to.matrix); const ChromaShare c = ChromaShareOf(from.matrix), d = ChromaShareOf(to.matrix);
        if (!(m_turns = !SameShare(from.matrix, to.matrix))) return;
        // grey stays grey, so the luma takes a share of the chroma and the chroma is turned within itself, all through R', G', B'
        const double g = 1 - n.r - n.b, yu = g * c.gu + n.b * c.bu, yv = n.r * c.rv + g * c.gv;
        m_y = { float(yu), float(yv) }; m_u = { float((c.bu - yu) / d.bu), float(-yv / d.bu) }; m_v = { float(-yu / d.rv), float((c.rv - yv) / d.rv) };
    }
    static constexpr bool SameShare(int a, int b) { return LumaShareOf(a).r == LumaShareOf(b).r; }
    void Run(uint8_t* const plane[], const ptrdiff_t stride[], int w, int h) const
    {
        if (m_turns) return m_wide ? Turn<uint16_t>(plane, stride, w, h) : Turn<uint8_t>(plane, stride, w, h);
        constexpr int kPlanes = 3;
        (*m_crew)((h + 1) / 2, [&](int from, int to) {
            for (int i = 0; i < kPlanes; ++i) {
                const int each = i ? 1 : 2, n = i ? (w + 1) / 2 : w, end = std::min(to * each, i ? (h + 1) / 2 : h);
                for (int y = from * each; y < end; ++y) Row(plane[i] + stride[i] * y, n, i ? m_chroma : m_luma);
            }
        });
    }
private:
    using Table = std::vector<uint16_t>;
    struct Of { float u = 0, v = 0; };
    uint16_t Code(float v) const { return uint16_t(std::lround(std::clamp(v, 0.0f, m_b.most))); }
    void Row(uint8_t* row, int n, const Table& t) const
    {
        auto* wide = reinterpret_cast<uint16_t*>(row);
        if (m_wide) for (int x = 0; x < n; ++x) wide[x] = t[std::min<size_t>(wide[x], t.size() - 1)];
        else for (int x = 0; x < n; ++x) row[x] = uint8_t(t[row[x]]);
    }
    // the luma first, with the old chroma at each of its places (between two lines, on the left column of two), then the chroma
    template <class T> void Turn(uint8_t* const plane[], const ptrdiff_t stride[], int w, int h) const
    {
        const int cw = (w + 1) / 2, ch = (h + 1) / 2;
        const auto row = [&](int i, int y) { return reinterpret_cast<T*>(plane[i] + stride[i] * y); };
        const auto of = [&](const Of& k, float u, float v) { return (k.u * (u - m_a.mid) + k.v * (v - m_a.mid)) / m_a.chroma; };
        (*m_crew)(ch, [&](int from, int to) {
            std::vector<float> adds(size_t(cw) + 1);
            for (int y = 2 * from; y < std::min(2 * to, h); ++y) {
                constexpr float kNear = 0.75f, kFar = 0.25f;   // the chroma lines a luma line lies between
                const int at = y / 2, beside = std::clamp(y & 1 ? at + 1 : at - 1, 0, ch - 1);
                const T *u = row(1, at), *v = row(2, at), *u2 = row(1, beside), *v2 = row(2, beside); T* const l = row(0, y);
                for (int x = 0; x < cw; ++x) adds[size_t(x)] = m_b.luma * of(m_y, kNear * u[x] + kFar * u2[x], kNear * v[x] + kFar * v2[x]);
                adds[size_t(cw)] = adds[size_t(cw) - 1];
                for (int x = 0; x < w; ++x) {
                    const float add = x & 1 ? (adds[size_t(x / 2)] + adds[size_t(x / 2) + 1]) / 2 : adds[size_t(x / 2)];
                    l[x] = T(Code(m_b.black + (float(l[x]) - m_a.black) * m_b.luma / m_a.luma + add));
                }
            }
        });
        (*m_crew)(ch, [&](int from, int to) {
            for (int y = from; y < to; ++y) {
                T *const u = row(1, y), *const v = row(2, y);
                for (int x = 0; x < cw; ++x) { const float cu = u[x], cv = v[x]; u[x] = T(Code(m_b.mid + m_b.chroma * of(m_u, cu, cv))); v[x] = T(Code(m_b.mid + m_b.chroma * of(m_v, cu, cv))); }
            }
        });
    }
    bool m_wide, m_turns = false;
    std::shared_ptr<RowCrew> m_crew;
    YuvCodes m_a, m_b;
    Of m_y, m_u, m_v;
    Table m_luma, m_chroma;
};

}  // namespace pm
