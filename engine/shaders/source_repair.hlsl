// BT.709: R - Y / V, G - Y / U and V, B - Y / U; the code spans of limited-range luma and chroma
static const float V_R = 1.5748, U_G = 0.1873, V_G = 0.4681, U_B = 1.8556, SPAN_Y = 219.0, SPAN_C = 224.0;
static const float TAP_STEP = 0.75;   // feather taps, in mask steps
static const float MEAN4 = 0.25, TAPS = 9.0;   // high-pass: the mean of 4 neighbours, taps of the energy
cbuffer Params : register(b0) { uint2 size; float2 maskScale; float lo, hi; float depthScale; uint parts; float4 shift01; float2 shift2; float detail; float pad; };
Texture2D<float> inY : register(t0);
Texture2D<float2> inUV : register(t1);
Texture2D<float4> rep0 : register(t2);
Texture2D<float4> mask : register(t3);
Texture2D<float4> rep1 : register(t4);
Texture2D<float4> rep2 : register(t5);
SamplerState lin : register(s0);
RWTexture2D<unorm float4> outRgb : register(u0);
RWTexture2D<unorm float> outY : register(u1);
RWTexture2D<unorm float2> outUV : register(u2);

// GA_FULL: a film in full range (black 0, white and the colour's swing all codes), a bytecode of its own: the other's pictures stay to the last bit what they were
#ifdef GA_FULL
float noColour() { return depthScale > 1.0 ? 512.0 / 1023.0 : 128.0 / 255.0; }   // 10 bits, 8 bits
float3 toRgb(float y, float2 uv)
{
    const float Y = y * depthScale, U = uv.x * depthScale - noColour(), V = uv.y * depthScale - noColour();
    return saturate(float3(Y + V_R * V, Y - U_G * U - V_G * V, Y + U_B * U));
}
float3 toYuv(float3 c)
{
    const float Y = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
    return float3(Y, (c.b - Y) / U_B + noColour(), (c.r - Y) / V_R + noColour()) / depthScale;
}
#else
// BT.709 limited range, normalised values (depthScale maps a P010 R16 sample to the same 0..1 code scale as NV12)
float3 toRgb(float y, float2 uv)
{
    const float Y = (y * depthScale - 16.0 / 255.0) * (255.0 / 219.0);
    const float U = (uv.x * depthScale - 128.0 / 255.0) * (255.0 / 224.0);
    const float V = (uv.y * depthScale - 128.0 / 255.0) * (255.0 / 224.0);
    return saturate(float3(Y + V_R * V, Y - U_G * U - V_G * V, Y + U_B * U));
}
float3 toYuv(float3 c)
{
    const float Y = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
    const float U = (c.b - Y) / 1.8556, V = (c.r - Y) / 1.5748;
    return float3((Y * SPAN_Y + 16.0) / 255.0, (U * SPAN_C + 128.0) / 255.0, (V * SPAN_C + 128.0) / 255.0) / depthScale;
}
#endif
float3 maskAt(float2 uv)
{
    float3 m = 0; float ws = 0;
    [unroll] for (int j = -2; j <= 2; ++j) [unroll] for (int i = -2; i <= 2; ++i) {
        const float w = (3 - abs(i)) * (3 - abs(j));
        m += w * mask.SampleLevel(lin, uv + float2(i, j) * TAP_STEP * maskScale, 0).rgb; ws += w;
    }
    return smoothstep(lo, hi, m / ws);
}
float2 shiftOf(uint i) { return i == 0 ? shift01.xy : i == 1 ? shift01.zw : shift2; }
float4 repAt(uint i, float2 uv)
{
    if (i == 0) return rep0.SampleLevel(lin, uv, 0);
    if (i == 1) return rep1.SampleLevel(lin, uv, 0);
    return rep2.SampleLevel(lin, uv, 0);
}
float repY(uint i, float2 p) { return toYuv(repAt(i, p / float2(size)).rgb).x; }   // p in pixels (centres at +0.5)
float slotY(int2 q) { return inY.Load(int3(clamp(q, int2(0, 0), int2(size) - 1), 0)); }
// local high-pass energy: 9 taps over 5 x 5 pixels of |pixel - mean of its 4 neighbours|
float energyRep(uint i, float2 p)
{
    float e = 0;
    [unroll] for (int j = -2; j <= 2; j += 2) [unroll] for (int k = -2; k <= 2; k += 2) {
        const float2 q = p + float2(k, j);
        e += abs(repY(i, q) - MEAN4 * (repY(i, q + float2(1, 0)) + repY(i, q - float2(1, 0)) + repY(i, q + float2(0, 1)) + repY(i, q - float2(0, 1))));
    }
    return e / TAPS;
}
float energySlot(int2 p)
{
    float e = 0;
    [unroll] for (int j = -2; j <= 2; j += 2) [unroll] for (int k = -2; k <= 2; k += 2) {
        const int2 q = p + int2(k, j);
        e += abs(slotY(q) - MEAN4 * (slotY(q + int2(1, 0)) + slotY(q - int2(1, 0)) + slotY(q + int2(0, 1)) + slotY(q - int2(0, 1))));
    }
    return e / TAPS;
}

[numthreads(16, 16, 1)]
void CS_ToRgb(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= size.x || id.y >= size.y) return;
    outRgb[id.xy] = float4(toRgb(inY.Load(int3(id.xy, 0)), inUV.Load(int3(id.xy / 2, 0))), 1);
}
[numthreads(16, 16, 1)]
void CS_RepairY(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= size.x || id.y >= size.y) return;
    const float y = inY.Load(int3(id.xy, 0));
    const float3 m = maskAt((float2(id.xy) + 0.5) / float2(size));
    float c = y;
    [loop] for (uint i = 0; i < parts; ++i) {
        const float mi = i == 0 ? m.r : i == 1 ? m.g : m.b;
        if (mi <= 0.001) continue;
        const float2 p = float2(id.xy) + 0.5 - shiftOf(i);
        float r = repY(i, p);
        if (detail > 0) {
            const float hf = r - 0.25 * (repY(i, p + float2(1, 0)) + repY(i, p - float2(1, 0)) + repY(i, p + float2(0, 1)) + repY(i, p - float2(0, 1)));
            const float g = clamp(sqrt((energySlot(int2(id.xy)) + 1e-4) / (energyRep(i, p) + 1e-4)), 0.8, 1.6);
            r += (g - 1.0) * hf;
        }
        c = lerp(c, r, mi);
    }
    outY[id.xy] = c;
}
[numthreads(16, 16, 1)]
void CS_RepairUV(uint3 id : SV_DispatchThreadID)
{
    const uint2 cs = size / 2;
    if (id.x >= cs.x || id.y >= cs.y) return;
    const float2 uv = inUV.Load(int3(id.xy, 0));
    const float3 m = maskAt((float2(id.xy * 2) + 1.0) / float2(size));
    float2 c = uv;
    [loop] for (uint i = 0; i < parts; ++i) {
        const float mi = i == 0 ? m.r : i == 1 ? m.g : m.b;
        if (mi <= 0.001) continue;
        // the 2 x 2 luma pixels of this chroma sample: bilinear at their centre is their mean (with the camera residual)
        const float3 s = repAt(i, (float2(id.xy * 2) + 1.0 - shiftOf(i)) / float2(size)).rgb;
        c = lerp(c, toYuv(s).yz, mi);
    }
    outUV[id.xy] = c;
}
