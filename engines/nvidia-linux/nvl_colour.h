// pushmpc.Enhance, backend "nvidia" on Linux: the colour conversions between VapourSynth's planar YUV 4:2:0 and the
// packed RGB the NVIDIA Video Effects take (NvCVImage RGBA U8 chunky, RGB10A2 P32 chunky), shared by the CUDA kernels
// (nvl_kernels.cu) and the CPU unit tests (nvl_test.cpp): one definition of every formula.
//
//   in:  Y, Cb, Cr at 8..16 bits, limited or full range, matrix BT.601 / BT.709 / BT.2020 NCL (H.273 codes 5/6, 1, 9;
//        others fall back to BT.709); chroma 4:2:0 left-sited (MPEG-2, H.273 chroma location 0: horizontally co-sited
//        with the even luma column, vertically between the rows), bilinear upsampling.
//   rgb: R'G'B' in the source's own transfer (no linearisation: VSR, TrueHDR and VFG all take gamma-encoded video),
//        packed as RGBA8 (r | g << 8 | b << 16 | 0xFF << 24) or RGB10A2 (r | g << 10 | b << 20 | 3 << 30).
//   out: Y'CbCr 4:2:0 at 8 or 10 bits, matrix and range the caller's (EngineConfig::as), chroma where it came in (ChromaOf).
#pragma once
#include <math.h>
#include <cmath>
#include <cstdint>
#include <vector>
#include "../../logic/picture/out_yuv.h"

#if defined(__CUDACC__)
#define NVL_HD __host__ __device__ __forceinline__
#else
#define NVL_HD inline
#endif

