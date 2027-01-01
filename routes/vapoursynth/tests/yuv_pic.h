// yuv_pic.h: a planar 4:2:0 picture of 8 to 16 bits for the tests and benches of the portable engines, by sample and as the packed bytes a host holds
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
#include "portable_engine.h"   // YuvView, YuvOut

using pmvs::portable::YuvOut;
using pmvs::portable::YuvView;

struct Pic {
    int w = 0, h = 0, bits = 8;
    std::vector<uint16_t> p[3];
    Pic() = default;
    Pic(int W, int H, int B) : w(W), h(H), bits(B) { for (int i = 0; i < 3; ++i) p[i].assign(size_t(i ? ((W + 1) / 2) * ((H + 1) / 2) : W * H), uint16_t(128 << (B - 8))); }
    void Alloc(int W, int H, int B) { w = W; h = H; bits = B; for (int i = 0; i < 3; ++i) p[i].assign(size_t(PW(i)) * size_t(PH(i)), 0); }
    int PW(int i) const { return i ? (w + 1) / 2 : w; }
    int PH(int i) const { return i ? (h + 1) / 2 : h; }
    uint16_t& At(int i, int x, int y) { return p[i][size_t(y) * size_t(PW(i)) + size_t(x)]; }
    uint16_t At(int i, int x, int y) const { return p[i][size_t(y) * size_t(PW(i)) + size_t(x)]; }
    // packed bytes as VapourSynth would hold them
    std::vector<uint8_t> bytes[3];
    YuvView View()
    {
        YuvView v; v.width = w; v.height = h; v.bits = bits;
        const int bps = bits > 8 ? 2 : 1;
        for (int i = 0; i < 3; ++i) {
            bytes[i].resize(p[i].size() * size_t(bps));
            for (size_t k = 0; k < p[i].size(); ++k) {
                if (bps == 1) bytes[i][k] = uint8_t(p[i][k]);
                else std::memcpy(&bytes[i][k * 2], &p[i][k], 2);
            }
            v.data[i] = bytes[i].data(); v.stride[i] = ptrdiff_t(PW(i)) * bps;
        }
        return v;
    }
    YuvOut Out()
    {
        const int bps = bits > 8 ? 2 : 1;
        YuvOut o;
        for (int i = 0; i < 3; ++i) { bytes[i].assign(p[i].size() * size_t(bps), 0); o.data[i] = bytes[i].data(); o.stride[i] = ptrdiff_t(PW(i)) * bps; }
        return o;
    }
    void FromBytes()
    {
        const int bps = bits > 8 ? 2 : 1;
        for (int i = 0; i < 3; ++i)
            for (size_t k = 0; k < p[i].size(); ++k) {
                if (bps == 1) p[i][k] = bytes[i][k];
                else std::memcpy(&p[i][k], &bytes[i][k * 2], 2);
            }
    }
};
