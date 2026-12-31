#include "../../logic/picture/area_weight.hlsli"   // the edge of an area left alone, areas.h's text
static const float3 LUMA709 = float3(0.2126, 0.7152, 0.0722);
static const float EDGE_LO = 0.15, EDGE_HI = 0.85;   // the feather of the mask
cbuffer Params : register(b0) {
    uint2 size; float2 maskScale;      // pixel -> mask uv
    float2 cam; float camScale; float t; // camera of the pair at output scale (pixels), phase of this frame
    uint flags; float split; uint side; float feather;   // flags: 1 whole, 2 nearest, 4 line art, 8 mask, 16 divider, 32 areas
    float gainMax; float doubled; float2 tap;   // tap: one feather step in mask uv
    float tSwitch; float areaFeather; uint2 origin;   // nearest: B from this t (0.5; P9 film time: the drawing's film time); areas alone: the pass covers their bounds from here
    float4 areas[4];                             // left, top, right, bottom in thousandths; right <= left: none
};
Texture2D<float4> G : register(t0);
Texture2D<float4> A : register(t1);
Texture2D<float4> B : register(t2);
Texture2D<float> M : register(t3);
SamplerState S : register(s0);
RWTexture2D<float4> O : register(u0);

float2 Warp(float2 x, bool fromB)
{
    const float2 c = 0.5 * float2(size);
    const float st = 1.0 + t * (camScale - 1.0);
    const float2 p = c + (x - c - t * cam) / st;            // where the content at x was in A
    return fromB ? c + camScale * (p - c) + cam : p;       // ... and where it is in B
}
float4 Real(float2 x, bool fromB)
{
    const float2 uv = Warp(x, fromB) / float2(size);
    return fromB ? B.SampleLevel(S, uv, 0) : A.SampleLevel(S, uv, 0);
}
float Luma(float4 c) { return dot(c.rgb, LUMA709); }
// the last step: in the areas left alone the real frame before (A), untouched; alpha stays the generated frame's
float4 Left(float4 o, uint2 q, float alpha)
{
    float w = 0.0;
    if (flags & 32) [unroll] for (int i = 0; i < 4; ++i)
        w = max(w, AreaWeight(q.x + 0.5, q.y + 0.5, size.x, size.y, areaFeather, areas[i].x, areas[i].y, areas[i].z, areas[i].w));
    if (w > 0.0) { const float4 a = A[q]; o = w < 1.0 ? lerp(o, a, w) : a; }
    return float4(o.rgb, alpha);
}

[numthreads(16, 16, 1)]
void CS_Hold(uint3 at : SV_DispatchThreadID)
{
    const uint2 id = at.xy + origin;
    if (id.x >= size.x || id.y >= size.y) return;
    const float2 x = float2(id.xy) + 0.5;
    const float4 g = G[id.xy];
    if ((flags & 16) && abs(x.x - split) < 1.0) { O[id.xy] = float4(0.5, 0.5, 0.5, g.a); return; }
    const bool inside = split < 0.0 || (side == 0 ? x.x < split : x.x >= split);
    if (!inside) { O[id.xy] = Left(g, id.xy, g.a); return; }
    const bool fromB = (flags & 2) != 0 && t >= tSwitch;
    float m = 0.0;
    if (flags & 1) m = 1.0;
    else if (flags & 8) {
        const float2 uv = x * maskScale;
        const float2 d = tap * 0.75;
        float s = 0.0, w = 0.0;
        [unroll] for (int j = -1; j <= 1; ++j) [unroll] for (int i = -1; i <= 1; ++i) {
            const float k = (2.0 - abs(i)) * (2.0 - abs(j));
            s += k * M.SampleLevel(S, uv + float2(i, j) * d, 0); w += k;
        }
        m = smoothstep(EDGE_LO, EDGE_HI, s / w);
    }
    float4 o = g;
    if (m > 0.0) o = lerp(g, Real(x, fromB), m);
    if ((flags & 4) && m < 1.0) {
        // line contrast: high-pass of g and of the nearest real frame (camera-warped) over 3 x 3 taps
        const bool nb = t >= 0.5;
        float eg = 0.0, er = 0.0;
        const float lg = Luma(g), lr = Luma(Real(x, nb));
        [unroll] for (int j = -1; j <= 1; ++j) [unroll] for (int i = -1; i <= 1; ++i) {
            if (i == 0 && j == 0) continue;
            const float2 q = x + float2(i, j);
            const float hg = lg - Luma(G[uint2(clamp(q, 0.5, float2(size) - 0.5))]);
            const float hr = lr - Luma(Real(q, nb));
            eg += hg * hg; er += hr * hr;
        }
        const float floorE = 1e-5;
        if (eg > floorE || er > floorE) {
            const float ratio = sqrt((er + floorE) / (eg + floorE));
            if (ratio < doubled) {
                // far more line energy than the drawing has: a doubled line; the nearest real frame there
                o = lerp(o, Real(x, nb), 1.0 - m);
            } else if (ratio > 1.0) {
                // a softened line: its high-pass scaled up (luma direction), at most gainMax
                const float4 avg = (G[uint2(clamp(x + float2(1, 0), 0.5, float2(size) - 0.5))] + G[uint2(clamp(x - float2(1, 0), 0.5, float2(size) - 0.5))] +
                                    G[uint2(clamp(x + float2(0, 1), 0.5, float2(size) - 0.5))] + G[uint2(clamp(x - float2(0, 1), 0.5, float2(size) - 0.5))]) * 0.25;
                const float k = min(ratio, gainMax) - 1.0;
                o.rgb = lerp(o.rgb, o.rgb + k * (g.rgb - avg.rgb), 1.0 - m);
            }
        }
    }
    O[id.xy] = Left(o, id.xy, g.a);
}