namespace pmvs::nvl {

struct Coeffs { float kr, kb; };
// H.273 matrix code -> luma coefficients (on the host: the kernels are handed them)
inline Coeffs MatrixCoeffs(int matrix)
{
    constexpr int kSmpte240 = 7;
    const pm::LumaShare s = pm::LumaShareOf(matrix);
    return matrix == kSmpte240 ? Coeffs{ 0.212f, 0.087f } : Coeffs{ s.r, s.b };
}

struct InFormat {
    int bits = 8;        // 8..16
    bool full = false;   // full range (VapourSynth _Range 1)
    int matrix = 1;      // H.273
};

NVL_HD float Clamp01(float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }

// normalised Y' (0..1) and Cb, Cr (-0.5..0.5) from code values
NVL_HD void Normalise(const InFormat& f, float y, float cb, float cr, float& Y, float& Cb, float& Cr)
{
    if (f.full) {
        const float mx = float((1u << f.bits) - 1u), mid = float(1u << (f.bits - 1));
        Y = y / mx; Cb = (cb - mid) / mx; Cr = (cr - mid) / mx;
    } else {
        const float s = float(1u << (f.bits - 8));
        Y = (y / s - 16.f) / 219.f; Cb = (cb / s - 128.f) / 224.f; Cr = (cr / s - 128.f) / 224.f;
    }
}

NVL_HD void YuvToRgb(const Coeffs& k, float Y, float Cb, float Cr, float& r, float& g, float& b)
{
    const float kg = 1.f - k.kr - k.kb;
    r = Y + 2.f * (1.f - k.kr) * Cr;
    b = Y + 2.f * (1.f - k.kb) * Cb;
    g = (Y - k.kr * r - k.kb * b) / kg;
    r = Clamp01(r); g = Clamp01(g); b = Clamp01(b);
}
NVL_HD void RgbToYuv(const Coeffs& k, float r, float g, float b, float& Y, float& Cb, float& Cr)
{
    const float kg = 1.f - k.kr - k.kb;
    Y = k.kr * r + kg * g + k.kb * b;
    Cb = (b - Y) / (2.f * (1.f - k.kb));
    Cr = (r - Y) / (2.f * (1.f - k.kr));
}

NVL_HD uint32_t PackRgba8(float r, float g, float b)
{
    const uint32_t R = uint32_t(Clamp01(r) * 255.f + 0.5f), G = uint32_t(Clamp01(g) * 255.f + 0.5f), B = uint32_t(Clamp01(b) * 255.f + 0.5f);
    return R | (G << 8) | (B << 16) | 0xFF000000u;
}
NVL_HD uint32_t PackRgb10a2(float r, float g, float b)
{
    const uint32_t R = uint32_t(Clamp01(r) * 1023.f + 0.5f), G = uint32_t(Clamp01(g) * 1023.f + 0.5f), B = uint32_t(Clamp01(b) * 1023.f + 0.5f);
    return R | (G << 10) | (B << 20) | 0xC0000000u;
}
NVL_HD void Unpack(uint32_t w, bool tenBit, float& r, float& g, float& b)
{
    if (tenBit) { r = float(w & 1023u) / 1023.f; g = float((w >> 10) & 1023u) / 1023.f; b = float((w >> 20) & 1023u) / 1023.f; }
    else { r = float(w & 255u) / 255.f; g = float((w >> 8) & 255u) / 255.f; b = float((w >> 16) & 255u) / 255.f; }
}

// code values of a range (pm::CodesOf)
NVL_HD uint32_t CodeY(float Y, const pm::YuvCodes& c) { return uint32_t(c.black + c.luma * Clamp01(Y) + 0.5f); }
NVL_HD uint32_t CodeC(float C, const pm::YuvCodes& c)
{
    const float v = c.mid + c.chroma * (C < -0.5f ? -0.5f : C > 0.5f ? 0.5f : C);
    return uint32_t((v > c.most ? c.most : v) + 0.5f);
}

// The chroma sample positions for luma pixel (x, y) of a left-sited 4:2:0 plane of cw x ch: the two columns / rows and
// the bilinear weights of the second ones.
struct ChromaTap { int x0, x1, y0, y1; float fx, fy; };
NVL_HD ChromaTap ChromaAt(int x, int y, int cw, int ch)
{
    ChromaTap t;
    // horizontally co-sited: luma x = 2 cx  ->  cx = x / 2
    const float cx = 0.5f * float(x);
    // vertically centred: luma y = 2 cy + 0.5  ->  cy = (y - 0.5) / 2
    const float cy = 0.5f * (float(y) - 0.5f);
    const float fx0 = floorf(cx), fy0 = floorf(cy);
    t.fx = cx - fx0; t.fy = cy - fy0;
    int x0 = int(fx0), y0 = int(fy0);
    int x1 = x0 + 1, y1 = y0 + 1;
    x0 = x0 < 0 ? 0 : x0 >= cw ? cw - 1 : x0; x1 = x1 < 0 ? 0 : x1 >= cw ? cw - 1 : x1;
    y0 = y0 < 0 ? 0 : y0 >= ch ? ch - 1 : y0; y1 = y1 < 0 ? 0 : y1 >= ch ? ch - 1 : y1;
    t.x0 = x0; t.x1 = x1; t.y0 = y0; t.y1 = y1;
    return t;
}
// The colour of the 4:2:0 sample (cx, cy) of a packed picture of w x h, read(x, y) its word: where ChromaAt takes a film's to be, so a picture
// that comes back keeps its colour's place. [1 2 1] across round the even column, the mean of the two rows, as the core (filter_output.hlsl CS_RGB2P010_UV)
template <class Read> NVL_HD void ChromaOf(const Coeffs& k, int cx, int cy, int w, int h, bool tenBit, Read read, float& Cb, float& Cr)
{
    float c[3] = {}, Y;
    for (int dy = 0; dy < 2; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            const int x = 2 * cx + dx, y = 2 * cy + dy;
            float r, g, b;
            Unpack(read(x < 0 ? 0 : x >= w ? w - 1 : x, y >= h ? h - 1 : y), tenBit, r, g, b);
            const float weight = dx == 0 ? 0.25f : 0.125f;
            c[0] += weight * r; c[1] += weight * g; c[2] += weight * b;
        }
    RgbToYuv(k, c[0], c[1], c[2], Y, Cb, Cr);
}
NVL_HD float Bilerp(float a, float b, float c, float d, float fx, float fy)
{
    return (a * (1.f - fx) + b * fx) * (1.f - fy) + (c * (1.f - fx) + d * fx) * fy;
}

// One full conversion of a luma pixel; read(plane, x, y) returns the code value (any integer type).
template <class Read> NVL_HD uint32_t PixelToPacked(const InFormat& f, const Coeffs& k, int x, int y, int cw, int ch, bool tenBitOut, Read read)
{
    const ChromaTap t = ChromaAt(x, y, cw, ch);
    const float cb = Bilerp(float(read(1, t.x0, t.y0)), float(read(1, t.x1, t.y0)), float(read(1, t.x0, t.y1)), float(read(1, t.x1, t.y1)), t.fx, t.fy);
    const float cr = Bilerp(float(read(2, t.x0, t.y0)), float(read(2, t.x1, t.y0)), float(read(2, t.x0, t.y1)), float(read(2, t.x1, t.y1)), t.fx, t.fy);
    float Y, Cb, Cr, r, g, b;
    Normalise(f, float(read(0, x, y)), cb, cr, Y, Cb, Cr);
    YuvToRgb(k, Y, Cb, Cr, r, g, b);
    return tenBitOut ? PackRgb10a2(r, g, b) : PackRgba8(r, g, b);
}

} // namespace pmvs::nvl

