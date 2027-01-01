// Grain laid over a finished picture (engine/src/stages/grain_pass.h; which grain: logic/picture/grain_lay.h). Its deviation is known in the luma codes of the film. Where the shown picture
// holds light the same way, as many codes are added to its red, green and blue, which is what adding to the luma is. Elsewhere (an SDR film shown as HDR, scRGB, HLG as PQ) the light of the
// pixel says which code it had, and it gets the share of light that many codes are there: near the truth, since the film's own way to this light is not known here.
#include "sdr_curve.hlsli"
#include "light.hlsli"
#include "../../logic/picture/grain_lay.h"
cbuffer GB : register(b0) { uint2 size; uint cell, over, seed, film, shown, pad; float4 am[2]; };   // grain_back.h LayConsts
Texture2D src : register(t0);
StructuredBuffer<float> tile : register(t1);
RWTexture2D<float4> dst : register(u0);
static const float HLG_ONE = 1000.0f, HLG_GAMMA = 1.2f;   // cd/m2 at 1.0; BT.2100's system gamma there
static const float HLG_A = 0.17883277f, HLG_B = 0.28466892f, HLG_C = 0.55991073f, HLG_KNEE = 12.0f, HLG_LOW = 3.0f;   // BT.2100's HLG
// the film's luma signal (0 to 1) of a light, and back
float Signal(float l, uint how)
{
    if (how == LIGHT_PQ) return PqOetf((l / PQ_ONE).xxx).x;
    if (how == LIGHT_SDR) return saturate(pow(max(l, 0.0f) / SDR_ONE, 1.0f / SDR_POWER));
    float e = pow(max(l, 0.0f) / HLG_ONE, 1.0f / HLG_GAMMA);
    return saturate(e * HLG_KNEE <= 1.0f ? sqrt(HLG_LOW * e) : HLG_A * log(max(HLG_KNEE * e - HLG_B, 1e-6f)) + HLG_C);
}
float Light(float s, uint how)
{
    if (how == LIGHT_PQ) return PqEotf(s.xxx).x * PQ_ONE;
    if (how == LIGHT_SDR) return pow(s, SDR_POWER) * SDR_ONE;
    float e = s <= 0.5f ? s * s / HLG_LOW : (exp((s - HLG_C) / HLG_A) + HLG_B) / HLG_KNEE;
    return pow(max(e, 0.0f), HLG_GAMMA) * HLG_ONE;
}
[numthreads(8, 8, 1)] void CS_GrainBack(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= size.x || id.y >= size.y) return;
    float4 p = src[id.xy]; const float amount[6] = {am[0].x, am[0].y, am[0].z, am[0].w, am[1].x, am[1].y};
    const bool same = film == shown; const float3 luma = shown == LIGHT_PQ ? float3(0.2627f, 0.6780f, 0.0593f) : float3(KR_709, KG_709, KB_709);   // BT.2020's, BT.709's
    const float3 light = same ? p.rgb : ToLight(p.rgb, shown); const float signal = same ? dot(p.rgb, luma) : Signal(dot(light, luma), film);
    const float a = Deviation(amount, BLACK + RANGE * signal);
    if (a > 0.0f) {
        const float g = a * Pattern(tile, (int)cell, (int)over, seed, (int)id.x, (int)id.y) / RANGE;
        if (same) p.rgb += g; else p.rgb = ToShown(light * (Light(saturate(signal + g), film) / max(Light(signal, film), 1e-6f)), shown);
    }
    dst[id.xy] = p;
}
