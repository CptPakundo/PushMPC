// logic/picture/recode.h - a planar 4:2:0 picture's codes written anew in another range, in place: a player that takes every picture of ours for limited
// range gets the file's own pictures so too, and no two pictures of a stream differ. Pure.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "../../base/rows.h"
#include "out_yuv.h"

namespace pm {

class RangeRecode {
public:
    RangeRecode(int from, int to, int bits) : m_wide(bits > 8)
    {
        const YuvCodes a = CodesOf(from, bits), b = CodesOf(to, bits);
        const auto code = [&](float v) { return uint16_t(std::lround(std::clamp(v, 0.0f, b.most))); };
        for (int c = 0; c <= int(a.most); ++c) {
            m_luma.push_back(code(b.black + (float(c) - a.black) * b.luma / a.luma));
            m_chroma.push_back(code(b.mid + (float(c) - a.mid) * b.chroma / a.chroma));
        }
    }
    void Run(uint8_t* const plane[], const ptrdiff_t stride[], int w, int h, int threads = 0) const
    {
        constexpr int kPlanes = 3;
        OverRows((h + 1) / 2, threads, [&](int from, int to) {
            for (int i = 0; i < kPlanes; ++i) {
                const int each = i ? 1 : 2, n = i ? (w + 1) / 2 : w, end = std::min(to * each, i ? (h + 1) / 2 : h);
                for (int y = from * each; y < end; ++y) Row(plane[i] + stride[i] * y, n, i ? m_chroma : m_luma);
            }
        });
    }
private:
    using Table = std::vector<uint16_t>;
    void Row(uint8_t* row, int n, const Table& t) const
    {
        auto* wide = reinterpret_cast<uint16_t*>(row);
        if (m_wide) for (int x = 0; x < n; ++x) wide[x] = t[std::min<size_t>(wide[x], t.size() - 1)];
        else for (int x = 0; x < n; ++x) row[x] = uint8_t(t[row[x]]);
    }
    bool m_wide;
    Table m_luma, m_chroma;
};

}  // namespace pm
