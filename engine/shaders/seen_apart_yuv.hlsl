// The Vulkan engine's last step with Colour vision assist (logic/picture/colour_vision.h) and no HDR made: the finished 4:2:0 picture in the film's own depth, matrix, range and light, and out
// in the same. Behind the HDR curve: sdr_curve_yuv.hlsl. Each pixel is changed with the colour of its four, and the mean of the four colours goes out, as there; where there is no colour the codes
// are copied. The processor's form has the same rule (engines/portable/vision_rows.h). BYTES: 1: samples of 8 bits; 2: of 16
#include "sdr_curve.hlsli"
#include "film_yuv.hlsli"        // a, b here, where no curve is: the highest code; what rgb has lost of its four numbers as it was cut to 32 bits; what white is above black, the colour's whole swing
#define FILM_LOW float4(a.y, a.z, a.w, b.x)
#define FILM_CODES float4(codes.x, b.y, codes.z, b.z)
#include "seen_apart_yuv.hlsli"
#include "seen_sure.hlsli"
#define PER (4u / BYTES)         // samples a word
#define PIXELS (16u / BYTES)     // a thread's, each of two rows
uint Code(float v) { return uint(clamp(floor(v + 0.5), 0.0, a.x)); }
uint Up(uint code, uint at) { return code << (flags >> 8) << (at % PER * 8u * BYTES); }   // sample `at` of a row in its word
// a pixel of these codes with the assist. A PQ one of which a channel all but cancels out: seen_sure.hlsli
float3 SeenFilm(float3 yuv) {
    const float3 v = FilmRgb(yuv, rgb, codes); if (uint(SEEN_HOW) != LIGHT_PQ || (v.r == v.g && v.g == v.b)) return SeenApart(v, SEEN_ROWS);
    const float3 l = SeenPqLight(v), is = SeenLight(l, SEEN_ROWS);
    if (Cancels(is, l)) return SeenSure(yuv, rgb, FILM_LOW, FILM_CODES, SEEN_ROWS);
    return saturate(ToShown(is, LIGHT_PQ));
}

[numthreads(8, 8, 1)] void CS_SeenApartYuv(uint3 id : SV_DispatchThreadID)
{
    const uint x0 = id.x * PIXELS, y0 = id.y * 2u; if (x0 >= size.x || y0 >= size.y) return;
    const uint2 chroma = (size + 1u) / 2u; const float red = 1.0 - rgb.x / 2.0, blue = 1.0 - rgb.w / 2.0;   // their shares of the luma
    uint4 rows[2] = { uint4(0u, 0u, 0u, 0u), uint4(0u, 0u, 0u, 0u) }, pairs = 0u; uint2 u = 0u, v = 0u;
    for (uint i = 0u; i < PIXELS / 2u && x0 / 2u + i < chroma.x; ++i) {
        const uint2 c = uint2(x0 / 2u + i, id.y); const float cb = Sample(from.z, from.y, c.x, c.y), cr = Sample(from.w, from.y, c.x, c.y); const bool colour = cb != codes.z || cr != codes.z; float2 sum = 0.0; float n = 0.0;
        for (uint k = 0u; k < 4u; ++k) {
            const uint2 p = c * 2u + uint2(k & 1u, k >> 1); if (any(p >= size)) continue;
            const float was = Sample(0u, from.x, p.x, p.y); uint code = uint(was); const uint at = i * 2u + (k & 1u);
            if (colour) { const float3 is = SeenFilm(float3(was, cb, cr)); const float luma = red * is.r + (1.0 - red - blue) * is.g + blue * is.b; code = Code(codes.x + luma / codes.y); sum += float2(is.b, is.r) - luma; n += 1.0; }
            rows[k >> 1][at / PER] |= Up(code, at);
        }
        const float2 mean = sum / max(n, 1.0) / (rgb.wx * codes.w) + codes.z; const uint cu = colour ? Code(mean.x) : uint(cb), cv = colour ? Code(mean.y) : uint(cr);
        u[i / PER] |= Up(cu, i); v[i / PER] |= Up(cv, i); pairs[i * 2u / PER] |= Up(cu, i * 2u) | Up(cv, i * 2u + 1u);
    }
    for (uint r = 0u; r < 2u && y0 + r < size.y; ++r) shown[(y0 + r) * to.x + id.x] = rows[r];
    if (flags & 1u) shown[to.z + id.y * to.y + id.x] = pairs;
    else { halves[to.z + id.y * to.y + id.x] = u; halves[to.w + id.y * to.y + id.x] = v; }
}