namespace pmvs::nvl {
// the fast interpolation tier's flow arithmetic (nvl_kernels.cu nvl_warp; nvl_test checks it): intermediate flows at time
// t from the two directions (Super SloMo's linear approximation), and a side's weight from its round-trip error
NVL_HD void IntermediateFlows(float t, float f01x, float f01y, float f10x, float f10y, float& t0x, float& t0y, float& t1x, float& t1y)
{
    const float u = 1.f - t;
    t0x = -u * t * f01x + t * t * f10x; t0y = -u * t * f01y + t * t * f10y;
    t1x = u * u * f01x - t * u * f10x;  t1y = u * u * f01y - t * u * f10y;
}
NVL_HD float RoundTripWeight(float timeWeight, float errPixels) { return timeWeight / (1.f + 0.5f * errPixels * errPixels); }
} // namespace pmvs::nvl

namespace pmvs::nvl {
// ---- supersampling's shrink (nvl_kernels.cu nvl_shrink; nvl_test checks it): RTX VSR's picture, larger than the output, fitted into it as the core
// does it (the engine's SrResolve.hlsl): Lanczos-2 in linear light, row by row and then the column, an HDR value held between those it is made of
NVL_HD float Lanczos2(float x)   // the engine's own polynomial (Lanczos2AA.hlsli)
{
    const float u = x * x, edge = 1.f - 0.25f * u;
    const float p = ((((-0.00009722712f * u + 0.002066204f) * u - 0.02167649f) * u + 0.14157045f) * u - 0.55597864f) * u + 0.99999049f;
    return u < 4.f ? (1.f - u) * edge * edge * p : 0.f;
}
// SMPTE ST 2084's numbers
constexpr float kPqM1 = 2610.f / 16384.f, kPqM2 = 2523.f / 32.f, kPqC1 = 3424.f / 4096.f, kPqC2 = 2413.f / 128.f, kPqC3 = 2392.f / 128.f;
// sRGB's (IEC 61966-2-1)
constexpr float kSrgbKnee = 0.04045f, kSrgbSlope = 12.92f, kSrgbLift = 0.055f, kSrgbPower = 2.4f;
constexpr int kRgb = 3;
NVL_HD float ToLight(float v, bool pq)
{
    if (!pq) return v <= kSrgbKnee ? v / kSrgbSlope : powf((v + kSrgbLift) / (1.f + kSrgbLift), kSrgbPower);
    const float p = powf(v, 1.f / kPqM2), n = p - kPqC1;
    return n <= 0.f ? 0.f : powf(n / (kPqC2 - kPqC3 * p), 1.f / kPqM1);
}
NVL_HD float FromLight(float v, bool pq)
{
    v = Clamp01(v);
    if (!pq) return v <= kSrgbKnee / kSrgbSlope ? v * kSrgbSlope : (1.f + kSrgbLift) * powf(v, 1.f / kSrgbPower) - kSrgbLift;
    const float p = powf(v, kPqM1);
    return powf((kPqC1 + kPqC2 * p) / (1.f + kPqC3 * p), kPqM2);
}
// every code of a channel in linear light: a shrink reads 64 pixels for each one it writes
inline std::vector<float> LinearTable(bool tenBit, bool pq)
{
    std::vector<float> t(tenBit ? 1024 : 256);
    for (size_t i = 0; i < t.size(); ++i) t[i] = ToLight(float(i) / float(t.size() - 1), pq);
    return t;
}
// the pixels one output pixel is made of along one side, and the weight of one of them
struct ShrinkSpan { float centre, inv; int first, end; };
NVL_HD ShrinkSpan ShrinkAt(int pixel, float scale)
{
    ShrinkSpan s;
    const float radius = 2.f * (scale > 1.f ? scale : 1.f);
    s.centre = (float(pixel) + 0.5f) * scale - 0.5f; s.inv = 2.f / radius;
    s.first = int(floorf(s.centre - radius)) + 1; s.end = int(ceilf(s.centre + radius));
    return s;
}
struct ShrinkSum {
    float v[kRgb] = {}, lo[kRgb] = {}, hi[kRgb] = {}, weight = 0.f; bool any = false;   // lo, hi: of the pixels with a weight above 0
    NVL_HD void Add(const float (&c)[kRgb], float w)
    {
        weight += w;
        for (int i = 0; i < kRgb; ++i) { v[i] += c[i] * w; if (w > 0.f) { lo[i] = any && lo[i] < c[i] ? lo[i] : c[i]; hi[i] = any && hi[i] > c[i] ? hi[i] : c[i]; } }
        any = any || w > 0.f;
    }
    NVL_HD void Finish(float (&o)[kRgb], bool hold) const
    {
        for (int i = 0; i < kRgb; ++i) { o[i] = v[i] / weight; if (hold) o[i] = o[i] < lo[i] ? lo[i] : o[i] > hi[i] ? hi[i] : o[i]; }
    }
};
template <class Read> NVL_HD uint32_t ShrinkPixel(int x, int y, int iw, int ih, int w, int h, bool tenBit, bool pq, const float* linear, Read read)
{
    const ShrinkSpan sx = ShrinkAt(x, float(iw) / float(w)), sy = ShrinkAt(y, float(ih) / float(h));
    const uint32_t shift = tenBit ? 10u : 8u, mask = tenBit ? 1023u : 255u;
    ShrinkSum column;
    for (int py = sy.first; py < sy.end; ++py) {
        ShrinkSum row;
        const int cy = py < 0 ? 0 : py >= ih ? ih - 1 : py;
        for (int px = sx.first; px < sx.end; ++px) {
            const uint32_t v = read(px < 0 ? 0 : px >= iw ? iw - 1 : px, cy);
            const float c[kRgb] = { linear[v & mask], linear[(v >> shift) & mask], linear[(v >> (2u * shift)) & mask] };
            row.Add(c, Lanczos2((float(px) - sx.centre) * sx.inv));
        }
        float r[kRgb];
        row.Finish(r, pq);
        column.Add(r, Lanczos2((float(py) - sy.centre) * sy.inv));
    }
    float o[kRgb];
    column.Finish(o, pq);
    const float r = FromLight(o[0], pq), g = FromLight(o[1], pq), b = FromLight(o[2], pq);
    return tenBit ? PackRgb10a2(r, g, b) : PackRgba8(r, g, b);
}
} // namespace pmvs::nvl

