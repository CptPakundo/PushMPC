// The Vulkan engine's last step where an ordinary film is shown as HDR10 (engines/gpu/gpu_engine_curve.cpp): the finished 4:2:0 picture as it lies in a buffer, planar, in the film's own
// depth, matrix and range -> PQ, BT.2020, 10 bit, 4:2:0, planar or interleaved. The curve: sdr_curve.hlsli, as in the core's stage.
// A chroma sample stands for its four pixels, and their mean goes out: no colour is spread and gathered again, so none moves (measured against the main core's way, which spreads it:
// 38 to 43 codes off the truth at hard colour edges, 44 to 50 there). The processor's form has the same rule (logic/hdr/sdr_to_hdr10.h).
#include "sdr_curve.hlsli"
// from, to: words a row of luma, words a row of chroma, where U begins, where V does; in 4 bytes; in 16, but for planar chroma, in 8. flags: bit 0 U and V interleaved, bit 1 the film has BT.2020's primaries, bits 8.. how far up a sample's bits lie (going out)
// rgb, codes: FilmRgb's; a, b: SdrCurve's
[[vk::push_constant]] cbuffer SY { uint2 size; uint bytes, flags; uint4 from, to; float4 rgb, codes, a, b; };
[[vk::binding(0)]] StructuredBuffer<uint> film;
// where the picture goes, by 16 bytes and by 8: two views of one buffer, a binding each. A thread stores once a row, right behind its neighbour's: stores with a gap to the next thread's cross the bus one by
// one, which took thirty times as long
[[vk::binding(1)]] RWStructuredBuffer<uint4> shown;
[[vk::binding(2)]] RWStructuredBuffer<uint2> halves;
#define CHROMA_SEED 0x8000u   // the dither's place for chroma, as the filter's P010 has it

float Sample(uint at, uint row, uint x, uint y) { const uint per = 4u / bytes, word = film[at + y * row + x / per], bits = 8u * bytes; return float((word >> ((x % per) * bits)) & (bytes == 1u ? 0xFFu : 0xFFFFu)); }
float3 Film(float3 yuv) { const float3 c = FilmRgb(yuv, rgb, codes); return flags & 2u ? To709(c, a.x) : c; }
uint Code(float v) { return (uint)clamp(floor(v + 0.5), 0.0, 1023.0) << (flags >> 8); }
uint2 Four(uint4 c) { return uint2(c.x | c.y << 16, c.z | c.w << 16); }

// a thread: 8 x 2 pixels, whole words in every plane
[numthreads(8, 8, 1)] void CS_SdrCurveYuv(uint3 id : SV_DispatchThreadID)
{
    const uint x0 = id.x * 8u, y0 = id.y * 2u; if (x0 >= size.x || y0 >= size.y) return;
    const uint2 chroma = (size + 1u) / 2u; uint4 u = 0u, v = 0u; uint4 row[4] = { u, u, u, u };
    for (uint i = 0u; i < 4u && x0 / 2u + i < chroma.x; ++i) {
        const uint2 c = uint2(x0 / 2u + i, id.y); const float cb = Sample(from.z, from.y, c.x, c.y), cr = Sample(from.w, from.y, c.x, c.y); float2 sum = 0.0; float n = 0.0;
        for (uint k = 0u; k < 4u; ++k) {
            const uint2 p = c * 2u + uint2(k & 1u, k >> 1); if (any(p >= size)) continue;
            const float3 e = Enc2020(SdrCurve(Film(float3(Sample(0u, from.x, p.x, p.y), cb, cr)), a, b)); const uint at = i * 2u + (k & 1u);
            row[(k >> 1) * 2u + at / 4u][at % 4u] = Code(e.x + (b.z > 0.5 ? Tpdf(p, 1u) : 0.0)); sum += e.yz; n += 1.0;
        }
        const float2 d = b.z > 0.5 ? float2(Tpdf(c + CHROMA_SEED, 2u), Tpdf(c + CHROMA_SEED, DITHER_B)) : 0.0; u[i] = Code(sum.x / n + d.x); v[i] = Code(sum.y / n + d.y);
    }
    for (uint r = 0u; r < 2u && y0 + r < size.y; ++r) shown[(y0 + r) * to.x + id.x] = uint4(Four(row[r * 2u]), Four(row[r * 2u + 1u]));
    if (flags & 1u) shown[to.z + id.y * to.y + id.x] = uint4(Four(uint4(u.x, v.x, u.y, v.y)), Four(uint4(u.z, v.z, u.w, v.w)));
    else { halves[to.z + id.y * to.y + id.x] = Four(u); halves[to.w + id.y * to.y + id.x] = Four(v); }
}
