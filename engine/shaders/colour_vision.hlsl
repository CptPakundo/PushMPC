// The core's Colour vision assist (engine/src/stages/vision_pass.h): the last pass over a finished picture, whatever it holds.
#include "sdr_curve.hlsli"
#include "light.hlsli"
#include "colour_vision.hlsli"
#define SEEN_SURELY
#include "seen_sure.hlsli"
cbuffer K : register(b0) { uint2 size; uint2 pad; float4 r0, r1, r2; };   // SeenApart's
Texture2D src : register(t0);
RWTexture2D<float4> dst : register(u0);
[numthreads(8, 8, 1)] void CS_SeenApart(uint3 id : SV_DispatchThreadID) {
    if (id.x >= size.x || id.y >= size.y) return;
    const float4 p = src[id.xy];
    dst[id.xy] = float4(SeenSurely(p.rgb, r0, r1, r2), p.a);
}
