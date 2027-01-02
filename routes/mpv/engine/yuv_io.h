// The frame layouts the engines behind pmeng meet on the CPU: the filter's YUV 4:2:0 (planar 8 / 10 bit LSB-aligned,
// NV12, P010 MSB-aligned) to and from three planes of samples (8-bit bytes, or 16-bit words LSB-aligned at `bits`).
// Used by every engine for frames in host memory: they take planar pictures; a bit depth change on the
// way out (an engine working at 8 bits on a 10-bit stream, or the reverse) shifts the samples.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>
#include "pmeng.h"
#include "../../../engines/portable/vision_rows.h"   // PlanesOf

namespace pme::yuv {

inline bool Ten(uint32_t f) { return f == PMENG_FMT_P010 || f == PMENG_FMT_YUV420P10; }
inline bool Semi(uint32_t f) { return f == PMENG_FMT_NV12 || f == PMENG_FMT_P010; }
inline int ShiftOf(uint32_t f) { constexpr int kP010 = 6; return f == PMENG_FMT_P010 ? kP010 : 0; }   // how far up a sample's bits lie
inline bool Supported(uint32_t f) { return f == PMENG_FMT_YUV420P || f == PMENG_FMT_YUV420P10 || f == PMENG_FMT_NV12 || f == PMENG_FMT_P010; }

inline constexpr int kPlanes = 3;   // Y, U, V

// planar scratch of one picture
struct Planes {
    int w = 0, h = 0, bits = 8;
    std::vector<uint8_t> p[kPlanes];
    size_t stride[kPlanes] = {};
    void Resize(int width, int height, int b)
    {
        w = width; h = height; bits = b;
        const size_t bps = b > 8 ? 2 : 1, cw = size_t((w + 1) / 2), ch = size_t((h + 1) / 2);
        stride[0] = size_t(w) * bps; stride[1] = stride[2] = cw * bps;
        p[0].resize(stride[0] * size_t(h)); p[1].resize(stride[1] * ch); p[2].resize(stride[2] * ch);
    }
};

// the same planes with 10 bits a sample
inline uint32_t Deep(uint32_t fmt) { return fmt == PMENG_FMT_YUV420P ? uint32_t(PMENG_FMT_YUV420P10) : fmt == PMENG_FMT_NV12 ? uint32_t(PMENG_FMT_P010) : fmt; }

// the caller's frame -> planar at the frame's own depth (P010's MSB samples moved to LSB)
inline void ToPlanar(const pmeng_image& s, uint32_t fmt, Planes& d)
{
    const int w = d.w, h = d.h, ch = (h + 1) / 2, cw = (w + 1) / 2;
    if (!Semi(fmt)) {
        for (int r = 0; r < h; ++r) std::memcpy(&d.p[0][size_t(r) * d.stride[0]], s.data[0] + r * s.linesize[0], d.stride[0]);
        for (int i = 1; i < kPlanes; ++i) for (int r = 0; r < ch; ++r) std::memcpy(&d.p[i][size_t(r) * d.stride[i]], s.data[i] + r * s.linesize[i], d.stride[i]);
    } else if (!Ten(fmt)) {
        for (int r = 0; r < h; ++r) std::memcpy(&d.p[0][size_t(r) * d.stride[0]], s.data[0] + r * s.linesize[0], d.stride[0]);
        for (int r = 0; r < ch; ++r) {
            const uint8_t* q = s.data[1] + r * s.linesize[1];
            uint8_t* u = &d.p[1][size_t(r) * d.stride[1]]; uint8_t* v = &d.p[2][size_t(r) * d.stride[2]];
            for (int x = 0; x < cw; ++x) { u[x] = q[2 * x]; v[x] = q[2 * x + 1]; }
        }
    } else {
        for (int r = 0; r < h; ++r) {
            const uint16_t* q = reinterpret_cast<const uint16_t*>(s.data[0] + r * s.linesize[0]);
            uint16_t* y = reinterpret_cast<uint16_t*>(&d.p[0][size_t(r) * d.stride[0]]);
            for (int x = 0; x < w; ++x) y[x] = uint16_t(q[x] >> 6);
        }
        for (int r = 0; r < ch; ++r) {
            const uint16_t* q = reinterpret_cast<const uint16_t*>(s.data[1] + r * s.linesize[1]);
            uint16_t* u = reinterpret_cast<uint16_t*>(&d.p[1][size_t(r) * d.stride[1]]);
            uint16_t* v = reinterpret_cast<uint16_t*>(&d.p[2][size_t(r) * d.stride[2]]);
            for (int x = 0; x < cw; ++x) { u[x] = uint16_t(q[2 * x] >> 6); v[x] = uint16_t(q[2 * x + 1] >> 6); }
        }
    }
}

// rows of samples, each moved down / up by so many bits; the same width and no move: copied
template <class S, class D> void Row(const S* s, D* d, int n, int down, int up)
{
    if constexpr (sizeof(S) == sizeof(D)) if (!down && !up) { std::memcpy(d, s, size_t(n) * sizeof(D)); return; }
    for (int x = 0; x < n; ++x) d[x] = D((uint32_t(s[x]) >> down) << up);
}
template <class S, class D> void Rows(const uint8_t* const src[3], const size_t pitch[3], int w, int h, bool semi, const pmeng_image& d, int down, int up)
{
    auto in = [&](int p, int r) { return reinterpret_cast<const S*>(src[p] + pitch[p] * size_t(r)); };
    auto out = [&](int p, int r) { return reinterpret_cast<D*>(d.data[p] + r * d.linesize[p]); };
    const int cw = (w + 1) / 2;
    for (int r = 0; r < h; ++r) Row(in(0, r), out(0, r), w, down, up);
    for (int r = 0; r < (h + 1) / 2; ++r) {
        if (!semi) { for (int i = 1; i < kPlanes; ++i) Row(in(i, r), out(i, r), cw, down, up); continue; }
        const S* u = in(1, r); const S* v = in(2, r); D* o = out(1, r);
        for (int x = 0; x < cw; ++x) { o[2 * x] = D((uint32_t(u[x]) >> down) << up); o[2 * x + 1] = D((uint32_t(v[x]) >> down) << up); }
    }
}
// three planes of samples at `bits` (stored as bytes, or as 16-bit words LSB-aligned when `words`; default: words above
// 8 bits) -> the caller's frame in `fmt`, w x h
inline void FromPlanes(const uint8_t* const src[3], const size_t pitch[3], int bits, int w, int h, uint32_t fmt, const pmeng_image& d, int words = -1)
{
    const bool wide = words < 0 ? bits > 8 : words != 0, ten = Ten(fmt), semi = Semi(fmt);
    const int more = (ten ? 10 : 8) - bits, down = more < 0 ? -more : 0, up = (more > 0 ? more : 0) + (ten && semi ? 6 : 0);   // P010: MSB-aligned
    if (wide) { if (ten) Rows<uint16_t, uint16_t>(src, pitch, w, h, semi, d, down, up); else Rows<uint16_t, uint8_t>(src, pitch, w, h, semi, d, down, up); }
    else { if (ten) Rows<uint8_t, uint16_t>(src, pitch, w, h, semi, d, down, up); else Rows<uint8_t, uint8_t>(src, pitch, w, h, semi, d, down, up); }
}

inline void FromPlanar(const Planes& s, uint32_t fmt, const pmeng_image& d)
{
    const uint8_t* src[3] = { s.p[0].data(), s.p[1].data(), s.p[2].data() };
    FromPlanes(src, s.stride, s.bits, s.w, s.h, fmt, d);
}

// a picture in the caller's memory, for who changes it in its place (engines/portable/vision_rows.h)
inline pm::vision::PlanesOf<uint8_t> PlanesIn(const pmeng_image& i)
{
    const bool semi = Semi(i.fmt); return { i.data[0], i.linesize[0], i.data[1], semi ? i.data[1] + (Ten(i.fmt) ? 2 : 1) : i.data[2], i.linesize[1], semi ? 2 : 1 };
}

// planar pictures as an engine's views (YuvView / YuvOut of the engine's own header: data and stride a plane)
template <class V> void PointAt(Planes& s, V& v) { for (int i = 0; i < kPlanes; ++i) { v.data[i] = s.p[i].data(); v.stride[i] = ptrdiff_t(s.stride[i]); } }
inline void PointTo(Planes& s, pmeng_image& i) { for (int p = 0; p < kPlanes; ++p) { i.data[p] = s.p[p].data(); i.linesize[p] = ptrdiff_t(s.stride[p]); } }
template <class V> void PointAt(const pmeng_image& s, V& v) { for (int i = 0; i < kPlanes; ++i) { v.data[i] = s.data[i]; v.stride[i] = s.linesize[i]; } }

} // namespace pme::yuv