namespace pmvs::nvl {
// ---- Colour vision assist over a 4:2:0 block as it is written (nvl_kernels.cu nvl_packed_to_yuv420_seen; nvl_test checks it): the rule every engine has for such pictures (engines/portable/vision_rows.h), on the codes
// that would go out without it: each pixel is changed with the block's one colour, the mean of the four colours goes out, and a block without colour keeps its codes
struct Seen { float row[kRgb][kRgb], power; };   // the whole step over the light, by its rows (logic/picture/colour_vision.h NumbersOf, on the host); how the picture holds light: by this power, or 0: PQ
constexpr int kBlock = 4;
// PQ by what its power is short of 1: c2 - c3 p and p - c1, as ToLight has them, lose the last digits near white, and a dark channel beside two bright ones shows that
NVL_HD float SeenLight(float v, float power)
{
    if (power > 0.f) return powf(v, power);
    if (v <= 0.f) return 0.f;
    const float less = -expm1f(logf(v) / kPqM2), n = (1.f - kPqC1) - less;
    return n <= 0.f ? 0.f : powf(n / ((kPqC2 - kPqC3) + kPqC3 * less), 1.f / kPqM1);
}
NVL_HD float SeenShown(float l, float power) { return power > 0.f ? powf(Clamp01(l), 1.f / power) : FromLight(l, true); }
// A PQ pixel of which one channel all but cancels out: what is left of two bright lights of 32 bits is their rounding, several codes of a dark one. So few pixels are that they may take doubles (the other engines:
// engine/shaders/seen_sure.hlsli, engines/portable/vision_rows.h)
constexpr float kSure = 1.f / 1024.f;   // of the brightest light the pixel has
NVL_HD double SeenSureLight(double v)
{
    if (v <= 0) return 0;
    const double less = -expm1(log(v < 1 ? v : 1) / double(kPqM2)), n = (1 - double(kPqC1)) - less;
    return n <= 0 ? 0 : pow(n / ((double(kPqC2) - double(kPqC3)) + double(kPqC3) * less), 1 / double(kPqM1));
}
NVL_HD void SeenSure(const Seen& s, const Coeffs& k, const pm::YuvCodes& c, uint32_t luma, uint32_t u, uint32_t v, float (&out)[kRgb])
{
    const double r = k.kr, b = k.kb, g = 1 - r - b, y = (double(luma) - c.black) / c.luma, cb = (double(u) - c.mid) / c.chroma, cr = (double(v) - c.mid) / c.chroma, rv = 2 * (1 - r), bu = 2 * (1 - b);
    const double lit[kRgb] = { SeenSureLight(y + rv * cr), SeenSureLight(y - bu * b / g * cb - rv * r / g * cr), SeenSureLight(y + bu * cb) };
    for (int i = 0; i < kRgb; ++i) out[i] = SeenShown(float(s.row[i][0] * lit[0] + s.row[i][1] * lit[1] + s.row[i][2] * lit[2]), s.power);
}
// luma: of the block's n pixels (fewer than four at a picture's odd edge)
NVL_HD void SeenBlock(const Seen& s, const Coeffs& k, const pm::YuvCodes& c, uint32_t (&luma)[kBlock], int n, uint32_t& u, uint32_t& v)
{
    if (float(u) == c.mid && float(v) == c.mid) return;
    const float cb = (float(u) - c.mid) / c.chroma, cr = (float(v) - c.mid) / c.chroma;
    float Cb = 0.f, Cr = 0.f;
    for (int i = 0; i < n; ++i) {
        float in[kRgb], out[kRgb], Y, b, r;
        YuvToRgb(k, (float(luma[i]) - c.black) / c.luma, cb, cr, in[0], in[1], in[2]);
        for (float& x : in) x = SeenLight(x, s.power);
        bool sure = false; const float most = fmaxf(in[0], fmaxf(in[1], in[2])) * kSure;
        for (int y = 0; y < kRgb; ++y) { const float lit = s.row[y][0] * in[0] + s.row[y][1] * in[1] + s.row[y][2] * in[2]; sure |= fabsf(lit) < most; out[y] = SeenShown(lit, s.power); }
        if (sure && s.power <= 0.f) SeenSure(s, k, c, luma[i], u, v, out);
        RgbToYuv(k, out[0], out[1], out[2], Y, b, r);
        luma[i] = CodeY(Y, c); Cb += b / float(n); Cr += r / float(n);
    }
    u = CodeC(Cb, c); v = CodeC(Cr, c);
}
} // namespace pmvs::nvl
