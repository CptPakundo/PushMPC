// The core's SDR to HDR stage (engine/src/stages/sdr_pass.h): the graph's SDR R'G'B' -> HDR10 (PQ, BT.2020, 10 bit), and the limiter's sums of a real frame.
#include "sdr_curve.hlsli"
#define COUNT_AT 12   // the fourth sum: the pixels
cbuffer K : register(b0) { uint2 size; uint2 pad; float4 a; float4 b; };   // a, b: SdrCurve's (sdr_curve.hlsli)
Texture2D src : register(t0);
RWTexture2D<unorm float4> dst : register(u0);
RWByteAddressBuffer sums : register(u0);   // never cleared: the reader takes the difference

[numthreads(8, 8, 1)] void CS_SdrCurve(uint3 id : SV_DispatchThreadID) {
    if (id.x >= size.x || id.y >= size.y) return;
    dst[id.xy] = float4(saturate(SdrCurve(src[id.xy].rgb, a, b) + (b.z > 0.5 ? Dither3(id.xy) / 1023.0 : 0.0)), 1.0);
}
groupshared uint gsA, gsB, gsM, gsN;
[numthreads(8, 8, 1)] void CS_SdrCurveSums(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    if (gi == 0) { gsA = 0; gsB = 0; gsM = 0; gsN = 0; }
    GroupMemoryBarrierWithGroupSync();
    const uint2 p = id.xy * 8u + 4u;
    if (p.x < size.x && p.y < size.y) {
        const float3 v = SdrCurveSums(saturate(src[p].rgb), a, b);
        uint o;
        InterlockedAdd(gsA, uint(v.x), o); InterlockedAdd(gsB, uint(v.y), o); InterlockedAdd(gsM, uint(v.z), o); InterlockedAdd(gsN, 1u, o);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0 && gsN) { sums.InterlockedAdd(0, gsA); sums.InterlockedAdd(4, gsB); sums.InterlockedAdd(8, gsM); sums.InterlockedAdd(COUNT_AT, gsN); }
}
