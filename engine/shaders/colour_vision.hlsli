// Colour vision assist, the one text of its rule for every shader (logic/picture/colour_vision.h: what it is, and its numbers): the picture's value as light, the matrix, and back.
// Needs sdr_curve.hlsli and light.hlsli before it.
// PQ's light here without PqEotf's divisor: that takes one number from another close to it and loses two digits of every bright light, which the matrix then hands to a dark channel (up to 37 codes of 10
// bits). q = 1 - p, by its series, is the same formula with nothing lost
#define SEEN_PQ_LOW 0.1640625   // 1 - PQ_C1, and PQ_C2 - PQ_C3
#define SEEN_PQ_LEAST 0.000000001
float3 SeenPqLight(float3 v) {
    const float3 t = -log(max(saturate(v), SEEN_PQ_LEAST)) / PQ_M2;   // 0 to 0.27
    const float3 q = t * (1.0 - t / 2.0 * (1.0 - t / 3.0 * (1.0 - t / 4.0 * (1.0 - t / 5.0 * (1.0 - t / 6.0)))));
    return pow(max(SEEN_PQ_LOW - q, 0.0) / (SEEN_PQ_LOW + PQ_C3 * q), 1.0 / PQ_M1) * PQ_ONE;
}
float3 SeenToLight(float3 v, uint how) { return how == LIGHT_PQ ? SeenPqLight(v) : ToLight(v, how); }
// r0, r1, r2: Numbers; the last of each row: how the picture holds light (light.hlsli LIGHT_*). A grey is handed on as it came, to the last bit
float3 SeenLight(float3 l, float4 r0, float4 r1, float4 r2) { return float3(dot(r0.xyz, l), dot(r1.xyz, l), dot(r2.xyz, l)); }   // of a picture whose light is at hand
float3 SeenApart(float3 v, float4 r0, float4 r1, float4 r2) {
    if (v.r == v.g && v.g == v.b) return v;
    const uint how = (uint)r0.w; const float3 l = SeenToLight(v, how);
    const float3 is = ToShown(SeenLight(l, r0, r1, r2), how);
    return how == LIGHT_LINEAR ? is : saturate(is);
}
